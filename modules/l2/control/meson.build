# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Robin Jarry

src += files(
	'bridge.c',
	'bridge_port.c',
	'fdb.c',
  'flood.c',
  'vxlan.c',
)

inc += include_directories('.')

tests += [
  {
    'sources': files('fdb_test.c', 'fdb.c'),
    'link_args': [
      '-Wl,--wrap=rte_hash_lookup_with_hash_data',
      '-Wl,--wrap=rte_hash_add_key_with_hash_data',
      '-Wl,--wrap=rte_hash_add_key_data',
      '-Wl,--wrap=rte_hash_del_key',
    ],
  },
  {
    'sources': files('bridge_port_test.c', 'bridge_port.c'),
    'link_args': [
      '-Wl,--wrap=iface_from_id',
      '-Wl,--wrap=rte_calloc',
      '-Wl,--wrap=rte_free',
      '-Wl,--wrap=rte_rcu_qsbr_synchronize',
      '-Wl,--wrap=rte_zmalloc',
    ],
  }
]
