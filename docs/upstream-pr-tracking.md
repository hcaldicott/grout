# Grout upstream PR tracker

Checked 30 December 2026 against Grout upstream `main` at `6d33139b`.
The all-active EVPN multihoming series tracks [Grout issue #698](https://github.com/DPDK/grout/issues/698).

EVPN-MH was rebased onto this upstream commit and validated on AlmaLinux 9
with the bundled DPDK 26.11 and FRR 10.8 snapshot.
[Rebased baseline and test coverage](evpn-mh-development.md#rebased-baseline)

## Submitted changes

| Change | PR | Status |
| --- | --- | --- |
| Concurrent FDB learning / QSBR self-deadlock | [#778](https://github.com/DPDK/grout/pull/778) | Closed on 30 December 2026 in favour of [#823](https://github.com/DPDK/grout/pull/823). |
| Tagged ingress on native bridge parents | [#777](https://github.com/DPDK/grout/pull/777) | Merged. |
| Guest-enabled vhost queues | [#729](https://github.com/DPDK/grout/pull/729) | Merged. |
| Bundled FRR build on AlmaLinux 9 | [#727](https://github.com/DPDK/grout/pull/727) | Draft. Local `review/frr-alma9-build` is based on current upstream and addresses the requested include formatting. Bundled FRR 10.7.1 and `dplane_grout.so` build on AlmaLinux 9 aarch64 with GCC 15.2.1 and DPDK 26.11. Update the draft and rerun upstream CI. |
| Trace-copy abandon-path coverage | [#726](https://github.com/DPDK/grout/pull/726) | Merged. |
| Connected routes across protocol replay | [#703](https://github.com/DPDK/grout/pull/703) | Merged. |
| Unsupported all-multicast mode | [#702](https://github.com/DPDK/grout/pull/702) | Merged. |
| Flow hashing on ports without RSS | [#701](https://github.com/DPDK/grout/pull/701) | Merged. |
| Trace pool exhaustion | [#700](https://github.com/DPDK/grout/pull/700) | Merged. |
| Preserve configured bond MAC | [#699](https://github.com/DPDK/grout/pull/699) | Merged. |

## Local changes awaiting upstream review

| Change | Local branch | Next validation |
| --- | --- | --- |
| Enforce port TX MTU, including vhost-user | `review/port-tx-mtu` | Extracted the two MTU commits into one commit on upstream. The Linux build and all 21 unit suites passed. Re-run the vhost checks against this baseline. Earlier isolated-lab results cover 1400-byte acceptance and oversize drops. |
| Keep static and external FDB entries over a stale learn | `evpn-mh-protodown` | A worker that missed an address can replace the entry the control plane has just inserted. Fixed with a grace period and a recheck after insertion, without a lock. Extract onto upstream `main` as its own commit. Measure bulk MAC installation from FRR first, as each new entry waits for one grace period. |
| Release HW filter references of replaced FDB entries | `evpn-mh-protodown` | References leak when an address is learned again before its deleted entry is reclaimed. Introduced by the deferred reclamation in #823. Extract onto upstream `main` as its own commit. |
| Withdraw learned FDB entries on link down | `fix/fdb-link-down` | The rebased bridge smoke test passed learned-MAC withdrawal and confirmed static-entry retention on a different port. Confirm static and external FDB entries survive on the affected port in the standalone PR validation. |
| FRR replay marker and timeout recovery | `fix/frr-replay` | Reproduce the marker failure against the current startup and sweep logic. Keep the marker fix and timeout policy independently reviewable. |
| Drain control TAP/TUN on packet pool exhaustion | `fix/pool-exhaustion` | Extract `164f1a30` and adapt it to the current allocation and rate-limited logging paths. The trace change is already upstream. |
| `net_virtio_user` software checksum policy | `evpn-mh-protodown` (`34aee017`) | Carried the checksum policy and its smoke case into the rebased integration branch. Verify on a host with `/dev/vhost-net`. Compare with [#776](https://github.com/DPDK/grout/pull/776) and [#756](https://github.com/DPDK/grout/issues/756). |

## EVPN-MH feature series

1. Start with L2 VTEP nexthops (`a2d5a170`) and FDB group forwarding and MAC ECMP (`3f9c9fea`). The rebased integration branch also contains upstream-compatible group reference accounting and lifecycle tests.
2. Extract synthetic VLAN metadata (`582d33cd`) and adapt the provider to FRR's upstream FDB nexthop operations (`f2d7a155`). [FRR #23056](https://github.com/FRRouting/frr/pull/23056) is merged and provides those operations in the FRR 10.8 development line.
3. Follow with bridge DF and split horizon (`4df8379c`), then LACP member protodown (`56a217b4`, `8754dd54`), each with its focused smoke coverage. [FRR #23766](https://github.com/FRRouting/frr/pull/23766) is still open. It was rebased onto FRR master on 30 December 2026 with the formatting feedback addressed, and awaits CI and review. The full `bgp_evpn_mh` topotest passes with the fix; only the attach case fails without it. Keep the carried patch as is: it applies to both the pinned 10.8 commit and master, whereas the rebased test hunk does not apply to 10.8.
