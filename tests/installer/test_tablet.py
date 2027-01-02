# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline local assembly, stock-preserving gates and interrupted writes on synthetic storage."""
from contextlib import nullcontext, redirect_stdout
import hashlib
import http.client
import io
import json
import os
from pathlib import Path
import runpy
import shlex
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import unittest
import urllib.error
from unittest.mock import Mock, patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import tablet
import setup_server
import test_install as host
import test_self_image as publisher
import isc_volumes
import system_disk as disk
from layout import CFG, GIB, MACOS_NAME, SECTOR, PROTECTED_COUNT, stock, validate
from transport import LocalSerial

assembly = runpy.run_path(str(tablet.ASSEMBLY))
SERIAL = 'DEMO0001'


def factory():
    import layout
    cfg = layout.CFG
    parts = [layout.Partition(row['number'], row['first'], row['last'], row['name'], row['type'], str(row['number']))
             for row in cfg['protected']]
    parts.append(layout.Partition(PROTECTED_COUNT + 1, cfg['userdata_first_lba'], cfg['last_usable_lba'],
                                  'userdata', layout.ANDROID, 'USER'))
    return layout.Table(cfg['disk_sectors'], cfg['last_usable_lba'], 'TEST', parts)


def sha(data):
    return hashlib.sha256(data).hexdigest()


class CutPower(Exception):
    pass


class FixtureSerial(LocalSerial):
    """Run the common update's file copies and readbacks inside a disposable root only."""
    def run(self, command, **options):
        if command == 'sync && blockdev --setro ' + CFG['disk']:
            return ''
        if '/dev/' in command and command != 'sha256sum ' + tablet.LIVE + 'boot_a':
            raise AssertionError(command)
        rename_id = f'mv /run/esp/{tablet.main.BOOT_PREV_ID}.NEW /run/esp/{tablet.main.BOOT_PREV_ID}'
        cut = self.cut == 'rotation' and rename_id in command
        for prefix in ('/run/', tablet.LIVE):
            command = command.replace(prefix, shlex.quote(str(self.root)) + prefix)
        result = super().run(command.replace('sync', ':'), quiet=True)
        if cut:
            raise CutPower()
        return result


def local_update(root, cut=None, firmware=None):
    """Simulate a boot with fresh Python state and a completely empty RAM workspace."""
    esp = root / 'run/esp'
    work = root / 'work'
    work.mkdir()
    layout = 'android-linux-macos'
    version = (REPO / 'VERSION').read_text().strip()
    installed = dict(version='old', disk_bytes=64 * GIB, root_code_sha256='a' * 64,
                     system_sha256='b' * 64, macos='26C62', scan={'disk.json': 'c' * 64})
    app = tablet.TabletInstaller('update', layout, work=work, shell=FixtureSerial(root))
    app.channel.cut = cut
    app.table = tablet.new_table(factory(), layout, {})
    for part in app.table.parts:
        # GUIDs of a fixed device are stable across boots.
        if part.number > PROTECTED_COUNT:
            app.table.parts[app.table.parts.index(part)] = tablet.replace(part, guid=str(part.number))
    boot = app.path(tablet.LIVE + 'boot_a')
    app.current = {'boot_a': dict(bytes=boot.stat().st_size, sha256=tablet.main.digest(boot))}
    app.args.serial = SERIAL
    app.pack_digest = 'd' * 64
    app.installed, app.scan = installed, installed['scan']
    app.checkpoint = (17, 19, 'e' * 64)
    app.resuming_update = (esp / tablet.UPDATE_TXN).exists()
    app.ready_to_write = app.connect = app.prepare = app.mark_boot = Mock()
    app.esp = lambda write=False: nullcontext(esp)
    mounted = tablet.main.Esp(app.channel, 'fixture', 'fixture')
    mounted.mount_ro = mounted.mount_rw = lambda: nullcontext(mounted)
    app._esp = lambda device: mounted
    app.installed_sensor_pack = Mock(return_value=True)
    if firmware:
        app.board_toml, app.gop_toml = firmware.board_toml, firmware.gop_toml
    else:
        app._inspect_boot_result = lambda path: (True, {}, None)
        app.keeps_boot = Mock(return_value=True)
    system = Mock(installed_xid=17, installed_checkpoint_block=19, installed_checkpoint_sha256='e' * 64)
    system.differs.return_value = False
    system.system.return_value = ['fixture']
    app.installed_system = lambda: nullcontext(system)

    def assemble(*args, **kwargs):
        files = {}
        for role, name in app.update_files().items():
            path = work / name
            data = {'stage0': firmware.stage0_bytes, 'uefi_esp': firmware.uefi_esp_bytes} if firmware else {}
            path.write_bytes(data.get(role, os.urandom(32)))
            files[role] = path
        return dict(files=files, version=dict(installed, version=version, project_sha256=sha(os.urandom(32))))

    def offline(*args, **kwargs):
        raise AssertionError('resume tried to reassemble or download')

    app.assembly_module = {'release_sums': offline, 'update': offline} if app.resuming_update else {
        'release_sums': Mock(), 'update': assemble}
    write = app._write_update_txn

    def interrupt(state, *args, **kwargs):
        if not (esp / tablet.UPDATE_TARGET).is_file():
            raise AssertionError('PREPARED before durable target')
        write(state, *args, **kwargs)
        if state == cut:
            raise CutPower()

    app._write_update_txn = interrupt
    with patch.object(tablet.esp_firmware, 'read_bundle', return_value=[]), \
            patch.dict(tablet.esp_firmware.CACHE, stage_esp=Mock()), patch.object(tablet.esp_firmware, 'add_to_bundle'), \
            patch.object(tablet.owner_inputs, 'publish'), patch.object(os, 'sync'), \
            patch.object(isc_volumes, 'check_live', return_value=app.checkpoint):
        app.run(confirmed=True)
    return app


