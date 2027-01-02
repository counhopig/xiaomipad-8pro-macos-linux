# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline LP, read-only stock acquisition and end-to-end pack fixtures."""
import errno
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import signal
import struct
import subprocess
import sys
import tarfile
import tempfile
import tomllib
import unittest
from unittest.mock import call, Mock, patch

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO / 'tools/installer'), str(REPO / 'drivers/soc/sensors/tests')]
import lp_metadata as lp
from pack_host import compile_checker
import owner_inputs as owner
import sensors
import snapshot_diag as diag
import stock_device as device
import stock_schema as stock

REPORT = ('SOC0 soc_id 639\nSOC0 revision 2.0\nSOCINFO hardware_platform 8\n'
          'SOCINFO hardware_platform_subtype 0\nSOCINFO platform_version 65536\n')
SIZE = 2 << 20
PAGE = 4096


def sha(data):
    return hashlib.sha256(data).digest()


def image(slot='a', minor=2, physical=256, fragment=False, attrs=1, group='default', target=0, wrong=False,
          flags=1, cow_limit=None, placeholders=(), active=None, cows=0, sectors=8):
    """Independent wire fixture, two slots with only the selected slot populated."""
    data = bytearray(SIZE)
    geom = bytearray(struct.pack('<II32sIII', 0x616c4467, 52, b'', PAGE, 2, PAGE))
    geom[8:40] = sha(geom)
    for offset in (PAGE, 2 * PAGE):
        data[offset:offset + len(geom)] = geom
    prefix = 'vendor_' + ('b' if wrong else slot)
    parts = struct.pack('<36s4I', prefix.encode(), attrs, 0, 1 + fragment, 0)
    parts += struct.pack('<36s4I', ('odm_' + slot).encode(), attrs, 1 + fragment, 1, 0)
    extents = struct.pack('<QIQI', 16, target, 128, 0)
    if fragment:
        extents += struct.pack('<QIQI', 24, 0, 384, 0)
    extents += struct.pack('<QIQI', 8, 0, physical, 0)
    groups = struct.pack('<36sIQ', group.encode(), 0, SIZE)
    if cow_limit is not None:
        groups += struct.pack('<36sIQ', b'cow', 0, cow_limit)
    for key, group_index in placeholders:
        parts += struct.pack('<36s4I', key.encode(), 0, len(extents) // 24, 0, group_index)
    for i in range(cows):
        parts += struct.pack('<36s4I', f'PRIVATE{i}-cow'.encode(), 0, len(extents) // 24, 1, 1)
        extents += struct.pack('<QIQI', sectors, 0, 512 + 8 * i, 0)
    if active:
        key, group_index = active
        parts += struct.pack('<36s4I', key.encode(), 0, len(extents) // 24, 1, group_index)
        extents += struct.pack('<QIQI', 8, 0, 512, 0)
    devices = struct.pack('<QIIQ36sI', 128, PAGE, 0, SIZE, b'super', 0)
    area = parts + extents + groups + devices
    size = 256 if minor == 2 else 128
    header = bytearray(struct.pack('<IHHI32sI32s', 0x414c5030, 10, minor, size, b'', len(area), sha(area)))
    cursor = 0
    for rows, stride in ((parts, 52), (extents, 24), (groups, 48), (devices, 64)):
        header.extend(struct.pack('<3I', cursor, len(rows) // stride, stride))
        cursor += len(rows)
    if size == 256:
        header.extend(struct.pack('<I124x', flags))
    header[12:44] = sha(header)
    for copy in (0, 2):
        start = (3 + 'ab'.index(slot) + copy) * PAGE
        data[start:start + size + len(area)] = header + area
    return data


class LogicalPartition(unittest.TestCase):
    def test_versions_slots_and_offset(self):
        for minor in range(3):
            for slot in 'ab':
                data = image(slot, minor)
                parts = lp.read_super(io.BytesIO(data), slot)
                self.assertEqual(parts['odm'].name, 'odm_' + slot)
                self.assertEqual(parts['odm'].offset, 256 * 512)
                self.assertEqual(parts['vendor'].dm_table('8:33'), ['0 16 linear 8:33 128'])
                with self.assertRaises(ValueError):
                    lp.read_super(io.BytesIO(data), 'a' if slot == 'b' else 'b')

    def test_completed_hyperos_406_ota(self):
        placeholders = [('vendor_a-cow', 1), ('odm_a-cow', 1), ('system_a-cow', 1)]
        for limit in (0, SIZE // 2):
            for attrs in (0, 1, 4, 5):
                with self.subTest(limit=limit, attrs=attrs):
                    data = image(group='dynamic_a', attrs=attrs, cow_limit=limit, placeholders=placeholders)
                    self.assertEqual(lp.read_super(io.BytesIO(data), 'a'), {
                        'vendor': lp.Partition('vendor_a', ((128, 16),)),
                        'odm': lp.Partition('odm_a', ((256, 8),)),
                    })

    def test_snapshot_allocations_and_slot_placeholders(self):
        for active in (('system_a', 1), ('vendor_a-cow', 0), ('system_Snapshot_a', 0)):
            with self.subTest(active=active), self.assertRaisesRegex(ValueError, 'Unfinished LP snapshot'):
                lp.read_super(io.BytesIO(image(group='dynamic_a', cow_limit=0, active=active)), 'a')
        for slot in 'ab':
            data = image(group='dynamic_a', placeholders=[(f'vendor_{slot}-cow', 0)])
            if slot == 'a':
                lp.read_super(io.BytesIO(data), 'a')
            else:
                with self.assertRaisesRegex(ValueError, 'slot mismatch'):
                    lp.read_super(io.BytesIO(data), 'a')

    def test_fragmented_dm_and_no_loop(self):
        part = lp.read_super(io.BytesIO(image(fragment=True)), 'a')['vendor']
        self.assertEqual(part.size, 40 * 512)
        self.assertEqual(part.dm_table('8:33'), ['0 16 linear 8:33 128', '16 24 linear 8:33 384'])
        specs = device.dm_targets(part, '8:33')
        self.assertEqual(struct.unpack_from('<QQiI16s', specs)[:4], (0, 16, 0, 56))
        self.assertEqual(struct.unpack_from('<QQ', specs, 56), (16, 24))
        self.assertIn(b'8:33 384\0', specs)
        with self.assertRaises(ValueError):
            _ = part.offset

    def test_damaged_copies(self):
        for offset in (PAGE + 8, 2 * PAGE + 40, 3 * PAGE + 12, 3 * PAGE + 256, 5 * PAGE + 256):
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                data = image()
                data[offset] ^= 1
                lp.read_super(io.BytesIO(data), 'a')
        data = image()
        data[5 * PAGE:6 * PAGE] = image(physical=320)[5 * PAGE:6 * PAGE]
        with self.assertRaisesRegex(ValueError, 'disagree'):
            lp.read_super(io.BytesIO(data), 'a')

    def test_reject_unsupported_or_ambiguous_maps(self):
        for kw in (dict(physical=128), dict(physical=4096), dict(physical=127), dict(physical=257),
                   dict(target=1), dict(flags=2), dict(attrs=2), dict(attrs=8), dict(attrs=9), dict(attrs=16),
                   dict(group='cow'), dict(group='dynamic_a', wrong=True),
                   dict(group='dynamic_b'), dict(wrong=True), dict(minor=3)):
            with self.subTest(kw=kw), self.assertRaises(ValueError):
                lp.read_super(io.BytesIO(image(**kw)), 'a')

    def test_magic_slot_and_merge(self):
        page = bytearray(PAGE)
        with self.assertRaises(ValueError):
            lp.filesystem(page)
        page[1080:1082] = b'\x53\xef'
        self.assertEqual(lp.filesystem(page), 'ext4')
        page[1024:1028] = b'\xe2\xe1\xf5\xe0'
        with self.assertRaises(ValueError):
            lp.filesystem(page)
        page[1080:1082] = bytes(2)
        self.assertEqual(lp.filesystem(page), 'erofs')
        self.assertEqual(device.slot_for('androidboot.slot_suffix = "_b"', ['b']), 'b')
        for args, slots in (('', []), ('', ['a', 'b']), ('androidboot.slot_suffix=_b', ['a'])):
            with self.assertRaises(ValueError):
                device.slot_for(args, slots)
        device.check_merge(bytes(64))
        device.check_merge(struct.pack('<BIB58x', 2, 0x56740ab0, 0))
        for status in (1, 2, 3, 4):
            with self.assertRaises(ValueError):
                device.check_merge(struct.pack('<BIB58x', 2, 0x56740ab0, status))


class SnapshotDiag(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.super = self.root / 'super'
        self.meta = self.root / 'metadata'
        self.page = bytearray(PAGE)
        self.page[1080:1084] = b'\x53\xef\x01\0'
        self.meta.write_bytes(self.page)
        self.lookup = Mock(return_value=self.meta)
        self.command = self.enterContext(patch.object(device, 'command', return_value='ext4'))

    def report(self, data):
        self.super.write_bytes(data)
        with self.super.open('rb', buffering=0) as stream:
            return diag.report(stream, 'a', {}, self.root, self.lookup, device.command, device.mount)

    def test_headers_and_redaction(self):
        data = image(cow_limit=0, cows=17)
        for i, version in enumerate((2, 3, 4, 3)):
            struct.pack_into('<Q5H8xQ20xQQ', data, (512 + i * 8) * 512,
                             0x436f77634f572121, version, 0, (38, 78, 38, 40)[i], 84, 20, 17, 33, 99)
        data[544 * 512:544 * 512 + 8] = b'PRIVATE!'
        with patch.object(os, 'pread', wraps=os.pread) as read:
            report = self.report(data)
        self.assertEqual([(c.args[1], c.args[2]) for c in read.call_args_list],
                         [(78, (512 + i * 8) * 512) for i in range(16)])
        self.assertIn('cow_total=17', report)
        self.assertIn('cow=ok major=2 minor=0 header_size=38 footer_size=84 op_size=20 num_merge_ops=17', report)
        self.assertIn('num_merge_ops=17 op_count=33 op_count_max=99', report)
        self.assertIn('cow=unsupported', report)
        self.assertIn('cow=truncated', report)
        self.assertIn('cow=unknown_magic', report)
        self.assertEqual(report.count('cow=zero'), 11)
        self.assertNotIn('PRIVATE', report)
        with patch.object(os, 'pread', return_value=b'PRIVATE'):
            self.assertIn('cow=short_read', self.report(data))
        for i in range(16):
            struct.pack_into('<Q5H8xQ20xQQ', data, (512 + i * 8) * 512,
                             0x436f77634f572121, 3, 0, 78, 65535, 65535, *([2**64 - 1] * 3))
        report = self.report(data)
        self.assertEqual(report.count('cow=ok'), 16)
        self.assertLessEqual(len((report + '\n').encode('ascii')), 4096)

    def test_untrusted_extents_never_read(self):
        mismatch = image(cow_limit=0, cows=1)
        mismatch[5 * PAGE + 12] ^= 1
        with patch.object(os, 'pread') as read:
            for data, expected in (
                    (mismatch, 'lp=copy_mismatch'),
                    (image(cow_limit=0, cows=1, sectors=0), 'lp=invalid_extent'),
                    (image(cow_limit=0, cows=1, sectors=4096), 'lp=invalid_extent'),
                    (image(cow_limit=0, cows=2, sectors=16), 'lp=extent_conflict'),
                    (image(cow_limit=0, cows=1)[:-1], 'lp=invalid_metadata'),
                    (image(active=('other-cow', 0)), 'cow_total=0'),
                    (image(cow_limit=0, active=('other', 1)), 'cow_total=0')):
                self.assertIn(expected, self.report(data))
            read.assert_not_called()

    def test_update_state_default_and_corruption(self):
        ota = self.root / 'ota'
        ota.mkdir()
        for data in (b'', b'\x28\x01'):  # Empty or only using_snapuserd.
            (ota / 'state').write_bytes(data)
            self.assertIn('state=none snapshot_state=missing', diag.inspect_ota(self.root))
        for data in (b'\x08\x80', b'\x42\x02x', b'\x0a\x00', b'\x08\x03\x00', b'\x08\x08', b'\x2f'):
            with self.subTest(data=data):
                (ota / 'state').write_bytes(data)
                self.assertIn('state=parse_err snapshot_state=missing', diag.inspect_ota(self.root))

    def test_ota(self):
        ota = self.root / 'ota'
        folder = ota / 'snapshots'
        folder.mkdir(parents=True)
        marker = ota / 'snapshot_state'
        marker.write_bytes(b'PRIVATE')
        state = ota / 'state'
        state.write_bytes(b'\x08\x03\x12\x07PRIVATE')
        (folder / 'PRIVATE').write_bytes(b'\x0a\x07PRIVATE\x10\x01')
        (folder / 'malformed').write_bytes(b'\x10\x02\x12\x7f')
        (folder / 'link').symlink_to(state)
        (folder / 'directory').mkdir()
        os.mkfifo(folder / 'pipe')
        (folder / 'big').write_bytes(bytes(65537))
        lines = diag.inspect_ota(self.root)
        self.assertIn('state=merging snapshot_state=present', lines)
        self.assertIn('snapshot_created=1', lines)
        self.assertIn('snapshot_parse_err=1', lines)
        self.assertIn('snapshot_rejected=3', lines)
        self.assertIn('snapshot_oversize=1', lines)
        self.assertNotIn('PRIVATE', str(lines))
        state.write_bytes(b'merge-needs-reboot')
        marker.unlink()
        marker.symlink_to(state)
        for i in range(20):
            (folder / str(i)).write_bytes(b'\x10\x03')
        lines = diag.inspect_ota(self.root)
        self.assertIn('state=merge-needs-reboot snapshot_state=rejected', lines)
        self.assertIn('snapshots=16', lines)
        self.assertIn('snapshots_capped=1', lines)
        with diag.opened(None, ota, True) as fd:
            for name in ('..', '../metadata', '/etc/passwd'):
                self.assertEqual(diag.inspect_file(fd, name), 'rejected')
        folder.rename(ota / 'other')
        folder.symlink_to(ota / 'other')
        self.assertIn('snapshots=rejected', diag.inspect_ota(self.root))
        ota.rename(self.root / 'other')
        ota.symlink_to(self.root / 'other')
        self.assertEqual(diag.inspect_ota(self.root), ['ota=rejected'])

    def test_unknown_and_missing_metadata(self):
        data = image(cow_limit=0, cows=1)
        self.meta.write_bytes(b'XFSB'.ljust(PAGE, b'\0'))
        self.assertIn('fs=unsupported', self.report(data))
        self.meta.unlink()
        self.assertIn('fs=unavailable', self.report(data))
        self.command.assert_not_called()

    def test_mount_policy_and_cleanup(self):
        data = image(cow_limit=0, cows=1)
        for offset, value, status in ((1024, b'\x10\x20\xf5\xf2', 'f2fs_unsupported'),
                                      (1082, b'\0', 'dirty'), (1082, b'\3', 'dirty'), (1120, b'\4', 'dirty')):
            page = self.page.copy()
            page[offset:offset + len(value)] = value
            self.meta.write_bytes(page)
            self.assertIn('fs=' + status, self.report(data))
        self.assertFalse(any(c.args[0] == 'mount' for c in self.command.call_args_list))
        self.meta.write_bytes(self.page)
        self.lookup.reset_mock()
        with patch.object(diag, 'inspect_ota', side_effect=RuntimeError('PRIVATE')):
            with self.assertRaises(RuntimeError):
                self.report(data)
        self.lookup.assert_called_once_with({}, 'metadata')
        root = self.command.call_args.args[1]
        self.assertEqual(self.command.call_args_list[-2:], [
            call('mount', '-t', 'ext4', '-o', 'ro,noload,nodev,nosuid,noexec', self.meta, root),
            call('umount', root)])
        self.assertFalse(root.exists())
        self.command.side_effect = ['ext4', OSError('PRIVATE')]
        report = self.report(data)
        self.assertIn('mount=err', report)
        self.assertIn('cow=zero', report)
        self.assertFalse(self.command.call_args.args[-1].exists())

    def test_probe_only_and_original_failure(self):
        self.super.write_bytes(image(cow_limit=0, cows=1))
        (self.root / 'misc').write_bytes(bytes((32 << 10) + 64))
        self.enterContext(patch.object(device, 'protected', side_effect=lambda cfg, label, **kw: self.root / label))
        self.enterContext(patch.object(device, 'active_slot', return_value='a'))
        for function in ('module', 'source', 'mapper', 'mount'):
            self.enterContext(patch.object(device, function))
        cfg = dict(model_names=['fixture'], cmdline_match=[], boot_disk='test')
        for action, failure in (('stock-probe', None), ('stock-probe', RuntimeError('PRIVATE')),
                                ('probe-stock', None), ('collect-touch', None), ('collect-stock', None)):
            output = io.StringIO()
            with patch.object(Path, 'read_bytes', side_effect=[json.dumps(cfg).encode(), b'fixture']), \
                    patch.object(Path, 'read_text', side_effect=['', '639']), patch.object(sys, 'stdout', output), \
                    patch.object(diag, 'report', wraps=diag.report, side_effect=failure) as report:
                with patch.object(sys, 'argv', ['stock_device.py', action, str(self.root), 'test-']), \
                        patch.object(os, 'umask'), self.assertRaises(SystemExit) as stopped:
                    device.main()
                self.assertEqual(stopped.exception.code, 1)
                self.assertEqual(output.getvalue().splitlines()[-1], 'Unfinished LP snapshot')
            probe = action in ('stock-probe', 'probe-stock')
            self.assertEqual(report.call_count, int(probe))
            self.assertNotIn('PRIVATE', output.getvalue())
            if probe:
                self.assertIn('snapshot_diag=err' if failure else 'cow=zero', output.getvalue())
            else:
                self.assertNotIn('snapshot_diag', output.getvalue())
            worker_output = output.getvalue()

            def failed_worker(action, tmp, prefix, report):
                report.write(worker_output.encode())
                return 1

            with patch.object(device, 'run_worker', side_effect=failed_worker), \
                    patch.object(device, 'RUN', self.root / 'sensors'), patch.object(os, 'umask'), \
                    patch.object(sys, 'argv', ['stock_device.py', action]), \
                    patch.object(sys, 'stdout', io.StringIO()) as parent, self.assertRaises(SystemExit) as stopped:
                device.main()
            self.assertEqual(stopped.exception.code, 1)
            self.assertEqual(parent.getvalue(), worker_output + 'Stock read failed\n')
        device.mapper.assert_not_called()


class Stock(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def test_schema_and_consumer_pins(self):
        doc = stock.load()
        pins = {r['output']: (r['bytes'], r['sha256']) for r in doc['firmware']}
        self.assertEqual(len(pins), 17)
        self.assertEqual(sum(v[0] for v in pins.values()), 10910238)
        self.assertEqual(len(doc['sensors']['files']), 66)
        self.assertEqual(sum(r['bytes'] for r in doc['sensors']['files']), 206897)
        board = tomllib.loads((REPO / 'boards/piano/board.toml').read_text())
        for row in board['wifi']['firmware']:
            self.assertEqual(pins['WCN7860/' + row['name']], (row['size'], row['sha256']))
        for name, spec in runpy.run_path(str(REPO / 'tools/stock-inputs.py'))['firmware_specs']().items():
            self.assertEqual(pins['Adreno830/' + name], spec)
        files = tomllib.loads((REPO / 'pins/vendor-firmware.lock.toml').read_text())['file']
        video, = (row for row in files if row['path'] == board['video']['firmware_path'])
        self.assertEqual(pins[video['path']], (video['size'], video['sha256']))
        cache = runpy.run_path(str(REPO / 'tools/build-support/firmware_cache.py'))
        self.assertEqual(pins, {row['path']: (row['size'], row['sha256']) for row in cache['pins']()})

    def test_verified_file_and_link_parents(self):
        path = self.root / 'firmware'
        path.mkdir()
        (path / 'sample').write_bytes(b'abc')
        row = dict(source='firmware/sample', bytes=3, sha256=sha(b'abc').hex())
        self.assertEqual(stock.firmware(self.root, row), b'abc')
        with self.assertRaises(ValueError):
            stock.firmware(self.root, dict(row, sha256='0' * 64))
        path.rename(self.root / 'elsewhere')
        path.symlink_to('elsewhere')
        with self.assertRaises(OSError):
            stock.firmware(self.root, row)

    def test_read_only_mount_cleanup(self):
        with patch.object(device, 'command') as command:
            with self.assertRaisesRegex(RuntimeError, 'interrupted'):
                with device.mount('/dev/test', self.root / 'mnt', 'ext4'):
                    raise RuntimeError('interrupted')
            self.assertIn('ro,noload,nodev,nosuid,noexec', command.call_args_list[0].args)
            command.assert_called_with('umount', self.root / 'mnt')
        with patch.object(device, 'command') as command:
            with device.mount('/dev/test', self.root / 'mnt', 'erofs'):
                pass
            self.assertIn('ro,nodev,nosuid,noexec', command.call_args_list[0].args)

    def test_mapping_cleanup_after_load_failure(self):
        control = self.root / 'control'
        control.touch()
        with patch.object(device, 'CONTROL', control), patch.object(device, 'dm') as op, control.open('rb') as stream:
            op.side_effect = [1, OSError('load failed'), 0]
            with self.assertRaisesRegex(OSError, 'load failed'):
                with device.mapped(stream, lp.Partition('odm_a', ((128, 8),)), 'fixture'):
                    self.fail('mapping failed')
            op.assert_called_with('fixture', device.DM_REMOVE)

    def test_timeout_kills_group_and_reclaims_mappings(self):
        control = self.root / 'control'
        control.touch()
        with patch.object(device, 'RUN', self.root / 'sensors'), patch.object(device, 'CONTROL', control), \
                patch.object(device.subprocess, 'Popen') as spawn, patch.object(device.os, 'killpg') as kill, \
                patch.object(device, 'dm') as remove:
            child = spawn.return_value
            child.wait.side_effect = [subprocess.TimeoutExpired('capture', 60), -signal.SIGKILL]
            child.poll.return_value = None
            child.returncode = None
            with self.assertRaises(subprocess.TimeoutExpired):
                device.supervise('sensors')
            self.assertEqual(child.wait.call_args_list[0], call(timeout=60))
            self.assertEqual(child.wait.call_count, 2)
            self.assertLessEqual(child.wait.call_args_list[1].kwargs['timeout'], 5)
            kill.assert_called_once_with(child.pid, device.signal.SIGKILL)
            self.assertEqual([call.args[1] for call in remove.call_args_list], [device.DM_REMOVE] * 2)
            self.assertEqual(list(device.RUN.iterdir()), [])

    def test_sigterm_during_spawn_reaps_child_and_attempts_both_removals(self):
        control = self.root / 'control'
        control.touch()
        child = Mock(pid=1234, returncode=None)
        child.poll.return_value = None
        child.wait.return_value = -signal.SIGKILL

        def cancel(sig, frame):
            raise SystemExit(128 + sig)

        def spawn(*args, **kwargs):
            self.assertTrue(kwargs['start_new_session'])
            signal.raise_signal(signal.SIGTERM)
            return child

        self.addCleanup(signal.signal, signal.SIGTERM, signal.signal(signal.SIGTERM, cancel))
        with patch.object(device, 'RUN', self.root / 'sensors'), patch.object(device, 'CONTROL', control), \
                patch.object(device.subprocess, 'Popen', side_effect=spawn), patch.object(device.os, 'killpg') as kill, \
                patch.object(device, 'dm', side_effect=[OSError(errno.EIO, 'first removal'), 0]) as remove:
            with self.assertRaises(SystemExit) as stopped:
                device.supervise('sensors')
            self.assertEqual(stopped.exception.code, 128 + signal.SIGTERM)
            self.assertIs(signal.getsignal(signal.SIGTERM), cancel)
            kill.assert_called_once_with(child.pid, signal.SIGKILL)
            child.wait.assert_called_once()
            self.assertLessEqual(child.wait.call_args.kwargs['timeout'], 5)
            self.assertEqual([(c.args[0].rsplit('-', 1)[1], c.args[1]) for c in remove.call_args_list],
                             [('odm', device.DM_REMOVE), ('vendor', device.DM_REMOVE)])
            self.assertEqual(list(device.RUN.iterdir()), [])

    def test_first_unmount_error_still_releases_both_autoclear_loops(self):
        # Exercise collect's actual stack. No host devices, mounts or privileged calls.
        (self.root / 'super').write_bytes(image())
        (self.root / 'misc').write_bytes(bytes((32 << 10) + 64))
        loops = []
        unmounted = []
        regular_open = Path.open

        def open_node(path, *args, **kwargs):
            if path.parent == Path('/dev'):
                loops.append(io.BytesIO())
                return loops[-1]
            return regular_open(path, *args, **kwargs)

        def command(name, *args):
            if name == 'blockdev':
                return '1' if args[0] == '--getro' else str((16, 8)[len(loops) - 1] * 512)
            if name == 'umount':
                unmounted.append(args[0].name)
                if len(unmounted) == 1:
                    raise OSError(errno.EIO, 'unmount failed')

        self.enterContext(patch.object(device, 'CONTROL', self.root / 'no-mapper'))
        self.enterContext(patch.object(device, 'protected', side_effect=lambda cfg, label, **kw: self.root / label))
        self.enterContext(patch.object(device, 'active_slot', return_value='a'))
        self.enterContext(patch.object(device, 'probe_fs', return_value='erofs'))
        self.enterContext(patch.object(device, 'command', side_effect=command))
        for function in ('mapper', 'module', 'source', 'probe_panels'):
            self.enterContext(patch.object(device, function))
        cfg = dict(model_names=['fixture'], cmdline_match=[], boot_disk='test')
        with patch.object(Path, 'read_bytes', side_effect=[json.dumps(cfg).encode(), b'fixture']), \
                patch.object(Path, 'read_text', side_effect=['', '639']), patch.object(Path, 'open', open_node), \
                patch('builtins.open'), patch.object(device.fcntl, 'ioctl', side_effect=[8, 0, 9, 0]) as ioctl:
            with self.assertRaisesRegex(OSError, 'unmount failed'):
                device.collect('stock-probe', self.root, 'fixture-')
        self.assertEqual(unmounted, ['odm', 'vendor'])
        self.assertEqual([loop.closed for loop in loops], [True, True])
        flags = [struct.unpack_from('<I', c.args[2], 60)[0] for c in ioctl.call_args_list if c.args[1] == 0x4c0a]
        self.assertEqual(flags, [5, 5])  # LO_FLAGS_READ_ONLY | LO_FLAGS_AUTOCLEAR

    def test_fs_crosscheck_and_journal_recovery_refusal(self):
        page = bytearray(PAGE)
        page[1080:1082] = b'\x53\xef'
        node = self.root / 'device'
        node.write_bytes(page)
        with patch.object(device, 'command', return_value='erofs'), self.assertRaisesRegex(ValueError, 'disagree'):
            device.probe_fs(node)
        with patch.object(device, 'command', return_value='ext4'):
            self.assertEqual(device.probe_fs(node), 'ext4')
            page[1024 + 96] = 4
            node.write_bytes(page)
            with self.assertRaisesRegex(ValueError, 'needs recovery'):
                device.probe_fs(node)

    def test_module_members_and_cache(self):
        build = runpy.run_path(str(REPO / 'tools/installer-build'))
        lock = tomllib.loads((REPO / 'pins/installer.lock.toml').read_text())
        data = io.BytesIO()
        with tarfile.open(fileobj=data, mode='w:xz') as tar:
            for key in ('socinfo', 'dm-mod', 'erofs'):
                self.assertIn('/7.4.0-rc2-piano113/kernel/', lock[key]['member'])
                self.assertEqual(len(lock[key]['sha256']), 64)
                body = key.encode()
                lock[key]['sha256'] = sha(body).hex()
                info = tarfile.TarInfo('./' + lock[key]['member'])
                info.size = len(body)
                tar.addfile(info, io.BytesIO(body))
        payload = data.getvalue()
        deb = self.root / 'test.deb'
        deb.write_bytes(b'!<arch>\n' + b'data.tar.xz/'.ljust(48) + str(len(payload)).encode().ljust(10) + b'`\n' + payload)
        lock['socinfo']['package_sha256'] = sha(deb.read_bytes()).hex()
        build['install_modules'](deb, lock, self.root)
        self.assertEqual((self.root / 'dm-mod.ko').read_bytes(), b'dm-mod')
        lock['dm-mod']['sha256'] = '0' * 64
        with self.assertRaisesRegex(ValueError, 'digest'):
            build['install_modules'](deb, lock, self.root)
        key = build['installer_version'](900)
        with patch.dict(build['installer_version'].__globals__, STOCK_SOURCES=()):
            self.assertNotEqual(key, build['installer_version'](900))


class OwnerFirmware(unittest.TestCase):
    """Use no vendor bytes. Exercise sizes from OS4 and independent owner hashes."""
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.rows = stock.load()['firmware']

    @staticmethod
    def image(row):
        data = bytearray(row.get('variants', [row])[0]['bytes'])
        fmt = row['format']
        if fmt == 'elf':
            data[:7] = b'\x7fELF\1\1\1'
            struct.pack_into('<I', data, 28, 52)
            signed = row['output'].endswith('.mbn')
            struct.pack_into('<3H', data, 40, 52, 32, 3 if signed else 1)
            if signed:
                struct.pack_into('<8I', data, 52, 0, 0, 0, 0, 148, 0, 7 << 24, 4096)
                struct.pack_into('<8I', data, 116, 0, 256, 0, 0, 128, 128, 2 << 24, 4096)
            length = len(data) - 4096
            struct.pack_into('<8I', data, 84 if signed else 52, 1, 4096, 0, 0, length, length, 5, 4096)
            data[4096] = 1
        elif fmt == 'gmu':
            struct.pack_into('<4I', data, 0, 0x4000, len(data) - 16, 0, 0)
            data[16] = 1
        elif fmt == 'adreno_fw':
            data[4] = 1
        elif fmt == 'novatek_fw':
            struct.pack_into('<6I', data, 0, 0x30, 0, 4, 0x100, 0, 4)
            data[-3:] = b'NVT'
            data[-4096] = 255
        elif fmt == 'fs19xx_fsm':
            crc = runpy.run_path(str(REPO / 'drivers/board/piano/audio/fs19xx-preset.py'))['fsm_crc16']
            data[26] = 1
            struct.pack_into('<HH', data, 22, len(data), crc(data[26:]))
        elif row['consumer'] == 'WN8030':
            data[0x7fc0:0x7fc7] = b'NANO IC'
            struct.pack_into('<II', data, 0x7ff0, 4, 1)
            data[0x8000] = 1
        elif row['consumer'] == 'Sm8750Bluetooth':
            data[0] = 2
            data[1:4] = (len(data) - 4).to_bytes(3, 'little')
        elif fmt == 'text':
            data[:] = b'a' * len(data)
        else:
            data[0] = 1
        return bytes(data)

    def test_profiles_and_format_refusals(self):
        self.assertEqual(sum('variants' in row for row in self.rows), 4)
        for row in self.rows:
            with self.subTest(path=row['output']):
                blob = self.image(row)
                self.assertEqual(stock.identify(row, blob)['profile'], 'owner-stock')
                if 'variants' in row:
                    pin, = row['variants']
                    self.assertEqual(len(blob), pin['bytes'])
                    with patch.object(stock.hashlib, 'sha256') as h:
                        h.return_value.hexdigest.return_value = pin['sha256']
                        self.assertEqual(stock.identify(row, blob)['profile'], 'OS4.0.6.0.XPYCN')
                for bad in (blob[:row['min_bytes'] - 1], bytes(len(blob)), bytes(row['max_bytes'] + 1)):
                    with self.assertRaises(ValueError):
                        stock.identify(row, bad)
                if row['format'] in ('gmu', 'adreno_fw', 'elf', 'novatek_fw', 'fs19xx_fsm'):
                    with self.assertRaises(ValueError):
                        stock.identify(row, blob[:-1])

    def test_inline_mdt_hash_boundaries(self):
        for row in self.rows:
            if not row['output'].endswith('.mbn'):
                continue
            data = bytearray(self.image(row))
            cap = 4096 if row['consumer'] == 'Sm8750Gpu' else 65536
            if row['consumer'] == 'Sm8750Video':
                data.extend(bytes((8 << 20) - len(data)))
            # End the file-backed load at 0x1c00, before the large hash fixtures.
            struct.pack_into('<II', data, 84 + 16, 0xc00, 0x2000)
            for offset, size in ((256, 0), (0, len(data)), (147, 1), (len(data) - 1, 2),
                                 (0x1c00, cap - 148 + 1), (0xfffffff0, 32)):
                with self.subTest(name=row['output'], offset=offset, size=size):
                    struct.pack_into('<I', data, 116 + 4, offset)
                    struct.pack_into('<I', data, 116 + 16, size)
                    with self.assertRaises(ValueError):
                        stock.identify(row, data)
            struct.pack_into('<I', data, 116 + 4, 0x1c00)
            struct.pack_into('<I', data, 116 + 16, cap - 148)
            self.assertEqual(stock.identify(row, data)['profile'], 'owner-stock')
            struct.pack_into('<I', data, 116 + 24, 0)
            with self.subTest(missing_hash=row['output']), self.assertRaises(ValueError):
                stock.identify(row, data)

    def test_inline_mdt_hash_and_load_ranges(self):
        row, = (r for r in self.rows if r['consumer'] == 'Sm8750Video')
        data = bytearray(self.image(row))
        # PT_LOAD occupies [0x1000, 0x1c00) in the file, with a longer in-memory tail.
        for load_ph, hash_ph in ((84, 116), (116, 84)):
            struct.pack_into('<8I', data, load_ph, 1, 0x1000, 0, 0, 0xc00, 0x2000, 5, 4096)
            for offset, overlaps in ((0xf01, True), (0x1bff, True), (0xf00, False), (0x1c00, False)):
                with self.subTest(hash_ph=hash_ph, offset=offset):
                    struct.pack_into('<8I', data, hash_ph, 0, offset, 0, 0, 0x100, 0x100, 2 << 24, 4096)
                    if overlaps:
                        with self.assertRaises(ValueError):
                            stock.identify(row, data)
                    else:
                        self.assertEqual(stock.identify(row, data)['profile'], 'owner-stock')

    def test_bluetooth_nvm_driver_capacity(self):
        row, = (r for r in self.rows if r['output'].endswith('.b2e'))
        for size in (16384, 16385):
            # A type-2 TLV holding one complete tag with a twelve-byte header.
            data = struct.pack('<IHH8x', (size - 4) << 8 | 2, 42, size - 16) + bytes(size - 16)
            if size == 16384:
                self.assertEqual(stock.identify(row, data)['size'], size)
            else:
                with self.assertRaises(ValueError):
                    stock.identify(row, data)

    def test_global_board_and_missing_cn(self):
        row, = (r for r in self.rows if 'global_variant' in r)
        cn, gl = (self.root / item['source'] for item in (row, row['global_variant']))
        cn.parent.mkdir(parents=True)
        blob = self.image(row)
        gl.write_bytes(blob + b'GL')
        self.assertEqual(stock.firmware(self.root, row), gl.read_bytes())
        self.assertEqual(stock.firmware(self.root, row, 'unknown'), gl.read_bytes())
        with self.assertRaises(FileNotFoundError):
            stock.firmware(self.root, row, 'CN')
        cn.write_bytes(blob)
        self.assertEqual(stock.firmware(self.root, row), blob)
        self.assertEqual(stock.firmware(self.root, row, 'unknown'), blob)
        self.assertEqual(stock.firmware(self.root, row, 'CN'), blob)
        self.assertEqual(stock.firmware(self.root, row, 'GLOBAL'), gl.read_bytes())
        cn.write_bytes(b'bad')
        with self.assertRaises(ValueError):
            stock.firmware(self.root, row, 'CN')
        cn.write_bytes(blob)
        gl.unlink()
        with self.assertRaises(FileNotFoundError):
            stock.firmware(self.root, row, 'GL')
        gl.symlink_to(cn)
        with self.assertRaises(OSError):
            stock.firmware(self.root, row, 'GL')

    def test_indexed_capture_aliases_and_esp(self):
        files = {r['output']: self.image(r) for r in self.rows}
        record = dict(schema=1, board='piano', files={k: sha(v).hex() for k, v in files.items()},
                      sizes={k: len(v) for k, v in files.items()})
        archive = self.root / 'firmware.tar'
        device.archive(archive, dict(files, COMPLETE=json.dumps(record).encode()))
        src, ram, esp = (self.root / name for name in ('src', 'ram', 'esp'))
        owner.unpack(archive, src)
        for wireless in (False, True):
            owner.aliases(src, ram, wireless=wireless)
        for row in self.rows:
            if 'ath12k' in row:
                name = 'ath12k/WCN7860/hw2.0/' + row['ath12k']
            elif row['consumer'] == 'NT36532':
                name = 'novatek/piano/' + row['output']
            else:
                continue
            self.assertEqual((ram / name).read_bytes(), files[row['output']])
        cache = owner.firmware_cache
        cache.stage_esp(src, esp)
        cur = esp / owner.ESP_CACHE / 'current'
        index = cur / 'COMPLETE'
        self.assertEqual(json.loads(index.read_bytes()), record)
        self.assertTrue(cache.valid_generation(cur, cache.pins()))
        pin = next(iter(files))
        record['sizes'][pin] += 1
        index.write_text(json.dumps(record))
        self.assertFalse(cache.valid_generation(cur, cache.pins()))
        del record['sizes']
        self.assertEqual(owner.inventory_key(owner.verify(src)), sha(json.dumps(record, sort_keys=True).encode()).hex())
        index.write_text(json.dumps(record))
        self.assertTrue(cache.valid_generation(cur, cache.pins()))
        index.write_text('{"schema": 1, ' + json.dumps(record)[1:])
        self.assertFalse(cache.valid_generation(cur, cache.pins()))
        files[pin] = files[pin][:-1] + b'X'
        (src / pin).write_bytes(files[pin])
        with self.assertRaises(ValueError):
            cache.stage_esp(src, esp)
        with self.assertRaises(ValueError):
            owner.aliases(src, ram, wireless=True)
        archive.unlink()
        device.archive(archive, dict(files, COMPLETE=json.dumps(record).encode()))
        with self.assertRaises(ValueError):
            owner.unpack(archive, self.root / 'bad')


class Capture(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.checker = compile_checker(Path(cls.enterClassContext(tempfile.TemporaryDirectory())))

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.stage = self.root / 'stage'
        self.stage.mkdir()
        self.rom = self.stage / 'rom.tar'
        self.persist = self.stage / 'persist.tar'
        self.files = {row['path']: (str(i) + '\n').encode() for i, row in enumerate(stock.load()['sensors']['files'])}
        self.registry = {stock.REGISTRY + 'registry/accel': b'fixture', stock.REGISTRY + 'file1': b'state'}
        for name, body in (self.files | self.registry | {'sensors/registry/not-selected': b'excluded',
                                                        'vendor/etc/sensors/debug': b'excluded'}).items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(body)
        for rom, target, expected in ((True, self.rom, self.files), (False, self.persist, self.registry)):
            tree = device.collect_tree(self.root, rom)
            self.assertEqual(tree, expected)
            device.archive(target, tree)
        self.manifest = self.root / 'synthetic.json'
        self.manifest.write_text(json.dumps(dict(files=[dict(path=p, bytes=len(v), sha256=sha(v).hex())
                                                        for p, v in self.files.items()])))

    def test_golden_pack(self):
        with self.assertRaisesRegex(ValueError, 'mismatch'):
            sensors.build(REPORT, self.stage)
        with patch.object(sensors, 'MANIFEST', self.manifest):
            path = sensors.build(REPORT, self.stage)
        blob = path.read_bytes()
        subprocess.run([self.checker], input=blob, check=True)
        self.assertEqual(sensors.validate(blob), '1ffff5669ee39d7f6d02c2c9435500870354e5314e790a9a7fceeed23cd98c41')
        self.assertNotIn(b'excluded', blob)
        with patch('sys.stdout', new_callable=io.StringIO) as notice:
            self.assertEqual(sensors.build(REPORT, self.stage, live_rom=True).read_bytes(), blob)
        self.assertIn('--allow-unpinned-rom-sensors', notice.getvalue())
        self.assertEqual(sensors.build(REPORT, self.stage, allow_unpinned_rom_sensors=True).read_bytes(), blob)
        self.assertEqual(set(self.stage.iterdir()), {path, self.rom, self.persist})
        for offset in (0, 8, 12, 16, 24, 28, 36):
            with self.assertRaises(ValueError):
                sensors.validate(blob[:offset] + bytes([blob[offset] ^ 1]) + blob[offset + 1:])

    def test_unsafe_tar_and_missing_list(self):
        pack = self.stage / 'piano-sensors.pack'
        pack.write_bytes(b'old')
        for path, name in ((self.rom, stock.ODM + 'bad.json'), (self.persist, stock.REGISTRY + 'registry/bad')):
            original = path.read_bytes()
            for kind, bad in ((tarfile.SYMTYPE, name), (tarfile.LNKTYPE, name), (tarfile.FIFOTYPE, name),
                              (tarfile.REGTYPE, name + '/../escape'), (tarfile.REGTYPE, '/' + name)):
                with tarfile.open(path, 'a') as tar:
                    info = tarfile.TarInfo(bad)
                    info.type = kind
                    tar.addfile(info)
                with self.assertRaises(ValueError):
                    sensors.build(REPORT, self.stage, allow_unpinned_rom_sensors=True)
                path.write_bytes(original)
        self.rom.unlink()
        del self.files[stock.ODM + 'json.lst']
        device.archive(self.rom, self.files)
        with self.assertRaises(ValueError):
            sensors.build(REPORT, self.stage, allow_unpinned_rom_sensors=True)
        self.assertEqual(pack.read_bytes(), b'old')

    def test_bounds_and_local_fallback(self):
        self.persist.unlink()
        device.archive(self.persist, {stock.REGISTRY + 'registry/x': bytes(stock.MAX_PACK)})
        with self.assertRaises(ValueError):
            sensors.build(REPORT, self.stage, allow_unpinned_rom_sensors=True)
        self.persist.unlink()
        device.archive(self.persist, self.registry)
        self.rom.unlink()
        with patch.object(sensors, 'ROM', self.root / 'absent'), self.assertRaisesRegex(ValueError, 'Missing tablet'):
            sensors.build(REPORT, self.stage)
        local = self.root / 'legacy'
        for name in ('sns_reg.conf', 'config/json.lst', 'odm-config/json_list'):
            (local / name).parent.mkdir(parents=True, exist_ok=True)
            (local / name).write_bytes(b'local')
        with patch.object(sensors, 'ROM', local):
            self.assertIn(b'/odm/etc/sensor/config/json_list', sensors.build(REPORT, self.stage).read_bytes())

    def test_local_plural_rom_requires_pins_or_explicit_opt_in(self):
        self.rom.unlink()
        for layout in ('odm-sensors-config', 'odm-config'):
            local = self.root / ('local-' + layout)
            for name in ('sns_reg_config', 'config/sample.json', layout + '/json.lst', layout + '/sample.json'):
                item = local / name
                item.parent.mkdir(parents=True, exist_ok=True)
                item.write_bytes(b'fixture')
            with self.subTest(layout=layout), patch.object(sensors, 'ROM', local):
                with self.assertRaisesRegex(ValueError, 'manifest|mismatch'):
                    sensors.build(REPORT, self.stage)
                pack = sensors.build(REPORT, self.stage, allow_unpinned_rom_sensors=True)
                self.assertIn(b'/odm/etc/sensors/config/json.lst', pack.read_bytes())
        local = self.root / 'pinned'
        for name, data in self.files.items():
            item = local / name.replace(stock.ODM, 'odm-sensors-config/').removeprefix(stock.VENDOR)
            item.parent.mkdir(parents=True, exist_ok=True)
            item.write_bytes(data)
        with patch.object(sensors, 'ROM', local), patch.object(sensors, 'MANIFEST', self.manifest):
            subprocess.run([self.checker], input=sensors.build(REPORT, self.stage).read_bytes(), check=True)

    def test_capture_rejects_aliases_and_bad_identity(self):
        path = self.root / stock.ODM / 'json.lst'
        path.unlink()
        path.symlink_to('another.json')
        with self.assertRaises(ValueError):
            device.collect_tree(self.root, True)
        with self.assertRaises(ValueError):
            sensors.soc0(REPORT + 'SOC0 soc_id 639\n')
        with self.assertRaises(ValueError):
            sensors.soc0(REPORT.replace('subtype 0', 'subtype 42'))
        self.assertEqual(len(sensors.soc0(REPORT)), 6)


if __name__ == '__main__':
    unittest.main()
