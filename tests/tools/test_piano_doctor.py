# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Unit tests for tools/piano-doctor.py (offline, deterministic, no device/Docker)."""
import hashlib
import importlib.util
import json
from pathlib import Path
import runpy
import shlex
import subprocess
import tempfile
import tomllib
import unittest
from unittest.mock import patch
import zipfile

REPO = Path(__file__).resolve().parents[2]
DOCTOR_PATH = REPO / 'tools/piano-doctor.py'
SPEC = importlib.util.spec_from_file_location('piano_doctor', DOCTOR_PATH)
DOCTOR = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(DOCTOR)


def _proc(stdout='', stderr='', returncode=0):
    return subprocess.CompletedProcess(args=[], returncode=returncode, stdout=stdout, stderr=stderr)


def _fake_which_all(name):
    return f'/usr/bin/{name}'


def _healthy_run_cmd(cmd, timeout=10):
    if cmd[0].endswith('tar') and '--version' in cmd:
        return _proc('tar (GNU tar) 1.35\n')
    if cmd[0] == 'file':
        return _proc('/usr/bin/busybox: ELF 64-bit LSB executable, statically linked\n')
    if cmd[0].endswith('docker') and 'info' in cmd:
        return _proc('/var/lib/docker\n')
    if cmd[0].endswith('fastboot') and cmd[1:] == ['devices']:
        return _proc('')
    if cmd[0].endswith('adb') and cmd[1:] == ['devices']:
        return _proc('List of devices attached\n')
    if cmd[0] == 'git' and 'rev-parse' in cmd:
        return _proc('6b91b9ad17ca5ea1fb3cc67302115b9d28fcef93\n')
    if cmd[0] == 'git' and 'status' in cmd:
        return _proc('')
    return _proc('')


