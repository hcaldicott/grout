// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Harrison Caldicott

#include "_cmocka.h"
#include "clock.h"
#include "config.h"
#include "control_queue.h"
#include "event.h"
#include "iface.h"
#include "l2.h"
#include "log.h"
#include "module.h"
#include "rcu.h"
#ifdef GR_BRIDGE_PORT_MAX_SPH_FILTERS
#include "nexthop.h"
#endif

#include <rte_eal.h>
#include <rte_hash.h>
#include <rte_lcore.h>
#include <rte_malloc.h>
#include <rte_mempool.h>

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <unistd.h>

#define BRIDGE_ID 42
#define PORT_ID 43
#define OTHER_PORT_ID 44
#define MAX_ENTRIES 1024
// A real QSBR self-deadlock must fail in bounded time, not hang CI.
#define WATCHDOG 5

int gr_rte_log_type;
struct log_types log_types = STAILQ_HEAD_INITIALIZER(log_types);
struct gr_config gr_config;
__thread gr_clock_ns_t clock_snapshot_ns;
__thread gr_wallclock_ns_t wallclock_snapshot_ns;
__thread bool clock_trusted;
_Atomic gr_clock_ns_t clock_wallclock_offset;

static struct module *fdb_module;
static struct rte_rcu_qsbr *test_rcu;
static cpu_set_t reader_affinity;
static struct event_base *test_base;
static struct iface *test_bridge;
static struct iface test_port = {
	.id = PORT_ID,
	.type = GR_IFACE_TYPE_PORT,
	.domain_id = BRIDGE_ID,
};
static struct iface other_port = {
	.id = OTHER_PORT_ID,
	.type = GR_IFACE_TYPE_PORT,
	.domain_id = BRIDGE_ID,
};
static const struct rte_ether_addr test_mac = {{0x02, 0, 0, 0, 0, 0x42}};
static const struct l3_addr no_vtep;

static api_handler_func add_handler, del_handler, flush_handler, config_handler;
static event_sub_cb_t remove_handler, down_handler, fdb_handler;

// Interleaving controls.
static pthread_barrier_t lookup_barrier;
static bool force_duplicate;
static bool force_api_race;
static bool signal_delete;
static atomic_bool first_inserted;
static atomic_bool reader_ready;
static atomic_bool release_reader;
static atomic_bool delete_started;
static _Thread_local int reader_slot = -1;
static _Thread_local bool first_lookup;

// Observations.
static atomic_uint add_events;
static atomic_uint del_events;
static int hw_refs[2]; // test_port, other_port
static bool ifaces_destroyed;

int __real_rte_hash_lookup_with_hash_data(
	const struct rte_hash *,
	const void *,
	hash_sig_t,
	void **
);
int __wrap_rte_hash_lookup_with_hash_data(
	const struct rte_hash *,
	const void *,
	hash_sig_t,
	void **
);
int __real_rte_hash_add_key_with_hash_data(
	const struct rte_hash *,
	const void *,
	hash_sig_t,
	void *
);
int __wrap_rte_hash_add_key_with_hash_data(
	const struct rte_hash *,
	const void *,
	hash_sig_t,
	void *
);
int __real_rte_hash_add_key_data(const struct rte_hash *, const void *, void *);
int __wrap_rte_hash_add_key_data(const struct rte_hash *, const void *, void *);
int32_t __real_rte_hash_del_key(const struct rte_hash *, const void *);
int32_t __wrap_rte_hash_del_key(const struct rte_hash *, const void *);