class Tablet(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.shell = LocalSerial(self.root)
        self.app = tablet.TabletInstaller('install', 'android-macos', work=self.root, shell=self.shell)
        self.app.args.serial = SERIAL
        self.app.table = factory()
        self.app.existing = 'stock'

    def test_native_keyboard_owns_first_login(self):
        for region in tablet.REGIONS:
            self.assertNotIn('accessibility_keyboard', tablet.recipe(region))

    def test_geometry_and_partition_identity(self):
        for layout in tablet.LAYOUTS:
            table = tablet.new_table(factory(), layout, {})
            self.assertEqual(table.parts[:PROTECTED_COUNT], factory().parts[:PROTECTED_COUNT])
            self.assertEqual(stock(table), factory())
            self.assertGreaterEqual(table.part(MACOS_NAME).size, 64 * GIB)
            self.assertEqual(tablet.shares(table, layout)['android'], CFG['android_gib'])
            self.assertEqual(validate(table), layout.removeprefix('android-'))
        for layout, sizes in [('macos', {}), ('android-macos', {'android': True}),
                              ('android-macos', {'android': 1024}), ('android-linux-macos', {'linux': 1})]:
            self.assertRaises(ValueError, tablet.new_table, factory(), layout, sizes)

    def test_efi_bootconfig_handoff(self):
        source = REPO / 'firmware/boot-manager/tests/test_fdt_bootargs.c'
        exe, fixture = self.root / 'bridge', self.root / 'args'
        cc = shlex.split(os.environ.get('CC', 'cc'))
        lib = subprocess.check_output([*cc, '-print-file-name=libfdt.so.1'], text=True).strip()
        subprocess.run([*cc, '-std=c11', '-O1', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', source, lib, '-o', exe], check=True)
        subprocess.run([exe, fixture], check=True)
        args = fixture.read_text()
        self.assertEqual(tablet.boot_identity(args), SERIAL)
        self.assertEqual(tablet.stock_device.slot_for(args, ['a']), 'a')
        for active in ([], ['b'], ['a', 'b']):
            self.assertRaises(ValueError, tablet.stock_device.slot_for, args, active)
        for old, new in (('hwid.project=9', ''), ('locked=0', 'locked=1'), ('orange', 'green'),
                         ('unlocked', 'locked'), ('_a', '_b'), ('_a', '_a androidboot.slot=b'),
                         ('orange', 'orange androidboot.verifiedbootstate=orange'),
                         ('androidboot.flash.locked=0 androidboot.verifiedbootstate=orange', '')):
            self.assertRaises(ValueError, tablet.boot_identity, args.replace(old, new))

    def test_wrong_board_lock_serial_and_slot(self):
        good = 'hwid.project=9 androidboot.serialno=DEMO0001 androidboot.slot_suffix=_a androidboot.flash.locked=0'
        self.assertEqual(tablet.boot_identity(good), SERIAL)
        for bad in (good.replace('=9', '=8'), good.replace('=_a', '=_b'), good.replace('=0', '=1'),
                    good.replace(SERIAL, ''), good + ' hwid.project=9', good + ' androidboot.verifiedbootstate=green',
                    good + ' androidboot.vbmeta.device_state=locked', good.split(' androidboot.flash')[0],
                    good + ' androidboot.vbmeta.device_state=locked androidboot.vbmeta.device_state=unlocked'):
            self.assertRaises(ValueError, tablet.boot_identity, bad)
        self.shell.path('/run').mkdir()
        self.shell.path('/run/abl-bootargs').write_text(good.replace('=9', '=8'))
        with patch.object(self.shell, 'run') as run:
            self.assertRaises(ValueError, self.app.connect)
            run.assert_not_called()

    def test_double_gauge_and_low_power(self):
        supplies = self.shell.path('/sys/class/power_supply')
        for number in range(2):
            gauge = supplies / f'bq-{number}'
            (gauge / 'device/of_node').mkdir(parents=True)
            (gauge / 'device/of_node/compatible').write_bytes(b'ti,bq27z561\0')
            (gauge / 'type').write_text('Battery')
            (gauge / 'capacity').write_text('50')
            (gauge / 'status').write_text('Charging')
            if number == 0:
                self.assertRaises(ValueError, self.app.check_power)
        self.app.check_power()
        for invalid in ('29', '-1', '101', 'unknown'):
            (gauge / 'capacity').write_text(invalid)
            self.assertRaises(ValueError, self.app.check_power)

    def test_five_modes_require_exact_confirmation(self):
        for mode in tablet.MODES:
            app = tablet.TabletInstaller(mode, shell=self.shell, work=self.root)
            with patch.object(app, 'connect') as connect:
                for value in (False, None, 'yes', 1):
                    self.assertRaises(ValueError, app.run, confirmed=value)
                connect.assert_not_called()
        self.assertEqual(self.app.modes({}), ['install'])
        self.app.existing = 'macos'
        self.assertEqual(self.app.modes({'txn': True}), ['update'])
        self.assertNotIn('restore-android', self.app.modes({}))
        self.assertNotIn('reinstall-macos', self.app.modes({}))
        self.assertIn('restore-android', self.app.modes({'backup': True}))

    def test_owner_failure_precedes_writes(self):
        with patch.object(self.app, 'connect'), patch.object(self.app, 'read_esp', return_value={}), \
                patch.object(self.app, 'check_memory'), \
                patch.object(self.app, 'check_power'), patch.object(self.app, 'boot_inputs'), \
                patch.object(self.app, 'owner', side_effect=ValueError('Missing sensors')), \
                patch.object(self.shell, 'run') as command, patch.object(self.app, 'install') as install:
            self.shell.path('/proc').mkdir()
            self.shell.path('/proc/meminfo').write_text('MemAvailable: 8388608 kB')
            self.assertRaisesRegex(ValueError, 'Missing sensors', self.app.run, confirmed=True)
            command.assert_not_called()
            install.assert_not_called()

    def test_resume_binding_and_no_erase_replay(self):
        self.app.table = tablet.new_table(factory(), 'android-macos', {})
        backup = self.root / 'backup'
        backup.mkdir()
        (backup / 'backup.json').write_text('{}')
        saved = self.app.state_record('assembling')
        tablet.validate_resume(saved, self.app.table, SERIAL, backup)
        for key in ('layout', 'mode', 'region', 'serial', 'table', 'phase', 'version', 'backup'):
            self.assertRaises(ValueError, tablet.validate_resume, dict(saved, **{key: 'bad'}), self.app.table, SERIAL, backup)
        self.app.saved = saved
        with patch.object(self.app, 'save_phase'), patch.object(self.app, 'erase') as erase, \
                patch.object(self.app, 'write_table') as gpt:
            self.app.partition()
            erase.assert_not_called()
            gpt.assert_not_called()
        (backup / 'backup.json').write_text('changed')
        self.assertRaises(ValueError, tablet.validate_resume, saved, self.app.table, SERIAL, backup)

    def test_reject_stale_erase_on_resume(self):
        self.app.saved = dict(phase='prepared')
        self.app.current = {'boot_a': 'stock'}
        (self.root / 'backup').mkdir()
        (self.root / 'backup/backup.json').write_text(json.dumps({'android': self.app.current}))
        esp = self.root / 'esp'
        device_id = esp / tablet.identity.FILE
        device_id.parent.mkdir(parents=True)
        device_id.touch()
        with patch.object(tablet.identity, 'unpack'):
            self.app.check_resume(esp)
            for name in (tablet.BOOT, tablet.VERSION, tablet.main.MENU, tablet.UPDATE_TXN):
                path = esp / name
                path.parent.mkdir(exist_ok=True, parents=True)
                path.touch()
                self.assertRaises(ValueError, self.app.check_resume, esp)
                path.unlink()
            self.app.current = {'boot_a': 'hooked'}
            self.assertRaises(ValueError, self.app.check_resume, esp)

    def test_only_known_erase_targets(self):
        self.app.apply = True
        with patch.object(self.shell, 'run') as run:
            for name in ('persist', 'super', 'boot_a', 'init_boot_a', 'modem_b', 'macos', 'macos_esp'):
                self.assertRaises(ValueError, self.app.erase, name)
            run.assert_not_called()

    def test_metadata_ranges_checked_before_first_write(self):
        with tempfile.TemporaryFile() as handle:
            handle.truncate(3 * SECTOR)
            for page, bad in ((-1, bytes(SECTOR)), (2, b''), (2, b'x'), (2, bytes(2 * SECTOR))):
                with self.subTest(page=page, size=len(bad)), patch.object(os, 'pwrite') as write:
                    self.assertRaises(ValueError, disk.write_metadata, handle.fileno(), {0: bytes(SECTOR), page: bad})
                    write.assert_not_called()

    def test_readback_gates_each_assembly_stage(self):
        path = self.root / 'partition'
        size = 64 * GIB
        pages = disk.store_pages(size)
        assemble = assembly['assemble']
        gpt = disk.gpt_pages(size, sum(disk.geometry(size)[1]))
        write, read = os.pwrite, os.pread
        for stage, offset in [('invalidate', 0), ('bitmap', SECTOR), ('header', 0),
                              *(('gpt', page * SECTOR) for page in gpt)]:
            for fault in ('corrupt', 'short read'):
                with self.subTest(stage=stage, offset=offset, fault=fault):
                    with path.open('wb') as handle:
                        handle.truncate(size)
                    writes = []

                    def inject(fd, data, at):
                        writes.append(at)
                        if at == offset and fault == 'corrupt':
                            data = bytes([data[0] ^ 1]) + data[1:]
                        return write(fd, data, at)

                    def fetch(fd, length, at):
                        return read(fd, length - int(at == offset and fault == 'short read'), at)

                    with patch.object(os, 'pwrite', inject), patch.object(os, 'pread', fetch), \
                            self.assertRaisesRegex(OSError, 'readback'):
                        if stage == 'invalidate':
                            zero = Mock(side_effect=AssertionError('workspace already touched'))
                            with patch.dict(assemble.__globals__, zero=zero), patch.object(subprocess, 'run'):
                                assemble(path, 'android-macos', None, self.root, out=self.root / 'out')
                        elif stage == 'gpt':
                            with patch.object(disk, 'volume_tools') as tools:
                                tools.return_value.Image.return_value.changed = set()
                                disk.finish(path, None)
                        else:
                            assembly['store_commit'](path, pages, (1, set()))
                    if stage == 'bitmap':
                        self.assertEqual(writes, [SECTOR])

    def test_store_bitmap_before_header_and_short_write(self):
        path = self.root / 'store'
        with path.open('wb') as f:
            f.truncate(64 * GIB)
        pages = disk.store_pages(64 * GIB)
        first, workspace = assembly['workspace_of'](64 * GIB, pages)
        self.assertGreaterEqual(64 * GIB - (first + workspace) * SECTOR, 24 * GIB)
        self.assertLess(workspace * SECTOR, 40 * GIB)
        self.assertGreater(disk.geometry(pages * SECTOR)[1][1], 60 * GIB)
        for size in (32 * GIB, 63 * GIB + 1):
            self.assertRaises(ValueError, assembly['workspace_of'], size, disk.store_pages(size))
        commit = assembly['store_commit']
        self.assertRaises(ValueError, commit, path, pages, (workspace, {pages}))
        with patch.object(os, 'pwrite', return_value=1):
            self.assertRaises(OSError, commit, path, pages, (workspace, set()))
        self.assertEqual(isc_volumes.read_blocks(path, [0])[0], bytes(SECTOR))
        offsets = []
        write = os.pwrite

        def record(fd, data, offset):
            offsets.append(offset)
            return write(fd, data, offset)
        with patch.object(os, 'pwrite', side_effect=record):
            self.assertEqual(commit(path, pages, (workspace, {pages - 1})), workspace + 1)
        self.assertEqual(offsets, [SECTOR, 0])
        self.assertEqual(isc_volumes.read_blocks(path, [0])[0], disk.store_header(pages, workspace + 1))
        self.assertRaises(ValueError, isc_volumes.read_blocks, path, [-1])
        self.assertRaises(ValueError, isc_volumes.read_blocks, path, [64 * GIB // SECTOR])

    def test_cancelled_download_is_resumed_and_rehashed(self):
        target = self.root / 'bundle'
        response = io.BytesIO(b'first')
        response.status, response.url = 200, 'https://example.invalid/file'
        progress = assembly['Progress'](lambda *args: False, 'download', 10)
        check = lambda path: self.assertEqual(path.read_bytes(), b'firstagain')
        with patch('urllib.request.urlopen', return_value=response):
            self.assertRaises(InterruptedError, assembly['download'], response.url, target, progress, check)
        self.assertFalse(target.exists())
        response = io.BytesIO(b'again')
        response.headers = {'Content-Range': 'bytes 5-9/10'}
        response.status, response.url = 206, 'https://example.invalid/file'
        with patch('urllib.request.urlopen', return_value=response) as request:
            assembly['download'](response.url, target, assembly['Progress'](None, 'download', 10), check)
            self.assertEqual(request.call_args.args[0].get_header('Range'), 'bytes=5-')
        self.assertEqual(target.read_bytes(), b'firstagain')
        self.assertRaises(ValueError, assembly['download'], 'http://example.invalid', target, progress, check)

    def test_region_is_the_only_recipe_on_esp(self):
        account = self.root / 'account'
        account.write_text(tablet.recipe('zh_CN', 'privateuser', 'do-not-write'))
        path = assembly['region_recipe'](account, self.root / 'region')
        self.assertIn('zh_CN', path.read_text())
        self.assertNotIn('privateuser', path.read_text())
        self.assertNotIn('do-not-write', path.read_text())

    def test_missing_or_tampered_scan_blocks_download(self):
        path = self.root / tablet.VERSION
        path.parent.mkdir(parents=True)
        path.write_text('{}')
        with patch('urllib.request.urlopen') as fetch:
            self.assertRaises(ValueError, assembly['check_scan'], self.root, 64 * GIB)
            scan = self.root / assembly['SCAN']
            scan.mkdir()
            for name in ('root-inventory.json', 'apple.trustcache', 'disk.json', 'recipe.toml'):
                (scan / name).write_bytes(b'fixture')
            assembly['bind_scan'](self.root, dict(disk_bytes=64 * GIB))
            (scan / 'disk.json').write_bytes(b'corrupt')
            self.assertRaisesRegex(ValueError, 'Damaged scan', assembly['check_scan'], self.root, 64 * GIB)
            fetch.assert_not_called()

    def test_live_apfs_checkpoint_is_required(self):
        system = Mock(installed_xid=7, installed_checkpoint_block=9, installed_checkpoint_sha256='a' * 64)
        system.system.return_value = {0: 'SYSTEM', 2: 'PREBOOT'}
        layout = {'main': {'volumes': [dict(index=0, role=1, uuid='system'), dict(index=2, role=16, uuid='preboot')]}}
        self.assertEqual(isc_volumes.check_live(system, layout), (7, 9, 'a' * 64))
        system.system.return_value[0] = 'FOREIGN'
        self.assertRaises(ValueError, isc_volumes.check_live, system, layout)

    def test_failed_android_readback_restores_verified_previous_boot(self):
        app = self.app
        app.mode = 'restore-android'
        app.current = {'boot_a': dict(bytes=4, sha256=sha(b'boot'))}
        live = self.shell.path(tablet.LIVE + 'boot_a')
        live.parent.mkdir(parents=True)
        live.write_bytes(b'boot')
        target = self.root / 'backup/android/boot_a.img'
        target.parent.mkdir(parents=True)
        target.write_bytes(b'orig')

        def command(cmd):
            if '--flushbufs' in cmd and live.read_bytes() == b'orig':
                live.write_bytes(b'or')

        with patch.object(app, 'ready_to_write'), patch.object(tablet.stock_device, 'source', return_value=live), \
                patch.object(app.channel, 'run', side_effect=command) as run:
            self.assertRaisesRegex(ValueError, 'restored and verified', app.write_boot, target)
        self.assertEqual(live.read_bytes(), b'boot')
        self.assertIn('--setro', run.call_args.args[0])

    def check_space(self, required, *, boot=(146, 135, 146), loader=(4, 4, 4), ext4=2,
                    stale=None, resume=False, unchanged=False, delta=(0, 0, 0), extra=0,
                    frsize=4096, bsize=4096, firmware=None, padding=0, staged_peak=False, firmware_only=False):
        # Sparse MiB fixtures. Exercise the actual preflight without copying the bundle.
        app = self.app
        app.args.layout = 'android-linux-macos'
        app.manifest = dict(files={})
        app.bundle = self.root / 'bundle'
        app.bundle.mkdir(exist_ok=True)
        sizes = dict(payload=boot[2], version=1, uni_xnu_efi=loader[2], stage0=50, uefi_esp=50, ext4_dxe=ext4)

        def sparse(path, mib, offset=0):
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open('wb') as stream:
                stream.truncate(mib * tablet.MIB + offset)

        for role, name in app.update_files().items():
            offset = delta[2] if role == 'payload' else 0
            sparse(app.bundle / name, sizes[role], offset)
            app.manifest['files'][role] = dict(name=name, bytes=sizes[role] * tablet.MIB + offset, sha256='a' * 64)
        with tempfile.TemporaryDirectory(dir=self.root) as directory:
            esp = Path(directory)
            live = {tablet.BOOT: boot[0], 'EFI/DARWIN/BOOT.PREV.BIN': boot[1],
                    'EFI/UniXNU/UniXNU.efi': loader[0], 'EFI/UniXNU/UniXNU.prev.efi': loader[1]}
            (esp / tablet.STAGED).mkdir(parents=True)
            offsets = {tablet.BOOT: delta[0], 'EFI/DARWIN/BOOT.PREV.BIN': delta[1]}
            for rel, mib in {**live, **(stale or {})}.items():
                if mib:
                    sparse(esp / rel, mib, offsets.get(rel, 0))
            (esp / tablet.main.BOOT_PREV_ID).write_bytes(b'a' * 64 + b'\n')
            app.update_firmware = []
            if firmware:
                current = esp / tablet.esp_firmware.BASE / 'current'
                for rel, data in [('sub/file', b'x' * 4097), ('COMPLETE', b'index')]:
                    source = app.bundle / Path(rel).name
                    source.write_bytes(data)
                    app.update_firmware.append((rel, source, sha(data)))
                    if firmware != 'missing':
                        path = current / rel
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_bytes(b'y' * len(data) if firmware == 'changed' and rel == 'sub/file' else data)
            if firmware_only:
                for role, rel in [('payload', tablet.BOOT), ('version', tablet.VERSION),
                                  ('uni_xnu_efi', 'EFI/UniXNU/UniXNU.efi'), ('ext4_dxe', 'EFI/UniXNU/Ext4Dxe.efi')]:
                    sparse(esp / rel, sizes[role])
                    app.manifest['files'][role]['sha256'] = tablet.main.digest(esp / rel)
                if resume:
                    (esp / tablet.UPDATE_TXN).write_text('{"state":"PREPARED"}')
            if unchanged:
                app.manifest['files']['payload']['sha256'] = tablet.main.digest(esp / tablet.BOOT)
            app.esp = lambda write=False: nullcontext(esp)
            app.update_binding = Mock(return_value=dict(padding='x' * padding))
            app.read_target = Mock()
            fs = Mock(f_frsize=frsize, f_bsize=bsize)
            with patch.object(shutil, 'disk_usage') as usage, patch.object(tablet, 'put') as put, \
                    patch.object(os, 'statvfs', return_value=fs):
                def check():
                    if resume:
                        app.check_update_space(esp)
                    else:
                        app.stage_target()

                # Fresh updates retain target.json and PREPARED after staging.
                if not resume and not staged_peak:
                    extra += 2 * 4096
                if firmware_only:
                    # The old threshold leaves 33,550,336 bytes during the final rename.
                    usage.return_value.free = required * tablet.MIB + extra - 4096
                    with self.assertRaisesRegex(ValueError, 'Insufficient ESP space'):
                        check()
                if extra:
                    usage.return_value.free = required * tablet.MIB
                    with self.assertRaisesRegex(ValueError, 'Insufficient ESP space'):
                        check()
                usage.return_value.free = required * tablet.MIB + extra - 1
                with self.assertRaisesRegex(ValueError, 'Insufficient ESP space for resumable update'):
                    check()
                put.assert_not_called()
                usage.return_value.free += 1
                check()
                if required <= 450:
                    usage.return_value.free = 450 * tablet.MIB
                    check()

    def test_resume_rounds_each_file_before_crediting_previous(self):
        for frsize, bsize, cluster in ((512, 512, 4096), (4096, 4096, 4096), (0, 8192, 8192), (16384, 4096, 16384)):
            with self.subTest(frsize=frsize, bsize=bsize):
                self.check_space(189, resume=True, delta=(1, 0, -1), frsize=frsize, bsize=bsize, extra=cluster)
        self.check_space(189, resume=True, delta=(-1, 1, 1))

    def test_target_spans_two_clusters(self):
        self.check_space(253 + 157 + 32, padding=4096, extra=4096)

    def test_firmware_generation_survives_rotation(self):
        # Three file clusters, two directories and possibly the firmware base.
        for state, clusters in (('missing', 6), ('changed', 5), ('matching', 0)):
            with self.subTest(state=state):
                self.check_space(189, resume=True, firmware=state, extra=clusters * 4096)
                self.check_space(253 + 189, firmware=state, extra=clusters * 4096)

    def test_firmware_only_needs_committed_transaction_temporary(self):
        # Five firmware clusters plus UPDATE.TXN.NEW alongside PREPARED.
        for resume in (False, True):
            with self.subTest(resume=resume):
                self.check_space(32 if resume else 32 + 104, resume=resume, firmware='changed',
                                 firmware_only=True, boot=(1, 1, 1), loader=(1, 1, 1), ext4=1, extra=6 * 4096)

    def test_first_update_preserves_full_reserve(self):
        self.check_space(253 + 153 + 150 + 32, boot=(146, 0, 146), loader=(4, 0, 4))

    def test_previous_payload_released_only_after_copy(self):
        for previous, peak in ((135, 157), (146, 146), (200, 146), (0, 292)):
            with self.subTest(previous=previous):
                self.check_space(253 + peak + 32, boot=(146, previous, 146))

    def test_rotation_growth_and_shrink_across_roles(self):
        self.check_space(285 + 191 + 32, boot=(146, 135, 180), loader=(4, 4, 2))
        # After BOOT and VERSION, 10 - 8 + 1 MiB remains. Loader adds 6 - 2 + 20.
        self.check_space(133 + 27 + 32, boot=(12, 8, 10), loader=(6, 2, 20))
        # The loader copy peaks before its larger previous file is released.
        self.check_space(115 + 23 + 32, boot=(12, 8, 10), loader=(20, 30, 2))
        # Ext4Dxe is last and has no previous copy.
        self.check_space(135 + 23 + 32, boot=(12, 8, 10), loader=(4, 4, 2), ext4=22, extra=4096)

    def test_stale_stage_and_forward_temporaries(self):
        staged = tablet.STAGED + '/BOOT.BIN'
        self.check_space(253 - 80 - 20 + 146 + 32,
                         stale={staged: 80, staged + '.NEW': 20, tablet.BOOT + '.NEW': 100})
        # Replacing a large staged boot peaks before the old file is freed.
        self.check_space(146 + 32, stale={staged: 300}, staged_peak=True)
        # A resumed copy needs room for PREV.NEW before it can truncate BOOT.BIN.NEW.
        self.check_space(146 + 32, resume=True, boot=(146, 146, 146),
                         stale={staged: 146, tablet.BOOT + '.NEW': 146})
        self.check_space(157 - 60 + 32, resume=True, stale={'EFI/DARWIN/BOOT.PREV.BIN.NEW': 60})
        self.check_space(32, resume=True, extra=4096, stale={'EFI/DARWIN/BOOT.PREV.BIN.NEW': 160})

    def test_resume_does_not_credit_skipped_rotation(self):
        self.check_space(1 + 4 + 32, resume=True, unchanged=True, boot=(146, 200, 146))

    def update_device(self, case):
        root = self.root / case
        esp = root / 'run/esp'
        (esp / tablet.BOOT).parent.mkdir(parents=True)
        (esp / tablet.BOOT).write_bytes(b'old-payload')
        boot = root / (tablet.LIVE + 'boot_a').lstrip('/')
        boot.parent.mkdir(parents=True)
        boot.write_bytes(b'boot')
        return root, esp

    def lose_ram(self, root):
        shutil.rmtree(root / 'work')
        for path in (root / 'run').iterdir():
            if path.is_file():
                path.unlink()

    def interrupted(self, phase):
        root, esp = self.update_device(phase)
        self.assertRaises(CutPower, local_update, root, phase)
        self.lose_ram(root)
        state = 'PREPARED' if phase == 'rotation' else phase
        self.assertEqual(json.loads((esp / tablet.UPDATE_TXN).read_text())['state'], state)
        return root, esp

    def next_boot(self, root, esp, previous):
        child = 'from test_tablet import local_update, Path, sys; local_update(Path(sys.argv[1]))'
        subprocess.run([sys.executable, '-B', '-c', child, str(root)], cwd=Path(__file__).parent,
                       check=True, stdout=subprocess.DEVNULL)
        self.assertFalse((esp / tablet.UPDATE_TXN).exists())
        self.assertFalse((esp / tablet.UPDATE_TARGET).exists())
        self.assertEqual((esp / 'EFI/DARWIN/BOOT.PREV.BIN').read_bytes(), previous)
        self.assertEqual((esp / tablet.main.BOOT_PREV_ID).read_text(), 'a' * 64 + '\n')
        self.assertNotEqual((esp / tablet.BOOT).read_bytes(), previous)

    def test_second_local_update_rotates_the_first_payload(self):
        root, esp = self.update_device('second')
        local_update(root)
        self.assertFalse((esp / tablet.UPDATE_TXN).exists())
        self.assertEqual((esp / 'EFI/DARWIN/BOOT.PREV.BIN').read_bytes(), b'old-payload')
        self.assertTrue((esp / tablet.main.BOOT_PREV_ID).is_file())
        previous = (esp / tablet.BOOT).read_bytes()
        self.lose_ram(root)
        self.next_boot(root, esp, previous)

    def test_resume_after_previous_id_rename_before_payload(self):
        root, esp = self.interrupted('rotation')
        expected = (esp / tablet.STAGED / 'BOOT.BIN').read_bytes()
        (esp / (tablet.BOOT + '.NEW')).write_bytes(expected)
        with patch.object(shutil, 'disk_usage', return_value=Mock(free=32 * tablet.MIB)):
            self.assertRaisesRegex(ValueError, 'Insufficient ESP space', local_update, root)
        self.lose_ram(root)
        self.assertTrue((esp / tablet.main.BOOT_PREV_ID).is_file())
        self.assertEqual((esp / tablet.BOOT).read_bytes(), b'old-payload')
        self.next_boot(root, esp, b'old-payload')
        self.assertEqual((esp / tablet.BOOT).read_bytes(), expected)

    def test_matching_committed_resume_needs_transaction_headroom(self):
        root, esp = self.interrupted('ESP_COMMITTED')
        with patch.object(os, 'statvfs', return_value=Mock(f_frsize=8192)), patch.object(shutil, 'disk_usage') as usage:
            for free in (0, 32 * tablet.MIB, 32 * tablet.MIB + 8191):
                with self.subTest(free=free):
                    usage.return_value.free = free
                    self.assertRaisesRegex(ValueError, 'Insufficient ESP space', local_update, root)
                    self.lose_ram(root)
            usage.return_value.free = 32 * tablet.MIB + 8192
            local_update(root)
        self.assertFalse((esp / tablet.UPDATE_TXN).exists())

    def test_resume_exact_files_in_fresh_process_after_each_local_phase(self):
        for phase in ('PREPARED', 'ESP_COMMITTED'):
            with self.subTest(phase=phase):
                root, esp = self.interrupted(phase)
                staged = esp / tablet.STAGED
                expected = {name: (staged / name).read_bytes() for name in
                            ('BOOT.BIN', 'VERSION', 'UniXNU.efi', 'Ext4Dxe.efi')}
                self.next_boot(root, esp, b'old-payload')
                for name, data in expected.items():
                    directory = 'EFI/UniXNU' if name.endswith('.efi') else 'EFI/DARWIN'
                    self.assertEqual((esp / directory / name).read_bytes(), data)

    def test_resume_rejects_changed_artifacts_identity_or_checkpoint(self):
        root, esp = self.interrupted('PREPARED')
        for path in [esp / tablet.UPDATE_TXN, *(esp / tablet.STAGED).iterdir()]:
            name = path.name
            original = path.read_bytes()
            if name.endswith('.json') or name.endswith('.TXN'):
                obj = json.loads(original)
                if name.endswith('.json'):
                    obj['binding']['checkpoint'][0] += 1
                else:
                    obj['bundle_sha256'] = '0' * 64
                path.write_text(json.dumps(obj))
            else:
                path.write_bytes(original[:-1])
            with self.subTest(name=name):
                self.assertRaises(ValueError, local_update, root)
            shutil.rmtree(root / 'work')
            path.write_bytes(original)
        self.assertEqual((esp / tablet.BOOT).read_bytes(), b'old-payload')

    def test_update_never_attempts_a_remote_trial(self):
        self.app.mode = 'update'
        self.app.args.action = 'update'
        self.app.scan, self.app.installed = {}, {}
        self.app.checkpoint = (1, 2, 'a' * 64)
        self.app.assembly_module = {'update': Mock()}
        self.app.sums = self.root / 'sums'
        with patch.object(self.app, 'esp', return_value=nullcontext(self.root)), \
                patch.object(self.app, 'local_bundle'), patch.object(self.app, 'ready_to_write'), \
                patch.object(self.app, 'installed_system', return_value=nullcontext(Mock())), \
                patch.object(isc_volumes, 'check_live', return_value=self.app.checkpoint), \
                patch.object(self.app, 'keeps_boot', return_value=False), \
                patch.object(self.app, '_update_with_system') as apply:
            self.assertRaisesRegex(ValueError, 'host tools/install', self.app.update)
            apply.assert_not_called()

    def environment_release(self, version):
        image, initrd = b'sealed-fixture', b'initrd'
        cmdline = f'piano.installer=1 piano.initrd_sha256={sha(initrd)}\n'.encode()
        files = {'installer.img': image, 'Image': b'kernel', 'initramfs.img': initrd,
                 'piano.dtb': b'dtb', 'cmdline': cmdline}
        specs = {name: dict(size=len(data), sha256=sha(data)) for name, data in files.items()}
        raw = json.dumps(dict(format=1, board='piano', version=version, files=specs)).encode()
        assets = [dict(name=name, browser_download_url=f'{tablet.ASSETS}/v{version}/{name}', digest='sha256:' + sha(data))
                  for name, data in [('PREBUILT-SHA256SUMS', b'index'), ('installer.img', image),
                                     (tablet.RELEASE_MANIFEST, raw)]]
        return dict(tag_name='v' + version, assets=assets), raw, files

    def test_candidate_requires_an_exact_tag_and_stays_out_of_update_discovery(self):
        version = '2.0.0-rc1'
        entry, raw, _ = self.environment_release(version)
        entry['prerelease'] = True
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps(entry).encode(), raw]) as fetch:
            self.assertEqual(tablet.latest_release(version=version)['version'], version)
            self.assertEqual(fetch.call_args_list[0].args[0], tablet.RELEASES_API + '/tags/v' + version)
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps(entry).encode(), raw + b' ']):
            self.assertRaisesRegex(ValueError, 'digest', tablet.latest_release, version=version)
        stable, manifest, _ = self.environment_release('1.4.0')
        preview, _, _ = self.environment_release('2.0.0')
        entries = [entry, dict(entry, prerelease=False), dict(preview, prerelease=True), stable]
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps(entries).encode(), manifest]):
            self.assertEqual(tablet.latest_release()['version'], '1.4.0')
        for bad in (dict(entry, draft=True), stable):
            with patch.object(tablet, 'release_bytes', return_value=json.dumps(bad).encode()):
                self.assertIsNone(tablet.latest_release(version=version))
        with patch.object(tablet, 'release_bytes') as fetch:
            self.assertRaises(ValueError, tablet.latest_release, version='2.0.0-rc256')
            fetch.assert_not_called()
        versions = ['1.4.0', '2.0.0-dev1', '2.0.0-alpha2', '2.0.0-beta3', version, '2.0.0-rc10', '2.0.0']
        for a, b in zip(versions, versions[1:]):
            self.assertLess(tablet.parse_version(a), tablet.parse_version(b))

    def test_release_must_authenticate_the_manifest_and_image(self):
        entry, raw, files = self.environment_release('1.4.0')
        version = entry['tag_name'][1:]
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps([entry]).encode(), raw]):
            selected = tablet.latest_release()
        self.assertEqual(selected['manifest'], raw)
        self.assertEqual(selected['manifest_sha256'], sha(raw))
        self.assertEqual(selected['sha256'], sha(files['installer.img']))
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps(entry).encode(), raw]) as fetch:
            self.assertEqual(tablet.latest_release(version=version), selected)
            self.assertEqual(fetch.call_args_list[0].args[0], tablet.RELEASES_API + '/tags/v' + version)
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps([entry]).encode(), raw + b' ']):
            self.assertRaisesRegex(ValueError, 'digest', tablet.latest_release)
        doc = json.loads(raw)
        for bad in (dict(doc, board='another'), dict(doc, format=True), dict(doc, files={}),
                    dict(doc, version='0.0.0'), dict(doc, files=dict(doc['files'], Image=dict(size=-1)))):
            data = json.dumps(bad).encode()
            self.assertRaises(ValueError, tablet.release_files, data, sha(data), version)
        for key, value in (('browser_download_url', 'https://example.invalid/installer-manifest.json'),
                           ('digest', None)):
            bad = dict(entry, assets=[*entry['assets'][:2], dict(entry['assets'][2], **{key: value})])
            with patch.object(tablet, 'release_bytes', return_value=json.dumps([bad]).encode()):
                self.assertIsNone(tablet.latest_release())

    def test_helper_invocation_and_confirmation_only_after_matching_efi_boot(self):
        entry, raw, files = self.environment_release((REPO / 'VERSION').read_text().strip())
        pin, version = sha(raw), entry['tag_name'][1:]
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps(entry).encode(), raw]):
            self.app.target_release = tablet.latest_release(version=version)
        self.app.current = {'boot_a': dict(bytes=len(files['installer.img']))}
        self.app.existing = 'macos'
        esp = self.root / 'esp'
        menu = esp / tablet.main.MENU
        menu.parent.mkdir(parents=True)
        menu.write_text('fixture')
        directory = f'EFI/installer/{version}-{pin}'
        active = Mock(return_value=directory)
        helper = self.root / 'helper'
        helper.touch(mode=0o755)
        writable = []
        ready = Mock()

        def mount(write=False):
            if write:
                self.assertTrue(ready.called)
                writable.append(write)
            return nullcontext(esp)

        def download(url, path, progress, check, size, *, opener):
            path.write_bytes(files['installer.img'])
            check(path)

        self.app.assembly_module = dict(Progress=assembly['Progress'], download=download)
        self.app.esp, self.app.ready_to_write = mount, ready
        self.app.boot_inputs = Mock(return_value=self.app.current)
        with patch.object(tablet, 'SELF_IMAGE', helper), patch.object(os, 'sync'), \
                patch.object(tablet.main.menu_config, 'installer_directory', active, create=True), \
                patch('subprocess.run') as run:
            self.app.update_installer()
            run.assert_called_once_with([helper, esp, '--from', self.root / 'installer.img',
                                         '--manifest', self.root / tablet.RELEASE_MANIFEST, '--manifest-sha256', pin],
                                        check=True, timeout=180)
            self.assertEqual((self.root / tablet.RELEASE_MANIFEST).read_bytes(), raw)
            self.assertEqual(json.loads((esp / tablet.PENDING).read_bytes())['pin'], pin)
            run.reset_mock()
            self.app.confirm_environment()  # same session or direct fastboot
            (esp / directory).mkdir(parents=True)
            (esp / directory / '.installer-manifest.json').write_bytes(raw)
            for name, data in [('/run/installer-efi', b''), ('/proc/cmdline', files['cmdline']),
                               ('/sys/firmware/devicetree/base/chosen/piano,installed-os', bytes(4)),
                               ('/etc/piano-installer.json', json.dumps(dict(version=version, kernel_sha256=sha(b'kernel'),
                                                                            dtb_sha256=sha(b'dtb'))).encode())]:
                path = self.shell.path(name)
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
            self.app.confirm_environment()  # no EFI firmware directory
            self.shell.path('/sys/firmware/efi').mkdir()
            active.return_value = 'EFI/installer/old'
            self.assertRaisesRegex(ValueError, 'Active installer', self.app.confirm_environment)
            active.return_value = directory
            self.shell.path('/proc/cmdline').write_bytes(b'older installer\n')
            self.assertRaisesRegex(ValueError, 'Running installer', self.app.confirm_environment)
            run.assert_not_called()
            self.assertEqual(len(writable), 1)
            self.shell.path('/proc/cmdline').write_bytes(files['cmdline'])
            run.side_effect = subprocess.CalledProcessError(1, 'fixture')
            self.assertRaises(subprocess.CalledProcessError, self.app.confirm_environment)
            self.assertTrue((esp / tablet.PENDING).is_file())
            self.assertFalse(self.app.apply)
            run.reset_mock(side_effect=True)
            # Exercise both live boot reads and the write gate with an unchanged boot triplet.
            del self.app.ready_to_write, self.app.boot_inputs
            serial = host.FakeSerial(host.original_table(), host.sealed_boot(b'android'))
            self.app.table = serial.table
            self.app.fb = host.FakeFastboot(serial)
            self.app.power = Mock(return_value=(65, True))
            self.shell.run = serial.run
            def fail_cleanup(command, **kwargs):
                if command[-1] == '--confirm':
                    self.assertFalse((esp / tablet.PENDING).exists())
                    self.assertEqual(json.loads((esp / tablet.CLEANUP).read_bytes())['pin'], pin)
                    raise subprocess.CalledProcessError(1, 'second unlink')

            run.side_effect = fail_cleanup
            with patch.object(tablet.stock_device, 'source', side_effect=lambda name, disk: self.shell.path(tablet.LIVE + name)):
                self.app.confirm_environment()
                self.assertEqual(serial.commands, ['installer-device boot-info', 'installer-device inspect',
                                                   'installer-device boot-info'])
                self.assertTrue((esp / tablet.CLEANUP).exists())
                run.side_effect = None
                self.app.confirm_environment()
            self.assertEqual([c.args[0][-1] for c in run.call_args_list], ['--check-running', '--confirm', '--confirm'])
            self.assertFalse((esp / tablet.PENDING).exists())
            self.assertFalse((esp / tablet.CLEANUP).exists())
            self.app.confirm_environment()
            self.assertEqual(run.call_count, 3)

    def generations(self, *, large=False):
        self.esp = self.root / 'esp'
        self.menu = self.esp / tablet.main.MENU
        self.menu.parent.mkdir(parents=True)
        (self.esp / tablet.DIR).mkdir(parents=True)
        (self.esp / tablet.BOOT).touch()
        self.menu.write_text(publisher.generate_unixnu_toml(('android', 'macos'), default='android'))
        self.folders = []
        for version in ('2.4.7', '2.4.8', '2.4.9'):
            ramdisk = os.urandom(22 * tablet.MIB) if large and version != '2.4.9' else None
            image, doc, parts = publisher.release(version, initrd=ramdisk)
            raw = json.dumps(doc).encode()
            directory = f'EFI/installer/{version}-{sha(raw)}'
            folder = self.esp / directory
            folder.mkdir(parents=True)
            for name, data in parts.items():
                (folder / name).write_bytes(data)
            (folder / publisher.MARKER).write_bytes(raw)
            self.folders.append(folder)
        self.menu.write_text(publisher.set_installer(self.menu.read_text(), directory))
        self.record = json.dumps(dict(version=version, pin=sha(raw), serial=SERIAL))
        entry = self.environment_release(version)[0]
        entry['assets'][1]['digest'] = 'sha256:' + sha(image)
        entry['assets'][2]['digest'] = 'sha256:' + sha(raw)
        self.fetch = self.enterContext(patch.object(tablet, 'release_bytes', return_value=json.dumps(entry).encode()))
        self.enterContext(patch.object(tablet, 'SELF_IMAGE', publisher.SCRIPT))
        self.enterContext(patch.object(tablet, 'REPO', self.root))
        (self.root / 'VERSION').write_text(version)
        meta = dict(version=version, kernel_sha256=sha(parts['Image']), dtb_sha256=sha(parts['piano.dtb']))
        for name, data in [('/run/installer-efi', b''), ('/proc/cmdline', parts['cmdline']),
                           ('/sys/firmware/devicetree/base/chosen/piano,installed-os', bytes(4)),
                           ('/etc/piano-installer.json', json.dumps(meta).encode()),
                           ('/proc/meminfo', b'MemAvailable: 4194304 kB')]:
            path = self.shell.path(name)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        self.shell.path('/sys/firmware/efi').mkdir()

        def helper(command, **kwargs):
            def device(path):
                return self.shell.path(str(path)) if str(path).startswith(('/sys/', '/etc/', '/proc/', '/run/')) else path
            with patch.dict(publisher.TOOL, Path=lambda name: device(Path(name))), redirect_stdout(io.StringIO()) as output:
                code = publisher.MAIN(list(map(str, command[1:])))
            result = subprocess.CompletedProcess(command, code, output.getvalue(), '')
            if kwargs.get('check'):
                result.check_returncode()
            return result

        self.run_helper = self.enterContext(patch('subprocess.run', side_effect=helper))
        self.enterContext(patch.object(os, 'sync'))
        self.app.existing = 'macos'
        self.app.esp = Mock(side_effect=lambda write=False: nullcontext(self.esp))
        self.app.boot_inputs = Mock(return_value={})
        self.app.ready_to_write = Mock()

    def test_deferred_menu_keeps_confirmation_until_both_old_generations_are_removed(self):
        self.generations()
        pending, confirmed = self.esp / tablet.PENDING, self.esp / tablet.CLEANUP
        pending.write_text(self.record)
        valid = self.menu.read_text()
        self.menu.write_text(valid + '\n[[driver]]\npath="/EFI/missing"\n')
        with redirect_stdout(io.StringIO()) as report:
            self.app.confirm_environment()
        self.assertIn('deferred', report.getvalue())
        self.assertFalse(pending.exists())
        self.assertEqual(confirmed.read_text(), self.record)
        self.assertTrue(all(p.is_dir() for p in self.folders))
        self.menu.write_text(valid)
        self.app.confirm_environment()
        self.assertFalse(confirmed.exists())
        self.assertEqual(list(self.folders[0].parent.iterdir()), self.folders[2:])
        self.fetch.assert_not_called()

    def test_lost_marker_requires_matching_efi_release_and_quiet_esp(self):
        self.generations()
        handoff = self.shell.path('/run/installer-efi')
        handoff.unlink()
        self.app.confirm_environment(recover=True)
        self.app.esp.assert_not_called()
        handoff.touch()
        for name in (tablet.UPDATE_TXN, tablet.STATE):
            (self.esp / name).touch()
            self.app.confirm_environment(recover=True)
            (self.esp / name).unlink()
        for name in (tablet.PENDING, tablet.CLEANUP):
            (self.esp / name).write_text(self.record.replace(SERIAL, 'other'))
            self.assertRaisesRegex(ValueError, 'Different pending', self.app.confirm_environment, recover=True)
            (self.esp / name).unlink()
        cmd = self.shell.path('/proc/cmdline')
        original = cmd.read_bytes()
        cmd.write_bytes(original + b' changed')
        self.assertRaisesRegex(ValueError, 'Running installer', self.app.confirm_environment, recover=True)
        cmd.write_bytes(original)
        self.run_helper.assert_not_called()
        pin = json.loads(self.record)['pin']
        self.fetch.return_value = self.fetch.return_value.replace(pin.encode(), b'0' * 64)
        self.assertRaisesRegex(ValueError, 'digest differs', self.app.confirm_environment, recover=True)
        self.app.ready_to_write.assert_not_called()
        self.assertTrue(all(p.is_dir() for p in self.folders))

    def test_recovery_checks_remount_and_skips_modified_or_unknown_siblings(self):
        self.generations()
        old, previous, active = self.folders
        unknown = old.parent / 'personal'
        unknown.mkdir()
        (old / 'Image').write_bytes(b'modified')
        self.app.ready_to_write.side_effect = lambda: (self.esp / tablet.CLEANUP).write_text(self.record)
        self.assertRaisesRegex(ValueError, 'changed before confirmation', self.app.confirm_environment, recover=True)
        self.assertFalse(self.app.apply)
        self.assertTrue(previous.exists())
        (self.esp / tablet.CLEANUP).unlink()
        self.app.ready_to_write.reset_mock(side_effect=True)
        retired = previous.rename(previous.with_name('.prune-' + previous.name))
        (retired / 'Image').unlink()
        self.app.confirm_environment(recover=True)
        self.assertEqual(set(old.parent.iterdir()), {unknown, old, active})
        self.assertEqual((old / 'Image').read_bytes(), b'modified')
        self.app.ready_to_write.reset_mock()
        self.fetch.reset_mock()
        self.app.confirm_environment(recover=True)
        self.app.ready_to_write.assert_not_called()
        self.fetch.assert_not_called()

    def test_invalid_linux_path_preserves_confirmed_record_and_all_files(self):
        self.generations()
        confirmed = self.esp / tablet.CLEANUP
        confirmed.write_text(self.record)
        self.menu.write_text(self.menu.read_text() + "\n[[entry]]\nid='other'\ntype='linux'\n"
                             "volume='linux_rootfs'\npath='/boot/../../Image'\n")
        def snapshot():
            return {p: p.read_bytes() for p in self.esp.rglob('*') if p.is_file()}
        before = snapshot()
        with redirect_stdout(io.StringIO()) as report:
            self.app.confirm_environment()
        self.assertIn('deferred', report.getvalue())
        self.assertEqual(confirmed.read_text(), self.record)
        self.assertEqual(snapshot(), before)

    def start_server(self):
        self.app.connect = Mock()
        self.app.read_esp = Mock(return_value={})
        self.app.bootstrap = Mock(return_value='/tmp/test')
        server = setup_server.Server(Mock(), installer=Mock(return_value=self.app))
        server.network_command = Mock()
        server.welcome = Mock(return_value={'screen': 'welcome'})
        with patch.object(setup_server, 'WRITER', self.root / 'writer'), \
                patch.object(setup_server, 'HOST', self.root / 'host'), patch('subprocess.Popen'), \
                patch('socket.create_connection', side_effect=AssertionError('offline')) as connect:
            server.start()
        connect.assert_not_called()
        self.app.bootstrap.assert_called_once_with()
        self.assertEqual(server.screen, 'welcome')
        return server

    def test_confirmation_protocol_error_does_not_disable_touch(self):
        self.generations()
        with patch.object(self.app, 'confirm_environment', side_effect=http.client.IncompleteRead(b'{')):
            self.start_server()
        self.app.ready_to_write.assert_not_called()

    def test_truncated_recovery_metadata_keeps_rollback_and_continues_update(self):
        self.generations()
        self.fetch.side_effect = http.client.IncompleteRead(b'{')
        server = self.start_server()
        self.fetch.assert_not_called()
        server.mode = 'update-installer'
        server.new_progress = server.show_progress = Mock()
        server.make = Mock()
        server.installer = server.make.return_value
        server.installer.boot_unmarked = True
        server.reserved = Mock(return_value=0)
        server.transaction()
        self.fetch.assert_called_once()
        server.installer.run.assert_called_once_with(confirmed=True)
        self.assertEqual(server.screen, 'done')
        self.assertTrue(server.retry_cleanup)
        self.app.ready_to_write.assert_not_called()
        self.assertTrue(all(p.is_dir() for p in self.folders))

    def test_lost_marker_offline_start_then_update_measures_freed_blocks(self):
        self.generations(large=True)
        app = self.app
        app.mode = 'update'
        app.table = tablet.new_table(factory(), app.args.layout, {})
        app.check_memory = app.check_power = app.owner = Mock()
        # Model a 278 MiB free ESP using actual allocated blocks on the fixture filesystem.
        def allocated():
            return sum(p.stat().st_blocks * 512 for p in self.esp.rglob('*') if p.is_file())
        capacity = allocated() + 278 * tablet.MIB
        readings = []
        def usage(root):
            self.assertEqual(root, self.esp)
            readings.append(capacity - allocated())
            return Mock(free=readings[-1])
        self.enterContext(patch.object(shutil, 'disk_usage', side_effect=usage))
        self.fetch.side_effect = tablet.ReleaseUnavailable('offline')
        server = self.start_server()
        self.fetch.assert_not_called()
        self.run_helper.assert_not_called()
        app.ready_to_write.assert_not_called()
        self.assertTrue(server.retry_cleanup)
        self.assertRaisesRegex(ValueError, 'Insufficient free ESP', app.prepare)
        self.assertTrue(all(p.is_dir() for p in self.folders))
        self.fetch.side_effect = None
        server.mode = 'update'
        server.make = Mock(return_value=Mock())
        server.new_progress = Mock(return_value=None)
        server.fail = Mock()
        server.show_progress = Mock()
        server.installer = server.make.return_value
        server.installer.run.side_effect = lambda **kwargs: app.prepare()
        # Stop immediately after the real gate, before unrelated system checks.
        sentinel = RuntimeError('passed capacity gate')
        with patch.object(tablet.identity, 'unpack', side_effect=sentinel):
            (self.esp / tablet.identity.FILE).touch()
            server.transaction()
            server.fail.assert_called_once_with('check', sentinel)
        self.assertFalse(server.retry_cleanup)
        self.assertEqual(list(self.folders[0].parent.iterdir()), self.folders[2:])
        self.fetch.assert_called_once_with(tablet.RELEASES_API + '/tags/v2.4.9', 4 * tablet.MIB)
        self.assertEqual(readings, [278 * tablet.MIB, capacity - allocated()])
        self.assertGreater(readings[-1], 320 * tablet.MIB)
        self.assertEqual(app.esp.call_args_list[-1].args, ())

    def test_installer_mode_requires_the_external_helper(self):
        with patch.object(tablet, 'SELF_IMAGE', self.root / 'not-present'), patch('subprocess.run') as command:
            self.assertRaisesRegex(ValueError, 'menu support', self.app.update_installer)
            command.assert_not_called()

    def test_apple_member_set_and_release(self):
        assembly['preflight']()
        self.assertEqual(assembly['macos_build'](), '26C62')
        _, members = assembly['apple_members']('26C62')
        self.assertEqual(set(members), {*assembly['APPLE'], 'KernelCache'})
        self.assertEqual(len(assembly['macos_release'].release()['system_sha256']), 64)
        self.assertRaises(ValueError, assembly['macos_release'].check_release, [])

    @unittest.skipUnless(os.environ.get('INSTALLER_LOOP_TEST') == '1', 'requires isolated Linux loop devices')
    def test_loop_store(self):
        backing = self.root / 'disk'
        size = 64 * GIB
        with backing.open('wb') as stream:
            stream.truncate(size)
        node = assembly['loop'](backing, 0, size)
        try:
            self.assertEqual(disk.size_of(node), size)
            pages = disk.store_pages(size)
            _, prefix = assembly['workspace_of'](size, pages)
            assembly['store_commit'](node, pages, (prefix, {pages - 1}))
            self.assertEqual(isc_volumes.read_blocks(backing, [0])[0], disk.store_header(pages, prefix + 1))
        finally:
            assembly['detach'](node)


