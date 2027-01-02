# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Only generated ELF files and simulated mounts. No device access."""
from contextlib import nullcontext, redirect_stdout
import io
import json
from pathlib import Path
import runpy
import stat
from struct import pack_into
import sys
import tempfile
import tomllib
import unittest
from unittest.mock import Mock, patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import fp_extract as fp
import stock_device as device

fixtures = runpy.run_path(str(REPO / 'userland/fingerprint/tests/piano_mdt.py'))
piano_mdt = fixtures['piano_mdt']

ASP = b'__asp_CAP_S_2_bin'
PALM = b'DLWeightLightDubaiU4_12_10_14MisTouch'
BASE = 0x810000
EXPECTED = {'cap-s-2.bin': b'A' * 4096, 'mistouch.bin': b'B' * 4096}


def elf(length, count):
    data = bytearray(length)
    pack_into('<16sHHIQQQIHHH', data, 0, b'\x7fELF\2\1\1', 3, 183, 1, 0, 64, 0, 0, 64, 56, count)
    return data


def pil():
    image = elf(4100, 3)
    pack_into('<II6Q', image, 64, 0, 0, 0, 0, 0, 232, 232, 1)
    pack_into('<II6Q', image, 120, 0, 2 << 24, 512, 0, 0, 4, 4, 1)
    pack_into('<II6Q', image, 176, 1, 5, 4096, BASE, 0, 4, 8, 4096)
    image[512:516] = b'hash'
    image[4096:] = b'code'
    return image


def library(layout='sections', names=(ASP, PALM)):
    data = elf(16384, 2)
    pack_into('<II6Q', data, 64, 1, 4, 0, BASE, 0, 12288, 16384, 4096)
    strings = bytearray(1)
    for i, name in enumerate(names, 1):
        pack_into('<IBBHQQ', data, 512 + i * 24, len(strings), 17, 0, 1, BASE + i * 4096, 4096)
        strings.extend(name + b'\0')
    data[1024:1024 + len(strings)] = strings
    count = len(names) + 1
    if layout == 'sections':
        pack_into('<Q', data, 40, 2048)
        pack_into('<HHH', data, 58, 64, 4, 3)
        pack_into('<IIQQQQIIQQ', data, 2112, 1, 11, 2, BASE + 512, 512, count * 24, 2, 1, 8, 24)
        pack_into('<IIQQQQ', data, 2176, 9, 3, 2, BASE + 1024, 1024, len(strings))
        labels = b'\0.dynsym\0.dynstr\0.shstrtab\0'
        pack_into('<IIQQQQ', data, 2240, 17, 3, 0, 0, 2400, len(labels))
        data[2400:2400 + len(labels)] = labels
    else:
        pack_into('<II6Q', data, 120, 2, 4, 256, BASE + 256, 0, 96, 96, 8)
        tags = [(6, BASE + 512), (11, 24), (5, BASE + 1024), (10, len(strings)),
                (4 if layout == 'sysv' else 0x6ffffef5, BASE + 1536)]
        for pos, pair in enumerate(tags):
            pack_into('<QQ', data, 256 + 16 * pos, *pair)
        if layout == 'sysv':
            pack_into('<III', data, 1536, 1, count, 1)
        else:
            pack_into('<IIIIQII', data, 1536, 2, 1, 1, 5, 0, 0, 1)
            pack_into('<I', data, 1568 + 4 * (count - 2), 1)
    data[4096:12288] = b''.join(EXPECTED.values())
    return data