void __api_handler(uint32_t type, api_handler_func callback, const char *, size_t) {
	if (type == GR_FDB_ADD)
		add_handler = callback;
	if (type == GR_FDB_DEL)
		del_handler = callback;
	if (type == GR_FDB_FLUSH)
		flush_handler = callback;
	if (type == GR_FDB_CONFIG_SET)
		config_handler = callback;
}
void api_send(struct api_ctx *, uint32_t, const void *) { }
void event_subscribe(uint32_t type, event_sub_cb_t callback) {
	if (type == GR_EVENT_IFACE_REMOVE)
		remove_handler = callback;
	if (type == GR_EVENT_IFACE_STATUS_DOWN)
		down_handler = callback;
	if (type == GR_EVENT_FDB_ADD)
		fdb_handler = callback;
}
void __event_serializer(uint32_t, event_serializer_cb_t, size_t) { }
void module_register(struct module *mod) {
	fdb_module = mod;
}
struct rte_rcu_qsbr *gr_datapath_rcu(void) {
	return test_rcu;
}
struct iface *iface_from_id(uint16_t id) {
	// The interface table is gone when the module is finalized.
	assert(!ifaces_destroyed);
	switch (id) {
	case BRIDGE_ID:
		return test_bridge;
	case PORT_ID:
		return &test_port;
	case OTHER_PORT_ID:
		return &other_port;
	}
	return NULL;
}
// Like the real implementation, count one reference per add and refuse to
// underflow.
int iface_add_eth_addr(struct iface *iface, const struct rte_ether_addr *) {
	hw_refs[iface->id - PORT_ID]++;
	return 0;
}
int iface_del_eth_addr(struct iface *iface, const struct rte_ether_addr *) {
	if (hw_refs[iface->id - PORT_ID] == 0)
		return errno_set(ENOENT);
	hw_refs[iface->id - PORT_ID]--;
	return 0;
}
#ifdef GR_BRIDGE_PORT_MAX_SPH_FILTERS
struct nexthop *nexthop_lookup_id(uint32_t) {
	return NULL;
}
#endif

// Worker to control plane queue with the same semantics as the real one.
static struct {
	control_queue_cb_t cb;
	void *obj;
	uintptr_t priv;
} queue[CONTROL_QUEUE_SIZE];
static unsigned queue_len;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;

int control_queue_push(control_queue_cb_t cb, void *obj, uintptr_t priv) {
	int ret = -ENOBUFS;

	pthread_mutex_lock(&queue_lock);
	if (queue_len < ARRAY_DIM(queue)) {
		queue[queue_len].cb = cb;
		queue[queue_len].obj = obj;
		queue[queue_len].priv = priv;
		queue_len++;
		ret = 0;
	}
	pthread_mutex_unlock(&queue_lock);
	return ret;
}
void control_queue_done(void) { }
void control_queue_drain(uint32_t, const void *) {
	pthread_mutex_lock(&queue_lock);
	for (unsigned i = 0; i < queue_len; i++)
		queue[i].cb(queue[i].obj, queue[i].priv, NULL);
	queue_len = 0;
	pthread_mutex_unlock(&queue_lock);
}

static void notify(void *obj, uintptr_t event, const struct control_queue_drain *) {
	if (event == GR_EVENT_FDB_ADD)
		atomic_fetch_add(&add_events, 1);
	if (event == GR_EVENT_FDB_DEL)
		atomic_fetch_add(&del_events, 1);
	fdb_handler(event, obj);
}
void event_push(uint32_t event, const void *obj) {
	if (rte_lcore_has_role(rte_lcore_id(), ROLE_NON_EAL))
		control_queue_push(notify, (void *)obj, event);
	else
		notify((void *)obj, event, NULL);
}

int __wrap_rte_hash_lookup_with_hash_data(
	const struct rte_hash *h,
	const void *key,
	hash_sig_t sig,
	void **data
) {
	int ret = __real_rte_hash_lookup_with_hash_data(h, key, sig, data);

	if (force_api_race && reader_slot >= 0 && !first_lookup) {
		assert(ret == -ENOENT);
		first_lookup = true;
		atomic_store(&reader_ready, true);
		while (!atomic_load(&release_reader))
			rte_pause();
	}
	if (force_duplicate && reader_slot >= 0 && !first_lookup) {
		assert(ret == -ENOENT);
		first_lookup = true;
		pthread_barrier_wait(&lookup_barrier);
		// Both readers observed a miss. Delay the second stale result
		// until the first real insert finishes to force the overwrite.
		if (reader_slot == 1)
			while (!atomic_load(&first_inserted))
				rte_pause();
	}
	return ret;
}