class StockDevice(host.FakeSerial):
    """LUN0 is FakeSerial's GPT model. LUN4 and the mounted ESP are ordinary temporary files."""
    def __init__(self, root, images):
        super().__init__(host.stock_table(), images['boot_a'])
        self.root = root
        self.path(tablet.ESP_MOUNT).mkdir(parents=True)
        self.path('/run/abl-bootargs').write_text('hwid.project=9 androidboot.serialno=FIXTURE '
                                                  'androidboot.slot_suffix=_a androidboot.flash.locked=0')
        self.path('/proc').mkdir()
        self.path('/proc/meminfo').write_text('MemAvailable: 8388608 kB')
        self.path(tablet.LIVE).mkdir(parents=True)
        for name, data in images.items():
            self.path(tablet.LIVE + name).write_bytes(data)
        self.boot = self.path(tablet.LIVE + 'boot_a')
        self.on_enable = self.on_flush = lambda: None

    path = LocalSerial.path

    def run(self, command, **kwargs):
        if command == 'installer-device boot-info':
            self.live = {n: self.path(tablet.LIVE + n).read_bytes() for n in tablet.main.TRIPLET}
        if command.startswith('blockdev --getsize64 ' + CFG['disk']):
            n = int(command.split()[-1].removeprefix(CFG['disk']))
            return str(next(p.size for p in self.table.parts if p.number == n))
        result = super().run(command, **kwargs)
        if command == f'blockdev --setrw {self.boot}':
            self.on_enable()
        if command == f'blockdev --flushbufs {self.boot}':
            self.on_flush()
        return result


