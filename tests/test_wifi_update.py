# SPDX-License-Identifier: BSD-2-Clause-Patent
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import runpy
import struct
import subprocess
import zlib
import tempfile
import unittest
from unittest.mock import patch
from uuid import UUID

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


class Receipt(unittest.TestCase):
    api = runpy.run_path(str(DEVICE.with_name('receipt.py')))

    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.path = Path(tmp.name)
        for name in ('installer', 'other'):
            subprocess.run(['openssl', 'genpkey', '-algorithm', 'EC', '-pkeyopt',
                            'ec_paramgen_curve:P-256', '-out', name], cwd=cls.path, check=True)
            subprocess.run(['openssl', 'pkey', '-in', name, '-pubout', '-out', name + '.pem'],
                           cwd=cls.path, check=True)

    def setUp(self):
        self.fields = dict(schema_version=1, esp_partition_uuid=bytes(range(16)).hex(),
                           active_sha256=MANIFEST['sha256'], active_bytes=len(DATA),
                           root_code_sha256='b' * 64, prev_sha256='c' * 64, prev_bytes=20,
                           generation=6, known_good=True)
        self.evidence = dict(boot_source='primary', loaded_bytes=len(DATA),
                             loaded_sha256=MANIFEST['sha256'], esp_root_code_sha256='b' * 64,
                             esp_partition_uuid=bytes(range(16)).hex(),
                             prev_probe='compatible', next_event=None)
        self.status = dict(guard_healthy=True, attempts=0, macos_attempts=0, bundle_attempts=0,
                           prev_latched=False, trial=False, trial_acked=False, selector=0,
                           fastboot=False, write_provider='unsupported', boot_evidence=self.evidence)
        self.sig = self.path / 'receipt.sig'
        self.sign()

    def sign(self, **changes):
        self.raw = json.dumps({**self.fields, **changes}, sort_keys=True).encode()
        subprocess.run(['openssl', 'dgst', '-sha256', '-sign', 'installer', '-out', self.sig],
                       cwd=self.path, input=self.raw, check=True)

    def verify(self, floor=6, key='installer.pem'):
        return self.api['verify_receipt'](self.raw, self.sig, self.status,
                                          pinned_key=self.path / key, min_generation=floor)

    def mailbox(self):
        boot = (struct.pack('<BBBBIQ', 1, 1, 3, 0, 7, len(DATA)) + bytes(range(16))
                + hashlib.sha256(DATA).digest() + bytes.fromhex('bb' * 32))
        prev = struct.pack('<BBB5xQ', 1, 3, 1, 20) + bytes.fromhex('cc' * 32)
        guard = dict(self.status, boot_evidence=boot, prev_boot_evidence=prev)
        del guard['write_provider']
        reply = plistlib.dumps([{'ota-status': guard}])
        with patch('subprocess.check_output', return_value=reply) as read:
            result = API['service']('PianoBootMailbox')['ota-status']
        read.assert_called_once()
        return result

    def measured(self, guard):
        return self.api['verify_receipt'](self.raw, self.sig, self.api['mailbox_v1'](guard),
                                          pinned_key=self.path / 'installer.pem', min_generation=6)

    def test_measured(self):
        guard = self.mailbox()
        self.status = dict(guard, write_provider='unsupported')
        before = self.verify()
        self.assertEqual(before, self.measured(guard))
        self.assertNotIn('write_provider', guard)
        self.assertEqual(json.loads(before), {**self.status,
                         'boot_evidence': guard['boot_evidence'].hex(),
                         'prev_boot_evidence': guard['prev_boot_evidence'].hex()})
        self.api['check_after_stream'](before, self.api['mailbox_v1'](guard))
        with self.assertRaisesRegex(ValueError, 'stale'):
            self.verify(7)
        with self.assertRaisesRegex(ValueError, 'signature'):
            self.verify(key='other.pem')
        for size, digest in ((len(DATA), MANIFEST['sha256']), (240 << 20, '0' * 64), (1, 'a' * 64)):
            self.sign(prev_bytes=size, prev_sha256=digest)
            guard['prev_boot_evidence'] = struct.pack('<BBB5xQ', 1, 3, 1, size) + bytes.fromhex(digest)
            self.measured(guard)

    def test_matching_incompatible_probes(self):
        guard = self.mailbox()
        boot, prev = guard['boot_evidence'], guard['prev_boot_evidence']
        for probe in (0, 1, 2):
            guard['boot_evidence'] = boot[:2] + bytes([probe]) + boot[3:]
            guard['prev_boot_evidence'] = prev[:1] + bytes([probe]) + prev[2:]
            with self.subTest(probe=probe), self.assertRaises(ValueError):
                self.measured(guard)

    def test_measured_generation_above_floor(self):
        self.sign(generation=7)
        self.measured(self.mailbox())

    def test_mailbox_dict_subclass(self):
        class DerivedDict(dict):
            pass

        with self.assertRaisesRegex(ValueError, 'missing mailbox'):
            self.api['mailbox_v1'](DerivedDict(self.mailbox()))

    def test_signed_measurements(self):
        guard = self.mailbox()
        for key, value in dict(prev_bytes=21, prev_sha256='a' * 64, active_bytes=len(DATA) + 1,
                               active_sha256='f' * 64, esp_partition_uuid='1' * 32,
                               root_code_sha256='d' * 64).items():
            self.sign(**{key: value})
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                self.measured(guard)

    def test_mailbox_shape(self):
        guard = self.mailbox()
        for key in guard:
            partial = guard.copy()
            del partial[key]
            with self.subTest(missing=key), self.assertRaises(ValueError):
                self.measured(partial)
        for bad in (None, [], dict(guard, active_bundle=None), dict(guard, recovery_ready=True),
                    dict(guard, write_provider='unsupported'), dict(guard, write_provider='enabled')):
            with self.assertRaises(ValueError):
                self.measured(bad)

    def test_measured_rejections(self):
        guard = self.mailbox()
        before = self.measured(guard)
        self.status = dict(guard, write_provider='unsupported')

        def reject(key, value):
            with self.subTest(key=key, value=value), patch.dict(self.status, {key: value}):
                with self.assertRaises(ValueError):
                    self.verify()
                with self.assertRaises(ValueError):
                    self.api['check_after_stream'](before, self.status)

        for key, value in self.api['IDLE'].items():
            if type(value) is bool:
                reject(key, not value)
                reject(key, int(value))
            elif type(value) is int:
                reject(key, 1)
                reject(key, False)
            else:
                reject(key, 'enabled')
            with patch.dict(self.status), self.assertRaises(ValueError):
                del self.status[key]
                self.verify()
        for key, value in dict(boot_evidence=self.evidence, extra=True, active_bundle=None,
                               prev_bytes=20, prev_sha256='c' * 64, prev_reused_loaded=False).items():
            reject(key, value)
        class DerivedBytes(bytes):
            pass

        for key in ('boot_evidence', 'prev_boot_evidence'):
            record = guard[key]
            for value in (None, record.hex(), bytearray(record), DerivedBytes(record),
                          record[:-1], record + b'x', {}):
                reject(key, value)
            for offset in range(len(record)):
                reject(key, record[:offset] + bytes([record[offset] ^ 1]) + record[offset+1:])
        prev = guard['prev_boot_evidence']
        for probe in (0, 1, 2, 4):
            reject('prev_boot_evidence', bytes([1, probe]) + prev[2:])
        for flags in (0, 2, 3, 5, 129):
            reject('prev_boot_evidence', bytes([1, 3, flags]) + prev[3:])
        reject('prev_boot_evidence', bytes([1, 3]) + bytes(46))
        reject('prev_boot_evidence', prev[:8] + bytes(8) + prev[16:])
        for source in (2, 3, 4, 5):
            reject('boot_evidence', bytes([1, source]) + guard['boot_evidence'][2:])
        del self.status['prev_boot_evidence']
        legacy = self.verify()
        with self.assertRaisesRegex(ValueError, 'ota-status changed'):
            self.api['check_after_stream'](before, self.status)
        self.status['prev_boot_evidence'] = prev
        with self.assertRaisesRegex(ValueError, 'ota-status changed'):
            self.api['check_after_stream'](legacy, self.status)

    def test_flat_loses_prev_probe(self):
        guard = self.mailbox()
        prev = guard['prev_boot_evidence']
        # boot-switch --ota-status and preflight expose the same trio for conflicting probes.
        trio = API['prev_evidence'](prev)
        self.assertEqual(trio, API['prev_evidence'](bytes([1, 2]) + prev[2:]))
        self.status = dict(self.status, active_bundle=None, **self.evidence)
        del self.status['boot_evidence']
        self.verify()
        self.status.update(trio)
        with self.assertRaises(ValueError):
            self.verify()
        with self.assertRaises(ValueError):
            self.measured(self.status)

    def test_live_formats(self):
        raw = (bytes([1, 1, 3, 0, 7, 0, 0, 0]) + len(DATA).to_bytes(8, 'little')
               + bytes(range(16)) + hashlib.sha256(DATA).digest() + bytes.fromhex('bb' * 32))
        flat = dict(self.status, active_bundle=None, **self.evidence)
        del flat['boot_evidence']
        for status in (self.status, dict(self.status, boot_evidence=raw), flat):
            self.status = status
            before = self.verify()
            self.assertEqual(self.verify(floor=1), before)
            self.api['check_after_stream'](before, status)
            self.assertEqual(status['write_provider'], 'unsupported')
        self.sign(prev_sha256=MANIFEST['sha256'], prev_bytes=len(DATA))
        self.verify()

    def test_authentication(self):
        with self.assertRaisesRegex(ValueError, 'signature'):
            self.verify(key='other.pem')
        original = self.raw
        self.raw = original.replace(b'"generation": 6', b'"generation": 7')
        with self.assertRaisesRegex(ValueError, 'signature'):
            self.verify()
        self.raw = original
        for signature in (b'bad', b''):
            self.sig.write_bytes(signature)
            with self.subTest(signature=signature), self.assertRaisesRegex(ValueError, 'signature'):
                self.verify()

    def test_schema(self):
        for raw in (b'[]', b'null', b'{}', b'\xff', b' ' * 4097,
                    b'{"generation": 6,' + self.raw[1:]):
            with self.assertRaises(ValueError):
                self.api['parse_receipt'](raw, 1)
        for key in self.fields:
            fields = self.fields.copy()
            del fields[key]
            with self.assertRaises(ValueError):
                self.api['parse_receipt'](json.dumps(fields).encode(), 1)
        for key, values in dict(schema_version=[True, 2, 1.0], generation=[True, 0, -1, 6.0, '6', 2**64],
                                known_good=[False, 1, None], unexpected=[1],
                                active_bytes=[True, 0, 1.0, (240 << 20) + 1],
                                prev_bytes=[True, 0, -1, (240 << 20) + 1],
                                esp_partition_uuid=['0' * 32, 'A' * 32, 'a' * 31],
                                prev_sha256=['x' * 64, 'a' * 63, None, MANIFEST['sha256']],
                                active_sha256=['A' * 64], root_code_sha256=[0]).items():
            for value in values:
                with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                    self.api['parse_receipt'](json.dumps(dict(self.fields, **{key: value})).encode(), 1)
        for floor in (7, 0, -1, True, None, 1.0):
            with self.assertRaises(ValueError):
                self.verify(floor)

    def test_live_mismatch(self):
        for key, value in dict(esp_partition_uuid='1' * 32, active_bytes=len(DATA) + 1,
                               active_sha256='d' * 64, root_code_sha256='e' * 64).items():
            self.sign(**{key: value})
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                self.verify()

    def test_unsafe_snapshot(self):
        before = self.verify()
        for state, changes in (
                (self.status, dict(guard_healthy=False, attempts=False, macos_attempts=1,
                                   bundle_attempts=1, selector=2, fastboot=True, trial=True,
                                   trial_acked=True, prev_latched=True, next=True, next_pending=True,
                                   write_provider='enabled', boot_evidence=b'bad')),
                (self.status, dict(attempts=1)),
                (self.evidence, dict(boot_source='prev', prev_probe='present', next_event='pending',
                                     loaded_bytes=float(len(DATA)), loaded_sha256='e' * 64))):
            for key, value in changes.items():
                with self.subTest(key=key), patch.dict(state, {key: value}):
                    with self.assertRaises(ValueError):
                        self.verify()
                    with self.assertRaises(ValueError):
                        self.api['check_after_stream'](before, self.status)
        for state in (self.status, self.evidence):
            for key in list(state):
                with patch.dict(state), self.assertRaises(ValueError):
                    del state[key]
                    self.verify()

    def test_loaded_bytes_drift(self):
        before = self.verify()
        self.evidence['loaded_bytes'] += 1
        with self.assertRaisesRegex(ValueError, 'ota-status changed'):
            self.api['check_after_stream'](before, self.status)