class PianoDoctorTest(unittest.TestCase):
    def test_native_linux_healthy_no_device(self):
        report, serials = DOCTOR.run_doctor(
            no_device=True,
            run_cmd=_healthy_run_cmd,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0-generic',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/nvme0n1p1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 7),
            cpu_count=16,
        )
        self.assertEqual(serials, [])
        self.assertEqual(report['schema_version'], 1)
        self.assertEqual(report['profile'], 'feat/turnipmetal')
        self.assertEqual(report['overall_status'], 'ok')
        self.assertFalse(report['detected']['is_wsl2'])
        self.assertNotIn('main-stable', json.dumps(report).lower())

    def test_wsl2_no_device_emits_usbipd_guidance(self):
        report, _ = DOCTOR.run_doctor(
            no_device=False,
            run_cmd=_healthy_run_cmd,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/home/user')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 5.15.153.1-microsoft-standard-WSL2',
            meminfo='MemTotal:       16384000 kB\n',
            mounts_text='/dev/sdd / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertTrue(report['detected']['is_wsl2'])
        self.assertEqual(report['overall_status'], 'warn')
        codes = {c['code'] for c in report['checks']}
        self.assertIn('WARN-WSL-USB', codes)
        usb_chk = next(c for c in report['checks'] if c['code'] == 'WARN-WSL-USB')
        self.assertIn('usbipd', usb_chk['action'])

    def test_missing_docker_and_low_disk_and_tmpfs_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / 'out'
            out_dir.mkdir()
            report, _ = DOCTOR.run_doctor(
                output_dir=out_dir,
                no_device=True,
                run_cmd=_healthy_run_cmd,
                which=lambda n: None if n in ('docker', 'fastboot') else f'/usr/bin/{n}',
                library_exists=lambda _n: True,
                free_gib=lambda _p: (20.0, out_dir),
                kvm_accessible=lambda: True,
                proc_version='Linux version 6.12.0',
                meminfo='MemTotal:       32768000 kB\n',
                mounts_text='tmpfs /tmp tmpfs rw 0 0\n',
                sys_platform='linux',
                machine='x86_64',
                py_version=(3, 12, 5),
                cpu_count=8,
            )
        self.assertEqual(report['overall_status'], 'fail')
        codes = {c['code'] for c in report['checks']}
        self.assertIn('ERR-HOST-DOCKER', codes)
        self.assertIn('ERR-DISK-SPACE', codes)
        self.assertIn('WARN-OUTPUT-TMPFS', codes)
        self.assertIn('WARN-HOST-USBTOOLS', codes)

    def test_inputs_check_never_opens_secret_header(self):
        with tempfile.TemporaryDirectory() as tmp:
            inputs = Path(tmp) / 'inputs'
            for rel, _ in DOCTOR._load_apple_inputs():
                p = inputs / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b'x')
            for rel, _ in DOCTOR.REQUIRED_FIRMWARE:
                p = inputs / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b'fw')
            secret = inputs / 'mipps_keys_local.h'
            secret.write_text('static const char SECRET[] = "DO_NOT_READ";\n', encoding='utf-8')

            real_open = Path.open

            def guarded_open(self_path, *args, **kwargs):
                if 'mipps_keys_local' in self_path.name:
                    raise AssertionError('piano-doctor must never open mipps_keys_local.h')
                return real_open(self_path, *args, **kwargs)

            with patch.object(Path, 'open', guarded_open):
                report, _ = DOCTOR.run_doctor(
                    inputs_dir=inputs,
                    no_device=True,
                    run_cmd=_healthy_run_cmd,
                    which=_fake_which_all,
                    library_exists=lambda _n: True,
                    free_gib=lambda _p: (120.0, Path('/data')),
                    kvm_accessible=lambda: True,
                    proc_version='Linux version 6.12.0',
                    meminfo='MemTotal:       32768000 kB\n',
                    mounts_text='/dev/sda1 / ext4 rw 0 0\n',
                    sys_platform='linux',
                    machine='x86_64',
                    py_version=(3, 12, 5),
                    cpu_count=8,
                )
        codes = {c['code'] for c in report['checks']}
        self.assertIn('OK-INPUT-APPLE', codes)
        self.assertIn('OK-INPUT-FIRMWARE', codes)
        self.assertIn('WARN-INPUT-FIRMWARE', codes)
        self.assertNotIn('DO_NOT_READ', json.dumps(report))

    def test_every_gpu_and_wifi_file_is_required_for_a_fresh_build(self):
        gpu = runpy.run_path(str(REPO / 'tools/stock-inputs.py'))['firmware_specs']()
        wifi = tomllib.loads((REPO / 'boards/piano/board.toml').read_text())['wifi']['firmware']
        files = [Path('Adreno830') / name for name in gpu]
        files.extend(Path('WCN7860') / entry['name'] for entry in wifi)
        with tempfile.TemporaryDirectory() as tmp, patch.object(DOCTOR, 'REPO', Path(tmp) / 'repo'):
            inputs = Path(tmp) / 'inputs'
            for name in [*files, Path('Sm8750Video/vpu35_4v.mbn')]:
                path = inputs / 'piano-firmware' / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'firmware')
            for name in files:
                with self.subTest(name=name):
                    path = inputs / 'piano-firmware' / name
                    path.unlink()
                    checks = []
                    DOCTOR._check_inputs(checks, inputs)
                    path.write_bytes(b'firmware')
                    required = next(c for c in checks if c['id'] == 'inputs.firmware_required')
                    self.assertEqual(required['status'], 'fail')
                    self.assertEqual(required['code'], 'ERR-INPUT-FIRMWARE')
                    self.assertIn(str(name), required['summary'])

            vendor = DOCTOR.REPO / 'firmware/vendor/piano' / files[0]
            vendor.parent.mkdir(parents=True)
            vendor.touch()
            checks = []
            DOCTOR._check_inputs(checks, inputs)
            self.assertIn('ERR-INPUT-FIRMWARE', {c['code'] for c in checks})
            vendor.write_bytes(b'firmware')
            (inputs / 'piano-firmware' / files[0]).unlink()
            checks = []
            DOCTOR._check_inputs(checks, inputs)
            self.assertIn('OK-INPUT-FIRMWARE', {c['code'] for c in checks})

    def test_inputs_missing_required_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(DOCTOR, 'REPO', Path(tmp) / 'repo'):
            inputs = Path(tmp) / 'empty-inputs'
            inputs.mkdir()
            report, _ = DOCTOR.run_doctor(
                inputs_dir=inputs,
                no_device=True,
                run_cmd=_healthy_run_cmd,
                which=_fake_which_all,
                library_exists=lambda _n: True,
                free_gib=lambda _p: (120.0, Path('/data')),
                kvm_accessible=lambda: True,
                proc_version='Linux version 6.12.0',
                meminfo='MemTotal:       32768000 kB\n',
                mounts_text='/dev/sda1 / ext4 rw 0 0\n',
                sys_platform='linux',
                machine='x86_64',
                py_version=(3, 12, 5),
                cpu_count=8,
            )
        self.assertEqual(report['overall_status'], 'fail')
        codes = {c['code'] for c in report['checks']}
        self.assertIn('ERR-INPUT-APPLE', codes)
        self.assertIn('ERR-INPUT-FIRMWARE', codes)

    def _fb_runner(self, vars_map, serial='TESTSER99'):
        def run(cmd, timeout=10):
            if cmd[0].endswith('fastboot') and cmd[1:] == ['devices']:
                return _proc(f'{serial}\tfastboot\n')
            if cmd[0].endswith('fastboot') and len(cmd) == 5 and cmd[3] == 'getvar':
                key = cmd[4]
                return _proc(stderr=f'{key}: {vars_map.get(key, "")}\nFinished.\n')
            return _healthy_run_cmd(cmd, timeout=timeout)
        return run

    def test_device_wrong_model_fails_closed(self):
        runner = self._fb_runner({'product': 'sheng', 'unlocked': 'yes', 'current-slot': 'a'})
        report, _ = DOCTOR.run_doctor(
            run_cmd=runner,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(report['overall_status'], 'fail')
        self.assertIn('ERR-DEV-MODEL', {c['code'] for c in report['checks']})

    def test_device_locked_bootloader_fails_closed(self):
        runner = self._fb_runner({
            'product': 'piano',
            'unlocked': 'no',
            'is-userspace': 'no',
            'current-slot': 'a',
            'slot-successful:a': 'yes',
            'slot-unbootable:a': 'no',
            'slot-retry-count:a': '7',
            'partition-size:userdata': '0x73517fb000',
        })
        report, _ = DOCTOR.run_doctor(
            run_cmd=runner,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(report['overall_status'], 'fail')
        self.assertIn('ERR-DEV-LOCKED', {c['code'] for c in report['checks']})

    def _fastboot_storage_report(self, userdata):
        runner = self._fb_runner({
            'product': 'piano',
            'unlocked': 'yes',
            'is-userspace': 'no',
            'current-slot': 'a',
            'slot-successful:a': 'yes',
            'slot-unbootable:a': 'no',
            'slot-retry-count:a': '7',
            'partition-size:userdata': userdata,
        })
        report, _ = DOCTOR.run_doctor(
            run_cmd=runner,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(report['detected']['slot'], 'a')
        return report

    def test_fastboot_stock_userdata(self):
        # Exact byte lengths from the first userdata LBA through the last usable LBA.
        for length, sku, sectors in (('0x36893fb000', 256, 60817408), ('0x73517fb000', 512, 124552192)):
            with self.subTest(length=length):
                report = self._fastboot_storage_report(length)
                self.assertEqual(report['overall_status'], 'ok')
                self.assertEqual(report['detected']['disk_gib'], sku)
                self.assertEqual(report['detected']['disk_sectors'], sectors)
                self.assertIn(f'--disk-gib {sku}', report['next_command'])
                self.assertTrue(report['next_command'].startswith('python3 tools/build bundle '))
                self.assertNotIn('metal-v2', report['next_command'].lower())

    def test_fastboot_nonstock_userdata_requires_ram_inspection(self):
        # A 512 GB tablet with 192 GiB of Android userdata reports 0x3000000000.
        for length in ('0x3000000000', hex(16 << 30), hex(218 << 30), hex(460 << 30),
                       hex(0x36893fb000 - 4096), hex(0x36893fb000 + 4096), hex(0x73517fb000 - 4096)):
            with self.subTest(length=length):
                report = self._fastboot_storage_report(length)
                self.assertEqual(report['overall_status'], 'warn')
                self.assertIsNone(report['detected']['disk_gib'])
                self.assertIsNone(report['detected']['disk_sectors'])
                codes = {c['code'] for c in report['checks']}
                self.assertIn('WARN-DEV-STORAGE', codes)
                self.assertNotIn('OK-DEV-STORAGE', codes)
                command = report['next_command']
                self.assertIn('tools/installer-build', command)
                self.assertIn('tools/install inspect', command)
                self.assertIn('--installer-image', command)
                self.assertNotIn('--disk-gib', command)
                self.assertNotIn('--bundle', command)
                self.assertNotIn('--execute', command)
                self.assertNotIn('TESTSER99', command)

    def test_work_dir_backup_verification(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp) / 'work'
            bdir = work / 'backup'
            adir = bdir / 'android'
            adir.mkdir(parents=True)
            gpt = bdir / 'gpt.bin'
            gpt.write_bytes(b'GPTDATA')
            meta = {
                'gpt_sha256': hashlib.sha256(b'GPTDATA').hexdigest(),
                'android': {},
            }
            for part in ('boot_a', 'init_boot_a', 'vendor_boot_a'):
                data = f'img-{part}'.encode()
                (adir / f'{part}.img').write_bytes(data)
                meta['android'][part] = {'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}
            (bdir / 'backup.json').write_text(json.dumps(meta), encoding='utf-8')

            report, _ = DOCTOR.run_doctor(
                work_dir=work,
                no_device=True,
                run_cmd=_healthy_run_cmd,
                which=_fake_which_all,
                library_exists=lambda _n: True,
                free_gib=lambda _p: (120.0, Path('/data')),
                kvm_accessible=lambda: True,
                proc_version='Linux version 6.12.0',
                meminfo='MemTotal:       32768000 kB\n',
                mounts_text='/dev/sda1 / ext4 rw 0 0\n',
                sys_platform='linux',
                machine='x86_64',
                py_version=(3, 12, 5),
                cpu_count=8,
            )
            self.assertEqual(report['overall_status'], 'ok')
            self.assertIn('OK-BACKUP-VERIFIED', {c['code'] for c in report['checks']})

    def test_collect_logs_excludes_secrets_and_redacts_content(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp) / 'work'
            work.mkdir()
            (work / 'mipps_keys_local.h').write_text('secret-mipps-data', encoding='utf-8')
            (work / 'private.key').write_text('secret-key-data', encoding='utf-8')
            (work / 'token.txt').write_text('secret-token-data', encoding='utf-8')
            (work / '.env').write_text('API_SECRET=12345', encoding='utf-8')
            (work / 'server.pem').write_text('pem-data', encoding='utf-8')
            (work / 'install.log').write_text(
                'line ok\n'
                'androidboot.serialno=ABC12345\n'
                '-----BEGIN RSA PRIVATE KEY-----\n'
                'MIIBOgIBAAJBALeak\n'
                '-----END RSA PRIVATE KEY-----\n'
                'token=supersecretvalue123\n'
                'aws=AKIAIOSFODNN7EXAMPLE\n',
                encoding='utf-8',
            )
            (work / 'keyboard.log').write_text('keyboard ok\n', encoding='utf-8')
            out_zip = Path(tmp) / 'bundle.zip'
            report = {'schema_version': 1, 'profile': 'feat/turnipmetal', 'overall_status': 'ok', 'detected': {}, 'checks': [], 'next_command': 'none'}
            DOCTOR.collect_logs(
                out_zip,
                report,
                work_dir=work,
                extra_secrets=('ABC12345',),
                run_cmd=_healthy_run_cmd,
            )
            with zipfile.ZipFile(out_zip) as zf:
                names = set(zf.namelist())
                self.assertIn('doctor.json', names)
                self.assertIn('repo-meta.txt', names)
                self.assertIn('work-logs/install.log', names)
                self.assertIn('work-logs/keyboard.log', names)
                for bad in ('mipps_keys_local.h', 'private.key', 'token.txt', '.env', 'server.pem'):
                    self.assertFalse(any(bad in n for n in names), f'Secret file leaked: {bad}')
                log_text = zf.read('work-logs/install.log').decode('utf-8')
                self.assertNotIn('ABC12345', log_text)
                self.assertNotIn('MIIBOgIBAAJBALeak', log_text)
                self.assertNotIn('supersecretvalue123', log_text)
                self.assertNotIn('AKIAIOSFODNN7EXAMPLE', log_text)
                self.assertIn('[REDACTED PRIVATE KEY BLOCK]', log_text)
                self.assertIn('[REDACTED-AWS-KEY]', log_text)

    def test_device_fastbootd_and_multiple_and_adb_sku(self):
        fastbootd_runner = self._fb_runner({
            'product': 'piano',
            'unlocked': 'yes',
            'is-userspace': 'yes',
            'current-slot': 'a',
            'slot-successful:a': 'yes',
            'slot-unbootable:a': 'no',
            'slot-retry-count:a': '7',
        })
        report, _ = DOCTOR.run_doctor(
            run_cmd=fastbootd_runner,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertIn('ERR-DEV-FASTBOOTD', {c['code'] for c in report['checks']})

        def multi_runner(cmd, timeout=10):
            if cmd[0].endswith('fastboot') and cmd[1:] == ['devices']:
                return _proc('SER1\tfastboot\nSER2\tfastboot\n')
            return _healthy_run_cmd(cmd, timeout=timeout)

        multi_report, _ = DOCTOR.run_doctor(
            run_cmd=multi_runner,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertIn('ERR-DEV-MULTIPLE', {c['code'] for c in multi_report['checks']})

        def adb_runner(cmd, timeout=10):
            if cmd[0].endswith('adb') and cmd[1:] == ['devices']:
                return _proc('List of devices attached\nADBSER1\tdevice\n')
            if cmd[0].endswith('adb') and 'getprop' in cmd:
                prop = cmd[-1]
                return _proc({
                    'ro.product.device': 'piano\n',
                    'ro.boot.slot_suffix': '_a\n',
                    'sys.boot_completed': '1\n',
                    'ro.build.version.incremental': 'OS4.0.6.0.XPYCNXM\n',
                }.get(prop, '\n'))
            if cmd[0].endswith('adb') and 'blockdev' in cmd:
                return _proc(f'{sectors * 4096}\n')
            return _healthy_run_cmd(cmd, timeout=timeout)

        for sku, sectors in ((256, 60817408), (512, 124552192)):
            with self.subTest(adb_sku=sku):
                adb_report, _ = DOCTOR.run_doctor(
                    run_cmd=adb_runner,
                    which=_fake_which_all,
                    library_exists=lambda _n: True,
                    free_gib=lambda _p: (120.0, Path('/data')),
                    kvm_accessible=lambda: True,
                    proc_version='Linux version 6.12.0',
                    meminfo='MemTotal:       32768000 kB\n',
                    mounts_text='/dev/sda1 / ext4 rw 0 0\n',
                    sys_platform='linux',
                    machine='x86_64',
                    py_version=(3, 12, 5),
                    cpu_count=8,
                )
                self.assertEqual(adb_report['overall_status'], 'ok')
                self.assertEqual(adb_report['detected']['disk_gib'], sku)
                self.assertEqual(adb_report['detected']['disk_sectors'], sectors)
                self.assertEqual(adb_report['detected']['android_build'], 'OS4.0.6.0.XPYCNXM')

    def test_doctor_targets_turnipmetal_only(self):
        source = DOCTOR_PATH.read_text(encoding='utf-8').lower()
        self.assertIn('feat/turnipmetal', source)
        self.assertNotIn('native metal v2', source)
        self.assertNotIn('metal-v2', source)

    def test_backup_json_empty_and_non_dict_fail_closed(self):
        for name, content in (
            ('empty-obj', '{}'),
            ('list-root', '["not-a-dict"]'),
            ('scalar-root', '"hello"'),
            ('bad-gpt-sha', json.dumps({'gpt_sha256': 'short', 'android': {}})),
            ('bool-bytes', json.dumps({
                'gpt_sha256': 'a' * 64,
                'android': {'boot_a': {'bytes': True, 'sha256': 'b' * 64}},
            })),
        ):
            with self.subTest(case=name), tempfile.TemporaryDirectory() as tmp:
                work = Path(tmp) / 'work'
                bdir = work / 'backup'
                bdir.mkdir(parents=True)
                (bdir / 'backup.json').write_text(content, encoding='utf-8')
                report, _ = DOCTOR.run_doctor(
                    work_dir=work,
                    no_device=True,
                    run_cmd=_healthy_run_cmd,
                    which=_fake_which_all,
                    library_exists=lambda _n: True,
                    free_gib=lambda _p: (120.0, Path('/data')),
                    kvm_accessible=lambda: True,
                    proc_version='Linux version 6.12.0',
                    meminfo='MemTotal:       32768000 kB\n',
                    mounts_text='/dev/sda1 / ext4 rw 0 0\n',
                    sys_platform='linux',
                    machine='x86_64',
                    py_version=(3, 12, 5),
                    cpu_count=8,
                )
                self.assertEqual(report['overall_status'], 'fail')
                self.assertIn('ERR-BACKUP-INVALID', {c['code'] for c in report['checks']})

    def test_fastboot_getvar_failures_and_slot_retries_fail_closed(self):
        missing_mode = self._fb_runner({
            'product': 'piano',
            'unlocked': 'yes',
            'is-userspace': '',
            'current-slot': 'a',
            'slot-successful:a': 'yes',
            'slot-unbootable:a': 'no',
            'slot-retry-count:a': '7',
        })
        r1, _ = DOCTOR.run_doctor(
            run_cmd=missing_mode,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(r1['overall_status'], 'fail')
        self.assertIn('ERR-DEV-MODE', {c['code'] for c in r1['checks']})

        def failing_getvar_runner(cmd, timeout=10):
            if cmd[0].endswith('fastboot') and cmd[1:] == ['devices']:
                return _proc('TESTSER99\tfastboot\n')
            if cmd[0].endswith('fastboot') and len(cmd) == 5 and cmd[3] == 'getvar':
                if cmd[4] == 'slot-unbootable:a':
                    return _proc(stderr='slot-unbootable:a: no\n', returncode=1)
                return _proc(stderr=f'{cmd[4]}: ' + {
                    'product': 'piano',
                    'unlocked': 'yes',
                    'is-userspace': 'no',
                    'current-slot': 'a',
                    'slot-successful:a': 'yes',
                    'slot-retry-count:a': '7',
                }.get(cmd[4], '') + '\n')
            return _healthy_run_cmd(cmd, timeout=timeout)

        r2, _ = DOCTOR.run_doctor(
            run_cmd=failing_getvar_runner,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(r2['overall_status'], 'fail')
        self.assertIn('ERR-DEV-SLOT-UNBOOTABLE', {c['code'] for c in r2['checks']})

        zero_retries = self._fb_runner({
            'product': 'piano',
            'unlocked': 'yes',
            'is-userspace': 'no',
            'current-slot': 'a',
            'slot-successful:a': 'no',
            'slot-unbootable:a': 'no',
            'slot-retry-count:a': '0',
        })
        r3, _ = DOCTOR.run_doctor(
            run_cmd=zero_retries,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(r3['overall_status'], 'fail')
        self.assertIn('ERR-DEV-SLOT-RETRIES', {c['code'] for c in r3['checks']})

        some_retries = self._fb_runner({
            'product': 'piano',
            'unlocked': 'yes',
            'is-userspace': 'no',
            'current-slot': 'a',
            'slot-successful:a': 'no',
            'slot-unbootable:a': 'no',
            'slot-retry-count:a': '3',
            'partition-size:userdata': '0x73517fb000',
        })
        r4, _ = DOCTOR.run_doctor(
            run_cmd=some_retries,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(r4['overall_status'], 'warn')
        self.assertIn('WARN-DEV-SLOT-UNCONFIRMED', {c['code'] for c in r4['checks']})

    def test_collect_logs_offline_redacts_json_serials(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp) / 'work'
            work.mkdir()
            (work / 'install-state.json').write_text(
                json.dumps({'serial': 'OFFLINESER99', 'device_serial': 'DEVSER88', 'layout': 'android-macos'}),
                encoding='utf-8',
            )
            out_zip = Path(tmp) / 'offline.zip'
            report = {'schema_version': 1, 'profile': 'feat/turnipmetal', 'overall_status': 'ok', 'detected': {}, 'checks': [], 'next_command': 'none'}
            DOCTOR.collect_logs(out_zip, report, work_dir=work, extra_secrets=(), run_cmd=_healthy_run_cmd)
            with zipfile.ZipFile(out_zip) as zf:
                text = zf.read('work-logs/install-state.json').decode('utf-8')
                self.assertNotIn('OFFLINESER99', text)
                self.assertNotIn('DEVSER88', text)
                parsed = json.loads(text)
                self.assertEqual(parsed['serial'], '[REDACTED]')
                self.assertEqual(parsed['device_serial'], '[REDACTED]')

    def test_subprocess_timeout_and_oserror_fail_closed(self):
        with patch.object(DOCTOR.subprocess, 'run', side_effect=subprocess.TimeoutExpired(['fastboot', 'devices'], 10)):
            res = DOCTOR._default_run_cmd(['fastboot', 'devices'])
        self.assertEqual(res.returncode, 124)
        self.assertIn('TimeoutExpired', res.stderr)

        with patch.object(DOCTOR.subprocess, 'run', side_effect=OSError('permission denied')):
            res2 = DOCTOR._default_run_cmd(['fastboot', 'devices'])
        self.assertEqual(res2.returncode, 127)
        self.assertIn('OSError', res2.stderr)

        def timeout_probe(cmd, timeout=10):
            if cmd[0].endswith('fastboot') and cmd[1:] == ['devices']:
                return _proc(stderr='TimeoutExpired: fastboot devices', returncode=124)
            return _healthy_run_cmd(cmd, timeout=timeout)

        report, _ = DOCTOR.run_doctor(
            run_cmd=timeout_probe,
            which=_fake_which_all,
            library_exists=lambda _n: True,
            free_gib=lambda _p: (120.0, Path('/data')),
            kvm_accessible=lambda: True,
            proc_version='Linux version 6.12.0',
            meminfo='MemTotal:       32768000 kB\n',
            mounts_text='/dev/sda1 / ext4 rw 0 0\n',
            sys_platform='linux',
            machine='x86_64',
            py_version=(3, 12, 5),
            cpu_count=8,
        )
        self.assertEqual(report['overall_status'], 'fail')
        self.assertIn('ERR-DEV-PROBE', {c['code'] for c in report['checks']})

    def test_next_command_shell_quotes_paths_with_spaces(self):
        cmd = DOCTOR.compute_next_command(
            'ok',
            {'disk_gib': 256},
            inputs_dir=Path('/tmp/my inputs'),
            output_dir=Path('/tmp/my out'),
            work_dir=Path('/tmp/my work'),
        )
        self.assertIn("'/tmp/my inputs'", cmd)
        self.assertIn("'/tmp/my out'", cmd)
        inspect_cmd = DOCTOR.compute_next_command(
            'warn', {'disk_gib': None}, inputs_dir=Path('/tmp/my inputs'),
            output_dir=Path('/tmp/my out'), work_dir=Path('/tmp/my work'),
        )
        self.assertEqual(shlex.split(inspect_cmd), [
            'python3', 'tools/installer-build', '--inputs', '/tmp/my inputs',
            '--output', '/tmp/my out/ram-installer', '&&',
            'python3', 'tools/install', 'inspect', '--serial', 'YOUR_FASTBOOT_SERIAL',
            '--installer-image', '/tmp/my out/ram-installer/installer.img', '--work', '/tmp/my work',
        ])
        fail_cmd = DOCTOR.compute_next_command(
            'fail',
            {},
            inputs_dir=None,
            output_dir=None,
            work_dir=Path('/tmp/my work'),
        )
        self.assertIn("'/tmp/my work'", fail_cmd)


if __name__ == '__main__':
    unittest.main()