int __wrap_rte_hash_add_key_with_hash_data(
	const struct rte_hash *h,
	const void *key,
	hash_sig_t sig,
	void *data
) {
	int ret = __real_rte_hash_add_key_with_hash_data(h, key, sig, data);

	if (force_duplicate && reader_slot == 0 && ret == 0)
		atomic_store(&first_inserted, true);
	return ret;
}

int __wrap_rte_hash_add_key_data(const struct rte_hash *h, const void *key, void *data) {
	int ret = __real_rte_hash_add_key_data(h, key, data);

	// The control plane entry is visible. Resume the reader which missed it.
	if (force_api_race)
		atomic_store(&release_reader, true);
	return ret;
}

int32_t __wrap_rte_hash_del_key(const struct rte_hash *h, const void *key) {
	if (signal_delete)
		atomic_store(&delete_started, true);
	return __real_rte_hash_del_key(h, key);
}

static void learn(uint16_t iface_id, const struct rte_ether_addr *mac) {
	fdb_learn_internal(BRIDGE_ID, iface_id, mac, 0, &no_vtep);
}

static const struct fdb_entry *lookup(const struct rte_ether_addr *mac) {
	return fdb_lookup_internal(BRIDGE_ID, mac, 0);
}

static unsigned reader_enter(void) {
	assert(sched_setaffinity(0, sizeof(reader_affinity), &reader_affinity) == 0);
	assert(rte_thread_register() == 0);
	unsigned id = rte_lcore_id();
	assert(rte_rcu_qsbr_thread_register(test_rcu, id) == 0);
	rte_rcu_qsbr_thread_online(test_rcu, id);
	return id;
}

static void reader_exit(unsigned id) {
	rte_rcu_qsbr_quiescent(test_rcu, id);
	rte_rcu_qsbr_thread_offline(test_rcu, id);
	assert(rte_rcu_qsbr_thread_unregister(test_rcu, id) == 0);
	rte_thread_unregister();
}

static int activate_event(const struct event_base *, const struct event *ev, void *) {
	event_active((struct event *)ev, EV_TIMEOUT, 1);
	return 0;
}

// Run the ageing timer now: it reclaims every entry past its grace period.
static void age(void) {
	event_base_foreach_event(test_base, activate_event, NULL);
	assert_int_equal(event_base_loop(test_base, EVLOOP_NONBLOCK), 0);
	control_queue_drain(0, NULL);
}

static unsigned pool_avail(void) {
	return rte_mempool_avail_count(rte_mempool_lookup("fdb-1024"));
}

static int setup(void **) {
	alarm(WATCHDOG);
	return 0;
}

// Every test must leave an empty table, a full pool and no HW filter.
static int teardown(void **) {
	struct gr_fdb_flush_req flush = {0};

	force_duplicate = force_api_race = signal_delete = false;
	flush_handler(&flush, NULL);
	fdb_purge_iface(PORT_ID);
	fdb_purge_iface(OTHER_PORT_ID);
	control_queue_drain(0, NULL);
	age();
	alarm(0);
	int refs = hw_refs[0] + hw_refs[1];
	unsigned avail = pool_avail();
	hw_refs[0] = hw_refs[1] = 0;
	atomic_store(&add_events, 0);
	atomic_store(&del_events, 0);
	atomic_store(&first_inserted, false);
	atomic_store(&reader_ready, false);
	atomic_store(&release_reader, false);
	atomic_store(&delete_started, false);
	if (avail != MAX_ENTRIES)
		fprintf(stderr, "leaked %u fdb entries\n", MAX_ENTRIES - avail);
	if (refs != 0)
		fprintf(stderr, "leaked %d hardware filter references\n", refs);
	return avail != MAX_ENTRIES || refs != 0;
}

static void *learn_reader(void *arg) {
	unsigned id = reader_enter();
	reader_slot = (intptr_t)arg;
	first_lookup = false;
	learn(PORT_ID, &test_mac);
	reader_exit(id);
	return NULL;
}

