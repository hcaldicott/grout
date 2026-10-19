#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Harrison Caldicott
"""Real-daemon RPM regression: explicit L2VNI RD equal to automatic RD."""
import argparse
import json
import os
import pathlib
import signal
import subprocess
import sys
import tempfile
import time

parser = argparse.ArgumentParser()
parser.add_argument('--payload-root', type=pathlib.Path)
options = parser.parse_args()
build = pathlib.Path.cwd()
runtime_env = dict(os.environ)
if options.payload_root:
    payload = options.payload_root.resolve()
    bgpd = payload / 'usr/libexec/frr/bgpd'
    vtysh = payload / 'usr/bin/vtysh'
    library = payload / 'usr/lib64/frr'
    assert bgpd.is_file() and vtysh.is_file() and library.is_dir(), 'Missing staged RPM runtime'
    runtime_env['LD_LIBRARY_PATH'] = str(library)
else:
    bgpd, vtysh = build / 'bgpd/bgpd', build / 'vtysh/vtysh'


def children(pid):
    try:
        return [int(value) for value in pathlib.Path(f'/proc/{pid}/task/{pid}/children').read_text().split()]
    except OSError:
        return []


with tempfile.TemporaryDirectory(prefix='frr-rd-smoke-') as directory:
    root = pathlib.Path(directory)
    for name in ('vtysh.conf', 'frr.conf'):
        (root / name).write_text('')
    config = root / 'bgpd.conf'
    config.write_text('router bgp 65001\n bgp router-id 192.0.2.1\n'
                      ' no bgp default ipv4-unicast\n'
                      ' address-family l2vpn evpn\n'
                      '  advertise-all-vni\n exit-address-family\nexit\n')
    with (root / 'daemon.log').open('w') as log:
        command = [str(bgpd), '-S', '-p', '0', '-P', '0', '-n',
            '-z', str(root / 'private-zebra.api'),
            '-f', str(config), '-i', str(root / 'bgpd.pid'),
            '--vty_socket', directory, '--log', 'stdout']
        if options.payload_root:
            command = ['strace', '-ff', '-tt', '-s', '160', '-o', str(root / 'trace')] + command
        started = time.monotonic()
        daemon = subprocess.Popen(command, stdout=log, stdin=subprocess.DEVNULL,
            stderr=subprocess.STDOUT, env=runtime_env, start_new_session=True)
        try:
            for _ in range(100):
                if (root / 'bgpd.vty').exists():
                    break
                if daemon.poll() is not None:
                    raise RuntimeError((root / 'daemon.log').read_text())
                time.sleep(0.1)
            else:
                raise RuntimeError('bgpd vty socket not ready')
            print('bgpd smoke readiness seconds=' + str(time.monotonic() - started), flush=True)

            def cli(command):
                completed = subprocess.run([
                    str(vtysh), '--vty_socket', directory,
                    '--config_dir', directory, '-d', 'bgpd', '-c', command],
                    text=True, capture_output=True, timeout=10, env=runtime_env,
                    stdin=subprocess.DEVNULL)
                output = completed.stdout + completed.stderr
                assert completed.returncode == 0 and '%' not in output, output
                return output

            def configure(commands):
                cli('configure terminal\nrouter bgp 65001\n'
                    'address-family l2vpn evpn\n' + commands + '\nend')

            def rd():
                return json.loads(cli('show bgp l2vpn evpn vni 1001 json'))['rd']

            def configured():
                return [line.strip()[3:] for line in
                        cli('show running-config').splitlines()
                        if line.strip().startswith('rd ')]

            configure('vni 1001\nexit-vni')
            automatic = rd()
            assert automatic.startswith('192.0.2.1:') and configured() == []
            configure('vni 1001\nrd ' + automatic + '\nexit-vni')
            assert configured() == [automatic], 'Explicit RD matching auto RD was lost'
            configure('vni 1001\nrd ' + automatic + '\nexit-vni')
            assert configured() == [automatic]
            cli('configure terminal\nrouter bgp 65001\nbgp router-id 192.0.2.2\nend')
            assert rd() == automatic and configured() == [automatic]
            configure('vni 1001\nno rd ' + automatic + '\nexit-vni')
            assert configured() == [] and rd().startswith('192.0.2.2:')
        except BaseException:
            print('bgpd smoke failure diagnostics:', file=sys.stderr)
            print('uid=' + str(os.getuid()) + ' gid=' + str(os.getgid()) +
                  ' groups=' + repr(os.getgroups()), file=sys.stderr)
            print('TMPDIR=' + repr(os.environ.get('TMPDIR')), file=sys.stderr)
            print('private_directory=' + directory, file=sys.stderr)
            print('vty_path_bytes=' + str(len(os.fsencode(str(root / 'bgpd.vty')))), file=sys.stderr)
            print('daemon_returncode=' + str(daemon.poll()), file=sys.stderr)
            print('runtime_command=' + repr(command), file=sys.stderr)
            for pid in [daemon.pid] + children(daemon.pid):
                for name in ('status', 'wchan', 'syscall', 'schedstat', 'cmdline'):
                    try:
                        value = pathlib.Path(f'/proc/{pid}/{name}').read_text().replace('\x00', ' ')
                    except OSError as error:
                        value = 'errno=' + str(error.errno)
                    print(f'process={pid} {name}={value[:6000]}', file=sys.stderr)
            print('private_files=' + repr(sorted(p.name for p in root.iterdir())), file=sys.stderr)
            print((root / 'daemon.log').read_text()[-12000:], file=sys.stderr)
            for path in sorted(root.glob('trace*')):
                print(path.name + ':\n' + path.read_text(errors='replace')[-12000:], file=sys.stderr)
            raise
        finally:
            if daemon.poll() is None:
                # When tracing, terminate the proven direct daemon child and
                # let strace propagate its real clean exit status.
                pidfile = root / 'bgpd.pid'
                actual = int(pidfile.read_text().strip()) if pidfile.exists() else None
                if options.payload_root and actual in children(daemon.pid):
                    os.kill(actual, signal.SIGTERM)
                else:
                    os.killpg(daemon.pid, signal.SIGTERM)
            try:
                daemon.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(daemon.pid, signal.SIGKILL)
                daemon.wait(timeout=5)
                raise RuntimeError('Smoke process failed bounded shutdown')
    assert daemon.returncode == 0, 'Daemon did not shut down cleanly'
print('PASS: actual bgpd explicit-equals-auto RD, repeat, router-ID stability, no-rd and clean shutdown')