class StockBoot(unittest.TestCase):
    """Real v4 composition, AVB digests, backup, matching, menu publisher and final writes. No device I/O."""
    @classmethod
    def setUpClass(cls):
        cls.fw = host.Acceptance
        cls.fw.setUpClass()
        cls.addClassCleanup(cls.fw.tearDownClass)
        directory = cls.fw.board_toml.parent
        cls.images = {'boot_a': cls.fw.android_boot_bytes}
        # The host's dummy auxiliary footers have no hash descriptors. Seal both test partitions for real.
        vendor = bytearray(8192)
        struct.pack_into('<8sII', vendor, 0, b'VNDRBOOT', 4, 4096)
        struct.pack_into('<I', vendor, 24, 4096)
        struct.pack_into('<I', vendor, 2096, 2128)
        for part, data in [('init_boot', host.make_v4_android_raw(b'')), ('vendor_boot', vendor)]:
            path = directory / part
            path.write_bytes(data)
            subprocess.run([sys.executable, host.AVBTOOL, 'add_hash_footer', '--image', path,
                            '--partition_name', part, '--partition_size', str(128 << 10), '--salt', 'ab'], check=True)
            cls.images[part + '_a'] = path.read_bytes()
        cls.version = (REPO / 'VERSION').read_text().strip()
        image, doc, cls.parts = publisher.release(cls.version)
        sealed = directory / 'environment.img'
        host.HOOK['seal_boot_image'](image, host.BOOT_BYTES, None, host.AVBTOOL, sealed)
        cls.environment = sealed.read_bytes()
        doc['files']['installer.img'] = publisher.record(cls.environment)
        raw = json.dumps(doc).encode()
        cls.release = dict(version=cls.version, manifest=raw, manifest_sha256=sha(raw), sha256=sha(cls.environment),
                           image_url=f'{tablet.ASSETS}/v{cls.version}/installer.img')

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(redirect_stdout(io.StringIO()))
        self.shell = StockDevice(self.root, self.images)
        self.esp = self.shell.path(tablet.ESP_MOUNT)
        self.boot = self.shell.boot
        self.fb = host.FakeFastboot(self.shell)
        misc = self.root / 'misc'
        misc.write_bytes(bytes((32 << 10) + 64))
        self.enterContext(patch.object(tablet.stock_device, 'protected', return_value=misc))
        self.enterContext(patch.object(tablet.stock_device, 'source',
                                      lambda name, disk, **kw: self.shell.path(tablet.LIVE + name)))
        self.enterContext(patch.object(os, 'sync'))
        self.mark = self.enterContext(patch.object(tablet.main.boot_slot, 'request', return_value=True))
        self.enterContext(patch.object(tablet, 'SELF_IMAGE', publisher.SCRIPT))
        self.lookup = tablet.latest_release
        self.latest = self.enterContext(patch.object(tablet, 'latest_release', return_value=self.release))
        self.stage0 = self.fw.stage0_bytes
        self.uefi = self.fw.uefi_esp_bytes
        self.assemble = Mock(side_effect=self.build)
        self.assets = Mock(side_effect=self.select)
        self.sums = Mock()
        self.zero = Mock()
        self.module = dict(assembly, boot_assets=self.assets, assemble=self.assemble, release_sums=self.sums,
                           download=self.download, zero=self.zero)
        macos = assembly['macos_release']
        synthetic = dict(macos.release(), system_sha256=macos.system_code([]))
        self.enterContext(patch.object(macos, 'release', return_value=synthetic))
        self.owner_inputs()
        self.app = self.installer('install')

    def owner_inputs(self):
        owner = tablet.owner_inputs
        cache = tablet.esp_firmware.CACHE
        directory = self.root / 'owner'
        firmware = directory / 'piano-firmware'
        pins = []
        for entry in cache['pins']():
            rel = entry['path']
            data = ('test ' + rel).encode()
            (firmware / rel).parent.mkdir(parents=True, exist_ok=True)
            (firmware / rel).write_bytes(data)
            pins.append(dict(path=rel, size=len(data), sha256=sha(data)))
        self.enterContext(patch.dict(cache, pins=lambda: pins))
        self.enterContext(patch.dict(cache['stage_esp'].__globals__, pins=lambda: pins))
        self.enterContext(patch.object(owner.firmware_cache, 'pins', return_value=pins))
        (firmware / 'COMPLETE').write_text(json.dumps(cache['inventory'](pins), sort_keys=True))
        self.enterContext(patch.object(owner, 'OWNER', directory))
        self.enterContext(patch.object(owner, 'FIRMWARE', firmware))
        self.enterContext(patch.object(owner.calibration, 'device', return_value=('fixture', 'boe')))
        fields = [26, 1, 10, 20, *range(40), *range(60)]
        (directory / 'electrodes').write_text(' '.join(map(str, fields)))
        pack = directory / 'pack'
        pack.write_bytes(host.VALID_PACK)
        self.enterContext(patch.object(owner, 'sensors_for', return_value=(pack, sha(host.VALID_PACK))))

    def installer(self, mode):
        work = Path(tempfile.mkdtemp(dir=self.root))
        app = tablet.TabletInstaller(mode, 'android-macos', work=work, shell=self.shell,
                                     fastboot=self.fb, assembly=self.module)
        app.board_toml, app.gop_toml = self.fw.board_toml, self.fw.gop_toml
        app.power = lambda: (70, True)
        return app

    def download(self, url, path, progress, check, size, *, opener):
        self.assertEqual(url, self.release['image_url'])
        path.write_bytes(self.environment)
        check(path)

    def select(self, directory, *args):
        directory.mkdir()
        stage, uefi = directory / 'stage0.bin', directory / 'uefi-esp.img'
        stage.write_bytes(self.stage0)
        uefi.write_bytes(self.uefi)
        return dict(stage0=stage, uefi_esp=uefi)

    def build(self, device, layout, account, *args, out, **kwargs):
        # Substitute a tiny synthetic inventory for APFS and Apple downloads, preserving the real ESP layout and checks.
        self.assertEqual(validate(self.shell.table), layout.removeprefix('android-'))
        files = self.select(out)
        size = disk.store_pages(self.shell.table.part(MACOS_NAME).size) * SECTOR
        record = assembly['macos_release'].version_record(self.version, [], size)
        geometry = {name: dict(offset=a, size=b) for name, (a, b) in zip(('isc', 'main'), disk.geometry(size))}
        scan = {}
        for name, data in [('disk.json', json.dumps(geometry)), ('root-inventory.json', '{"records":[]}'),
                           ('recipe.toml', '[settings]'), ('apple.trustcache', 'fixture')]:
            scan[name] = out / name
            scan[name].write_text(data)
        (out / 'UniXNU.efi').write_bytes(b'loader')
        (out / 'Ext4Dxe.efi').write_bytes(b'ext4')
        (out / 'payload').write_bytes(b'macOS payload')
        assembly['esp_tree'](out / 'esp', layout, out, out / 'payload', record, scan)
        assembly['bind_scan'](out / 'esp', record)
        return dict(files=files, version=record, esp=out / 'esp')

    def check_esp(self, deferred=False):
        backup = self.esp / 'EFI/piano-installer/backup'
        self.assertEqual((backup / 'gpt.bin').read_bytes(), b'fixture-gpt-backup')
        record = json.loads((backup / 'backup.json').read_bytes())
        self.assertEqual(record['gpt_sha256'], tablet.main.digest(backup / 'gpt.bin'))
        self.assertEqual(record['android_source'], 'current-stock-layout')
        for name, data in self.images.items():
            path = backup / 'android' / (name + '.img')
            self.assertEqual(path.read_bytes(), data)
            self.assertEqual(record['android'][name], dict(bytes=len(data), sha256=sha(data)))
        self.assertEqual((self.esp / tablet.BOOT).read_bytes(), b'macOS payload')
        self.assertEqual((self.esp / 'EFI/UniXNU/UniXNU.efi').read_bytes(), b'loader')
        self.assertEqual((self.esp / tablet.sensors.PACK).read_bytes(), host.VALID_PACK)
        menu = (self.esp / tablet.main.MENU).read_text()
        selected = tablet.main.menu_config.installer_directory(menu)
        if deferred:
            self.assertIsNone(selected)
            self.assertFalse((self.esp / 'EFI/installer').exists())
            self.assertFalse((self.esp / tablet.PENDING).exists())
            return
        self.assertEqual(selected, f'EFI/installer/{self.version}-' + self.release['manifest_sha256'])
        for name, data in self.parts.items():
            self.assertEqual((self.esp / selected / name).read_bytes(), data)

    def test_only_a_complete_verified_backup_enables_restore(self):
        self.app.connect()
        self.app.prepare()
        self.app.sums = self.sums()
        self.app.preflight_hook()
        self.app.table = self.app.target
        self.app.existing = validate(self.app.table)
        self.app.esp = lambda: nullcontext(self.esp)
        put = tablet.put
        payloads = {'table.txt', 'gpt.bin', *('android/' + name + '.img' for name in self.images)}

        def interrupt(root, rel, source):
            put(root, rel, source)
            if rel == tablet.BACKUP + '/' + name:
                raise CutPower

        def corrupt(root, rel, source):
            put(root, rel, source)
            if rel == tablet.BACKUP + '/' + name:
                (root / rel).write_bytes(b'corrupt')

        for name in sorted(payloads):
            for inject, error in ((interrupt, CutPower), (corrupt, ValueError)):
                with self.subTest(name=name, fault=inject.__name__), patch.object(tablet, 'put', inject):
                    self.assertRaises(error, self.app.publish_backup, self.esp)
                    esp = self.app.read_esp()
                    self.assertFalse(esp['backup'])
                    self.assertNotIn('restore-android', self.app.modes(esp))
                    shutil.rmtree(self.esp / tablet.BACKUP)
        name = 'backup.json'
        with patch.object(tablet, 'put', interrupt):
            self.assertRaises(CutPower, self.app.publish_backup, self.esp)
        self.assertIn('restore-android', self.app.modes(self.app.read_esp()))
        self.app.verify_backup(self.esp / tablet.BACKUP)

    def offline_install(self):
        self.app.events = Mock()
        self.app.run(confirmed=True)
        self.app.events.installer_deferred.assert_called_once()
        self.assertIs(self.assemble.call_args.kwargs['fingerprint'], tablet.owner_inputs.fingerprint)
        self.check_esp(deferred=True)
        self.assertEqual(self.boot.read_bytes(), self.fw.hooked_android_boot)
        self.assertFalse((self.esp / tablet.STATE).exists())
        self.mark.assert_called_once()

    def test_fresh_embedded_zero_github_requests(self):
        bundle = EmbeddedRelease()
        self.addCleanup(bundle.doCleanups)
        bundle.setUp()
        self.assertEqual(len(list(bundle.dist.iterdir())), 6)
        self.module['preflight'] = Mock()
        self.module['release_sums'] = assembly['release_sums']

        def select(work, sums, progress):
            files = assembly['boot_assets'](work, sums, progress)
            # Replace the tiny hydrated boot inputs with the stock fixture's matching payloads.
            files['stage0'].write_bytes(self.stage0)
            files['uefi_esp'].write_bytes(self.uefi)
            return files

        self.assets.side_effect = select
        self.latest.side_effect = self.lookup
        self.offline_install()
        self.assets.assert_called_once()
        self.latest.assert_not_called()
        bundle.net.assert_not_called()

    def test_fresh_dns_failure(self):
        self.latest.side_effect = self.lookup
        with patch('urllib.request.urlopen', side_effect=urllib.error.URLError(socket.gaierror())):
            self.offline_install()

    def test_fresh_image_connect_timeout(self):
        self.module['download'] = assembly['download']
        with patch('urllib.request.urlopen', side_effect=TimeoutError()):
            self.offline_install()

    def assert_stock(self):
        self.assertEqual(validate(self.shell.table), 'stock')
        self.assertEqual(self.boot.read_bytes(), self.images['boot_a'])
        self.assemble.assert_not_called()
        self.mark.assert_not_called()

    def test_fresh_http_errors_stop_before_partition(self):
        self.latest.side_effect = self.lookup
        self.module['download'] = assembly['download']
        assets = [dict(name=name, browser_download_url=f'{tablet.ASSETS}/v{self.version}/{name}',
                       digest='sha256:' + digest) for name, digest in (
                           ('PREBUILT-SHA256SUMS', sha(b'index')), ('installer.img', self.release['sha256']),
                           (tablet.RELEASE_MANIFEST, self.release['manifest_sha256']))]
        api = json.dumps(dict(tag_name='v' + self.version, assets=assets)).encode()
        for code in (404, 503):
            for step in range(3):
                replies = [io.BytesIO(body) for body in [api, self.release['manifest']][:step]]
                for reply in replies:
                    reply.url = 'https://github.com/'
                replies.append(urllib.error.HTTPError('https://github.com/', code, 'failed', {}, None))
                self.addCleanup(replies[-1].close)
                with self.subTest(code=code, step=step), patch('urllib.request.urlopen', side_effect=replies) as net:
                    self.assertRaises(urllib.error.HTTPError, self.installer('install').run, confirmed=True)
                    self.assertEqual(net.call_count, step + 1)
                    self.assert_stock()

    def test_fresh_interrupted_image_stops_before_partition(self):
        self.module['download'] = assembly['download']
        for end, error in [(ConnectionResetError(), ConnectionResetError), (b'', ValueError)]:
            reply = io.BytesIO()
            reply.status, reply.url = 200, self.release['image_url']
            reply.read = Mock(side_effect=[self.environment[:100], end])
            with self.subTest(end=end), patch('urllib.request.urlopen', return_value=reply):
                self.assertRaises(error, self.installer('install').run, confirmed=True)
                self.assertEqual(reply.read.call_count, 2)
                self.assert_stock()

    def test_fresh_local_manifest_timeout_stops_before_partition(self):
        with patch.object(self.app, 'create_file', side_effect=TimeoutError()) as create:
            self.assertRaises(TimeoutError, self.app.run, confirmed=True)
            create.assert_called_once_with(tablet.RELEASE_MANIFEST)
        self.assert_stock()

    def test_installer_update_timeout_still_stops(self):
        app = self.installer('update-installer')
        app.target_release = self.release
        app.current = {'boot_a': dict(bytes=len(self.environment))}
        self.module['download'] = assembly['download']
        app.ready_to_write = Mock()
        with patch('urllib.request.urlopen', side_effect=TimeoutError()):
            self.assertRaises(tablet.ReleaseUnavailable, app.update_installer)
        app.ready_to_write.assert_not_called()

    def test_fresh_invalid_release_stops_before_partition(self):
        for error in (urllib.error.URLError(ssl.SSLCertVerificationError()), urllib.error.URLError('unknown'),
                      PermissionError(), InterruptedError()):
            with self.subTest(error=error):
                self.latest.side_effect = self.lookup
                with patch('urllib.request.urlopen', side_effect=error):
                    self.assertRaises(type(error), self.installer('install').run, confirmed=True)
        self.latest.side_effect = None
        for release in (None, dict(self.release, manifest=b'{}'),
                        dict(self.release, manifest=b'{}', manifest_sha256=sha(b'{}'))):
            self.latest.return_value = release
            self.assertRaises(ValueError, self.installer('install').run, confirmed=True)
        self.latest.return_value = self.release
        self.environment = b'X' + self.environment[1:]
        self.assertRaisesRegex(ValueError, 'Unverified installer image', self.app.run, confirmed=True)
        self.assert_stock()

    def test_offline_first_hook_still_checks_esp(self):
        self.latest.side_effect = self.lookup
        self.enterContext(patch('urllib.request.urlopen', side_effect=TimeoutError()))
        commit = self.app.commit_first_hook

        def corrupt(tree):
            for rel in (tablet.BACKUP + '/gpt.bin', tablet.BOOT, 'EFI/UniXNU/UniXNU.efi',
                        tablet.VERSION, tablet.main.MENU):
                path = self.esp / rel
                original = path.read_bytes()
                with self.subTest(rel=rel):
                    path.write_bytes(b'corrupt')
                    self.assertRaises(ValueError, commit, tree)
                    path.write_bytes(original)
            menu = self.esp / tablet.main.MENU
            menu.write_text(tablet.main.menu_config.set_installer(
                menu.read_text(), f'EFI/installer/{self.version}-' + self.release['manifest_sha256']))
            commit(tree)

        self.app.commit_first_hook = corrupt
        self.assertRaisesRegex(ValueError, 'Unexpected installer', self.app.run, confirmed=True)
        self.assertEqual(self.boot.read_bytes(), self.images['boot_a'])
        self.mark.assert_not_called()
        self.assertRaises(tablet.ReleaseUnavailable, self.installer('install').run, confirmed=True)

    def test_fresh_stock_commits_before_one_verified_boot_write(self):
        def before_write():
            self.check_esp()
            self.assertEqual(self.boot.read_bytes(), self.images['boot_a'])
            self.assertEqual(json.loads((self.esp / tablet.STATE).read_bytes())['phase'], 'boot')
            self.mark.assert_not_called()

        self.shell.on_enable = before_write
        self.app.run(confirmed=True)
        self.assertEqual(self.boot.read_bytes(), self.fw.hooked_android_boot)
        self.assertEqual(self.shell.commands.count(f'blockdev --setrw {self.boot}'), 1)
        self.assertEqual(self.shell.commands.count(f'blockdev --flushbufs {self.boot}'), 1)
        self.assertIn(f'blockdev --setro {self.boot}', self.shell.commands)
        self.assertFalse((self.esp / tablet.STATE).exists())
        self.mark.assert_called_once()
        self.check_esp()

    def test_failed_boot_readback_restores_esp_original_and_resumes(self):
        writes = []

        def after_write():
            writes.append(self.boot.read_bytes())
            if len(writes) == 1:
                self.boot.write_bytes(b'short readback')
                shutil.rmtree(self.app.work / 'backup')

        self.shell.on_flush = after_write
        with self.assertRaisesRegex(ValueError, 'restored and verified'):
            self.app.run(confirmed=True)
        self.assertEqual(writes, [self.fw.hooked_android_boot, self.images['boot_a']])
        self.assertEqual(self.boot.read_bytes(), self.images['boot_a'])
        self.assertIn(f'blockdev --setro {self.boot}', self.shell.commands)
        self.mark.assert_not_called()
        self.check_esp()
        shutil.rmtree(self.app.work)
        self.installer('install').run(confirmed=True)
        self.assertEqual(writes[-1], self.fw.hooked_android_boot)
        self.assertFalse((self.esp / tablet.STATE).exists())
        self.assertEqual(self.zero.call_count, 3)  # Only the first pass erases Android and NVRAM.

    def test_partial_write_restores_original_before_reprotecting(self):
        opened = Path.open
        writes = []

        def intercept(path, mode='r', *args, **kwargs):
            stream = opened(path, mode, *args, **kwargs)
            if path == self.boot and mode == 'r+b':
                writes.append(mode)
                if len(writes) == 1:
                    write = stream.write
                    stream.write = lambda data: write(data[:-1])
            return stream

        with patch.object(Path, 'open', intercept), self.assertRaisesRegex(ValueError, 'restored and verified'):
            self.app.run(confirmed=True)
        self.assertEqual(len(writes), 2)
        self.assertEqual(self.boot.read_bytes(), self.images['boot_a'])
        flush = self.shell.commands.index(f'blockdev --flushbufs {self.boot}')
        self.assertEqual(self.shell.commands[flush + 1], f'blockdev --setro {self.boot}')
        self.mark.assert_not_called()

    def test_rollback_readback_failure_holds_the_ram_session(self):
        def corrupt():
            self.boot.write_bytes(b'bad readback')

        self.shell.on_flush = corrupt
        with self.assertRaisesRegex(ValueError, 'Boot rollback failed'):
            self.app.run(confirmed=True)
        self.assertTrue(self.shell.path(tablet.main.boot_slot.HOLD).is_file())
        self.assertEqual(self.shell.commands.count(f'blockdev --flushbufs {self.boot}'), 2)
        self.assertIn(f'blockdev --setro {self.boot}', self.shell.commands)
        self.mark.assert_not_called()
        self.check_esp()

    def test_esp_damage_after_publishing_prevents_first_hook(self):
        publish = self.app.publish_environment

        def damage(root, *args):
            publish(root, *args)
            (root / tablet.BACKUP / 'gpt.bin').write_bytes(b'corrupt')

        self.app.publish_environment = damage
        self.assertRaisesRegex(ValueError, 'GPT backup differs', self.app.run, confirmed=True)
        self.assertEqual(self.boot.read_bytes(), self.images['boot_a'])
        self.assertNotIn(f'blockdev --setrw {self.boot}', self.shell.commands)
        self.mark.assert_not_called()

    def test_power_cut_after_final_readback_never_rewrites_boot(self):
        self.mark.side_effect = CutPower()
        self.assertRaises(CutPower, self.app.run, confirmed=True)
        self.assertEqual(self.boot.read_bytes(), self.fw.hooked_android_boot)
        shutil.rmtree(self.app.work)
        self.mark.side_effect = None
        self.installer('install').run(confirmed=True)
        self.assertFalse((self.esp / tablet.STATE).exists())
        self.assertEqual(self.shell.commands.count(f'blockdev --setrw {self.boot}'), 1)
        self.assertEqual(self.zero.call_count, 3)

    def test_avb_boot_version_survives_a_zero_header_version(self):
        raw = bytearray(host.make_v4_android_raw(self.fw.android_kernel))
        struct.pack_into('<I', raw, 16, 0)
        props = {'com.android.build.boot.os_version': '16', 'com.android.build.boot.security_patch': '2026-07-01'}
        meta = dict(rollback_index=7, rollback_index_location=1, flags=0, props=props)
        host.HOOK['seal_boot_image'](raw, host.BOOT_BYTES, meta, host.AVBTOOL, self.boot)
        self.app.args.layout = 'android-linux-macos'

        def verify_before_cleanup(*args, **kwargs):
            self.assertTrue(self.app.keeps_boot(self.boot))
            return True

        self.mark.side_effect = verify_before_cleanup
        self.app.run(confirmed=True)
        self.mark.assert_called_once()
        avb = host.HOOK['parse_avb_footer'](self.boot.read_bytes())
        self.assertEqual({k: avb[k] for k in meta}, meta)
        self.assertEqual((self.esp / 'EFI/UniXNU/Ext4Dxe.efi').read_bytes(), b'ext4')

    def test_reject_resealed_hook_with_different_avb_before_partition(self):
        compose = self.app.compose_boot_target

        def wrong_version(size):
            target = compose(size)
            data = target.read_bytes()
            avb = host.HOOK['parse_avb_footer'](data)
            avb['props']['com.android.build.boot.os_version'] = '13'
            host.HOOK['seal_boot_image'](data[:avb['original_size']], size, avb, host.AVBTOOL, target)
            return target

        self.app.compose_boot_target = wrong_version
        self.assertRaisesRegex(ValueError, 'AVB metadata differs', self.app.run, confirmed=True)
        self.assert_no_write()

    def test_slot_change_before_partition_requires_host_recovery(self):
        def flip_slot(*args, **kwargs):
            self.fb.slot_vars = {'current-slot': 'b'}
            return self.release

        self.latest.side_effect = flip_slot
        self.assertRaisesRegex(ValueError, 'wrong slot', self.app.run, confirmed=True)
        self.assert_no_write()

    def test_hooked_stock_hands_off_before_setup_or_network(self):
        self.boot.write_bytes(self.fw.hooked_android_boot)
        sent = []
        service = setup_server.Server(lambda line: sent.append(json.loads(line)), installer=lambda _: self.app, mark=Mock())
        with patch.object(setup_server, 'HOST', str(self.root / 'host')), \
                patch.object(setup_server, 'WRITER', str(self.root / 'writer')), \
                patch.object(service, 'network_command') as network, patch.object(self.app, 'bootstrap') as bootstrap:
            service.start()
            for action in ('mode', 'check_update', 'default_account', 'confirm'):
                service.handle(dict(action=action, value='install'))
            self.assertEqual(sent, [dict(screen='android_backup')])
            self.assertFalse(self.app.modes(service.esp))
            bootstrap.assert_not_called()
            network.assert_not_called()
        self.assertRaisesRegex(ValueError, '--android-backup', self.app.run, confirmed=True)
        self.sums.assert_not_called()
        self.assets.assert_not_called()
        self.latest.assert_not_called()
        self.assert_no_write()

    def assert_no_write(self):
        self.assertFalse(any('--setrw' in cmd or '--set-alignment' in cmd for cmd in self.shell.commands))
        self.assemble.assert_not_called()
        self.zero.assert_not_called()
        self.mark.assert_not_called()

    def test_reinstall_keeps_identical_hook_and_rejects_different_firmware(self):
        self.app.run(confirmed=True)
        identity = (self.esp / tablet.identity.FILE).read_bytes()
        self.shell.commands.clear()
        self.installer('reinstall-macos').run(confirmed=True)
        self.assertFalse(any(str(self.boot) in cmd for cmd in self.shell.commands))
        self.assertEqual((self.esp / tablet.identity.FILE).read_bytes(), identity)
        self.assertEqual(self.boot.read_bytes(), self.fw.hooked_android_boot)
        self.latest.assert_called_once()
        self.check_esp()
        self.assemble.reset_mock()
        self.zero.reset_mock()
        self.mark.reset_mock()
        self.shell.commands.clear()
        self.shell.fail_backup = True
        self.assertRaisesRegex(ValueError, 'Incomplete boot_a', self.installer('reinstall-macos').run, confirmed=True)
        self.assert_no_write()
        self.shell.fail_backup = False
        self.stage0 = b'\0' + self.stage0[1:]
        self.assertRaisesRegex(ValueError, 'target UEFI trial', self.installer('reinstall-macos').run, confirmed=True)
        self.assert_no_write()
        self.stage0 = self.fw.stage0_bytes
        self.uefi = self.uefi.replace(b'bootshim', b'diffshim')
        self.assertRaisesRegex(ValueError, 'target UEFI trial', self.installer('reinstall-macos').run, confirmed=True)
        self.assert_no_write()

    def test_update_rereads_and_retains_only_matching_installed_hook(self):
        for match in (False, True):
            root = self.root / str(match)
            live = root / (tablet.LIVE + 'boot_a').lstrip('/')
            live.parent.mkdir(parents=True)
            data = self.fw.hooked_android_boot
            live.write_bytes(data)
            esp = root / 'run/esp'
            (esp / tablet.BOOT).parent.mkdir(parents=True)
            (esp / tablet.BOOT).write_bytes(b'old')
            if match:
                local_update(root, firmware=self.fw)
                self.assertNotEqual((esp / tablet.BOOT).read_bytes(), b'old')
            else:
                changed = b'\0' + self.fw.stage0_bytes[1:]
                with patch.object(self.fw, 'stage0_bytes', changed), self.assertRaisesRegex(ValueError, 'target UEFI trial'):
                    local_update(root, firmware=self.fw)
                self.assertEqual([esp / tablet.BOOT], [p for p in esp.rglob('*') if p.is_file()])
            self.assertEqual(live.read_bytes(), data)

    def test_bad_stock_triplet_or_owner_data_stops_before_writes(self):
        for name in tablet.main.TRIPLET:
            with self.subTest(name=name):
                path = self.shell.path(tablet.LIVE + name)
                data = self.images[name]
                path.write_bytes(data[:4096] + bytes([data[4096] ^ 1]) + data[4097:])
                self.assertRaisesRegex(ValueError, 'AVB|Damaged', self.installer('install').run, confirmed=True)
                path.write_bytes(data)
        self.shell.fail_backup = True
        self.assertRaisesRegex(ValueError, 'Incomplete boot_a', self.installer('install').run, confirmed=True)
        self.shell.fail_backup = False
        owner = tablet.owner_inputs
        for path in (owner.OWNER / 'electrodes', owner.OWNER / 'pack', next(p for p in owner.FIRMWARE.rglob('*') if p.is_file())):
            with self.subTest(path=path):
                data = path.read_bytes()
                path.write_bytes(b'bad')
                self.assertRaises(ValueError, self.installer('install').run, confirmed=True)
                path.write_bytes(data)
        self.assert_no_write()