static void duplicate_learning_does_not_wait_for_itself(void **) {
	pthread_t readers[2];

	force_duplicate = true;
	assert_int_equal(pthread_barrier_init(&lookup_barrier, NULL, 2), 0);
	assert_int_equal(pthread_create(&readers[0], NULL, learn_reader, (void *)0), 0);
	assert_int_equal(pthread_create(&readers[1], NULL, learn_reader, (void *)1), 0);
	assert_int_equal(pthread_join(readers[0], NULL), 0);
	assert_int_equal(pthread_join(readers[1], NULL), 0);
	assert_int_equal(pthread_barrier_destroy(&lookup_barrier), 0);
	force_duplicate = false;
	control_queue_drain(0, NULL);

	// The replaced entry is reclaimed without reporting the address as gone.
	assert_non_null(lookup(&test_mac));
	age();
	assert_non_null(lookup(&test_mac));
	assert_int_equal(pool_avail(), MAX_ENTRIES - 1);
	assert_int_equal(atomic_load(&del_events), 0);

	fdb_purge_iface(PORT_ID);
	assert_null(lookup(&test_mac));
	age();
	assert_int_equal(atomic_load(&del_events), 1);
	assert_int_equal(pool_avail(), MAX_ENTRIES);
}

static void api_insert_wins_over_a_stale_learning_miss(void **) {
	struct gr_fdb_add_req req = {
		.fdb = {
			.iface_id = OTHER_PORT_ID,
			.mac = test_mac,
			.flags = GR_FDB_F_STATIC,
		}
	};
	const struct fdb_entry *fdb;
	pthread_t reader;

	force_api_race = true;
	assert_int_equal(pthread_create(&reader, NULL, learn_reader, (void *)0), 0);
	while (!atomic_load(&reader_ready))
		rte_pause();
	assert_int_equal(add_handler(&req, NULL).status, 0);
	assert_int_equal(pthread_join(reader, NULL), 0);
	force_api_race = false;
	control_queue_drain(0, NULL);
	age();

	fdb = lookup(&test_mac);
	assert_non_null(fdb);
	assert_int_equal(fdb->flags, GR_FDB_F_STATIC);
	assert_int_equal(fdb->iface_id, OTHER_PORT_ID);
}

static void *learn_while_control_deletes(void *) {
	struct rte_ether_addr mac = test_mac;
	unsigned id = reader_enter();

	mac.addr_bytes[5]++;
	atomic_store(&reader_ready, true);
	while (!atomic_load(&delete_started))
		rte_pause();
	learn(PORT_ID, &mac);
	reader_exit(id);
	return NULL;
}

enum delete_kind {
	PURGE,
	API_DELETE,
	API_FLUSH,
	IFACE_REMOVE,
	IFACE_DOWN,
	AGE,
};

static void control_writers_never_block_online_learners(void **) {
	struct gr_fdb_flush_req flush = {.bridge_id = BRIDGE_ID, .iface_id = PORT_ID};
	struct gr_fdb_del_req del = {.bridge_id = BRIDGE_ID, .mac = test_mac};
	pthread_t reader;

	for (enum delete_kind kind = PURGE; kind <= AGE; kind++) {
		if (kind == IFACE_DOWN && down_handler == NULL)
			continue;
		alarm(WATCHDOG);
		learn(PORT_ID, &test_mac);
		assert_non_null(lookup(&test_mac));
		if (kind == AGE)
			((struct fdb_entry *)lookup(&test_mac))->last_seen = 0;
		atomic_store(&reader_ready, false);
		atomic_store(&delete_started, false);
		signal_delete = true;
		assert_int_equal(
			pthread_create(&reader, NULL, learn_while_control_deletes, NULL), 0
		);
		while (!atomic_load(&reader_ready))
			rte_pause();
		switch (kind) {
		case PURGE:
			fdb_purge_iface(PORT_ID);
			break;
		case API_DELETE:
			assert_int_equal(del_handler(&del, NULL).status, 0);
			break;
		case API_FLUSH:
			assert_int_equal(flush_handler(&flush, NULL).status, 0);
			break;
		case IFACE_REMOVE:
			remove_handler(GR_EVENT_IFACE_REMOVE, &test_port);
			break;
		case IFACE_DOWN:
			down_handler(GR_EVENT_IFACE_STATUS_DOWN, &test_port);
			break;
		case AGE:
			age();
			break;
		}
		assert_int_equal(pthread_join(reader, NULL), 0);
		signal_delete = false;
		assert_null(lookup(&test_mac));
		control_queue_drain(0, NULL);
		fdb_purge_iface(PORT_ID);
	}
	age();
}

