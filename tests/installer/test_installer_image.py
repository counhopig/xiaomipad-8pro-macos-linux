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
import tomllib
import unittest
from unittest.mock import Mock, patch

REPO = Path(__file__).resolve().parents[2]
BUILD = runpy.run_path(str(REPO / 'tools/installer-build'))
AUDIT = runpy.run_path(str(REPO / 'tools/build-support/prebuilt_audit.py'))
LOCK = tomllib.loads((REPO / 'pins/installer.lock.toml').read_text())


class Hardware(unittest.TestCase):
    def display_harness(self, root, initial):
        init = (REPO / 'boot/installer/init').read_text()
        setup = init[init.index('if [ -x /bin/installer-setup ]'):init.index('# The host installer')]
        setup = (setup.replace('/bin/installer-setup', './installer-setup').replace('/run/', './')
                 .replace('/sys/class/graphics/fb0/name', 'name').replace('/dev/fb0', 'fb0'))
        # Block the first insmod until PID 1 can serve ACM. Simulate fb0 disappearing during takeover.
        os.mkfifo(root / 'acm')
        for name in ('firmware-tmpfs', 'disk-protected', 'waits', 'installer-setup', 'setsid'):
            (root / name).touch(mode=0o700)
        (root / 'name').write_text(initial + '\n')
        (root / 'fb0').symlink_to('/dev/null')
        return init.split('mount -t proc')[0] + '''
PATH=.:$PATH
exec 3<>acm
insmod() {
    [ -f modules ] || read -r ready <&3
    echo "$1" >> modules
    [ "$1" != /lib/modules/fsa4480.ko ] || [ "$fault" != mux ]
}
sleep() {
    echo "$1" >> waits
    if [ "$i" = 49 ] && [ "$fault" != mux ]; then
        rm name fb0
    elif [ "$fault" = early ]; then
        if [ -f name ]; then rm name; else echo "$final" >name; fi
    fi
}
''' + setup + '\n[ -n "$!" ] || exit 1\necho ready >&3\nwait "$!"\n'

    def test_display_handover_and_private_fallback(self):
        for initial, final, polls in (('msmdrmfb', 'msmdrmfb', 0), ('simpledrmdrmfb', 'msm-kmsdrmfb', 2),
                                      ('simpledrmdrmfb', 'simpledrmdrmfb', 50)):
            with self.subTest(final=final), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                harness = self.display_harness(root, initial)
                (root / 'setsid').write_text('#!/bin/sh\necho "$1 $(cat name)"\necho diagnostic >&2\n')
                subprocess.run(['sh', '-c', harness], cwd=root, timeout=5, check=True,
                               env=dict(final=final, fault='mux' if polls == 50 else 'early'))
                modules = [Path(p).stem for p in (root / 'modules').read_text().splitlines()]
                self.assertEqual(modules, ['qcom-vadc-common', 'qcom-spmi-adc5-gen3', 'qrtr', 'qmi_helpers',
                                           'qcom_pdr_msg', 'pdr_interface', 'aux-hpd-bridge', 'fsa4480',
                                           'pmic_glink', 'pmic_glink_altmode'])
                display = {Path(p['member']).stem for p in LOCK['display']}
                self.assertEqual(set(modules), display | {'qrtr', 'qmi_helpers'})
                self.assertEqual((root / 'waits').read_text().splitlines(), ['0.1'] * polls)
                log = root / 'installer-setup.log'
                self.assertEqual(stat.S_IMODE(log.stat().st_mode), 0o600)
                self.assertIn(f'installer-setup {final}\ndiagnostic\n', log.read_text())

    @unittest.skipUnless('INSTALLER_AUDIT_DIR' in os.environ, 'needs the built installer UI sources')
    def test_ui_during_final_display_poll(self):
        # Reuse the image build's pinned LVGL sources, including its second open, ioctls and mmap.
        ui = Path(os.environ['INSTALLER_AUDIT_DIR']).resolve() / 'ui'
        build = runpy.run_path(str(REPO / 'boot/installer/ui/build'))
        tmp = Path(self.enterContext(tempfile.TemporaryDirectory()))
        (tmp / 'src').symlink_to(ui / 'src')
        obj = tmp / 'obj'
        fixture = Path(__file__).resolve().with_name('fbdev_host.c')
        cc = os.environ.get('CC', 'cc') + ' -fsanitize=address,undefined -fno-sanitize-recover=all'
        wraps = '-Wl,--wrap=open,--wrap=ioctl,--wrap=mmap,--wrap=usleep'
        build['ninja'](obj, tmp / 'src', build['UI'], cc, '-DINSTALLER_UI_DEVICE', f'{fixture} {wraps} -lm -lpthread')
        subprocess.run(['ninja', '-C', obj, '-j8', '--quiet'], check=True)
        for fault, tick in (('swap', 3), ('ioctl', 4), ('reopen', 4), ('mmap', 4), ('denied', 3), ('missing', 50)):
            with self.subTest(fault=fault):
                root = tmp / fault
                root.mkdir()
                harness = self.display_harness(root, 'simpledrmdrmfb')
                # Run the real one-shot launcher. Stub out tablet operations and give the UI EOF after init.
                (root / 'setsid').write_text(f'''#!{sys.executable}
import sys
from unittest.mock import Mock
sys.path.insert(0, {str(REPO / 'tools/installer')!r})
import setup_server
print(sys.argv[1], file=sys.stderr)
setup_server.Server = Mock(return_value=Mock(worker=None, touch=None))
setup_server.UI = './ui'
setup_server.main()
''')
                (root / 'ui').write_text(f'#!/bin/sh\necho ui-start >&2\nexec "{obj}/installer-ui" </dev/null\n')
                (root / 'ui').chmod(0o700)
                run = subprocess.run(['sh', '-c', harness], cwd=root, timeout=10,
                                     env=dict(fault=fault, INSTALLER_UI_FONT=str(ui / 'NotoSansCJKsc-Regular.otf')))
                log = (root / 'installer-setup.log').read_text()
                self.assertEqual((root / 'waits').read_text().splitlines(), ['0.1'] * 50)
                self.assertIn('fb0=unavailable after 50 polls', log)
                self.assertEqual(log.splitlines().count('installer-setup'), 1, log)
                self.assertEqual(log.splitlines().count('ui-start'), 1, log)
                failed = fault in ('denied', 'missing')
                self.assertEqual(run.returncode, int(failed), log)
                self.assertIn(f'fb0 open {tick}\n', log)
                self.assertNotIn(f'fb0 open {tick + 1}\n', log)
                if failed:
                    self.assertIn('no compatible framebuffer, use USB recovery', log)
                else:
                    self.assertIn(f'fb0 mapped {tick}\n', log)

    def test_radio_modules_after_display(self):
        start = runpy.run_path(str(REPO / 'boot/installer/installer-net'))['start']
        quiet = Mock()
        with patch.dict(sys.modules, owner_inputs=Mock()), patch.dict(
                start.__globals__, quiet=quiet, interface=Mock(), ensure_address=Mock()), \
                patch.object(Path, 'exists', lambda p: p.name in ('qrtr', 'qmi_helpers')):
            start()
        loaded = [Path(call.args[0][1]).stem for call in quiet.call_args_list]
        self.assertEqual(loaded[:2], ['phy-qcom-qmp-pcie', 'pci-pwrctrl-pwrseq'])
        self.assertEqual(loaded, [Path(p['member']).stem for p in LOCK['wifi']
                                  if Path(p['member']).stem not in ('qrtr', 'qmi_helpers')])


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
        for pin in LOCK['display'] + LOCK['wifi']:
            self.assertEqual(inventory['lib/modules/' + Path(pin['member']).name][2], pin['sha256'])
        cmdline = (directory / 'esp/cmdline').read_text().split()
        for flag in ('clk_ignore_unused', 'pd_ignore_unused', 'regulator_ignore_unused'):
            self.assertEqual(cmdline.count(flag), 1)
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
