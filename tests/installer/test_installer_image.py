# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the exact RAM imports outside the source tree and reject additions and payload substitutions."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
BUILD = runpy.run_path(str(REPO / 'tools/installer-build'))
AUDIT = runpy.run_path(str(REPO / 'tools/build-support/prebuilt_audit.py'))


class Image(unittest.TestCase):
    def test_clean_room_import(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'src'
            for p in BUILD['source_files']():
                dest = src / p.relative_to(REPO)
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(p, dest)
            self.assertFalse((src / '.git').exists())
            self.assertFalse((src / 'firmware').exists())
            self.assertTrue((src / 'tools/installer/installer-setup').is_file())
            self.assertTrue((src / 'drivers/soc/sensors/make-piano-sensor-pack.py').is_file())
            script = BUILD['PYTHON_CHECK'].replace('/opt/installer/src', str(src))
            script += """
assert tablet.REPO == setup_server.tablet.REPO
assert len(list(tablet.esp_firmware.members())) == 18
assert len(tablet.owner_inputs.stock.load()['firmware']) == 17
assert tablet.main.menu_config.LAYOUTS['android-macos']
"""
            subprocess.run([sys.executable, '-IB', '-c', script], cwd=tmp, check=True,
                           env={'PATH': os.environ['PATH'], 'HOME': tmp, 'PYTHONDONTWRITEBYTECODE': '1'})

    def test_private_objects_and_anonymous_nested_payloads(self):
        test = AUDIT['_ram_member']
        mode = stat.S_IFREG | 0o644
        for name in ('/etc/shadow', '../escape', 'lib/firmware/x', 'usr/lib/firmware/renamed',
                     'config.ini', 'persist/sensors/panel.json', 'piano-sensors.pack', 'data.ipsw',
                     'private.IMG.bin', 'mipps_keys_local.h', 'kernel.trustcache'):
            self.assertRaises(ValueError, test, name, mode, b'placeholder')
        for content in (b'PMIPKEY1\x01\0\0\0', b'\x1f\x8b\x08', b'070701', b'AEA1', b'PK\x03\x04',
                        b'\xcf\xfa\xed\xfe', b'\xfd7zXZ\x00', b'\x28\xb5\x2f\xfd',
                        b'-----BEGIN PRIVATE KEY-----\n' + b'A' * 42, b'SSCPACK1\x01\0\0\0'):
            self.assertRaises(ValueError, test, 'lib/renamed', mode, content)

    def test_sensor_and_calibration_content_not_just_names(self):
        test = AUDIT['_ram_member']
        mode = stat.S_IFREG | 0o644
        self.assertGreaterEqual(len(AUDIT['_owner_digests']()), 80)
        with patch.dict(test.__globals__, _owner_digests=lambda: {hashlib.sha256(b'fixture').hexdigest()}):
            self.assertRaisesRegex(ValueError, 'sensor payload', test, 'usr/share/file', mode, b'fixture')
        for data in (b'default_mapping_x = {42}', b'[test]\n project_vendor_id=4'):
            self.assertRaisesRegex(ValueError, 'calibration', test, 'data', mode, data)
        path = 'drivers/soc/sensors/Sm8750Sensors.json'
        desc = json.loads((REPO / path).read_text())
        name = 'opt/installer/src/' + path
        entry = {k: desc[k] for k in ('bundle', 'copyright')}
        test(name, mode, json.dumps(entry).encode())
        entry['payload'] = []
        self.assertRaises(ValueError, test, name, mode, json.dumps(entry).encode())
        self.assertRaises(ValueError, test, 'renamed.json', mode, b'{}')

    def test_newc_exact_inventory(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / 'root'
            root.mkdir()
            (root / 'init').write_bytes(b'example')
            (root / 'start').symlink_to('init')
            path = root.parent / 'archive'
            records = AUDIT['ram_inventory'](root)
            BUILD['newc'](root, path)
            raw = path.read_bytes()
            check = AUDIT['audit_newc']
            self.assertEqual(check(raw, records), 2)
            for bad in (raw + b'\0', raw + raw, raw[:-1], raw.replace(b'example', b'altered'),
                        raw.replace(b'init\0', b'../x\0', 1), raw.replace(b'070701', b'070702', 1)):
                self.assertRaises(ValueError, check, bad, records)
            (root / 'unexpected').touch()
            BUILD['newc'](root, path)
            self.assertRaises(ValueError, check, path.read_bytes(), records)

    def test_nested_archives_never_reach_seal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = root / 'unknown'
            opaque = io.BytesIO()
            with tarfile.open(mode='w', fileobj=opaque) as archive:
                entry = tarfile.TarInfo('panel.ini')
                entry.size = 10
                archive.addfile(entry, io.BytesIO(b'fake-panel'))
            self.assertEqual(opaque.getvalue()[257:262], b'ustar')
            for magic in (opaque.getvalue(), *AUDIT['CONTAINERS']):
                with self.subTest(magic=magic[:12]):
                    path.write_bytes(magic + b'untrusted')
                    self.assertRaises(ValueError, AUDIT['ram_inventory'], root)
                    self.assertRaises(ValueError, AUDIT['scan'], 'unknown', path.read_bytes())

    def test_helper_package_uses_repository_import_root(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / 'opt/installer/src'
            (root / 'bin').mkdir()
            package = BUILD['install_self_image']
            package(root)
            link = root / 'bin/installer-self-image'
            self.assertFalse(link.is_symlink())
            helper = src / 'boot/installer/installer-self-image'
            helper.parent.mkdir(parents=True)
            helper.touch(mode=0o755)
            self.assertRaises(ValueError, package, root)
            (src / 'boot/menu').mkdir()
            for name in ('config.py', '__init__.py', 'layouts.py'):
                (src / 'boot/menu' / name).touch()
            package(root)
            target = root / os.readlink(link).lstrip('/')
            self.assertEqual(target, helper)
            self.assertEqual(target.resolve().parents[2], src)
            BUILD['runnable'](root)
            helper.chmod(0o644)
            self.assertRaisesRegex(ValueError, 'not executable', BUILD['runnable'], root)
            link.unlink()
            link.symlink_to('/bin/sh')  # available on the host only
            self.assertRaisesRegex(ValueError, 'not executable', BUILD['runnable'], root)

    def test_cache_exports_match_the_audited_parts(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            parts = {'Image': b'uncompressed', 'initramfs.img': b'ram', 'piano.dtb': b'dtb', 'cmdline': b'args\n'}
            args = (b'sealed', b'v2', 3, parts)
            with contextlib.redirect_stdout(io.StringIO()):
                BUILD['exports'](root, 900, create=True)(*args)
            verify = BUILD['exports'](root, 900)
            verify(*args)
            raw = (root / 'installer-manifest.json').read_bytes()
            manifest = json.loads(raw)
            self.assertEqual(manifest, dict(format=1, board='piano', version=(REPO / 'VERSION').read_text().strip(),
                files={name: dict(size=len(data), sha256=hashlib.sha256(data).hexdigest())
                       for name, data in {'installer.img': args[0], **parts}.items()}))
            self.assertEqual(json.loads((root / 'build.json').read_text())['manifest_sha256'],
                             hashlib.sha256(raw).hexdigest())
            for name in ('build.json', 'installer-manifest.json', *('esp/' + n for n in parts)):
                with self.subTest(name=name):
                    path = root / name
                    original = path.read_bytes()
                    path.write_bytes(original[:-1] + b'!')
                    self.assertRaisesRegex(ValueError, 'differs', verify, *args)
                    path.write_bytes(original)
            verify(*args)

    def test_config_preserves_module_abi(self):
        BUILD['same_config']('CONFIG_MHI_BUS=m\nCONFIG_CC_CAN_LINK=y', 'CONFIG_MHI_BUS=m\n')
        self.assertRaises(ValueError, BUILD['same_config'], 'CONFIG_PREEMPT=y', 'CONFIG_PREEMPT=n')

    def test_boot_image_if_supplied(self):
        if 'INSTALLER_AUDIT_DIR' not in os.environ:
            return
        directory = Path(os.environ['INSTALLER_AUDIT_DIR'])
        inventory = json.loads((directory / 'ram-inventory.json').read_text())
        image = directory / 'installer.img'
        self.assertEqual(AUDIT['audit_installer'](image, inventory, export=BUILD['exports'](directory, 900)),
                         len(inventory))
        for name in ('apfs', 'erofs', 'dm-mod', 'socinfo', 'ath12k', 'ath12k_wifi7', 'qrtr-mhi'):
            self.assertIn(f'lib/modules/{name}.ko', inventory)
        for name in ('installer-net', 'installer-setup', 'installer-ui', 'thp-touch', 'blkstream', 'reboot-bootloader'):
            self.assertIn('bin/' + name, inventory)
        helper = 'opt/installer/src/boot/installer/installer-self-image'
        mode, size, sha = inventory['bin/installer-self-image']
        self.assertTrue(stat.S_ISLNK(mode))
        self.assertEqual((size, sha), (len(helper) + 1, hashlib.sha256(('/' + helper).encode()).hexdigest()))
        for rel in ('boot/installer/installer-self-image', 'boot/menu/__init__.py', 'boot/menu/config.py',
                    'boot/menu/layouts.py'):
            mode, size, sha = inventory['opt/installer/src/' + rel]
            self.assertTrue(stat.S_ISREG(mode))
            self.assertEqual((size, sha), ((REPO / rel).stat().st_size, hashlib.sha256((REPO / rel).read_bytes()).hexdigest()))
        self.assertTrue(inventory[helper][0] & 0o111)
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / 'tampered.img'
            shutil.copyfile(image, bad)
            with bad.open('r+b') as stream:
                stream.seek(-1, os.SEEK_END)
                old = stream.read(1)[0]
                stream.seek(-1, os.SEEK_END)
                stream.write(bytes([old ^ 1]))
            self.assertRaises(ValueError, AUDIT['audit_installer'], bad, inventory)


if __name__ == '__main__':
    unittest.main()