static void pool_exhaustion_is_recoverable(void **) {
	struct rte_mempool *pool = rte_mempool_lookup("fdb-1024");
	void *held[MAX_ENTRIES];
	unsigned count = 0;

	assert_non_null(pool);
	while (count < ARRAY_DIM(held) && rte_mempool_get(pool, &held[count]) == 0)
		count++;
	assert_int_equal(count, ARRAY_DIM(held));
	learn(PORT_ID, &test_mac);
	assert_null(lookup(&test_mac));
	rte_mempool_put_bulk(pool, held, count);
	learn(PORT_ID, &test_mac);
	assert_non_null(lookup(&test_mac));
}

static void deleted_entries_outlive_their_readers(void **) {
	const struct fdb_entry *fdb;
	pthread_t reader;

	learn(PORT_ID, &test_mac);
	fdb = lookup(&test_mac);
	assert_non_null(fdb);
	atomic_store(&delete_started, false);
	assert_int_equal(pthread_create(&reader, NULL, learn_while_control_deletes, NULL), 0);
	while (!atomic_load(&reader_ready))
		rte_pause();
	fdb_purge_iface(PORT_ID);
	age();
	// The reader has not been quiescent since the deletion.
	assert_null(lookup(&test_mac));
	assert_int_equal(atomic_load(&del_events), 0);
	assert_int_equal(pool_avail(), MAX_ENTRIES - 1);
	assert_int_equal(fdb->iface_id, PORT_ID);
	atomic_store(&delete_started, true);
	assert_int_equal(pthread_join(reader, NULL), 0);
	age();
	assert_int_equal(atomic_load(&del_events), 1);
}

static void configuration_swap_reclaims_deleted_entries(void **) {
	struct gr_fdb_config_set_req req = {.max_entries = 2048};

	learn(PORT_ID, &test_mac);
	assert_int_equal(config_handler(&req, NULL).status, EBUSY);
	fdb_purge_iface(PORT_ID);
	assert_int_equal(config_handler(&req, NULL).status, 0);
	assert_int_equal(atomic_load(&del_events), 1);
	req.max_entries = MAX_ENTRIES;
	assert_int_equal(config_handler(&req, NULL).status, 0);
}

static void relearning_a_flushed_address_keeps_filters_balanced(void **) {
	learn(PORT_ID, &test_mac);
	assert_int_equal(hw_refs[1], 1);
	// The address comes back before the deleted entry is reclaimed.
	fdb_purge_iface(PORT_ID);
	learn(PORT_ID, &test_mac);
	age();
	assert_non_null(lookup(&test_mac));
	assert_int_equal(atomic_load(&del_events), 0);
	assert_int_equal(hw_refs[0], 0);
	assert_int_equal(hw_refs[1], 1);
	// Same thing when it comes back on another port.
	fdb_purge_iface(PORT_ID);
	learn(OTHER_PORT_ID, &test_mac);
	age();
	assert_int_equal(hw_refs[0], 1);
	assert_int_equal(hw_refs[1], 0);
}

static void link_down_reports_withdrawn_addresses_immediately(void **) {
	if (down_handler == NULL)
		skip();
	learn(PORT_ID, &test_mac);
	down_handler(GR_EVENT_IFACE_STATUS_DOWN, &test_port);
	assert_null(lookup(&test_mac));
	assert_int_equal(atomic_load(&del_events), 1);
	assert_int_equal(hw_refs[1], 0);
	assert_int_equal(pool_avail(), MAX_ENTRIES);
}

