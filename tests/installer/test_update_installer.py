# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host EFI publication through simulated Fastboot and ACM, using the real release verifier."""
import contextlib
import io
import json
import lzma
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/installer'))
import main
import tablet
from test_install import HOOK, FakeFastboot, FakeSerial, SERIAL, original_table, sealed_boot, stock_table
from test_self_image import MAIN, generate_unixnu_toml, installer_directory, release, sha


class HostInstaller(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        self.enterContext(contextlib.redirect_stderr(io.StringIO()))
        self.image = self.root / 'installer.img'
        self.manifest = self.root / 'installer-manifest.json'
        init = (main.REPO / 'boot/installer/init').read_bytes()
        payload, doc, _ = release('2.2.1', compressed=True, initrd=lzma.compress(init))
        HOOK['seal_boot_image'](payload, 2 * main.MIB, None, main.AVBTOOL, self.image)
        image = self.image.read_bytes()
        doc['files']['installer.img'] = dict(size=len(image), sha256=sha(image))
        raw = json.dumps(doc).encode()
        self.manifest.write_bytes(raw)
        self.pin = sha(raw)
        self.argv = ['update-installer', '--serial', SERIAL, '--installer-image', str(self.image),
                     '--installer-manifest', str(self.manifest)]
        assets = [dict(name=name, browser_download_url=f'{tablet.ASSETS}/v2.2.1/{name}', digest='sha256:' + sha(data))
                  for name, data in [('PREBUILT-SHA256SUMS', b''), ('installer.img', image),
                                     ('installer-manifest.json', raw)]]
        entry = json.dumps(dict(tag_name='v2.2.1', assets=assets)).encode()
        self.enterContext(patch.object(tablet, 'release_bytes', return_value=entry))
        self.serial = FakeSerial(original_table(), sealed_boot(b'android'))
        self.menu = generate_unixnu_toml(('macos', 'android', 'linux'), default='android')
        self.serial.files['/run/esp/' + main.MENU] = self.menu.encode()
        self.fb = FakeFastboot(self.serial)
        self.enterContext(patch.object(main, 'Fastboot', return_value=self.fb))
        self.enterContext(patch.object(main, 'Serial', return_value=self.serial))
        self.enterContext(patch.object(main, 'preflight'))
        boot = self.fb.run

        def check_boot(*args):
            if args[0] == 'boot':
                data = Path(args[1]).read_bytes()
                self.assertTrue(HOOK['parse_avb_footer'](data))
                info = HOOK['read_v2_boot'](data)
                original = HOOK['read_v2_boot'](image)
                self.assertEqual(info.pop('cmdline'), original.pop('cmdline') + b' piano.host=1')
                self.assertEqual(info, original)
            return boot(*args)

        self.fb.run = check_boot
        self.free = 742 * 256
        run = self.serial.run

        def command(cmd, **kwargs):
            result = run(cmd, **kwargs)
            if cmd.startswith('stat -f '):
                return f'{self.free} 4096'
            if cmd.startswith(str(tablet.SELF_IMAGE)):
                pending = self.serial.files['/run/esp/' + tablet.PENDING]
                self.assertEqual(json.loads(pending), dict(serial=SERIAL, pin=self.pin, version='2.2.1'))
                self.assertEqual(cmd.split()[2:], ['--from', '/run/installer.img', '--manifest',
                                                   '/run/installer-manifest.json', '--manifest-sha256', self.pin])
                for path in ['/run/installer.img', '/run/installer-manifest.json', '/run/esp/' + main.MENU]:
                    target = self.root / path[1:]
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(self.serial.files[path])
                with patch('os.sync'):
                    MAIN(cmd.replace('/run/', str(self.root) + '/run/').split()[1:])
            return result

        self.serial.run = command

    def test_preview_and_execute(self):
        before = self.serial.files.copy()
        main.cli(self.argv)
        self.assertEqual(self.serial.files, before)
        self.assertNotRegex(str(self.serial.commands), r'UPLOAD|setrw| -o rw|--from')
        self.assertEqual(self.serial.commands[-1], 'reboot-bootloader')
        main.cli(self.argv + ['--execute'])
        directory = 'EFI/installer/2.2.1-' + self.pin
        menu = (self.root / 'run/esp' / main.MENU).read_text()
        self.assertEqual(installer_directory(menu), directory)
        self.assertEqual(menu, main.menu_config.set_installer(self.menu, directory))
        self.assertEqual((self.root / 'run/esp' / directory / '.installer-manifest.json').read_bytes(),
                         self.manifest.read_bytes())
        self.assertTrue(self.serial.read_only)
        self.assertNotRegex(str(self.serial.commands), r'boot_a|super|sgdisk|disk.img|collect-|stock-probe|--confirm')
        self.assertTrue(all(c[0] in ('getvar', 'boot') for c in self.fb.commands))

    def refuse(self, reason):
        with self.assertRaisesRegex(ValueError, reason):
            main.cli(self.argv + ['--execute'])
        self.assertNotRegex(str(self.serial.commands), r'UPLOAD|setrw| -o rw|--from')

    def test_corrupt_upload_stops_before_pending(self):
        upload = self.serial.upload

        def corrupt(local, remote):
            upload(local, remote)
            if remote.endswith('.json'):
                self.serial.files[remote] += b' '

        self.serial.upload = corrupt
        with self.assertRaisesRegex(ValueError, 'transfer mismatch'):
            main.cli(self.argv + ['--execute'])
        self.assertNotIn('/run/esp/' + tablet.PENDING, self.serial.files)
        self.assertNotRegex(str(self.serial.commands), r'setrw| -o rw|--from')

    def test_missing_menu_returns_to_fastboot(self):
        run = self.serial.run

        def missing(command, **kwargs):
            if command == 'sha256sum /run/esp/' + main.MENU:
                raise RuntimeError('No such file')
            return run(command, **kwargs)

        self.serial.run = missing
        with self.assertRaisesRegex(RuntimeError, 'No such file'):
            main.cli(self.argv)
        self.assertEqual(self.serial.commands[-2:], ['umount /run/esp', 'reboot-bootloader'])

    def test_gates(self):
        for path in (tablet.STATE, main.UPDATE_TXN):
            self.serial.files['/run/esp/' + path] = b'{}'
            self.refuse('Interrupted')
            del self.serial.files['/run/esp/' + path]
        self.free = 127 * 256
        self.refuse('Insufficient')
        self.serial.table = stock_table()
        self.refuse('installed macOS')
        self.argv[2] = 'OTHER'
        self.refuse('different tablet')
        self.fb.slot_vars = {'slot-unbootable:a': 'yes'}
        self.refuse('unbootable')

    def test_legacy_ram_startup_refused_before_fastboot(self):
        with patch('lzma.LZMADecompressor') as decoder:
            decoder.return_value.decompress.return_value = b'#!/bin/sh\nexec setsid installer-setup'
            self.refuse('host-only startup')
        self.assertEqual(self.fb.commands, [])

    def test_refuse_before_fastboot(self):
        for args in (self.argv[:-2], self.argv + ['--erase-android']):
            self.assertRaises(SystemExit, main.cli, args)
        raw = self.manifest.read_bytes()
        self.manifest.write_bytes(raw + b' ')
        self.refuse('manifest digest')
        self.manifest.write_bytes(raw)
        self.image.write_bytes(b'wrong')
        self.refuse('mismatch')
        self.manifest.unlink()
        self.assertRaises(FileNotFoundError, main.cli, self.argv)
        self.assertEqual(self.fb.commands, [])


if __name__ == '__main__':
    unittest.main()
