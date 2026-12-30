#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Harrison Caldicott

set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
version=${GROUT_RPM_VERSION:-0.19.3}
dist="$repo/dist/obs"
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT HUP INT TERM

# Prevent macOS bsdtar from emitting AppleDouble ._ files and provenance
# xattrs. Meson treats ._*.wrap files as package definitions on Linux.
export COPYFILE_DISABLE=1

verify_source() {
	expected=$1
	file=$2
	actual=$(sha256sum "$file" | awk '{print $1}')
	if test "$actual" != "$expected"; then
		echo "checksum mismatch: $file" >&2
		exit 1
	fi
}

dpdk="$repo/subprojects/packagecache/dpdk-26.11.tar.xz"
ecoli="$repo/subprojects/packagecache/libecoli-0.11.6.tar.gz"
frr="$repo/subprojects/packagecache/frr-10.7.1.tar.gz"

verify_source 392b7be5d830ecd6842ce12f5dbd530f8211c20efebc65e7992dfe15ee32ed33 "$dpdk"
verify_source bd4499f4d9944f357e44ba07f991639475051c044ee87b11cfa6959b8764ac43 "$ecoli"
verify_source 6aaf9d89deb94eeda6acceaa6fe48d8cd365d0908231e58f628538ff49696fc4 "$frr"

mkdir -p "$dist" "$stage/grout-$version/subprojects/packagecache"
git -C "$repo" archive --format=tar HEAD | tar -xf - -C "$stage/grout-$version"
cp "$dpdk" "$ecoli" "$stage/grout-$version/subprojects/packagecache/"
# COPYFILE_DISABLE prevents AppleDouble sidecars, while --no-xattrs also keeps
# com.apple.provenance metadata out of the POSIX source archive. GNU tar in the
# AlmaLinux builder otherwise warns about every such extended header.
tar --no-xattrs -C "$stage" -czf "$dist/grout-$version.tar.gz" "grout-$version"
cp "$frr" "$dist/frr-10.7.1.tar.gz"
cp "$repo/rpm/grout.spec" "$dist/grout.spec"
cp "$repo/rpm/frr.spec" "$dist/frr.spec"
cp "$repo/packaging/obs/frr-explicit-rd-smoke.py" "$dist/frr-explicit-rd-smoke.py"
cp "$repo/subprojects/packagefiles/frr/10.7-zebra-route-IPv4-link-local-neighbor-updates-through.patch" \
	"$dist/zebra-route-IPv4-link-local-neighbor-updates-through.patch"
cp "$repo/subprojects/packagefiles/frr/10.7-bgpd-fix-crash-when-debug-bgp-updates-out-enabled.patch" \
	"$dist/bgpd-fix-crash-when-debug-bgp-updates-out-enabled.patch"
cp "$repo/subprojects/packagefiles/frr/10.7-bgpd-retain-explicit-VNI-RD-matching-auto.patch" \
	"$dist/bgpd-retain-explicit-VNI-RD-matching-auto.patch"

echo "Prepared OBS sources in $dist"