static void api_insert_succeeds_after_flushing_a_full_table(void **) {
	struct gr_fdb_add_req req = {
		.fdb = {
			.iface_id = OTHER_PORT_ID,
			.mac = test_mac,
			.flags = GR_FDB_F_EXTERN,
		}
	};
	struct rte_ether_addr mac = test_mac;

	for (unsigned i = 0; i < MAX_ENTRIES; i++) {
		mac.addr_bytes[3] = i >> 8;
		mac.addr_bytes[4] = i & 0xff;
		learn(PORT_ID, &mac);
	}
	assert_int_equal(pool_avail(), 0);
	fdb_purge_iface(PORT_ID);
	assert_int_equal(add_handler(&req, NULL).status, 0);
	assert_int_equal(lookup(&test_mac)->flags, GR_FDB_F_EXTERN);
}

#ifdef GR_BRIDGE_PORT_MAX_SPH_FILTERS
static void recycled_entries_do_not_inherit_a_nexthop_group(void **) {
	struct gr_fdb_add_req req = {
		.fdb = {
			.iface_id = PORT_ID,
			.mac = test_mac,
			.flags = GR_FDB_F_EXTERN,
			.nhg_id = 1234,
		}
	};

	// Leave the nexthop group ID in every object of the pool.
	for (unsigned i = 0; i < MAX_ENTRIES; i++) {
		req.fdb.mac.addr_bytes[3] = i >> 8;
		req.fdb.mac.addr_bytes[4] = i & 0xff;
		assert_int_equal(add_handler(&req, NULL).status, 0);
	}
	fdb_purge_iface(PORT_ID);
	age();
	assert_int_equal(pool_avail(), MAX_ENTRIES);

	learn(PORT_ID, &test_mac);
	assert_int_equal(lookup(&test_mac)->nhg_id, GR_NH_ID_UNSET);
	fdb_purge_iface(PORT_ID);

	assert_int_equal(fdb_add_local(BRIDGE_ID, &test_mac), 0);
	uint32_t nhg_id = lookup(&test_mac)->nhg_id;
	assert_int_equal(fdb_del_local(BRIDGE_ID, &test_mac), 0);
	assert_int_equal(nhg_id, GR_NH_ID_UNSET);
}
#endif

static atomic_bool stress_stop;
static atomic_ulong stress_learned;

static void *stress_reader(void *arg) {
	struct rte_ether_addr mac = test_mac;
	unsigned id = reader_enter();
	unsigned long n = 0;

	while (!atomic_load_explicit(&stress_stop, memory_order_relaxed)) {
		// Same addresses on every reader, alternating between two ports.
		for (unsigned i = 0; i < 32; i++) {
			mac.addr_bytes[4] = n % 128;
			learn(PORT_ID + ((intptr_t)arg & 1), &mac);
			const struct fdb_entry *fdb = lookup(&mac);
			if (fdb != NULL)
				assert(rte_is_same_ether_addr(&fdb->mac, &mac));
			n++;
		}
		rte_rcu_qsbr_quiescent(test_rcu, id);
	}
	atomic_fetch_add(&stress_learned, n);
	reader_exit(id);
	return NULL;
}

static void concurrent_learning_and_deletion_makes_progress(void **) {
	pthread_t readers[4];
	unsigned rounds = 0;

	alarm(WATCHDOG + 5);
	atomic_store(&stress_stop, false);
	for (intptr_t i = 0; i < (intptr_t)ARRAY_DIM(readers); i++)
		assert_int_equal(pthread_create(&readers[i], NULL, stress_reader, (void *)i), 0);
	for (time_t end = time(NULL) + 2; time(NULL) < end; rounds++) {
		fdb_purge_iface(PORT_ID + (rounds & 1));
		control_queue_drain(0, NULL);
		usleep(100);
	}
	atomic_store(&stress_stop, true);
	for (unsigned i = 0; i < ARRAY_DIM(readers); i++)
		assert_int_equal(pthread_join(readers[i], NULL), 0);
	printf("%lu lookups, %u deletion rounds\n", atomic_load(&stress_learned), rounds);
	assert_true(atomic_load(&stress_learned) > 0);
	fdb_purge_iface(PORT_ID);
	fdb_purge_iface(OTHER_PORT_ID);
	control_queue_drain(0, NULL);
	age();
	assert_int_equal(pool_avail(), MAX_ENTRIES);
	// Events may be lost when the control queue is full.
	hw_refs[0] = hw_refs[1] = 0;
}