class Scratch(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.object(tempfile, 'tempdir', str(self.root)))

    def test_late_account_link_and_caller_file_survive_interrupt(self):
        caller = self.root / 'caller'
        caller.mkdir()
        target = self.root / 'private'
        target.write_bytes(b'owner')
        link = caller / 'account.toml'
        app = tablet.TabletInstaller('install', work=caller, shell=Mock())
        app.connect = lambda: link.symlink_to(target)
        app.prepare = app.ready_to_write = Mock()
        app.assembly_module = dict(assembly, release_sums=Mock(), assemble=Mock())
        app.preflight_hook = app.partition = Mock()
        app.installed_layout = Mock(return_value=False)
        app.fetch_environment = Mock()
        app.device = Mock(side_effect=KeyboardInterrupt)
        with patch.object(tablet, 'require_helper'), patch.object(tablet, 'latest_release'), \
                patch.object(tablet, 'recipe', return_value='account'):
            self.assertRaises(KeyboardInterrupt, app.run, confirmed=True)
        self.assertEqual(target.read_bytes(), b'owner')
        self.assertTrue(link.is_symlink())
        self.assertEqual(list(caller.iterdir()), [link])

    def test_replacement_backup_tree_survives(self):
        app = tablet.TabletInstaller('install', shell=Mock())
        original = app.work
        original.rename(self.root / 'moved')
        backup = original / 'backup'
        backup.mkdir(parents=True)
        (backup / 'gpt.bin').write_bytes(b'owner')
        app.cleanup()
        self.assertEqual((backup / 'gpt.bin').read_bytes(), b'owner')
        self.assertTrue((self.root / 'moved').is_dir())

    def test_setup_swap_before_manifest_write(self):
        entry, raw, files = Tablet.environment_release(self, '1.4.0')
        with patch.object(tablet, 'release_bytes', side_effect=[json.dumps(entry).encode(), raw]):
            release = tablet.latest_release(version='1.4.0')
        owner = self.root / 'owner'
        owner.write_bytes(b'private')
        app = tablet.TabletInstaller('update-installer', shell=Mock(), target_release=release)
        app.current = {'boot_a': dict(bytes=len(files['installer.img']))}
        app.connect = app.ready_to_write = Mock()
        app.assembly_module = dict(Progress=assembly['Progress'], download=Mock(side_effect=KeyboardInterrupt))

        def swap():
            app.work.rename(self.root / 'moved')
            app.work.mkdir()
            (app.work / tablet.RELEASE_MANIFEST).symlink_to(owner)

        app.prepare = swap
        with patch.object(tablet, 'require_helper'):
            self.assertRaises(KeyboardInterrupt, app.run, confirmed=True)
        self.assertEqual(owner.read_bytes(), b'private')
        self.assertEqual((self.root / 'moved' / tablet.RELEASE_MANIFEST).read_bytes(), raw)

    def test_backup_only_swap_before_cleanup(self):
        app = tablet.TabletInstaller('install', shell=Mock())
        backup = app.work / 'backup'
        backup.mkdir()
        (backup / 'gpt.bin').write_bytes(b'original')
        backup.rename(self.root / 'saved')
        backup.mkdir()
        (backup / 'gpt.bin').write_bytes(b'owner')
        app.cleanup()
        self.assertEqual((backup / 'gpt.bin').read_bytes(), b'owner')
        self.assertEqual((self.root / 'saved/gpt.bin').read_bytes(), b'original')

    def test_swap_empty_backup_during_cleanup(self):
        app = tablet.TabletInstaller('install', shell=Mock())
        backup = app.work / 'backup'
        backup.mkdir()
        scan = os.scandir

        def swap(fd):
            if os.path.samestat(os.fstat(fd), backup.stat()):
                backup.rename(self.root / 'moved')
                backup.mkdir()
            return scan(fd)

        with patch.object(os, 'scandir', swap):
            app.cleanup()
        self.assertTrue((self.root / 'moved').is_dir())
        self.assertTrue(backup.is_dir())

    def test_corrupt_deflate_and_full_disk_retry(self):
        import errno
        import zlib
        data = b'good'
        compressed = zlib.compress(data, wbits=-15)
        member = dict(file='kernel', method=8, compressed=len(compressed), bytes=len(data),
                      crc32=f'{zlib.crc32(data):08x}', sha256=sha(data))
        fetch = assembly['_fetch_inputs']()
        for fault in (zlib.error, OSError):
            with self.subTest(fault=fault):
                cache = self.root / fault.__name__
                cache.mkdir()
                part, state = cache / 'kernel.part', cache / 'kernel.part.json'
                part.write_bytes(b'\xff' * len(compressed) if fault is zlib.error else compressed)
                state.write_text('complete')

                def download(*args):
                    if not part.exists():
                        part.write_bytes(compressed)
                        state.write_text('complete')
                    return part

                def full_disk(path, mode):
                    stream = open(path, mode)
                    if mode == 'wb':
                        with stream:
                            stream.write(b'partial')
                        raise OSError(errno.ENOSPC, 'full')
                    return stream

                with patch.dict(assembly['download_member'].__globals__, _fetch_inputs=lambda: dict(fetch, download=download)):
                    finish = fetch['finish']
                    args = (None, member, cache, Mock())
                    with patch.dict(finish.__globals__, open=full_disk) if fault is OSError else nullcontext():
                        self.assertRaises(fault, assembly['download_member'], *args)
                    self.assertEqual(set(cache.iterdir()), set() if fault is zlib.error else {part, state})
                    self.assertEqual(assembly['download_member'](*args).read_bytes(), data)
                    self.assertEqual(list(cache.iterdir()), [cache / 'kernel'])

    def test_transaction_and_cache_lifetimes(self):
        cache = tablet.UpdateDownloads()
        self.addCleanup(cache.clear)
        retained = cache.directory(('release', 'digest'))
        for fault in (KeyboardInterrupt, InterruptedError, ValueError, SystemExit, None):
            with self.subTest(fault=fault):
                app = tablet.TabletInstaller('update', shell=Mock(), update_downloads=cache)
                (app.work / 'account.toml').touch()
                app.connect = app.prepare = app.ready_to_write = Mock()
                app.assembly_module = dict(release_sums=Mock())
                app.update = Mock(side_effect=fault)
                with self.assertRaises(fault) if fault else self.subTest(success=True):
                    app.run(confirmed=True)
                app.channel.run.assert_called_once_with('sync && blockdev --setro ' + tablet.CFG['disk'])
                self.assertFalse(app.work.exists())
                self.assertEqual(retained.exists(), fault is not None)
                app.cleanup()
        self.assertEqual(list(self.root.iterdir()), [])

    def test_init_failure_unconfirmed_and_early_abort(self):
        with patch.object(tablet.main.Installer, '__init__', side_effect=KeyboardInterrupt):
            self.assertRaises(KeyboardInterrupt, tablet.TabletInstaller, 'install')
        app = tablet.TabletInstaller('install')
        self.assertRaises(ValueError, app.run)
        app = tablet.TabletInstaller('install')
        app.connect = Mock(side_effect=InterruptedError)
        self.assertRaises(InterruptedError, app.run, confirmed=True)
        self.assertEqual(list(self.root.iterdir()), [])

    def test_caller_work_and_output_are_never_replaced(self):
        caller = self.root / 'caller'
        caller.mkdir()
        sentinel = caller / 'installer.img'
        sentinel.write_bytes(b'private')
        for fault in (None, KeyboardInterrupt, OSError):
            app = tablet.TabletInstaller('update-installer', work=caller, shell=Mock())
            app.connect = app.prepare = app.ready_to_write = Mock()

            def write():
                (app.work / sentinel.name).write_bytes(b'new')
                if fault:
                    raise fault()

            app.update_installer = write
            with self.assertRaises(fault) if fault else self.subTest(success=True):
                app.run(confirmed=True)
            self.assertEqual(list(caller.iterdir()), [sentinel])
            self.assertEqual(sentinel.read_bytes(), b'private')
        self.assertRaisesRegex(ValueError, 'empty output', assembly['update'], caller, 'android-macos', caller, out=caller)
        self.assertEqual(sentinel.read_bytes(), b'private')

    def test_still_mounted_downloads_refuse_recursive_cleanup(self):
        app = tablet.TabletInstaller('install')
        with patch('os.path.ismount', return_value=True):
            self.assertRaisesRegex(ValueError, 'still mounted', app.cleanup)
        self.assertTrue(app.work.exists())
        app.cleanup()