class NextLayout(unittest.TestCase):
    verify = staticmethod(runpy.run_path(str(DEVICE.with_name('next_layout.py')))['verify'])
    base, blocks, block = 16, 262144, 4096
    uid = bytes(range(16))
    last = base + blocks + 8
    eoc = 0xfffffff

    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.parser = Path(tmp.name) / 'layout'
        ufs = ROOT / 'drivers/soc/ufs'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', ufs,
                        ufs / 'tests/root_publication.cpp', '-o', cls.parser], check=True)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.image = Path(tmp.name) / 'lun'
        self.table = bytearray(16384)
        self.table[:16] = bytes.fromhex('28732ac11ff8d211ba4b00a0c93ec93b')
        self.table[16:32] = self.uid
        struct.pack_into('<QQ', self.table, 32, self.base, self.base + self.blocks - 1)
        self.table[56:77] = 'macos_esp\0'.encode('utf-16le') + b'X'
        self.bpb = bytearray(self.block)
        struct.pack_into('<HBHBHHB', self.bpb, 11, self.block, 1, 32, 2, 0, 0, 248)
        struct.pack_into('<IIIIHH', self.bpb, 32, self.blocks, 256, 0, 2, 1, 6)
        self.bpb[510:512] = b'\x55\xaa'
        self.fat = bytearray(1 << 20)
        struct.pack_into('<11I', self.fat, 0, self.eoc-7, *([self.eoc]*7), 9, 10, self.eoc)
        self.root = self.entry(b'efi        ', 3)
        self.efi = self.entry(b'DARWIN     ', 4)
        self.folder = (self.entry(b'.          ', 4) + self.entry(b'..         ', 3)
                       + self.entry(b'BOOT    BIN', 5, 10) + self.entry(b'UNIXNU  EFI', 6, 2)
                       + self.entry(b'BOOTPR~1BIN', 7, 1, 'BOOT.PREV.BIN')
                       + self.entry(b'BOOTNE~1BIN', 8, 12288, 'Boot.Next.Bin'))

    @staticmethod
    def entry(alias, start, size=0, name=None):
        short = bytearray(struct.pack('<11sB14xHI', alias, 32 if size else 16, start, size))
        if not name:
            return short
        checksum = 0
        for c in alias:
            checksum = ((checksum & 1)*128 + checksum//2 + c) % 256
        for i in range(0, len(name), 13):
            part = name[i:i+13]
            if len(part) < 13:
                part = (part + '\0').ljust(13, '\uffff')
            data = part.encode('utf-16le')
            seq = i//13 + 1
            if i+13 >= len(name):
                seq |= 64
            short = bytearray(struct.pack('<B10sBxB12s2x4s', seq, data[:10], 15, checksum,
                                          data[10:22], data[22:])) + short
        return short

    def build(self, standalone=False, patches=(), first=6, mismatch=False, header=None):
        base = 0 if standalone else self.base
        with self.image.open('wb') as f:
            def put(lba, data, offset=0):
                f.seek(lba*self.block + offset)
                f.write(data)
            f.truncate((self.blocks if standalone else self.last+1)*self.block)
            if not standalone:
                for here, other, table in ((1, self.last, 2), (self.last, 1, self.last-4)):
                    h = bytearray(struct.pack('<8sIIIIQQQQ16sQIII', b'EFI PART', 65536, 92, 0, 0,
                                              here, other, first, self.last-5,
                                              bytes(16) if mismatch and here == 1 else self.uid, table, 128, 128,
                                              zlib.crc32(self.table)))
                    if header and here == header[0]:
                        _, offset, value = header
                        h[offset:offset+len(value)] = value
                    struct.pack_into('<I', h, 16, zlib.crc32(h))
                    put(here, h)
                    put(table, self.table)
            for offset, data in ((0, self.bpb), (32, self.fat), (288, self.fat),
                                 (544, self.root), (545, self.efi), (546, self.folder)):
                put(base+offset, data)
            for lba, offset, data in patches:
                put(lba, data, offset)

    def cpp_layout(self, uuid, size=12288, records=(46, 47)):
        pins = [size, self.last, self.base, self.blocks, uuid, *records]
        return subprocess.check_output([self.parser, '--layout', self.image, *map(str, pins)], text=True).strip()

    def check(self, error=None, size=12288, records=(46, 47), *, b2_only=False,
              uuid='000102030405060708090a0b0c0d0e0f', start=566):
        # Offline JSON retains raw GPT bytes. Boot evidence and the C++ pin are canonical.
        canonical = UUID(bytes_le=bytes.fromhex(uuid)).hex
        cpp = self.cpp_layout(canonical, size, records)
        raw = self.verify(self.image, size, records)
        result = json.loads(raw)
        # Offline planning additionally checks recovery aliases and space.
        expected = f'{canonical} {start} {size // 4096}'
        if error:
            self.assertEqual(result, dict(verified=False, error=error))
            self.assertEqual(cpp, expected if b2_only else 'reject', error)
        else:
            self.assertTrue(result['verified'])
            self.assertEqual(raw, json.dumps(result, sort_keys=True, separators=(',', ':')))
            self.assertEqual(result['record_lbas'], list(records))
            self.assertEqual(result['container_bytes'], size)
            self.assertEqual(cpp, expected)
            self.assertEqual(result['esp_partition_uuid'], uuid)
            self.assertEqual(cpp, f"{canonical} {result['container_lba']} "
                                  f"{result['container_bytes'] // 4096}")
        return result

    def check_input(self, error, size=12288, standalone=False):
        # Invalid API inputs and incomplete images have no shared range contract.
        raw = self.verify(self.image, size, [46, 47], standalone=standalone)
        self.assertEqual(json.loads(raw), dict(verified=False, error=error))

    def test_canonical_pin(self):
        self.build()
        self.assertEqual(self.cpp_layout(self.uid.hex()), 'reject')
        self.assertEqual(self.cpp_layout('00'*16), 'reject')
        self.check(records=(19, 45))
        self.table[16:32] = bytes.fromhex('33221100554477668899aabbccddeeff')
        self.build()
        self.assertEqual(self.cpp_layout(UUID(bytes_le=self.uid).hex), 'reject')
        self.assertEqual(self.cpp_layout('00112233445566778899aabbccddeeff'),
                         '00112233445566778899aabbccddeeff 566 3')
        self.check(uuid=self.table[16:32].hex())

    def test_relocated(self):
        # Distinguish partition UUID from disk UUID and move NEXT to cluster 12.
        self.table[16:32] = bytes(reversed(self.uid))
        struct.pack_into('<H', self.folder, 250, 12)
        struct.pack_into('<7I', self.fat, 32, 0, 0, 0, 0, 13, 14, self.eoc)
        self.build()
        self.check(uuid='0f0e0d0c0b0a09080706050403020100', start=570)

    def test_snapshot(self):
        def digest():
            with self.image.open('rb') as f:
                return hashlib.file_digest(f, 'sha256').digest()
        self.build()
        before = digest()
        result = self.check()
        free = (self.blocks-544-9)*4096
        expected = dict(verified=True, esp_lba=16, esp_blocks=262144, cluster_bytes=4096,
                        esp_partition_uuid=self.uid.hex(), container_lba=566, container_bytes=12288,
                        record_lbas=[46, 47], free_bytes=free, headroom_bytes=free + 4096 - (480 << 20))
        self.assertEqual(result, expected)
        self.check('Size', 8192)
        self.assertEqual(before, digest())
        self.assertEqual(API['PROVIDER'], {'write_provider': 'unsupported'})
        self.build(standalone=True)
        expected.update(esp_lba=0, esp_partition_uuid=None, container_lba=550, record_lbas=[30, 31])
        self.assertEqual(self.verify(self.image, 12288, [30, 31], standalone=True),
                         json.dumps(expected, sort_keys=True, separators=(',', ':')))
        self.check('Primary')

    def test_pins(self):
        self.build()
        self.check('Size', 8192)
        for size in (True, 0, -4096, 241 << 20, 12288.0):
            self.check_input('Size', size)
        self.check_input('Alignment', 12289)
        for pins in ([46, 46], [46], [False, 47], [46.0, 47]):
            self.check('Records', records=pins)
        for offset in (-1, 0, 1, 2, 6, 7, 8, 32, 288, 544, 550, self.blocks):
            self.check('RecordOverlap', records=[self.base+offset, 47])
        self.check_input('Image', standalone=0)
        self.bpb[48] = 10
        self.build()
        for offset in (10, 16):
            self.check('RecordOverlap', records=[self.base+offset, 47])
        for lba, offset in ((46, 0), (47, 4095)):
            self.build(patches=[(lba, offset, b'x')])
            self.check('RecordUsed')
        self.assertIn('"Image"', self.verify(self.image.parent, 4096, [1, 2]))
        self.image.write_bytes(b'x')
        self.check_input('Alignment')
        self.image.write_bytes(b'')
        self.check_input('Bounds')
        self.check_input('ReadError', standalone=True)

    def test_gpt(self):
        for here, code in ((1, 'Primary'), (self.last, 'Backup')):
            for offset in (0, 10, 12, 20, 24, 32, 80, 84):
                self.build(header=(here, offset, b'Z'))
                self.check(code)
        self.build(header=(self.last, 72, struct.pack('<Q', self.last-3)))
        self.check('Bounds')
        self.build(patches=[(lba, 100, b'Z') for lba in (2, self.last-4)])
        self.check('Tables')
        self.build(mismatch=True)
        self.check('Backup')
        self.build(first=5)
        self.check('Bounds')
        for lba, offset, code in ((1, 16, 'Primary'), (self.last, 16, 'Backup'),
                                  (2, 100, 'Tables'), (self.last-1, 4095, 'Tables')):
            self.build(patches=[(lba, offset, b'Z')])
            self.check(code)
        original = self.table[:]
        for offset, data, code in ((0, b'Z', 'Guid'), (16, bytes(16), 'Guid'),
                                   (32, b'\x05', 'Bounds'), (75, b'X', 'MissingEsp')):
            self.table = original[:]
            self.table[offset:offset+len(data)] = data
            self.build()
            self.check(code)
        self.table = original[:]
        self.table[128:256] = original[:128]
        self.table[144] = 99
        self.build()
        self.check('Overlap')
        struct.pack_into('<QQ', self.table, 160, 7, 8)
        for pad in (0, 88):
            self.table[204] = pad
            self.build()
            self.check('DuplicateEsp')
        self.table[144] = 0
        self.build()
        self.check('Guid')

    def test_budget_boundary(self):
        cap = 240 << 20
        struct.pack_into('<I', self.folder, 252, cap)
        end = 8 + cap//4096
        for c in range(8, end):
            struct.pack_into('<I', self.fat, 4*c, c+1 if c+1 < end else self.eoc)
        # Two existing single-cluster files reduce the growth reservation.
        first_used = end + 2*(cap//4096) - 1
        self.fat[first_used*4:] = b'\xff' * (len(self.fat)-first_used*4)
        self.build()
        result = self.check(size=cap)
        self.assertEqual(result['headroom_bytes'], 0)
        struct.pack_into('<I', self.fat, (first_used-1)*4, self.eoc)
        self.build()
        self.check('Budget', cap, b2_only=True)

    def test_recovery_presence(self):
        # Space for future growth proves neither file exists.
        original = self.folder
        for primary, prev in ((False, True), (True, False), (False, False)):
            self.folder = (original[:64] + original[64:96]*primary + original[96:128]
                           + original[128:192]*prev + original[192:])
            self.build()
            self.assertGreater(self.check()['headroom_bytes'], 0)
        self.folder = original + self.entry(b'bootpr~1bin', 11, 1, 'BOOT.PREV.BIN')
        struct.pack_into('<I', self.fat, 44, self.eoc)
        self.build()
        self.check('Alias')

    def test_recovery_boundary(self):
        # One cluster short without PREV, exactly enough with a unique PREV.
        n = 11 + 2*(240 << 20)//4096 - 1
        self.fat[4*n:] = b'\xff' * (len(self.fat)-4*n)
        original = self.folder
        self.folder = original[:128] + self.entry(b'OTHER   BIN', 7, 1) + original[192:]
        self.build()
        self.check('Budget', b2_only=True)
        self.folder = original
        self.build()
        result = self.check()
        self.assertEqual(result['free_bytes'], (480 << 20)-4096)
        self.assertEqual(result['headroom_bytes'], 0)
        for start, attr in ((0, 32), (11, 16)):
            if start:
                # Keep the free count unchanged when allocating the directory.
                struct.pack_into('<I', self.fat, 4*start, self.eoc)
                struct.pack_into('<I', self.fat, 4*n, 0)
            duplicate = self.entry(b'BOOTPR~2BIN', start, 0, 'Boot.Prev.Bin')
            duplicate[43] = attr
            for pos in (128, 192):
                with self.subTest(attr=attr, pos=pos):
                    self.folder = original[:pos] + duplicate + original[pos:]
                    self.build()
                    self.check('Alias', b2_only=True)

    def test_recovery_cap(self):
        cap = 240 << 20
        count = cap//4096 + 1
        self.folder[64:96] = self.entry(b'BOOT    BIN', 11, cap+1)
        for c in range(11, 11+count):
            struct.pack_into('<I', self.fat, 4*c, c+1 if c < 10+count else self.eoc)
        self.build()
        result = self.check()
        self.assertEqual(result['headroom_bytes'], result['free_bytes'] - cap)

    def test_non_power_of_two_clusters(self):
        # Three sectors per cluster still leave enough FAT32 data clusters.
        self.bpb[13] = 3
        struct.pack_into('<III', self.fat, 32, self.eoc, 0, 0)
        self.build(patches=[(self.base+547, 0, self.efi), (self.base+550, 0, self.folder)])
        self.check('Bpb')

    def test_volume(self):
        for offset in (17, 19, 22, 40, 42, 48, 50):
            self.build(patches=[(self.base, offset, b'\x20')])
            self.check('Bpb')
        self.blocks -= 1
        self.build(standalone=True, patches=[(0, 32, struct.pack('<I', self.blocks))])
        self.check_input('Bpb', standalone=True)
        self.blocks += 1
        for offset in (12, 13, 14, 16, 21, 34, 37, 44, 510):
            self.build(patches=[(self.base, offset, b'\0')])
            self.check('Bpb')
        self.build(patches=[(self.base+543, 4095, b'Z')])
        self.check('Mirrors')
        self.fat[44:] = b'\xff' * (len(self.fat)-44)
        self.build()
        self.check('Budget', b2_only=True)

    def test_chains(self):
        original = self.fat[:]
        for cluster, link, code in ((0, 0, 'Bpb'), (1, 0x7ffffff, 'Dirty'), (1, 0xbffffff, 'HardError'),
                                    (9, self.eoc, 'Truncated'), (10, 8, 'Loop'), (9, self.eoc-8, 'BadCluster'),
                                    (9, 262144, 'Cluster'), (9, 11, 'Fragmented'), (10, 11, 'LongChain'),
                                    (15, 9, 'CrossLink'), (3, 3, 'Loop')):
            self.fat = original[:]
            struct.pack_into('<I', self.fat, 44, self.eoc)
            struct.pack_into('<I', self.fat, cluster*4, link)
            self.build()
            self.check(code)

    def test_directory_limits(self):
        # 32 full clusters plus one entry exceed the per-directory alias bound.
        for c in [4, *range(11, 43)]:
            struct.pack_into('<I', self.fat, c*4, 11 if c == 4 else c+1 if c < 42 else self.eoc)
        for folders in (False, True):
            entries = bytearray()
            for i in range(4096 if folders else 4097):
                e = self.entry(f'{i:011}'.encode(), 50+i if folders else 0)
                if folders:
                    struct.pack_into('<I', self.fat, (50+i)*4, self.eoc)
                else:
                    e[11] = 32
                entries += e
            self.folder = entries[:4096]
            self.build(patches=[(self.base+553, 0, entries[4096:])])
            self.check('Bounds')

    def test_directory_structure(self):
        original = self.folder[:]
        for offset, value in ((11, 32), (64, 1), (75, 8), (107, 8), (107, 64), (107, 128), (204, 1), (218, 1)):
            self.folder = original[:]
            self.folder[offset] = value
            self.build()
            self.check('Name')
        self.folder = original + original[192:224]*2 + b"\xe5"*32
        self.build()
        self.check('Name')
        self.folder = original.ljust(4096-32, b'\xe5') + original[192:224]
        self.build()
        self.check('Name')
        self.folder = original[:64] + original[96:128] + self.entry(b'BOOT    BIN', 7, 1, 'BOOT.PREV.BIN') + original[192:]
        self.build()
        self.check('Alias', b2_only=True)
        self.folder = original + self.entry(b'BOOTPR~2BIN', 11, 1, 'BOOT.PREV.BIN')
        struct.pack_into('<I', self.fat, 44, self.eoc)
        self.build()
        self.check('Alias', b2_only=True)
        self.folder = original
        self.efi[11] = 32
        self.build()
        self.check('Name')
        self.efi[11], self.efi[28] = 16, 1
        self.build()
        self.check('Name')

    def test_protected_names(self):
        original = self.folder
        for attr in (8, 16, 32):
            entry = self.entry(b'BOOT    BIN', 0)
            entry[11] = attr
            self.folder = original[:64] + entry + original[96:]
            self.build()
            self.check('Name' if attr == 8 else 'Alias', b2_only=attr != 16)
        for alias, pos in ((b'BOOT    BIN', 64), (b'UNIXNU  EFI', 96)):
            self.folder = original[:pos] + original[pos+32:192] + self.entry(alias, 8, 12288, 'BOOT.NEXT.BIN')
            self.build()
            self.check('Alias')
        for name, pos, end in (('BOOT.BIN', 64, 96), ('BOOT.PREV.BIN', 128, 192),
                               ('BOOT.NEXT.BIN', 192, 256)):
            for attr in (8, 16, 32):
                entry = self.entry(b'OTHER~1 BIN', 0, 0, name)
                entry[43] = attr
                self.folder = original[:pos] + entry + original[end:]
                self.build()
                if name == 'BOOT.NEXT.BIN':
                    self.check('Size' if attr == 32 else 'Name')
                else:
                    self.check('Name' if attr == 8 else 'Alias', b2_only=attr == 32)
            self.folder = original + self.entry(b'OTHER~1 BIN', 11, 1, name)
            struct.pack_into('<I', self.fat, 44, self.eoc)
            self.build()
            self.check('Alias', b2_only=name != 'BOOT.NEXT.BIN')

    def test_lfn_sequence(self):
        self.folder += self.entry(b'OTHER~1 BIN', 11, 1, 'Other filename.bin')
        struct.pack_into('<I', self.fat, 44, self.eoc)
        self.build()
        self.check()
        self.folder[288] = 2
        self.build()
        self.check('Name')

    def test_names(self):
        original = self.folder[:]
        for offset, value, code in ((26, 3, 'Name'), (192, 66, 'Name'), (192, 64, 'Name'),
                                    (205, 0, 'Name'), (193, 1, 'Name'), (235, 16, 'Name'),
                                    (235, 8, 'Name'), (252, 1, 'Alignment'), (250, 4, 'Alias'),
                                    (224, 0, 'Name'), (224, 1, 'Name'), (192, 0, 'MissingPath')):
            self.folder = original[:]
            self.folder[offset] = value
            self.build()
            self.check(code)
        for entry, code in ((self.entry(b'BOOTNE~2BIN', 11, 4096, 'BOOT.NEXT.BIN'), 'Alias'),
                            (self.entry(b'bootne~1bin', 11, 4096), 'Alias'),
                            (self.entry(b'OTHER   BIN', 9, 8192), 'CrossLink'),
                            (self.entry(b'OTHER   BIN', 8, 12288), 'Alias'),
                            (self.entry(b'OTHER      ', 10), 'CrossLink')):
            self.folder = original + entry
            self.build()
            self.check(code)


class Plan(unittest.TestCase):
    diagnose = staticmethod(runpy.run_path(str(DEVICE.with_name('plan.py')))['diagnose'])
    setUpClass = classmethod(Receipt.setUpClass.__func__)

    def setUp(self):
        self.disk = NextLayout()
        self.addCleanup(self.disk.doCleanups)
        self.disk.setUp()
        self.disk.build()
        self.proof = Receipt()
        self.proof.path = self.path
        self.proof.setUp()
        self.capture = dict(STATUS, mailbox=self.proof.mailbox())
        self.args = dict(before=self.capture, after=self.capture.copy(),
                         release_key=self.path / 'other.pem', manifest_sig=self.path / 'release.sig',
                         installer_key=self.path / 'installer.pem', receipt_sig=self.proof.sig,
                         trusted_floor=6, pinned_uuid=self.disk.uid.hex(), image=self.disk.image,
                         container_bytes=12288, record_lbas=[46, 47])
        self.sign()

    def sign(self, size=12288, **changes):
        payload = DATA[:size]
        fields = dict(MANIFEST, length=size, sha256=hashlib.sha256(payload).hexdigest())
        raw = json.dumps({**fields, **changes}).encode()
        subprocess.run(['openssl', 'dgst', '-sha256', '-sign', 'other', '-out',
                        self.args['manifest_sig']], cwd=self.path, input=raw, check=True)
        self.args.update(manifest=raw, payload=payload)

    def run_plan(self, rejected=None, status='fail', **changes):
        result = json.loads(self.diagnose(**{**self.args, 'receipt': self.proof.raw, **changes}))
        self.assertIs(result['can_stage'], False)
        self.assertEqual(result['write_provider'], 'unsupported')
        self.assertIs(result['diagnostics_passed'], rejected is None)
        if rejected:
            self.assertIn(rejected, result['blockers'])
            self.assertEqual(result['checks'][rejected]['status'], status)
            self.assertTrue(result['checks'][rejected]['reason'])
        else:
            self.assertEqual(result['blockers'], ['capture freshness unverified',
                                                   'unsupported write provider'])
            self.assertEqual({c['status'] for c in result['checks'].values()}, {'pass'})
        return result

    def test_offline(self):
        def digest():
            with self.disk.image.open('rb') as stream:
                return hashlib.file_digest(stream, 'sha256').digest()
        original = digest()
        run = subprocess.run

        def openssl(args, **kwargs):
            self.assertEqual(args[:4], ['openssl', 'dgst', '-sha256', '-verify'])
            self.assertNotIn('-out', args)
            return run(args, **kwargs)

        with patch('subprocess.run', side_effect=openssl) as calls, \
                patch('socket.socket', side_effect=AssertionError):
            result = self.run_plan()
            self.assertEqual(calls.call_count, 2)
            self.run_plan('payload', payload=bytes(12288))
        self.assertEqual(digest(), original)
        self.assertEqual(result['provenance']['evidence'], 'mailbox_v1')
        self.assertEqual(result['geometry']['container_lba'], 566)
        self.assertEqual(result['installed'], self.proof.fields)
        self.assertEqual(result['candidate'], json.loads(self.args['manifest']))
        self.assertEqual(result['trusted_floor'], 6)

    def test_identity(self):
        self.run_plan('uuid', pinned_uuid='ff' * 16)
        self.run_plan('uuid', 'unknown', pinned_uuid=None)
        self.disk.table[16:32] = bytes(reversed(range(16)))
        self.disk.build()
        self.run_plan('uuid')
        self.disk.table[16:32] = self.disk.uid
        self.disk.build()
        self.sign(root_code_sha256='d' * 64)
        other = dict(self.capture, root_code_sha256='d' * 64)
        self.run_plan('root', before=other, after=other)

    def test_receipt(self):
        for change in (dict(prev_sha256='d'*64), dict(active_bytes=1),
                       dict(esp_partition_uuid='ab'*16), dict(root_code_sha256='0'*64)):
            self.proof.sign(**change)
            self.run_plan('receipt')

    def test_generation(self):
        self.run_plan(trusted_floor=5)
        self.run_plan('receipt', trusted_floor=7)
        self.run_plan('receipt', 'unknown', trusted_floor=None)
        for generation in (6, 5):
            self.sign(generation=generation)
            self.run_plan('generation')
        self.sign()
        stale = dict(self.capture, generation=5)
        self.run_plan('before', before=stale, after=stale)

    def test_drift(self):
        self.run_plan('stable', after=dict(self.capture, battery=31))
        mailbox = self.capture['mailbox']
        prev = mailbox['prev_boot_evidence']
        changed = dict(mailbox, prev_boot_evidence=prev[:-1] + b'x')
        self.run_plan('stable', after=dict(self.capture, mailbox=changed))
        legacy = dict(mailbox)
        del legacy['prev_boot_evidence']
        self.run_plan('receipt', before=dict(self.capture, mailbox=legacy))
        self.run_plan('receipt', before=dict(self.capture, mailbox=dict(mailbox, trial=True)))
        self.run_plan('receipt', before=dict(self.capture, mailbox=dict(mailbox, extra=1)))
        self.run_plan('stable', after=dict(self.capture, mailbox=None))
        self.run_plan('stable', 'unknown', after=None)
        self.run_plan('before', before=dict(self.capture, esp_partition_uuid='ff'*16))
        self.run_plan('after', after=dict(self.capture, extra=True))

    def test_a1(self):
        for name in ('before', 'after'):
            for change in (dict(pd=None), dict(battery=None)):
                self.run_plan(name, 'unknown', **{name: dict(self.capture, **change)})
            for change in (dict(battery=29), dict(pd=1), dict(battery=True),
                           dict(attempts=1), dict(version='0.0.0'), dict(known_good=False)):
                self.run_plan(name, **{name: dict(self.capture, **change)})
        charging = dict(self.capture, battery=1, pd=True)
        self.run_plan(before=charging, after=charging)

    def test_authentication(self):
        self.run_plan('manifest', manifest=self.args['manifest'] + b' ')
        self.run_plan('receipt', receipt=self.proof.raw + b' ')
        self.run_plan('manifest', release_key=self.args['installer_key'])
        self.run_plan('receipt', installer_key=self.args['release_key'])
        self.run_plan('manifest', 'unknown', release_key=None)
        self.run_plan('receipt', 'unknown', installer_key=None)
        self.sign(length=(240 << 20) + 1)
        self.run_plan('manifest')

    def test_layout(self):
        self.run_plan('layout', record_lbas=[46, 46])
        for size in (8192, 12287, 12289, 16384):
            self.sign(size)
            checks = self.run_plan('size')['checks']
            for name in ('manifest', 'payload', 'layout'):
                self.assertEqual(checks[name]['status'], 'pass')
            self.assertEqual(checks['size']['reason'], 'unresolved payload/container framing')
        self.sign()
        self.disk.build(standalone=True)
        self.run_plan('full_disk', record_lbas=[30, 31], standalone=True)
        self.run_plan('layout')



class LivePlan(unittest.TestCase):
    setUpClass = Plan.__dict__['setUpClass']
    sign = Plan.sign

    def setUp(self):
        Plan.setUp(self)
        self.pin = self.path / 'hosts'
        self.pin.write_text('pin')
        self.host = 'user@example.invalid;touch executed'
        self.calls = self.path / 'calls'
        self.inputs = {'release': self.args['manifest'], 'receipt': self.proof.raw,
                       'payload': self.args['payload']}
        for name, data in self.inputs.items():
            (self.path / name).write_bytes(data)
        ssh = self.path / 'ssh'
        ssh.write_text("""#!/usr/bin/env python3
import json, sys, os
from pathlib import Path
with open('calls', 'a') as log:
    print(json.dumps(sys.argv[1:]), file=log)
assert not sys.stdin.buffer.read()
index = len(Path('calls').read_text().splitlines())
print(Path(['before', 'after'][index-1]).read_text())
sys.exit(int(os.environ['EXIT']))
""")
        ssh.chmod(0o755)
        self.state = json.loads(json.dumps(self.capture, default=bytes.hex))

    def invoke(self, before=None, after=None, *, offline=False, image=True,
               calls=2, ok=False, code=0):
        self.calls.write_text('')
        for name, data in [('before', before), ('after', after)]:
            if data is None:
                data = self.state
            (self.path / name).write_text(data if type(data) is str else json.dumps(data))
        args = (['plan', '--before', 'before', '--after', 'after'] if offline else
                ['live-plan', '--host', self.host, '--known-hosts', self.pin])
        args += ['--bundle', 'payload', '--manifest', 'release', '--release-key', 'other.pem',
                 '--receipt', 'receipt', '--installer-key', 'installer.pem', '--trusted-floor', '6',
                 '--pinned-uuid', self.disk.uid.hex()]
        if image:
            args += ['--image', self.disk.image, '--container-bytes', '12288', '--record-lbas', '46', '47']
        env = dict(os.environ, PATH=str(self.path) + os.pathsep + os.environ['PATH'], EXIT=str(code))
        original = {p: p.stat().st_mtime_ns for p in [*self.path.iterdir(), self.disk.image]
                    if p != self.calls}
        proc = subprocess.run([HOST, *args], cwd=self.path, env=env, capture_output=True,
                              input=b'never forward stdin')
        self.assertEqual([json.loads(line) for line in self.calls.read_text().splitlines()],
                         [['-n', '-F', '/dev/null', '-T', '-o', 'BatchMode=yes',
                           '-o', 'StrictHostKeyChecking=yes', '-o', 'GlobalKnownHostsFile=/dev/null',
                           '-o', 'UpdateHostKeys=no', '-o', 'UserKnownHostsFile=' + str(self.pin.resolve()),
                           '--', self.host, '/usr/local/libexec/piano-esp-update', 'snapshot']] * calls)
        self.assertEqual(original, {p: p.stat().st_mtime_ns for p in [*self.path.iterdir(), self.disk.image]
                                    if p != self.calls})
        self.assertEqual(proc.returncode, 0 if ok else 1, (proc.stdout, proc.stderr))
        result = json.loads(proc.stdout)
        self.assertIs(result['can_stage'], False)
        self.assertEqual(result['write_provider'], 'unsupported')
        self.assertIs(result['diagnostics_passed'], ok)
        return result

    def test_transport(self):
        live = self.invoke(ok=True)
        self.assertEqual(live['provenance']['status'], 'pinned SSH')
        self.assertEqual(live['installed'], self.proof.fields)
        self.assertEqual(live['checks'], self.invoke(offline=True, calls=0, ok=True)['checks'])
        self.assertEqual(self.invoke(image=False)['checks']['layout']['status'], 'unknown')
        self.invoke(code=1, calls=1)

    def test_pin(self):
        self.pin.unlink()
        self.invoke(calls=0)
        self.pin.touch()
        self.invoke(calls=0)

    def test_invalid(self):
        raw = json.dumps(self.state)
        for bad in ('[]', '{', raw * 2, ' ' * 4096 + raw, '{"battery":30,' + raw[1:],
                    raw.replace('"selector":', '"selector":0,"selector":'),
                    dict(self.state, mailbox=dict(self.state['mailbox'], boot_evidence='zz' * 96)),
                    dict(self.state, mailbox=dict(self.state['mailbox'], extra=True))):
            with self.subTest(reply=str(bad)[:30]):
                self.invoke(before=bad, calls=1)
        self.invoke(after='{}')
        self.invoke(after=dict(self.state, write_provider='enabled'))

    def test_drift(self):
        changed = self.state['mailbox'].copy()
        changed['prev_boot_evidence'] = changed['prev_boot_evidence'][:-2] + '11'
        for after in (dict(self.state, mailbox=changed), dict(self.state, battery=31)):
            self.assertIn('stable', self.invoke(after=after)['blockers'])

    def test_power(self):
        for value in (None, True, 29):
            state = dict(self.state, battery=value)
            result = self.invoke(state, state)
            for name in ('before_power', 'after_power'):
                self.assertIn(name, result['blockers'])
        state = dict(self.state, battery=1, pd=True)
        self.invoke(state, state, ok=True)

    def test_real_snapshot_shape(self):
        guard = self.capture['mailbox']
        power = dict(CurrentCapacity=4, MaxCapacity=10,
                     PowerTelemetryData=dict(AppleRawExternalConnected=True),
                     AdapterDetails=dict(Description='PD PPS'))
        with patch('subprocess.check_output', side_effect=[plistlib.dumps([{'ota-status': guard}]),
                                                         plistlib.dumps([power])]) as command, patch.object(
                Path, 'read_text', return_value='2.4.0\ncommit=' + MANIFEST['commit']):
            state = API['main'](['snapshot'])
        self.assertEqual([c.args[0] for c in command.call_args_list],
                         [['/usr/sbin/ioreg', '-arc', name, '-d', '1']
                          for name in ('PianoBootMailbox', 'AppleSmartBattery')])
        self.assertEqual(state['mailbox'], self.state['mailbox'])
        self.assertEqual(state['battery'], 40)
        self.assertIs(state['pd'], True)
        self.assertIsNone(state['recovery_ready'])
        checks = self.invoke(state, state)['checks']
        for name in ('receipt', 'stable', 'before_power', 'after_power'):
            self.assertEqual(checks[name]['status'], 'pass')
        self.assertEqual(checks['before']['status'], 'fail')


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

    def test_prev_boot_evidence(self):
        boot = bytes([1, 1, 3, 0, 7, 0, 0, 0]) + bytes(range(8, 96))
        guard = dict(attempts=0, trial=False, guard_healthy=True, boot_evidence=boot)

        def read(**changes):
            node = {'ota-status': {**guard, **changes}}
            with patch.dict(API['status'].__globals__, service=lambda name: node):
                return API['main'](['status'])

        legacy = read()
        fields = dict.fromkeys(('prev_bytes', 'prev_sha256', 'prev_reused_loaded'))
        self.assertTrue(fields.keys().isdisjoint(legacy))
        self.assertEqual(legacy['boot_source'], 'primary')
        # DARWIN_OTA_PREV streamed and reused, LE64 crosses the 32-bit boundary.
        raw = bytes.fromhex('0103010000000000 0d00000001000000') + bytes(range(32))
        for flags in (1, 3):
            data = raw[:2] + bytes([flags]) + raw[3:]
            state = read(prev_boot_evidence=data)
            expected = dict(prev_bytes=2**32 + 13, prev_sha256=bytes(range(32)).hex(),
                            prev_reused_loaded=flags == 3)
            self.assertEqual(state, {**legacy, **expected})
            self.assertIs(state['prev_reused_loaded'], flags == 3)
            self.assertEqual(state['write_provider'], 'unsupported')
            with self.assertRaises(ValueError):
                API['check'](state, MANIFEST)
            self.assertEqual(read(boot_evidence=None, prev_boot_evidence=data),
                             {**legacy, **API['evidence'](None), **expected})
        for probe in range(4):
            empty = bytes([1, probe]) + bytes(46)
            self.assertEqual(read(prev_boot_evidence=empty), {**legacy, **fields})
        invalid = [raw[:-1], raw + b'x', raw.hex(), None]
        invalid.append(bytes([0]) + raw[1:])
        for bit in range(2, 8):
            invalid.append(raw[:2] + bytes([1 | (1 << bit)]) + raw[3:])
        for flags in (0, 2):
            invalid.append(raw[:2] + bytes([flags]) + raw[3:])
        for i, value in enumerate([2, 4, 7, 1, 1, 1, 1, 1]):
            invalid.append(raw[:i] + bytes([value]) + raw[i+1:])
        for flags in (1, 2, 3):
            invalid.append(bytes([1, 3, flags]) + bytes(45))
        for i in range(8, 48):
            invalid.append(empty[:i] + b'x' + empty[i+1:])
        for value in invalid:
            with self.subTest(value=value):
                self.assertEqual(read(prev_boot_evidence=value), legacy)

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