#define fdb_unit_test(f) cmocka_unit_test_setup_teardown(f, setup, teardown)

int main(void) {
	cpu_set_t allowed;
	char lcores[64];

	assert(sched_getaffinity(0, sizeof(allowed), &allowed) == 0);
	reader_affinity = allowed;
	int cpu = 0;
	while (cpu < CPU_SETSIZE && !CPU_ISSET(cpu, &allowed))
		cpu++;
	assert(cpu < CPU_SETSIZE);
	snprintf(lcores, sizeof(lcores), "0@%d", cpu);
	char *args[] = {
		"fdb_test",
		"--lcores",
		lcores,
		"--no-huge",
		"--no-shconf",
		"--no-pci",
		"--no-telemetry",
		"-m",
		"128",
		NULL
	};
	assert(rte_eal_init(ARRAY_DIM(args) - 1, args) >= 0);
	test_rcu = rte_zmalloc(NULL, rte_rcu_qsbr_get_memsize(RTE_MAX_LCORE), RTE_CACHE_LINE_SIZE);
	assert(test_rcu != NULL);
	assert(rte_rcu_qsbr_init(test_rcu, RTE_MAX_LCORE) == 0);
	test_bridge = rte_zmalloc(
		NULL, sizeof(*test_bridge) + sizeof(struct iface_info_bridge), RTE_CACHE_LINE_SIZE
	);
	assert(test_bridge != NULL);
	test_bridge->id = BRIDGE_ID;
	test_bridge->type = GR_IFACE_TYPE_BRIDGE;
	struct iface_info_bridge *br = iface_info_bridge(test_bridge);
	br->ageing_time = 1;
	br->members[0] = &test_port;
	br->members[1] = &other_port;
	br->n_members = 2;
	gr_config.max_fdb_entries = MAX_ENTRIES;
	test_base = event_base_new();
	assert(test_base != NULL && fdb_module != NULL);
	fdb_module->init(test_base);
	const struct CMUnitTest tests[] = {
		fdb_unit_test(duplicate_learning_does_not_wait_for_itself),
		fdb_unit_test(api_insert_wins_over_a_stale_learning_miss),
		fdb_unit_test(control_writers_never_block_online_learners),
		fdb_unit_test(pool_exhaustion_is_recoverable),
		fdb_unit_test(deleted_entries_outlive_their_readers),
		fdb_unit_test(configuration_swap_reclaims_deleted_entries),
		fdb_unit_test(relearning_a_flushed_address_keeps_filters_balanced),
		fdb_unit_test(link_down_reports_withdrawn_addresses_immediately),
		fdb_unit_test(api_insert_succeeds_after_flushing_a_full_table),
#ifdef GR_BRIDGE_PORT_MAX_SPH_FILTERS
		fdb_unit_test(recycled_entries_do_not_inherit_a_nexthop_group),
#endif
		fdb_unit_test(concurrent_learning_and_deletion_makes_progress),
	};
	if (getenv("FDB_TEST") != NULL)
		cmocka_set_test_filter(getenv("FDB_TEST"));
	int ret = cmocka_run_group_tests(tests, NULL, NULL);
	// Leave a deleted entry pending so that it is only freed on shutdown.
	learn(PORT_ID, &test_mac);
	fdb_purge_iface(PORT_ID);
	assert(pool_avail() == MAX_ENTRIES - 1);
	ifaces_destroyed = true;
	alarm(WATCHDOG);
	fdb_module->fini(test_base);
	alarm(0);
	event_base_free(test_base);
	rte_free(test_bridge);
	rte_free(test_rcu);
	rte_eal_cleanup();
	return ret;
}
