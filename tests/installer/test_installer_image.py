# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the exact RAM imports outside the source tree and reject additions and payload substitutions."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import runpy
import shlex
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
    rtc_modules = ['nvmem_qcom-spmi-sdam.ko', 'autoload/02-nvmem-reboot-mode.ko', 'rtc-pm8xxx.ko']

    def display_harness(self, root, initial):
        init = (REPO / 'boot/installer/init').read_text()
        setup = init.split('>"$g/UDC"\n', 1)[1].split('# The host installer', 1)[0]
        (root / 'cmdline').write_text('rdinit=/init piano.installer=1')
        setup = (setup.replace('/proc/cmdline', 'cmdline').replace('/bin/installer-setup', './installer-setup').replace('/run/', './')
                 .replace('/sys/class/rtc/rtc0/since_epoch', 'since_epoch')
                 .replace('/sys/class/graphics/fb0/name', 'name').replace('/dev/fb0', 'fb0'))
        # Block the first insmod until PID 1 can serve ACM. Simulate fb0 disappearing during takeover.
        os.mkfifo(root / 'acm')
        for name in ('firmware-tmpfs', 'disk-protected', 'waits', 'installer-setup', 'setsid'):
            (root / name).touch(mode=0o700)
        (root / 'name').write_text(initial + '\n')
        (root / 'since_epoch').write_text('0\n')
        (root / 'fb0').symlink_to('/dev/null')
        return init.split('mount -t proc')[0] + '''
PATH=.:$PATH
CLOCK_FLOOR=1798436078
exec 3<>acm
date() { echo "date $*" >> modules; }
insmod() {
    [ -f modules ] || read -r ready <&3
    echo "$1" >> modules
    [ "$1" != /lib/modules/fsa4480.ko ] || [ "$fault" != mux ]
}
sleep() {
    echo "$1" >> waits
    if [ ! -f since_epoch ]; then
        if [ "$fault" = delayed ] && [ "$i" = 19 ]; then echo 1798436078 >since_epoch; fi
        return
    fi
    if [ "$i" = 49 ] && [ "$fault" != mux ]; then
        rm name fb0
    elif [ "$fault" = early ]; then
        if [ -f name ]; then rm name; else echo "$final" >name; fi
    fi
}
''' + setup + '\n[ -n "$!" ] || exit 1\necho ready >&3\nwait "$!"\n'

    def test_rtc_probe_before_setup(self):
        self.assertEqual([Path(pin['member']).name for pin in LOCK['rtc']],
                         ['nvmem_qcom-spmi-sdam.ko', 'rtc-pm8xxx.ko'])
        self.assertIn('date', BUILD['APPLETS'])
        for value, sync in [('1798436078', True), ('4102444799', True), ('4102444800', False),
                            ('1798436077', False), ('0', False), ('bad', False), ('missing', False), ('delayed', True)]:
            with self.subTest(value=value), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                harness = self.display_harness(root, 'msmdrmfb')
                (root / 'setsid').write_text('#!/bin/sh\necho "$1"\n')
                rtc = root / 'since_epoch'
                wait = value in ('missing', 'delayed')
                if wait:
                    rtc.unlink()
                else:
                    rtc.write_text(value + '\n')
                subprocess.run(['sh', '-c', harness], cwd=root, timeout=5, check=True, env=dict(fault=value))
                expected = ['/lib/modules/' + name for name in self.rtc_modules]
                if sync:
                    expected.append('date -u -s @' + ('1798436078' if wait else value))
                calls = (root / 'modules').read_text().splitlines()
                self.assertEqual(calls[:len(expected) + 1], expected + ['/lib/modules/qcom-vadc-common.ko'])
                self.assertEqual((root / 'waits').read_text().splitlines(), ['0.1'] * (20 if wait else 0))
                self.assertIn('installer-setup', (root / 'installer-setup.log').read_text())

    def test_host_only_skips_setup_before_any_acm_command(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        harness = self.display_harness(root, 'msmdrmfb').replace('/lib/modules/autoload/', 'autoload/')
        (root / 'autoload').mkdir()
        (root / 'autoload/maintenance.ko').touch()
        (root / 'cmdline').write_text('rdinit=/init piano.installer=1 piano.host=1 androidboot.serialno=fixture')
        subprocess.run(['sh', '-c', harness], cwd=root, timeout=5, check=True)
        self.assertFalse((root / 'installer-setup.log').exists())
        self.assertNotIn('qcom-vadc-common', (root / 'modules').read_text())

    def test_recovery_keeps_fastboot_without_setup_log(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        harness = self.display_harness(root, 'msmdrmfb').replace('/lib/modules/autoload/', 'autoload/')
        (root / 'installer-setup').unlink()
        (root / 'autoload').mkdir()
        pair = ['autoload/01-nvmem_qcom-spmi-sdam.ko', 'autoload/02-nvmem-reboot-mode.ko']
        for name in pair:
            (root / name).touch()
        subprocess.run(['sh', '-c', harness], cwd=root, timeout=5, check=True)
        self.assertEqual((root / 'modules').read_text().splitlines(), pair)
        self.assertFalse((root / 'installer-setup.log').exists())
        self.assertEqual((root / 'waits').read_text(), '')

    def test_display_handover_and_private_fallback(self):
        for initial, final, polls in (('msmdrmfb', 'msmdrmfb', 0), ('simpledrmdrmfb', 'msm-kmsdrmfb', 2),
                                      ('simpledrmdrmfb', 'simpledrmdrmfb', 50)):
            with self.subTest(final=final), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                harness = self.display_harness(root, initial)
                (root / 'setsid').write_text('#!/bin/sh\necho "$1 $(cat name)"\necho diagnostic >&2\n')
                subprocess.run(['sh', '-c', harness], cwd=root, timeout=5, check=True,
                               env=dict(final=final, fault='mux' if polls == 50 else 'early'))
                calls = (root / 'modules').read_text().splitlines()
                self.assertEqual(calls[:3], ['/lib/modules/' + name for name in self.rtc_modules])
                modules = [Path(p).stem for p in calls[3:]]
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
        # Use the same sanitized LVGL and ui.o with synthetic Linux input nodes.
        objects = sorted(p for p in (obj / 'o').glob('*.o') if not p.name.endswith('-main.o'))
        subprocess.run([*shlex.split(cc), '-DINSTALLER_UI_DEVICE', '-DLV_CONF_INCLUDE_SIMPLE',
                        '-I', build['UI'], '-I', ui / 'src' / build['LVGL'], '-I', ui / 'src/cjson',
                        fixture.with_name('evdev_host.c'), *objects, '-lm', '-lpthread', '-o', obj / 'evdev'],
                       check=True)
        subprocess.run([obj / 'evdev', ui / build['FONT']], check=True, timeout=10)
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
    def test_clock_floor_uses_commit_time(self):
        for result, floor in [(b'1\n', 1767225600), (b'1798436078\n', 1798436078),
                              (FileNotFoundError(), 1767225600), (subprocess.CalledProcessError(1, 'git'), 1767225600)]:
            with self.subTest(result=result), patch('subprocess.check_output', side_effect=[result]) as git:
                self.assertEqual(BUILD['clock_floor'](), floor)
                self.assertIn('--format=%ct', git.call_args.args[0])

    def test_revision_sources(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        identity = root / 'release-identity.json'
        revision = runpy.run_path(str(REPO / 'tools/project_identity.py'))['revision']
        with patch.dict(revision.__globals__, ROOT=root / 'src'), patch.dict(os.environ), \
                patch('subprocess.check_output', return_value='abcdef012345\n') as git:
            os.environ['PROJECT_REVISION'] = '  '
            for invalid in (None, '{', '[]', '{}', '{"commit":42}', '{"commit":"g123456789ab"}',
                            '{"commit":"0123456789a"}', json.dumps(dict(commit='a' * 41))):
                if invalid is not None:
                    identity.write_text(invalid)
                self.assertEqual(revision(), 'abcdef012345')
            git.side_effect = FileNotFoundError('git')
            identity.write_text(json.dumps(dict(commit='ABCDEF012345' + 'f' * 28)))
            del os.environ['PROJECT_REVISION']
            self.assertEqual(revision(), 'abcdef012345')
            os.environ['PROJECT_REVISION'] = '  override  '
            self.assertEqual(revision(), 'override')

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
            (src.parent / 'release-identity.json').write_text(json.dumps(dict(commit='123456789abc')))
            script = BUILD['PYTHON_CHECK'].replace('/opt/installer/src', str(src))
            script += """
import os
os.environ['PATH'] = ''
assert runpy.run_path(str(tablet.REPO / 'tools/project_identity.py'))['revision']() == '123456789abc'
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

    def test_private_key_in_ordinary_ram_file(self):
        for kind in (b'RSA', b'EC', b'OPENSSH'):
            data = b'prefix -----BEGIN ' + kind + b' PRIVATE KEY-----\n' + b'A' * 24
            with self.subTest(kind=kind), self.assertRaisesRegex(ValueError, 'lib/renamed: private key'):
                AUDIT['_ram_member']('lib/renamed', stat.S_IFREG | 0o644, data)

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

    def test_payload_must_leave_avb_margin(self):
        hook = runpy.run_path(str(REPO / 'tools/boot-hook.py'))
        capacity = hook['load_board_config'](REPO / 'boards/piano/board.toml')['boot_bytes']
        self.assertEqual(capacity, 96 << 20)
        with self.assertRaisesRegex(ValueError, 'insufficient room'):
            hook['seal_boot_image'](range((95 << 20) + 1), capacity, None, None, None)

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
        modules = Path(self.enterContext(tempfile.TemporaryDirectory()))
        board = []
        package = modules / 'opt/installer'
        scripts = {}

        def inspect(name, mode, data):
            record = AUDIT['_ram_member'](name, mode, data)
            if name in ('init', 'opt/installer/src/image/apfs_vm.py'):
                scripts[name] = data.decode()
            if name in ('opt/installer/release-identity.json', 'opt/installer/src/tools/project_identity.py'):
                dest = modules / name
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
            if name == 'etc/installer-board':
                board.append(data.decode())
            if name.startswith('lib/modules/') and name.endswith('.ko'):
                (modules / Path(name).name).write_bytes(data)
            return record

        with patch.dict(AUDIT['audit_newc'].__globals__, _ram_member=inspect):
            self.assertEqual(AUDIT['audit_installer'](image, inventory, export=BUILD['exports'](directory, 900)),
                             len(inventory))
        config, = board
        revision = json.loads((package / 'release-identity.json').read_text())['commit'][:12]
        self.assertRegex(revision, '^[0-9a-f]{12}$')
        self.assertIn(f"PROJECT_REVISION='{revision}'", config.splitlines())
        self.assertIn('umask 077', scripts['init'])
        self.assertIn('export PROJECT_REVISION', scripts['init'].split('. /etc/installer-board')[1])
        self.assertIn('umask 022', scripts['opt/installer/src/image/apfs_vm.py'].split('def volume_job(')[1])
        code = "import runpy; print(runpy.run_path('src/tools/project_identity.py')['revision']())"
        self.assertEqual(subprocess.check_output([sys.executable, '-IB', '-c', code], cwd=package, text=True,
                                                 env={'PATH': '', 'PYTHONDONTWRITEBYTECODE': '1'}).strip(), revision)
        self.assertIn(f"CLOCK_FLOOR={BUILD['clock_floor']()}", config.splitlines())
        self.assertEqual(len(list(modules.glob('*.ko'))), 27)
        self.assertEqual(inventory['lib/modules/autoload/01-nvmem_qcom-spmi-sdam.ko'][2], LOCK['rtc'][0]['sha256'])
        for pin in LOCK['rtc'] + LOCK['display'] + LOCK['wifi']:
            self.assertEqual(inventory['lib/modules/' + Path(pin['member']).name][2], pin['sha256'])
        # Recheck the sealed bytes when the build container's cross-binutils are on PATH.
        if all(shutil.which('aarch64-linux-gnu-' + tool) for tool in ('readelf', 'nm')):
            kernel = (directory / 'esp/Image').read_bytes()
            with contextlib.redirect_stdout(io.StringIO()):
                for module in sorted(modules.glob('*.ko')):
                    BUILD['verify_module'](kernel, module, '7.4.0-rc2-piano113')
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
