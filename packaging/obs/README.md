# OBS packaging

This directory defines the signed AlmaLinux 9 x86_64 build for the EVPN-MH
Grout fork. The production repository is intentionally separate from the
OpenNebula VNM plugin repository because it also owns a patched FRR runtime.

Run `packaging/obs/prepare-sources.sh` from a checkout containing the verified
Meson package-cache downloads. It creates ignored artifacts under `dist/obs`.

Upload these files to the unpublished `Grout:Staging:AlmaLinux9.8` project:

- package `frr`: `dist/obs/frr.spec`, `dist/obs/frr-10.7.1.tar.gz`, and the
  renamed patches referenced by that generated spec (currently three), plus
  `dist/obs/frr-explicit-rd-smoke.py`;
- package `grout`: `dist/obs/grout.spec` and
  `dist/obs/grout-0.19.3.tar.gz`.

OBS builds `frr` first because `grout` requires the resulting `frr-headers`.
The Grout source archive embeds only the checksum-verified DPDK and libecoli
release archives required by Meson's offline wrap mode. It does not embed the
FRR source because FRR is independently packaged and updateable.

The Grout archive is made from `git archive HEAD`, whereas the separate FRR
spec and patches are copied from the working tree. Commit intended source/wrap
changes and use a clean, matched checkout before preparing release inputs;
otherwise the bundle can mix revisions. Do not reuse stale `dist/obs` files or
assume this checkout's patch baseline equals an already installed package just
because its FRR version is the same. Review the exact sources/patches, hashes and
release identity before upload or promotion.

The explicit-VNI-RD retention fix is registered in the FRR10.7,10.8 and master
Meson wraps, the RPM spec and source preparation. Run its packaging regression:

```sh
python3 packaging/obs/test-frr-rd-patch.py -v
```

To include pinned10.8 application checks, pass
`--frr-10.8-source /absolute/path/to/the/pinned/archive.tar.gz`. The tests check
registration, real source preparation in a disposable checkout, archive hashes
and patch application. They do not run FRR/Topogen or qualify a live upgrade;
actual-daemon and coordinated runtime qualification remain separate gates.

The FRR RPM now runs the actual-daemon regression during `%check`, against its
staged `bgpd`, `vtysh` and matching libraries. It checks explicit-equals-auto RD
retention, repeated configuration, router-ID changes, `no rd` and clean shutdown.
The daemon has only private sockets: no peers, BGP listener or Zebra connection.
Startup is bounded to ten seconds; syscall/process diagnostics are retained on
failure. The packaging regression above checks this wiring but is not a
substitute for a successful native RPM build or coordinated host replay test.

Create production initially with `production-disabled-project.xml`, then upload
`staging-project.xml` so its manual release target is active. After validating
both staging builds, release the exact `frr` and `grout` binaries to production
through the OBS `cmd=release` API. Upload `production-project.xml` only after
the released repository has passed metadata and signature checks; that final
metadata change enables publishing. Both production metadata files keep builds
disabled: production is a binary-promotion repository, and all compilation and
tests must succeed in staging before release.

Installing the RPMs does not enable or start either service. NIC binding,
service activation, FRR configuration, and OpenNebula VNM activation remain
separate, explicitly reviewed deployment steps.