class Parser(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.fd = self.enterContext(fp.directory(self.root))
        self.mdt = self.root / 'gfpia.mdt'

    def split(self):
        image = pil()
        self.mdt.write_bytes(image[:232] + image[512:516])
        for i, piece in enumerate((image[:232], image[512:516], image[4096:])):
            (self.root / f'gfpia.b{i:02d}').write_bytes(piece)

    def test_split_against_offline_tool(self):
        self.split()
        reference = runpy.run_path(str(REPO / 'userland/fingerprint/assemble-mdt.py'))
        self.assertEqual(reference['assemble'](self.fd, self.mdt, self.root / 'assembled'), pil())
        self.assertEqual(fp.assemble(self.fd), pil())
        (self.root / 'gfpia.b01').unlink()
        self.assertEqual(fp.assemble(self.fd), pil())

    def test_piano_aliases(self):
        expected = piano_mdt(self.mdt)
        self.assertEqual(self.mdt.stat().st_size, 4752)
        self.assertEqual(fp.assemble(self.fd), expected)
        self.mdt.write_bytes(expected)
        for piece in self.root.glob('gfpia.b*'):
            piece.unlink()
        self.assertEqual(fp.assemble(self.fd), expected)

    def test_invalid_piano_headers(self):
        for case in fixtures['invalid_piano_headers'](self.mdt):
            with self.subTest(case=case), self.assertRaises(ValueError):
                fp.assemble(self.fd)

    def test_piano_dynamic_conflict(self):
        piano_mdt(self.mdt, conflict=5)
        with self.assertRaises(ValueError):
            fp.assemble(self.fd)

    def test_piano_relro_conflict(self):
        piano_mdt(self.mdt, conflict=7)
        with self.assertRaises(ValueError):
            fp.assemble(self.fd)

    def test_piano_relro_one_byte_outside_load(self):
        piano_mdt(self.mdt, relro_offset=0x48d001)
        with self.assertRaises(ValueError):
            fp.assemble(self.fd)

    def test_piano_overlapping_loads(self):
        piano_mdt(self.mdt, dynamic_type=1)
        with self.assertRaises(ValueError):
            fp.assemble(self.fd)

    def test_complete_with_stray_parts(self):
        self.split()
        self.mdt.write_bytes(pil())
        with self.assertRaises(ValueError):
            fp.assemble(self.fd)

    def test_single_and_bad_headers(self):
        self.mdt.write_bytes(pil())
        self.assertEqual(fp.assemble(self.fd), pil())
        for offset, value in ((0, 1), (32, 9000), (184, 512), (184, 1 << 26),
                              (216, 3), (224, 3), (192, BASE + 1)):
            data = pil()
            pack_into('<Q', data, offset, value)
            self.mdt.write_bytes(data)
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                fp.assemble(self.fd)
        self.mdt.write_bytes(pil()[:-1])
        with self.assertRaises(ValueError):
            fp.assemble(self.fd)

    def test_split_damage_and_symlink(self):
        for name, value in [('b00', bytes(232)), ('b01', b'fake'), ('b02', b'x'), ('b03', b'x')]:
            self.split()
            (self.root / ('gfpia.' + name)).write_bytes(value)
            with self.subTest(name=name), self.assertRaises(ValueError):
                fp.assemble(self.fd)
        (self.root / 'gfpia.b03').unlink()
        piece = self.root / 'gfpia.b02'
        piece.unlink()
        with self.assertRaises(ValueError):
            fp.assemble(self.fd)
        (self.root / 'target').write_bytes(b'code')
        piece.symlink_to('target')
        with self.assertRaises(OSError):
            fp.assemble(self.fd)

    def test_symbols(self):
        for layout in ('sections', 'sysv', 'gnu'):
            for names in ((ASP, PALM), (b'__asp_new_bin', b'NewMisTouchModel'),
                          (ASP, PALM, b'__asp_other_bin', b'otherMisTouch')):
                with self.subTest(layout=layout, names=names):
                    self.assertEqual(fp.models(library(layout, names)), EXPECTED)

    def test_ambiguous_or_absent(self):
        for names in ((ASP, ASP, PALM), (ASP, b'AMisTouch', b'BMisTouch'),
                      (b'__asp_x_bin', PALM, b'__asp_y_bin'), (ASP,)):
            with self.subTest(names=names), self.assertRaises(ValueError):
                fp.models(library(names=names))

    def test_conflicting_models(self):
        for layout in ('sections', 'sysv', 'gnu'):
            with self.subTest(layout=layout, mixed=True), self.assertRaises(ValueError):
                fp.models(library(layout, (ASP, b'__asp_MisTouch_bin')))
            for offset in (4096, 8191):
                data = library(layout)
                pack_into('<Q', data, 568, BASE + offset)
                with self.subTest(layout=layout, offset=offset), self.assertRaises(ValueError):
                    fp.models(data)
            data = library(layout)
            # A second PT_LOAD maps the ASP file bytes at a distinct virtual address.
            pack_into('<H', data, 56, 3)
            pack_into('<II6Q', data, 176, 1, 4, 4096, BASE + 16384, 0, 4096, 4096, 4096)
            pack_into('<Q', data, 568, BASE + 16384)
            with self.subTest(layout=layout, alias=True), self.assertRaises(ValueError):
                fp.models(data)
            # Disjoint virtual ranges, one shared file byte, different model data.
            pack_into('<II6Q', data, 176, 1, 4, 8191, BASE + 16384, 0, 4096, 4096, 1)
            with self.subTest(layout=layout, partial=True), self.assertRaises(ValueError):
                fp.models(data)
            # Disjoint file bytes but overlapping virtual ranges.
            pack_into('<Q', data, 96, 8192)
            pack_into('<II6Q', data, 176, 1, 4, 8192, BASE + 8191, 0, 4096, 4096, 1)
            pack_into('<Q', data, 568, BASE + 8191)
            with self.subTest(layout=layout, virtual=True), self.assertRaises(ValueError):
                fp.models(data)
            data = library(layout)
            data[8192:12288] = data[4096:8192]
            with self.subTest(layout=layout, duplicate=True), self.assertRaises(ValueError):
                fp.models(data)

    def test_bad_ranges_and_export(self):
        for fmt, offset, value in [('Q', 552, 4095), ('Q', 552, 0x124801), ('Q', 544, 42),
                                   ('Q', 568, BASE + 8193), ('B', 540, 1), ('B', 541, 2),
                                   ('H', 542, 0), ('Q', 40, 16382), ('I', 2152, 99)]:
            data = library()
            pack_into('<' + fmt, data, offset, value)
            with self.subTest(offset=offset, value=value), self.assertRaises(ValueError):
                fp.models(data)
        for layout, offset in [('gnu', 1572), ('sysv', 1540), ('gnu', 328)]:
            data = library(layout)
            pack_into('<I', data, offset, 0)
            with self.assertRaises(ValueError):
                fp.models(data)


class Collection(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.dest = self.root / 'out'
        self.config = tomllib.loads((REPO / 'boards/piano/board.toml').read_text())['installer']
        (self.root / 'misc').write_bytes(bytes(32832))
        (self.root / 'super').touch()
        self.enterContext(patch.object(device, 'RUN', self.root / 'sensors'))
        self.enterContext(patch.object(device, 'run_worker', side_effect=self.worker))
        self.slot = 'a'
        self.version = b'1234'
        self.location = 'modem/image'
        self.library = library('gnu')
        self.missing = False
        self.symlink = False

    def worker(self, action, tmp, prefix, report):
        root = Path(tmp)
        data = root / 'persist/data'
        data.mkdir(parents=True)
        version = data / 'fingerprint_version'
        if self.symlink:
            (data / 'private').write_bytes(self.version)
            version.symlink_to('private')
        else:
            version.write_bytes(self.version)
        firmware = root / self.location
        firmware.mkdir(parents=True)
        (firmware / 'gfpia.mdt').write_bytes(pil())
        lib = root / 'odm/lib64/hw'
        lib.mkdir(parents=True)
        if not self.missing:
            (lib / 'libgoodix.so').write_bytes(self.library)
        parts = {base: Mock(dm_table=lambda _: []) for base in ('odm', 'vendor')}
        output = io.StringIO()
        with patch.object(Path, 'read_bytes', side_effect=[json.dumps(self.config).encode(), b'xiaomi,piano']), \
                patch.object(Path, 'read_text', side_effect=['hwid.project=9', '639']), \
                patch.object(device, 'module'), patch.object(device, 'mapper'), \
                patch.object(device, 'source', return_value='fixture') as source, \
                patch.object(device, 'protected', side_effect=lambda cfg, label, **kw: self.root / label), \
                patch.object(device, 'command') as command, patch.object(device, 'probe_fs', return_value='ext4'), \
                patch.object(device, 'mapped', side_effect=lambda *args: nullcontext('fixture')), \
                patch.object(device, 'active_slot', return_value=self.slot), \
                patch.object(device.lp, 'read_super', return_value=parts) as lp, redirect_stdout(output):
            try:
                device.collect(action, root, prefix)
            except (ValueError, OSError):
                report.write(output.getvalue().encode() + b'PRIVATE')
                return 1
            finally:
                self.commands = [c.args for c in command.call_args_list]
                self.source, self.lp = source, lp
        report.write(output.getvalue().encode())
        return 0

    def test_slots_mounts_modes_and_summary(self):
        for self.slot, self.location in [('a', 'modem/image'), ('b', 'vendor/firmware'), ('b', 'odm/etc/firmware')]:
            with self.subTest(slot=self.slot, location=self.location):
                self.dest = self.root / self.location.replace('/', '-')
                self.dest.mkdir()
                result = device.collect_fingerprint(self.dest)
                expected = dict(EXPECTED, fingerprint_version=self.version, **{'gfpia.mdt': pil()})
                self.assertEqual(result, dict(status='ok', slot=self.slot, bytes={k: len(v) for k, v in expected.items()}))
                self.assertEqual({p.name: p.read_bytes() for p in self.dest.iterdir()}, expected)
                self.assertEqual(stat.S_IMODE(self.dest.stat().st_mode), 0o700)
                for path in self.dest.iterdir():
                    self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
                self.source.assert_any_call('persist', disk='/dev/sdf', number=7, size=32 << 20)
                self.source.assert_any_call('modem_' + self.slot, '/dev/sde', optional=True)
                self.assertEqual(self.lp.call_args.args[1], self.slot)
                self.assertEqual([c[4] for c in self.commands if c[0] == 'mount'],
                                 ['ro,noload,nodev,nosuid,noexec', 'ro,nodev,nosuid,noexec',
                                  'ro,noload,nodev,nosuid,noexec', 'ro,noload,nodev,nosuid,noexec'])
                self.assertEqual([c[-1].name for c in self.commands if c[0] == 'umount'],
                                 ['persist', 'vendor', 'odm', 'modem'])

    def test_dual_match_never_publishes(self):
        for layout in ('sections', 'sysv', 'gnu'):
            with self.subTest(layout=layout):
                self.library = library(layout, (b'__asp_MisTouch_bin',))
                self.assertEqual(device.collect_fingerprint(self.dest), dict(status='warning', slot='a', bytes={}))
                self.assertFalse(self.dest.exists())

    def test_warnings_and_cleanup(self):
        for self.version, self.symlink in ((b'123', False), (b'12345', False), (b'1234', True)):
            self.assertEqual(device.collect_fingerprint(self.dest), dict(status='warning', slot=None, bytes={}))
            self.assertEqual(self.commands[-1][0], 'umount')
        self.symlink = False
        self.missing = True
        self.assertEqual(device.collect_fingerprint(self.dest), dict(status='warning', slot='a', bytes={}))
        self.assertEqual(sum(c[0] == 'umount' for c in self.commands), 4)
        self.assertFalse(self.dest.exists())

    def test_target_containment_and_atomic_failure(self):
        self.dest.mkdir()
        (self.dest / 'saved').write_bytes(b'keep')
        alias = self.root / 'link'
        alias.symlink_to(self.dest)
        for dest in (self.dest, alias, alias / 'child', self.dest / '..' / 'escape'):
            self.assertEqual(device.collect_fingerprint(dest)['status'], 'warning')
        self.assertEqual((self.dest / 'saved').read_bytes(), b'keep')
        self.assertFalse((self.root / 'escape').exists())
        self.assertFalse((self.dest / 'child').exists())
        self.assertFalse(list(self.root.glob('.fp-*')))

    def test_failed_worker_cli_is_nonfatal_and_redacted(self):
        with patch.object(device, 'run_worker', side_effect=OSError('PRIVATE')), patch.object(device.os, 'umask'), \
                patch.object(sys, 'argv', ['stock_device.py', 'collect-fingerprint', str(self.dest)]), \
                redirect_stdout(io.StringIO()) as output:
            device.main()
        self.assertEqual(json.loads(output.getvalue()), dict(status='warning', slot=None, bytes={}))
        self.assertFalse(self.dest.exists())

    def test_rename_failure_leaves_no_files(self):
        with patch.object(fp.os, 'rename', side_effect=OSError('PRIVATE')) as rename:
            self.assertEqual(device.collect_fingerprint(self.dest)['status'], 'warning')
        rename.assert_called_once()
        self.assertFalse(self.dest.exists())
        self.assertFalse(list(self.root.glob('.fp-*')))

    def test_packaging(self):
        self.assertIn(REPO / 'tools/installer/fp_extract.py', runpy.run_path(str(REPO / 'tools/installer-build'))['source_files']())


if __name__ == '__main__':
    unittest.main()
