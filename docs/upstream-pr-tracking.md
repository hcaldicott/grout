# Grout bug / PR tracker

Checked 18 October 2026. Includes all 9 PRs submitted by `hcaldicott` to
`DPDK/grout`, including merged work, plus identified bugs still needing a PR.
Update this table when a bug is found or its PR status changes.

| Bug / change | PR | Status / action |
| --- | --- | --- |
| Tagged ingress on native bridge parents can crash Grout | [#777](https://github.com/DPDK/grout/pull/777) | **Open** — already submitted; do not duplicate. |
| Use only vhost queues enabled by the guest | [#729](https://github.com/DPDK/grout/pull/729) | **Open** — follow review; check downstream changes before updating. |
| Bundled FRR build on AlmaLinux 9 | [#727](https://github.com/DPDK/grout/pull/727) | **Open** — follow review. |
| Trace-copy abandon-path test coverage | [#726](https://github.com/DPDK/grout/pull/726) | **Merged** — PR sorted. |
| Connected routes lost during protocol replay | [#703](https://github.com/DPDK/grout/pull/703) | **Merged** — PR sorted. |
| Unsupported all-multicast mode handling | [#702](https://github.com/DPDK/grout/pull/702) | **Merged** — PR sorted. |
| Flow hashing on ports without RSS | [#701](https://github.com/DPDK/grout/pull/701) | **Open** — check against downstream flow-hash changes before updating. |
| Trace pool exhaustion can spin | [#700](https://github.com/DPDK/grout/pull/700) | **Merged** — PR sorted. |
| Bond MAC changes when attaching members | [#699](https://github.com/DPDK/grout/pull/699) | **Merged** — PR sorted. |
| Concurrent FDB learning / QSBR deadlock | Not submitted; local fix `75621a89`, standalone candidate `4ff672fd` | **Needs PR** — review/test and submit the focused fix. |
| `net_virtio_user` missing from checksum negotiation policy | Local fix `1bc560f8`; related [#776](https://github.com/DPDK/grout/pull/776) / [#756](https://github.com/DPDK/grout/issues/756) | **Needs upstream follow-up / release review** — `29abb611` currently omits the virtio-user case again (source diff, not a new live-failure test); retain/reapply the fix when preparing that release. #776 is another author's PR and is not verified to cover our fix. |
| Vhost-user L2 port MTU is not enforced (OVS-DPDK parity gap) | No PR submitted; local `722fa781` plus fixture correction `6a18f541` on `fix/port-tx-mtu` | **Local fix isolated-lab qualified; needs focused PR and release qualification** — E61 reproduces on current signed candidate source `1bc560f8`; patched Grout passes22 groups/30 vhost checks, including1400 fit,1401/1500 drops with counter, revert and interrupted updates. No driver filter/offload override. MTU/vhost issue/PR searches found no exact existing fix (not exhaustive). Signed x86_64/native rollout remains unqualified; live opt-in stays off. |