class Retry(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.object(tempfile, 'tempdir', str(self.root)))
        self.cache = tablet.UpdateDownloads()
        self.addCleanup(self.cache.clear)
        self.downloads = self.root / 'caller'
        for name in ('work', 'build', 'prebuilt', 'KernelCache'):
            path = self.downloads / name
            path.mkdir(parents=True)
            (path / 'keep').write_bytes(b'owner')
        self.sums = self.root / 'sums'
        self.sums.write_text('release A')
        self.esp = self.root / 'esp'
        scan = self.esp / assembly['SCAN']
        scan.mkdir(parents=True)
        size = 64 * GIB
        geometry = {name: dict(offset=a, size=b) for name, (a, b) in zip(('isc', 'main'), disk.geometry(size))}
        for name, data in [('disk.json', json.dumps(geometry)), ('root-inventory.json', '{"records":[]}'),
                           ('recipe.toml', '[settings]'), ('apple.trustcache', 'fixture')]:
            (scan / name).write_text(data)
        release = assembly['macos_release']
        self.pin = dict(release.release(), system_sha256=release.system_code([]))
        self.enterContext(patch.object(release, 'release', return_value=self.pin))
        self.record = release.version_record('old', [], size)
        assembly['bind_scan'](self.esp, self.record)
        self.member = dict(file='KernelCache', bytes=4, compressed=4, sha256=sha(b'good'))
        (self.root / 'KernelCache').write_bytes(b'good')
        self.fetch = Mock(wraps=assembly['_get'])
        self.collect = Mock(side_effect=KeyboardInterrupt)
        self.version = self.root / 'VERSION'
        self.version.write_text('1')
        self.enterContext(patch.dict(assembly['update'].__globals__, REPO=self.root,
                                     _build=lambda: dict(PIN=dict(desktop_collection=dict(build='26C62'))),
                                     apple_members=lambda build: ('offline', dict(KernelCache=self.member)),
                                     prebuilt=self.prebuilt, _get=self.fetch, desktop_dir=Mock(),
                                     _layouts=lambda: {'android-macos': ['macos']},
                                     project_image=lambda *args: self.sums, base_collection=Mock(),
                                     collection=self.collect, boot_files=lambda *args: (self.sums, self.sums)))
        self.enterContext(patch.object(assembly['runpy'], 'run_path', return_value=dict(desktop_recipe=Mock())))
        self.enterContext(patch.object(assembly['trust_gate'], 'scan', return_value=dict(records=[])))
        self.enterContext(patch.object(assembly['trust_gate'], 'make_trust', return_value=b'cache'))
        self.enterContext(patch.object(disk, 'empty_seed'))

    def prebuilt(self, source, sums, cache, output, progress):
        cache.mkdir(exist_ok=True)
        self.assertFalse((output / 'stage0.bin').exists())
        for name in ('stage0.bin', 'UniXNU.efi'):
            (output / name).write_bytes(b'stage')

    def attempt(self):
        return assembly['update'](self.esp, 'android-macos', self.downloads, cache=self.cache,
                                  sums=self.sums, apple_mirror=self.root)

    def test_bounded_retries_rehash_rotate_and_publish(self):
        for fault in (KeyboardInterrupt, InterruptedError, ValueError, OSError) * 3:
            self.collect.side_effect = fault
            self.assertRaises(fault, self.attempt)
            self.assertEqual(len(list(self.root.glob('piano-update-*'))), 1)
            self.assertEqual(list(self.root.glob('piano-assembly-*')), [])
            self.assertEqual(len(list(self.downloads.iterdir())), 4)
        self.assertEqual(self.fetch.call_count, 1)
        cached = next(self.root.glob('piano-update-*'))
        (cached / 'KernelCache').write_bytes(b'evil')
        self.assertRaises(OSError, self.attempt)
        self.assertEqual((cached / 'KernelCache').read_bytes(), b'good')
        self.assertEqual(self.fetch.call_count, 2)
        for count, path in enumerate((self.sums, self.version), 3):
            path.write_text('changed')
            self.assertRaises(OSError, self.attempt)
            self.assertFalse(cached.exists())
            cached = next(self.root.glob('piano-update-*'))
            self.assertEqual(self.fetch.call_count, count)
        self.collect.side_effect = None
        result = self.attempt()
        self.assertEqual(result['files']['payload'].read_bytes(), self.sums.read_bytes())
        self.assertEqual(self.fetch.call_count, 4)
        self.assertEqual(sorted(p.name for p in self.downloads.iterdir()), ['KernelCache', 'build', 'prebuilt', 'work'])
        self.assertEqual([p.read_bytes() for p in self.downloads.glob('*/keep')], [b'owner'] * 4)

    def test_foreign_os_refused_before_cache_or_download(self):
        self.assertRaises(KeyboardInterrupt, self.attempt)
        self.record['macos'] = 'other'
        assembly['bind_scan'](self.esp, self.record)
        self.assertRaisesRegex(ValueError, 'Wrong macOS inventory', self.attempt)
        self.assertEqual(self.collect.call_count, 1)
        self.assertEqual(self.fetch.call_count, 1)


