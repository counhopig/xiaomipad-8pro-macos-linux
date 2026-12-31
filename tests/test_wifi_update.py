# SPDX-License-Identifier: BSD-2-Clause-Patent
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import runpy
import subprocess
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / 'tools/piano-wifi-update'
DEVICE = ROOT / 'userland/esp-update/preflight.py'
API = runpy.run_path(str(DEVICE))
DATA = bytes(range(256)) * 600
MANIFEST = dict(target='piano', abi='arm64e', version='2.4.0', commit='a' * 40,
                root_code_sha256='b' * 64, generation=7, length=len(DATA),
                sha256=hashlib.sha256(DATA).hexdigest())
STATUS = dict({k: MANIFEST[k] for k in API['IDENTITY']}, generation=6, guard_healthy=True,
              attempts=0, trial=False, known_good=True, recovery_ready=True, battery=30,
              pd=False, write_provider='unsupported')


class Preflight(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)
        self.calls = self.path / 'calls'
        self.pin = self.path / 'hosts'
        self.pin.write_text('mock pin')
        self.bundle = self.path / 'BOOT.BIN'
        self.bundle.write_bytes(DATA)
        self.manifest = self.path / 'manifest'
        # Ephemeral signing key. The SSH shim only permits the two read-only commands.
        subprocess.run(['openssl', 'genpkey', '-algorithm', 'EC', '-pkeyopt', 'ec_paramgen_curve:P-256',
                        '-out', 'key'], cwd=self.path, check=True)
        subprocess.run(['openssl', 'pkey', '-in', 'key', '-pubout', '-out', 'public'],
                       cwd=self.path, check=True)
        self.sign()
        ssh = self.path / 'ssh'
        ssh.write_text("""#!/usr/bin/env python3
import json, os, runpy, sys
from pathlib import Path
args = sys.argv[1:]
prefix = ['-F', '/dev/null', '-T', '-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=yes',
          '-o', 'GlobalKnownHostsFile=/dev/null', '-o', 'UpdateHostKeys=no',
          '-o', 'UserKnownHostsFile=' + os.environ['PIN'], '--', os.environ['DESTINATION'],
          '/usr/local/libexec/piano-esp-update']
assert args[:len(prefix)] == prefix
command = args[len(prefix):]
assert command == ['status'] or command == ['verify-stdin', Path(os.environ['MANIFEST_PATH']).read_bytes().hex()]
with open('calls', 'a') as log:
    print(command[0], file=log)
api = runpy.run_path(os.environ['DEVICE'])
api['main'].__globals__['status'] = lambda: json.loads(os.environ['STATE'])
if command[0] == os.environ['REPLY_STAGE']:
    print(os.environ['REPLY_DATA'])
else:
    api['report'](lambda: api['main'](command))
""")
        ssh.chmod(0o755)

    def sign(self, **changes):
        self.manifest.write_text(json.dumps(dict(MANIFEST, **changes)))
        subprocess.run(['openssl', 'dgst', '-sha256', '-sign', 'key', '-out',
                        'manifest.sig', 'manifest'], cwd=self.path, check=True)

    def invoke(self, ok=False, calls='', host='tester@example.invalid',
               reply_stage='', reply_data='', **state):
        self.calls.write_text('')
        env = dict(os.environ, PATH=str(self.path) + os.pathsep + os.environ['PATH'],
                   MANIFEST_PATH=str(self.manifest), DESTINATION=host, PIN=str(self.pin.resolve()),
                   REPLY_STAGE=reply_stage, REPLY_DATA=reply_data,
                   DEVICE=str(DEVICE), STATE=json.dumps(dict(STATUS, **state)))
        result = subprocess.run([HOST, 'preflight', '--host', host,
                                 '--known-hosts', self.pin, '--bundle', self.bundle,
                                 '--manifest', self.manifest, '--release-key', 'public'],
                                cwd=self.path, env=env, capture_output=True)
        self.assertFalse((self.path / 'executed').exists(), 'shell executed an argument')
        self.assertEqual(result.returncode, 0 if ok else 1, result.stderr)
        self.assertEqual(self.calls.read_text().split(), calls.split())
        reply = json.loads(result.stdout)
        self.assertIs(reply['verified'], ok)
        self.assertEqual(reply['write_provider'], 'unsupported')
        if ok:
            self.assertEqual(reply, API['verdict'](MANIFEST))

    def test_success(self):
        self.invoke(True, 'status verify-stdin')
        self.invoke(True, 'status verify-stdin', battery=1, pd=True)

    def test_missing_pin(self):
        self.pin.write_bytes(b'')
        self.invoke()
        self.pin.unlink()
        self.invoke()

    def test_invalid_local(self):
        for data in (DATA[:-1], DATA + b'x', DATA[::-1]):
            self.bundle.write_bytes(data)
            self.invoke()
        self.bundle.write_bytes(DATA)
        self.manifest.write_bytes(self.manifest.read_bytes() + b' ')
        self.invoke()
        for change in (dict(length=(240 << 20) + 1), dict(generation=True),
                       dict(abi='wrong'), dict(target='other'), dict(root_code_sha256='')):
            self.sign(**change)
            self.invoke()

    def test_bad_status(self):
        for key, value in dict(guard_healthy=False, attempts=1, trial=True, known_good=False,
                               recovery_ready=False, battery=29, pd=None, generation=7,
                               abi='arm64', root_code_sha256='c' * 64, commit='d' * 40,
                               version='2.3.0', write_provider='enabled').items():
            with self.subTest(key=key):
                self.invoke(calls='status', **{key: value})

    def test_invalid_ssh_replies(self):
        for stage, calls in [('status', 'status'), ('verify-stdin', 'status verify-stdin')]:
            for data in ('{', '{"verified":true', '[]', 'null', '{}'):
                with self.subTest(stage=stage, data=data):
                    self.invoke(calls=calls, reply_stage=stage, reply_data=data)

    def test_literal_arguments(self):
        # The shim checks argv exactly. A shell would create the marker in the test cwd.
        suffix = ' $(touch executed) `touch executed`; touch executed; #'
        self.bundle = self.bundle.rename(self.path / ('bundle' + suffix))
        self.manifest = self.manifest.rename(self.path / ('metadata' + suffix))
        (self.path / 'manifest.sig').rename(str(self.manifest) + '.sig')
        self.invoke(True, 'status verify-stdin', host='tester@example.invalid' + suffix)

    def test_known_hosts_arguments(self):
        for suffix in (' with spaces', '$(true>executed)', '; touch executed; #', '`touch executed`'):
            with self.subTest(suffix=suffix):
                self.pin = self.pin.rename(self.path / ('hosts' + suffix))
                self.invoke()
        self.pin = self.pin.rename(self.path / 'hosts;`true>executed`')
        self.invoke(True, 'status verify-stdin')


