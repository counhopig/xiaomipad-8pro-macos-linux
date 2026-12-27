# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Feed private, synthetic stock and legacy trees through the generator and production loader."""
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest

BASE = Path(__file__).resolve().parents[1]
ROOT = BASE.parents[2]
TOOL = BASE / 'make-piano-sensor-pack.py'


def compile_checker(out):
    binary = out / 'check-pack'
    sensors = BASE / 'Sm8750Sensors'
    fat = ROOT / 'drivers/common/fat'
    subprocess.run([sys.executable, BASE / 'board-header.py', ROOT / 'boards/piano/board.toml',
                    out / 'PianoSensorsBoard.h'], check=True)
    subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-I', out, '-I', sensors, '-I', fat, '-I', ROOT / 'drivers/common/include',
                    BASE / 'tests/check_pack.c', sensors / 'SensorsLoad.c', sensors / 'SensorsPack.c',
                    fat / 'FatVolume.c', '-o', binary], check=True)
    return binary


class SensorPack(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.checker = compile_checker(Path(cls.enterClassContext(tempfile.TemporaryDirectory())))

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.pack = self.root / 'private/out.pack'
        self.vendor = self.root / 'vendor/etc/sensors'
        self.odm = self.root / 'odm/etc/sensors/config'
        self.rom = ['--vendor-dir', self.vendor, '--odm-config', self.odm]
        self.manifest = self.root / 'manifest.json'
        for name in runpy.run_path(str(TOOL))['SOC_ATTRS']:
            self.write(self.root / 'soc0' / name)
        self.write(self.root / 'soc0/serial_number', b'excluded')
        self.write(self.root / 'persist/registry/registry/sub/accel')
        self.write(self.root / 'persist/registry/parsed_file_list.csv')
        rows = []
        for directory, names in (
            (self.vendor, ['sns_reg_config', 'sns_odp_config', 'hals.conf']),
            (self.vendor / 'config', [f'v{i}.json' for i in range(3)]),
            (self.odm, ['json.lst'] + [f'o{i}.json' for i in range(59)]),
        ):
            for name in names:
                target = directory / name
                data = (name + '\n').encode()
                self.write(target, data)
                rows.append(dict(path=target.relative_to(self.root).as_posix(), bytes=len(data),
                                 sha256=hashlib.sha256(data).hexdigest()))
        self.manifest.write_text(json.dumps({'files': rows}))

    def write(self, path, data=b'fixture\n'):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def generate(self, *args, ok=True, out=None):
        command = [sys.executable, '-I', TOOL, '--soc0', self.root / 'soc0', '--persist', self.root / 'persist',
                   '--out', out or self.pack, *args]
        result = subprocess.run(command, capture_output=True)
        self.assertEqual(result.returncode == 0, ok, result.stderr)
        if ok:
            data = self.pack.read_bytes()
            subprocess.run([self.checker], input=data, check=True)
            self.assertNotIn(b'excluded', data)
            self.assertIn(b'/registry/parsed_file_list.csv\0', data)
            return data

    def test_stock_manifest_and_corruption(self):
        data = self.generate(*self.rom, '--manifest', self.manifest)
        self.assertEqual(self.pack.parent.stat().st_mode & 0o777, 0o700)
        self.assertEqual(data.count(b'.json\0'), 62)
        self.assertIn(b'/odm/etc/sensors/config/json.lst\0', data)
        self.assertNotIn(b'/vendor/etc/sensors/config/json.lst', data)
        for index in (0, 8, 16, 24, 32):
            broken = bytearray(data)
            broken[index] ^= 1
            self.assertEqual(subprocess.run([self.checker], input=broken).returncode, 1)
        self.odm.rename(self.vendor / 'odm-sensors-config')
        self.assertEqual(self.generate('--rom-config', self.vendor), data)

    def test_legacy_requires_both_lists(self):
        rom = self.root / 'legacy'
        self.write(rom / 'sns_reg.conf')
        self.write(rom / 'odm-config/json_list')
        self.write(rom / 'config/vendor.json')
        self.generate('--rom-config', rom, ok=False)
        self.write(rom / 'config/json.lst')
        self.assertIn(b'/odm/etc/sensor/config/json_list\0', self.generate('--rom-config', rom))
        (rom / 'odm-config/json_list').unlink()
        self.generate('--rom-config', rom, ok=False)

    def test_failures_leave_previous_output_intact(self):
        old = self.generate(*self.rom)
        self.generate(*self.rom, ok=False, out=ROOT / 'private.pack')
        item = self.odm / 'o0.json'
        for bad in (b'x0.json\n', b'too short'):
            item.write_bytes(bad)
            self.generate(*self.rom, '--manifest', self.manifest, ok=False)
        item.unlink()
        self.generate(*self.rom, '--manifest', self.manifest, ok=False)
        item.symlink_to('o1.json')
        self.generate(*self.rom, ok=False)
        item.unlink()
        self.write(item, bytes(4 << 20))
        self.generate(*self.rom, ok=False)
        item.unlink()
        (self.odm / 'json.lst').unlink()
        self.generate(*self.rom, ok=False)
        self.assertEqual(self.pack.read_bytes(), old)


if __name__ == '__main__':
    unittest.main()
