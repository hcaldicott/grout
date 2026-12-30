#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Harrison Caldicott

"""Check RD patch registration, source packaging, and pinned-source application.

Run from any directory. To also check the pinned 10.8 snapshot without adding
it to the package cache, pass --frr-10.8-source /path/to/frr-snapshot.tar.gz.
This checks packaging and patch application; it does not run FRR or Topogen.
"""

import argparse
import ast
import configparser
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[2]
PATCH = "10.7-bgpd-retain-explicit-VNI-RD-matching-auto.patch"
RPM_PATCH = PATCH.removeprefix("10.7-")
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--frr-10.8-source", dest="frr_10_8_source", type=Path)
options, unittest_args = parser.parse_known_args()


def run(*command, cwd=None):
    result = subprocess.run(
        command, cwd=cwd, text=True, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    if result.returncode:
        raise AssertionError(f"{command!r} failed:\n{result.stdout}")
    return result.stdout


class FrrRdPatchTests(unittest.TestCase):
    def test_patch_registered_once_in_each_build(self):
        for version in ("10.7", "10.8", "master"):
            with self.subTest(version=version):
                wrap = configparser.ConfigParser()
                wrap.read(REPO / "subprojects" / f"frr-{version}.wrap")
                section = wrap["wrap-git" if version == "master" else "wrap-file"]
                patches = section["diff_files"].replace("\n", "").split(",")
                self.assertEqual(patches.count(f"frr/{PATCH}"), 1)
        spec = (REPO / "rpm/frr.spec").read_text()
        self.assertEqual(spec.count(f"Patch2: {RPM_PATCH}\n"), 1)
        self.assertIn("%autosetup -n %{name}-%{name}-%{version} -p1", spec)

    def test_prepare_sources_copies_registered_patch(self):
        # Exercise the real preparation script in a disposable repository so
        # neither the live dist/obs candidate nor the working tree is changed.
        with tempfile.TemporaryDirectory(prefix="grout-obs-rd-") as tmp:
            fixture = Path(tmp)
            files = ["packaging/obs/prepare-sources.sh", "rpm/grout.spec", "rpm/frr.spec",
                     "packaging/obs/frr-explicit-rd-smoke.py"]
            files += [str(path.relative_to(REPO)) for path in
                      (REPO / "subprojects/packagefiles/frr").glob("*.patch")]
            for name in files:
                destination = fixture / name
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(REPO / name, destination)
            run("git", "init", "-q", str(fixture))
            run("git", "add", ".", cwd=fixture)
            run("git", "-c", "user.name=Packaging Test", "-c",
                "user.email=packaging-test@example.invalid", "-c", "commit.gpgsign=false",
                "-c", "core.hooksPath=/dev/null", "commit", "-qm", "Test fixture", cwd=fixture)
            cache = fixture / "subprojects/packagecache"
            cache.mkdir(parents=True)
            for name in ("dpdk-26.11.tar.xz", "libecoli-0.11.6.tar.gz", "frr-10.7.1.tar.gz"):
                source = REPO / "subprojects/packagecache" / name
                if not source.is_file():
                    self.skipTest(f"verified source archive unavailable: {source}")
                os.symlink(source, cache / name)
            run("env", "GROUT_RPM_VERSION=0.19.3", "sh", "packaging/obs/prepare-sources.sh", cwd=fixture)
            dist = fixture / "dist/obs"
            sources = run("tar", "-tf", str(dist / "grout-0.19.3.tar.gz")).splitlines()
            self.assertIn("grout-0.19.3/subprojects/packagecache/dpdk-26.11.tar.xz", sources)
            self.assertEqual((dist / RPM_PATCH).read_bytes(),
                             (REPO / "subprojects/packagefiles/frr" / PATCH).read_bytes())
            self.assertEqual((dist / "frr.spec").read_bytes(), (REPO / "rpm/frr.spec").read_bytes())
            self.assertEqual((dist / "frr-explicit-rd-smoke.py").read_bytes(),
                             (REPO / "packaging/obs/frr-explicit-rd-smoke.py").read_bytes())

    def test_rpm_runs_staged_daemon_regression(self):
        spec = (REPO / "rpm/frr.spec").read_text()
        self.assertEqual(spec.count("Source1: frr-explicit-rd-smoke.py\n"), 1)
        self.assertEqual(spec.count("BuildRequires: strace\n"), 1)
        check = spec.split("\n%check\n", 1)[1].split("\n%install\n", 1)[0]
        self.assertIn("%{__python3} %{SOURCE1} --payload-root %{buildroot}", check)
        smoke = (REPO / "packaging/obs/frr-explicit-rd-smoke.py").read_text()
        ast.parse(smoke)
        for contract in (
            "range(100)", "time.sleep(0.1)", "assert configured() == [automatic]",
            "assert rd() == automatic and configured() == [automatic]",
            "assert configured() == [] and rd().startswith('192.0.2.2:')",
            "assert daemon.returncode == 0", "private-zebra.api",
            "start_new_session=True", "daemon.wait(timeout=10)",
        ):
            self.assertIn(contract, smoke)

    def check_pinned_source(self, version, override=None):
        wrap = configparser.ConfigParser()
        wrap.read(REPO / "subprojects" / f"frr-{version}.wrap")
        source = wrap["wrap-file"]
        archive = override or REPO / "subprojects/packagecache" / source["source_filename"]
        if not archive.is_file():
            self.skipTest(f"pinned source archive unavailable: {archive}")
        self.assertEqual(hashlib.sha256(archive.read_bytes()).hexdigest(), source["source_hash"])
        with tempfile.TemporaryDirectory(prefix=f"grout-frr-{version}-rd-") as tmp:
            run("tar", "-xf", str(archive), "-C", tmp)
            tree = Path(tmp) / source["directory"]
            output = run("patch", "--batch", "--forward", "-p1", "-F", "0", "-i",
                         str(REPO / "subprojects/packagefiles/frr" / PATCH), cwd=tree)
            self.assertNotIn("fuzz", output.lower())
            code = (tree / "bgpd/bgp_evpn_vty.c").read_text()
            self.assertIn("if (is_rd_configured(vpn) && bgp_evpn_rd_matches_existing(vpn, &prd))", code)
            regression = tree / "tests/topotests/bgp_evpn_explicit_rd/test_bgp_evpn_explicit_rd.py"
            ast.parse(regression.read_text())
            self.assertTrue((regression.parent / "r1/frr.conf").is_file())

    def test_applies_to_pinned_10_7(self):
        self.check_pinned_source("10.7")

    def test_applies_to_pinned_10_8(self):
        self.check_pinned_source("10.8", options.frr_10_8_source)


if __name__ == "__main__":
    unittest.main(argv=[__file__] + unittest_args)
