#!/bin/bash
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Harrison Caldicott

grout_max_mtu=9216
. $(dirname $0)/_init.sh

[ -c /dev/vhost-net ] || fail "virtio-user checksum test requires /dev/vhost-net"
grcli interface add bridge cb0 mtu 9000
for n in 0 1; do
	grcli interface add port c$n \
		devargs net_virtio_user$n,path=/dev/vhost-net,iface=x-c$n,mac=02:ca:00:00:00:0$n,queues=2 \
		mac 02:ca:00:00:00:0$n rxqs 2 mtu 9000 domain cb0
	# Match host attachment: the Linux peer has its own MAC/MTU. Do not
	# disable offloads with ethtool: capability negotiation must be correct.
	ip link set x-c$n address 02:cb:00:00:00:0$n mtu 9000
	netns_add n$n
	move_to_netns x-c$n n$n
	ip -n n$n address add 198.19.247.$((n+1))/24 dev x-c$n
	ip -n n$n -6 address add fd6e:ca:247::$((n+1))/64 dev x-c$n nodad
done

ip netns exec n0 ping -4 -c2 -i0.1 -W1 198.19.247.2
ip netns exec n0 ping -6 -c2 -i0.1 -W1 fd6e:ca:247::2

cat > $tmp/checksum_echo.py <<'PY'
import socket
import sys

mode, family, kind, address, port, size = sys.argv[1:]
family, kind, port, size = map(int, (family, kind, port, size))
data = (b'grout-virtio-user-checksum-' * (size // 25 + 1))[:size]
with socket.socket(family, kind) as sock:
    sock.settimeout(5)
    if mode == 'server':
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind((address, port))
        if kind == socket.SOCK_STREAM:
            sock.listen(1)
            conn, _ = sock.accept()
            with conn:
                conn.settimeout(5)
                received = b''
                while len(received) < size:
                    part = conn.recv(size - len(received))
                    assert part, 'short TCP request'
                    received += part
                assert received == data
                conn.sendall(received)
        else:
            received, peer = sock.recvfrom(65535)
            assert received == data
            sock.sendto(received, peer)
    else:
        sock.connect((address, port))
        sock.sendall(data) if kind == socket.SOCK_STREAM else sock.send(data)
        received = b''
        while len(received) < size:
            part = sock.recv(65535)
            assert part, 'short echo reply'
            received += part
        assert received == data, 'corrupted echo reply'
PY

# ICMP alone misses partially checksummed TCP/UDP frames. Exercise both IP
# families and a multi-packet TCP payload without any guest-side clamps.
port=47000
for family in 2 10; do
	address=198.19.247.2
	[ "$family" = 2 ] || address=fd6e:ca:247::2
	for kind in 1 2; do
		sizes="64 32768"
		[ "$kind" = 1 ] || sizes="64 4096"
		for size in $sizes; do
			ip netns exec n1 python3 $tmp/checksum_echo.py server $family $kind $address $port $size &
			server=$!
			echo "kill $server 2>/dev/null || :" >> $tmp/cleanup
			wait_listeners --netns n1 $port
			ip netns exec n0 python3 $tmp/checksum_echo.py client $family $kind $address $port $size
			wait $server
			port=$((port+1))
		done
	done
done