class EmbeddedRelease(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.work = self.root / 'work'
        self.work.mkdir()
        self.pin = self.root / 'ram/opt/installer/prebuilt.sha256'
        self.dist = self.pin.with_name('prebuilt')
        self.dist.mkdir(parents=True)
        self.module = runpy.run_path(str(REPO / 'tools/build-support/prebuilt.py'))
        abl = struct.pack('>III24xII', 0xd00dfeed, 44, 40, 4, 0)
        self.enterContext(patch.dict(self.module['AUDIT']['validate'].__globals__, firmware_volume=Mock()))
        self.identity = dict(board='piano', version=(REPO / 'VERSION').read_text().strip(),
                             commit='c' * 40, components={'abl': sha(abl)})
        self.pin.with_name('release-identity.json').write_text(json.dumps(self.identity))
        layout = {'boot': ['stage0.bin', 'piano-esp.fd', 'boot-inputs/piano-abl.dtb', 'boot-inputs/esp-shim.bin'],
                  'kernel': ['kernel'], 'host-tools': ['host-tools.json'], 'userland': ['userland']}
        for role, names in layout.items():
            for name in names:
                path = self.module['_root'](self.root / 'output', role) / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(abl if name == self.module['ABL'] else b'{}')
        self.enterContext(patch.dict(self.module['_write_dist'].__globals__,
                                     _layout=lambda role, *_: dict.fromkeys(layout[role], 0o644)))
        self.module['_write_dist'](self.root / 'output', self.dist, {}, self.identity)
        self.pin.write_bytes((self.dist / 'PREBUILT-SHA256SUMS').read_bytes())
        self.net = self.enterContext(patch('urllib.request.urlopen', side_effect=AssertionError('unexpected network')))
        self.enterContext(patch.dict(os.environ))
        self.enterContext(patch.dict(assembly['release_sums'].__globals__, SUMS=self.pin,
                                     _build=lambda: dict(PIN={'linux_boot_piano': {'dtb_sha256': sha(abl)}},
                                                         _prebuilt_helpers=lambda: dict(REPO=REPO))))
        original = runpy.run_path

        def load(path, *args, **kwargs):
            if Path(path).name == 'prebuilt.py':
                return self.module
            if Path(path).name == 'boot-build-kc.py':
                return dict(abl_dtb=lambda *_: b'dtb')
            if Path(path).name == 'boot-build-diagnostics.py':
                return dict(write_v2=lambda target, *parts: target.write_bytes(b''.join(parts)))
            return original(path, *args, **kwargs)
        self.enterContext(patch.object(runpy, 'run_path', load))

    def test_offline_release_and_boot_assets(self):
        sums = assembly['release_sums'](self.work)
        assets = assembly['boot_assets'](self.work, sums, None)
        self.assertEqual(assets['stage0'].read_bytes(), b'{}')
        self.assertEqual(assets['uefi_esp'].read_bytes(), b'{}{}dtb')
        for path in self.dist.iterdir():
            self.assertEqual((self.work / 'prebuilt' / path.name).read_bytes(), path.read_bytes())
        (self.dist / 'piano-prebuilt-boot.tar.zst').unlink()
        self.assertRaises(ValueError, assembly['boot_assets'], self.work, sums, None)
        self.net.assert_not_called()

    def test_bundle_inventory_and_newc(self):
        build = runpy.run_path(str(REPO / 'tools/installer-build'))
        audit = self.module['AUDIT']
        for path in self.dist.iterdir():
            path.chmod(0o444)
        self.dist.chmod(0o555)
        self.addCleanup(self.dist.chmod, 0o755)
        inventory = audit['ram_inventory'](self.root / 'ram')
        raw = self.work / 'archive'
        build['newc'](self.root / 'ram', raw)
        self.assertEqual(audit['audit_newc'](raw.read_bytes(), inventory), len(inventory))
        self.pin.write_bytes(b'bad')
        self.assertRaises(ValueError, audit['ram_inventory'], self.root / 'ram')

    def test_invalid_bundle_never_falls_back(self):
        for path in [*self.dist.iterdir(), self.pin]:
            data = path.read_bytes()
            with self.subTest(path=path.name):
                path.unlink()
                self.assertRaises(ValueError, assembly['release_sums'], self.work)
                path.write_bytes(data + b'!')
                self.assertRaises(ValueError, assembly['release_sums'], self.work)
                path.write_bytes(data)
        manifest = self.dist / 'prebuilt-manifest.json'
        manifest.write_bytes(self.module['_json'](dict(json.loads(manifest.read_text()), version='wrong')))
        sums = self.dist / 'PREBUILT-SHA256SUMS'
        sums.write_bytes(self.module['_sums']({p.name: p.read_bytes() for p in self.dist.iterdir() if p != sums}))
        self.pin.write_bytes(sums.read_bytes())
        self.assertRaisesRegex(ValueError, 'incompatible', assembly['release_sums'], self.work)
        self.net.assert_not_called()

    def test_absent_directory_downloads_pinned_manifest(self):
        remote = self.dist.rename(self.root / 'remote')
        self.net.side_effect = None
        data = (remote / 'prebuilt-manifest.json').read_bytes()
        response = self.net.return_value
        response.status, response.url = 200, 'https://github.com/'
        response.read.side_effect = [data, b'']
        self.assertEqual(assembly['release_sums'](self.work), self.pin)
        self.net.assert_called_once()
        self.assertTrue(self.net.call_args.args[0].full_url.endswith('/prebuilt-manifest.json'))


if __name__ == '__main__':
    unittest.main()