class Device(unittest.TestCase):
    def test_unknown(self):
        for key in STATUS:
            state = STATUS.copy()
            del state[key]
            with self.assertRaises((ValueError, KeyError)):
                API['check'](state, MANIFEST)
        with patch.dict(API['status'].__globals__, service=lambda name: {}):
            status = API['status']()
        self.assertIsNone(status['guard_healthy'])
        self.assertIsNone(status['battery'])
        self.assertEqual(status['write_provider'], 'unsupported')

    def test_mailbox_ioreg_snapshot(self):
        # Even a healthy guard cannot attest to which bundle was loaded.
        sample = dict(guard_healthy=True, attempts=0, macos_attempts=0, bundle_attempts=0,
                      prev_latched=False, trial=False, trial_acked=False, selector=0, fastboot=False)
        power = dict(CurrentCapacity=80, MaxCapacity=100,
                     PowerTelemetryData=dict(AppleRawExternalConnected=False))
        for change in ({}, dict(guard_healthy=False), dict(attempts=1, macos_attempts=1),
                       dict(attempts=2, bundle_attempts=2, prev_latched=True),
                       dict(trial=True), dict(trial=True, trial_acked=True),
                       dict(selector=2), dict(fastboot=True), None):
            with self.subTest(change=change):
                guard = {} if change is None else {**sample, **change}
                mailbox = [] if change is None else [{'ota-status': guard}]
                outputs = [plistlib.dumps(mailbox), plistlib.dumps([power])]
                with patch('subprocess.check_output', side_effect=outputs) as command, patch.object(
                        Path, 'read_text', return_value='2.4.0\ncommit=' + MANIFEST['commit']):
                    state = API['main'](['status'])
                self.assertEqual([c.args[0] for c in command.call_args_list],
                                 [['/usr/sbin/ioreg', '-arc', name, '-d', '1']
                                  for name in ('PianoBootMailbox', 'AppleSmartBattery')])
                for key in ('guard_healthy', 'attempts', 'trial'):
                    self.assertEqual(state[key], guard.get(key))
                for key in ('known_good', 'recovery_ready', 'root_code_sha256', 'generation'):
                    self.assertIsNone(state[key])
                self.assertEqual(state['battery'], 80)
                self.assertEqual(state['write_provider'], 'unsupported')
                with self.assertRaises(ValueError):
                    API['check'](state, MANIFEST)

    def test_boot_evidence(self):
        raw = bytes([1, 2, 3, 0, 7, 0, 0, 0]) + (2**32 + 13).to_bytes(8, 'little') + bytes(range(80))
        expected = dict(boot_source='prev', prev_probe='compatible', next_event=None,
                        loaded_bytes=2**32 + 13, loaded_sha256=raw[32:64].hex(),
                        esp_partition_uuid=raw[16:32].hex(), esp_root_code_sha256=raw[64:].hex())
        empty = dict.fromkeys(expected)
        invalid = [raw[:-1], raw + b'x', bytes(96)]
        for offset, value in ((0, 2), (1, 6), (2, 4), (3, 1), (4, 8), (7, 128), (4, 6), (4, 5), (4, 3)):
            invalid.append(raw[:offset] + bytes([value]) + raw[offset+1:])
        for data, fields in [(raw, expected), *((v, empty) for v in [*invalid, raw.hex(), None])]:
            guard = dict(attempts=0, guard_healthy=True, trial=False, boot_evidence=data)
            with patch.dict(API['status'].__globals__, service=lambda name: {'ota-status': guard}):
                state = API['status']()
            self.assertEqual({k: state[k] for k in fields}, fields)
            self.assertEqual(state['attempts'], 0)
            self.assertEqual(state['write_provider'], 'unsupported')
            for key in ('known_good', 'recovery_ready', 'root_code_sha256', 'generation'):
                self.assertIsNone(state[key])
            with self.assertRaises(ValueError):
                API['check'](state, MANIFEST)

    def test_sources(self):
        nodes = {'PianoBootMailbox': {'ota-status': STATUS}, 'AppleSmartBattery': {
            'CurrentCapacity': 50, 'MaxCapacity': 200, 'AdapterDetails': {'Description': 'PD PPS'},
            'PowerTelemetryData': {'AppleRawExternalConnected': True}}}
        with patch.dict(API['status'].__globals__, service=nodes.get), patch.object(
                Path, 'read_text', return_value='2.4.0\ncommit=' + MANIFEST['commit']):
            self.assertEqual(API['status'](), dict(STATUS, battery=25, pd=True, **API['evidence'](None)))

    def test_stream(self):
        class Bounded(io.BytesIO):
            def read(self, n=-1):
                assert 0 < n <= 65536
                return super().read(n)
        API['verify'](Bounded(DATA), MANIFEST)
        for payload in (DATA[:-1], DATA + b'x', DATA[::-1]):
            with self.assertRaises(ValueError):
                API['verify'](Bounded(payload), MANIFEST)

    def test_invalid_device_stream(self):
        for data in (DATA[:-1], DATA + b'x', DATA[::-1]):
            with patch.dict(API['main'].__globals__, status=lambda: STATUS), \
                    patch('sys.stdin', io.TextIOWrapper(io.BytesIO(data))), self.assertRaises(ValueError):
                API['main'](['verify-stdin', json.dumps(MANIFEST).encode().hex()])

    def test_malformed_telemetry(self):
        with patch('subprocess.check_output', return_value=b'<?xml version="1.0"?><plist>'):
            state = API['status']()
        self.assertIsNone(state['battery'])
        self.assertIsNone(state['guard_healthy'])

    def test_guard_changes(self):
        states = iter([STATUS, dict(STATUS, attempts=1)])
        with patch.dict(API['main'].__globals__, status=lambda: next(states)), \
                patch('sys.stdin', io.TextIOWrapper(io.BytesIO(DATA))), self.assertRaisesRegex(ValueError, 'pending'):
            API['main'](['verify-stdin', json.dumps(MANIFEST).encode().hex()])

    def test_read_only(self):
        for cmd in ('write', 'install', 'mount', 'reboot'):
            result = subprocess.run([DEVICE, cmd], capture_output=True)
            self.assertEqual(result.returncode, 1)
            self.assertFalse(json.loads(result.stdout)['verified'])
        for script in (HOST, DEVICE):
            self.assertNotRegex(script.read_text(), r'mount_msdos|reboot|boot_a|disk\.img|\bGPT\b|\.write\(')


if __name__ == '__main__':
    unittest.main()
