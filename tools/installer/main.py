# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 yzddmr6
# Origin: https://github.com/yzddmr6/onepluspad-2pro-mainline
# 0d1d32e870c94e5aff06f5b5b01aa5f3372ceaaf, tools/install.py (adapted workflow).
"""Standalone host installation, upgrade and recovery transactions."""
import argparse
import base64
import binascii
from dataclasses import asdict, replace
import gzip
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import runpy
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import uuid
import zlib

from layout import (
    CFG,
    ESP_NAME,
    GIB,
    LAYOUT_SYSTEMS,
    LAYOUTS,
    MACOS_NAME,
    MIB,
    SECTOR,
    TYPES,
    Partition,
    Table,
    commands,
    keep_partitions,
    need,
    parse,
    plan,
    show,
    stock,
    validate,
)
from esp import Esp
import boot_slot
import identity
from recovery import rollback_update_esp, validate_restore_backup
import sensors
from sparse import encode, logical_size, zero_image
from transaction import (
    BOOT_PREV_ID,
    UPDATE_TXN,
    UPDATE_TXN_SCHEMA,
    UPDATE_TXN_STATES,
    bundle_identity,
    decide_update,
    is_sha256_hex as _is_sha256_hex,
    make_update_txn,
    parse_update_txn,
    prev_id_compatible as _prev_id_compatible,
)
from trial import (
    STAGE0_SDAM_BYTES,
    STAGE0_SDAM_TRIAL_ACK_FLAG,
    STAGE0_SDAM_TRIAL_BYTES,
    STAGE0_SDAM_TRIAL_NONCE_MASK,
    TRIAL_BOOT_ARGS,
    TRIAL_RECONNECT_SECONDS,
    TRIAL_RESET_SECONDS,
    restore_or_remove_trial_menu,
    trial_healthy,
    trial_nonce,
)
from transport import FASTBOOT_TIMEOUT, Fastboot, Serial, preflight, quote

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'boot/menu'))
import config as menu_config  # noqa: E402
sys.path.insert(0, str(REPO / 'image'))
import system_disk  # noqa: E402

TRIPLET = ('boot_a', 'init_boot_a', 'vendor_boot_a')
MENU = 'EFI/UniXNU/unixnu.toml'
MEMORY_RULES = REPO / 'tools/piano-memory.py'
HOOK_TOOL = REPO / 'tools/boot-hook.py'
AVBTOOL = REPO / 'tools/build-support/avbtool.py'
BOARD_TOML = (REPO / 'boards' / os.environ.get('BOARD', 'piano') / 'board.toml')
GOP_TOML = (REPO / 'boards' / os.environ.get('BOARD', 'piano') / 'gop.toml')
STAGE0_META_MAGIC = b'STAGE0-META-V1\0\0'
SYSTEM_DISK_LIMIT = ('System disk transfer is preview-only on piano. Large sparse fastboot flashes have '
                     'disconnected after the erase. This installer does not include the RAM streaming transfer.')
BOOT_V4_REQUIRED = ('A persistent boot_a rewrite on piano requires the Android v4 image. '
                    'This layout would produce a standalone v2 image.')
# An update that replaced the system and then could not write boot_a keeps the ESP files that go with the new system.
REPLACED_ROLLBACK = ('the system was replaced, so the ESP keeps this bundle\'s BOOT.BIN, which goes with it. To go '
                     'back, run update with the previous installation bundle: it puts that system back and keeps the Data volume')
# An ESP_COMMITTED resume without recoverable original_esp did not restore ESP files written by an earlier run.
UNBACKED_ESP_ROLLBACK = ('ESP files were written in an earlier interrupted run and were NOT restored by this run '
                         '(no in-memory backup was taken); UPDATE.TXN was preserved on the ESP. Restore from the '
                         'earlier update-backup/ directory or retry update --execute with a fixed bundle')


def _esp_rollback_detail(rollback, *, for_boot_mismatch=False):
    if rollback.skipped_for_new_system:
        return '; ' + REPLACED_ROLLBACK
    if not rollback.complete:
        if rollback.unrestored_paths:
            missing = ', '.join(rollback.unrestored_paths)
            return (f'; ESP rollback was incomplete (could not restore: {missing}); '
                    f'{UPDATE_TXN} was preserved on the ESP. Restore from an earlier update-backup/ directory '
                    'or retry update --execute with a fixed bundle')
        return '; ' + UNBACKED_ESP_ROLLBACK
    if rollback.restored_esp:
        if not rollback.restored_paths and rollback.removed_paths:
            return (' and newly created ESP files removed'
                    if for_boot_mismatch else ' and newly created ESP files were removed')
        return ' and ESP files' if for_boot_mismatch else ' and backed-up ESP files were restored'
    return ''


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save_json(path, obj):
    with Path(path).open('x') as stream:
        json.dump(obj, stream, indent=2)
        stream.write('\n')
        stream.flush()
        os.fsync(stream.fileno())


class Installer:
    boot_unmarked = False

    def __init__(self, args, fastboot=None, serial=None, board_toml=BOARD_TOML, gop_toml=GOP_TOML):
        self.args = args
        self.fb = fastboot or Fastboot(args.serial, args.fastboot)
        self.channel = serial
        self.work = args.work.resolve()
        self.bundle = args.bundle.resolve() if args.bundle else None
        self.manifest = json.loads((self.bundle / 'install.json').read_text()) if self.bundle else None
        self.apply = args.erase_android or args.execute
        self.verified = set()
        self.board_toml = Path(board_toml)
        self.gop_toml = Path(gop_toml)

    def file(self, role):
        entry = self.manifest['files'][role]
        path = self.bundle / entry['name']
        need(path.is_file(), f'Missing {role}: {path}')
        need(path.stat().st_size == entry['bytes'], f'{role} file size differs')
        return path

    def verify_files(self, roles):
        for role in roles:
            if role not in self.verified:
                need(digest(self.file(role)) == self.manifest['files'][role]['sha256'], f'{role} digest differs')
                self.verified.add(role)

    def check_slot_a(self):
        # ABL's retry budget is independent of UniXNU's SDAM boot guard.
        need(self.fb.variable('slot-unbootable:a') == 'no', 'Slot A is unbootable. Stop and check the slot state.')
        success = self.fb.variable('slot-successful:a')
        retries = self.fb.variable('slot-retry-count:a')
        need(success in ('yes', 'no'), 'Invalid slot A success flag')
        need(re.fullmatch('[0-7]', retries), 'Invalid slot A retry count')
        if success == 'no':
            need(retries != '0', 'Slot A has no retries left')
            print(f'WARNING Slot A is unconfirmed ({retries} retries left). '
                  'On an Android dual boot, start Android A once and verify slot-successful:a before repeated restarts.',
                  flush=True)

    def connect(self, timeout=120):
        need(self.fb.variable('product') == 'piano', 'Expected Xiaomi Pad 8 Pro (piano)')
        slot = self.fb.variable('current-slot')
        if self.args.action == 'restore-android' and slot == 'b':
            raise ValueError('Only active slot A is supported. An Android OTA may have switched to B. '
                             'Do not force a slot change or flash old boot images.')
        need(slot == 'a', 'Only active slot A is supported')
        need(self.fb.variable('is-userspace') == 'no', 'Use bootloader fastboot, not fastbootd')
        need(self.fb.variable('unlocked').lower() in ('yes', 'true'), 'Unlock the tablet before installation')
        self.check_slot_a()
        if not self.args.installer_image:
            self.verify_files(['installer'])
        image = self.args.installer_image or self.file('installer')
        if self.channel is None:
            preflight()
        if self.args.action == 'update-installer':
            image = self.host_image
        self.fb.run('boot', image)
        self.wait_ram_session(timeout=timeout)

    def wait_ram_session(self, timeout=120):
        if self.channel is None:
            self.channel = Serial(self.args.port, timeout=timeout, serial=self.args.serial)
        raw = self.channel.run('installer-device inspect')
        model = re.search(r'^MODEL=(.*)$', raw, re.M)
        cmdline = re.search(r'^CMDLINE=(.*)$', raw, re.M)
        allowed_models = CFG['model_names']
        model_substrs = CFG.get('model_substrings', [])
        need(model and (model[1] in allowed_models or any(sub in model[1] for sub in model_substrs)), 'Wrong tablet model')
        need(cmdline is not None, 'Missing bootloader identity')
        words = cmdline[1].split()
        need(any(token in words for token in CFG['cmdline_match']), 'Wrong board project ID')
        need('androidboot.serialno=' + self.args.serial in words, 'Serial port belongs to a different tablet')
        need('rdinit=/init' in words and 'piano.installer=1' in words, 'Not running the RAM installer')
        mounts = raw.partition('\nMOUNTS\n')[2]
        need(not re.search(r'^/dev/(?:sd|disk/)', mounts, re.M), 'A storage filesystem is already mounted')
        self.raw = raw
        self.table = parse(raw)
        self.existing = validate(self.table)
        print(f'Disk: {self.table.sectors} sectors')
        show(self.table)

    def finish_preview(self):
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'RAM session did not return to slot-A fastboot')
        print('Returned to fastboot without issuing storage write commands.')

    def inspect(self):
        self.check_memory()

    def check_memory(self):
        """Refuse a tablet whose live device tree the boot firmware could not turn into a memory map: SEC and
        DarwinLoader apply the same rules at every boot."""
        with tempfile.TemporaryDirectory() as temporary:
            fdt = Path(temporary) / 'live.dtb'
            self.channel.download('/sys/firmware/fdt', fdt)
            try:
                runpy.run_path(str(MEMORY_RULES))['extract'](fdt)
            except (ValueError, KeyError, IndexError, struct.error) as error:
                raise ValueError(f'The boot firmware cannot build a memory map from this tablet\'s device tree ({error}); '
                                 'nothing was written') from error

    def mark_boot(self):
        """Last, whether or not this run wrote boot_a: its starts have been counted since it was first written."""
        self.boot_unmarked = not boot_slot.request(self.channel, CFG['disk'] + str(self.table.part('macos_esp').number))

    def preview_mark_boot(self):
        self.preview('mark boot_a as started successfully: its A/B attribute bits and the CRCs over them in both copies of the '
                     f'GPT on {boot_slot.BOOT_DISK}; the sectors before are kept on the ESP in {boot_slot.SAVED}')

    def preview(self, command):
        print('PLAN ' + command, flush=True)

    def boot_info(self):
        text = self.channel.run('installer-device boot-info')
        result = {}
        for name in TRIPLET:
            size = re.search(r'^' + name + r' (\d+)$', text, re.M)
            sha = re.search(r'^([a-f0-9]{64})\s+/dev/disk/by-partlabel/' + name + r'$', text, re.M)
            need(size and sha, f'Missing full-partition identity for {name}')
            result[name] = {'bytes': int(size[1]), 'sha256': sha[1]}
        return result

    def backup(self, info):
        # New directory only: failed runs never overwrite a known recovery set.
        backup = self.work / 'backup'
        need(not backup.exists(), 'Backup already exists; choose a new --work directory and retain the old backup')
        backup.mkdir(parents=True)
        self.channel.run('sgdisk --backup=/run/gpt.bin ' + CFG['disk'])
        self.channel.download('/run/gpt.bin', backup / 'gpt.bin')
        need(digest(backup / 'gpt.bin') == self.channel.run('sha256sum /run/gpt.bin').split()[0],
             'GPT backup transfer mismatch; refusing writes')
        (backup / 'table.txt').write_text(self.raw)
        current = backup / 'current'
        current.mkdir()
        for name in TRIPLET:
            path = current / (name + '.img')
            self.channel.download('/dev/disk/by-partlabel/' + name, path)
            need(path.stat().st_size == info[name]['bytes'] and digest(path) == info[name]['sha256'],
                 f'Incomplete {name} backup; refusing writes')
        android = backup / 'android'
        android.mkdir()
        android_info = {}
        if self.args.android_backup:
            source = 'host-archive'
            for name in TRIPLET:
                original = self.args.android_backup / (name + '.img')
                need(original.is_file() and original.stat().st_size == info[name]['bytes'],
                     f'Supply a full original {name}.img in --android-backup')
                shutil.copyfile(original, android / original.name)
        elif self.existing == 'stock':
            # A stock GPT alone does not prove a stock boot. Refuse installer, Linux and Stage 0 markers.
            raw_boot = (current / 'boot_a.img').read_bytes()
            head = raw_boot[:4096]
            need(b'piano.installer=1' not in head,
                 'boot_a holds the RAM installer that an earlier installation put there before it stopped; it is not '
                 'the original Android boot. Run again with that installation\'s Android backup, '
                 '--android-backup EARLIER_WORK/backup/android, or first flash EARLIER_WORK/backup/current/boot_a.img '
                 'to boot_a')
            need(b'piano.boot=mainline' not in head, 'Current boot is Linux; supply --android-backup')
            need(STAGE0_META_MAGIC not in raw_boot, 'Current boot already carries Stage 0; supply --android-backup')
            source = 'current-stock-layout'
            for name in TRIPLET:
                os.link(current / (name + '.img'), android / (name + '.img'))
        elif any(p.name == 'linux_rootfs' for p in self.table.parts):
            source = 'piano-switch-android-archive'
            self.channel.run('installer-device android-archive')
            try:
                for name in TRIPLET:
                    remote = '/run/linux/var/lib/piano/switch/android/' + name.removesuffix('_a') + '.img'
                    path = android / (name + '.img')
                    self.channel.download(remote, path)
                    expected = self.channel.run('sha256sum ' + quote(remote)).split()[0]
                    need(path.stat().st_size == info[name]['bytes'] and digest(path) == expected,
                         f'Incomplete original {name} backup')
            finally:
                self.channel.run('umount /run/linux')
        else:
            raise ValueError('Reinstallation needs the original --android-backup triplet')
        for name in TRIPLET:
            path = android / (name + '.img')
            android_info[name] = {'bytes': path.stat().st_size, 'sha256': digest(path)}
        save_json(backup / 'backup.json', dict(serial=self.args.serial, disk_guid=self.table.guid,
                  table_sha256=digest(backup / 'table.txt'), gpt_sha256=digest(backup / 'gpt.bin'),
                  current=info, android=android_info, android_source=source))
        return backup

    def validate_bundle(self):
        need(self.manifest and self.manifest.get('format') == 2, 'Expected installer bundle format 2')
        need(self.manifest.get('layout') in LAYOUTS, 'Bundle layout is missing or unsupported')
        need(self.manifest['disk_bytes'] > 0, 'Invalid system disk size')
        for role in ('disk', 'disk_header'):
            need(logical_size(self.file(role)) == self.manifest['store_bytes'], 'System disk store size differs')
        need(self.file('esp').stat().st_size == GIB, 'Expected a 1 GiB ESP')
        for role in ('stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'):
            need(role in self.manifest['files'], f'Bundle is missing {role}')
        if 'linux' in LAYOUT_SYSTEMS[self.manifest['layout']]:
            need('ext4_dxe' in self.manifest['files'], 'Linux layout bundle is missing ext4_dxe')

    def validate_next_boot(self):
        if self.args.next_boot is None:
            return
        systems = LAYOUT_SYSTEMS[self.args.layout]
        need(self.args.next_boot in systems,
             f'--next-boot {self.args.next_boot} is not in layout {self.args.layout} '
             f'(available: {", ".join(systems)})')

    def compose_boot_target(self, expected_bytes):
        """Build the Stage 0 boot_a image on the host via tools/boot-hook.py before modifying partitions."""
        hook = runpy.run_path(str(HOOK_TOOL))['hook_boot_image']
        target = self.work / 'boot-target.img'
        has_android = 'android' in LAYOUT_SYSTEMS[self.args.layout]
        android_boot = (self.work / 'backup/android/boot_a.img') if has_android else None
        hook(
            android_path=android_boot,
            no_android=not has_android,
            stage0_path=self.file('stage0'),
            uefi_path=self.file('uefi_esp'),
            output_path=target,
            board_path=self.board_toml,
            gop_path=self.gop_toml,
            avbtool_path=AVBTOOL,
        )
        need(target.stat().st_size == expected_bytes,
             f'Hooked boot_a image ({target.stat().st_size} B) differs from boot_a ({expected_bytes} B)')
        return target

    @staticmethod
    def _inspect_boot_result(path):
        try:
            return True, runpy.run_path(str(HOOK_TOOL))['inspect_hooked_boot'](Path(path).read_bytes()), None
        except (ValueError, struct.error, zlib.error) as exc:
            return False, None, exc

    @classmethod
    def inspect_boot(cls, path):
        """(whole, hooked): whether boot_a at PATH parses cleanly rather than being left torn by a power cut."""
        whole, hooked, _ = cls._inspect_boot_result(path)
        return whole, hooked

    def keeps_boot(self, boot):
        """Keep a matching boot_a. Only installation can start from an unhooked or torn image."""
        hook = runpy.run_path(str(HOOK_TOOL))
        whole, hooked, err = self._inspect_boot_result(boot)
        if not whole:
            if self.args.action == 'update':
                if isinstance(err, zlib.error):
                    raise ValueError('Invalid compressed kernel in boot_a') from err
                raise ValueError(
                    'boot_a appears truncated or corrupt (possible power cut during boot_a write); '
                    'supply --android-backup with the original intact boot_a.img or run restore-android'
                ) from err
            return False
        if hooked is None:
            need(self.args.action != 'update',
                 'boot_a does not carry the unified Stage 0 boot image; reinstall with a full bundle')
            return False
        layout = self.manifest['layout']
        android = 'android' in LAYOUT_SYSTEMS[layout]
        need(hooked['have_android'] == android,
             f'boot_a {"holds the" if not android else "has no"} Android kernel, and layout {layout} would '
             f'{"drop" if not android else "add"} it; give the installed layout')
        data = Path(boot).read_bytes()
        return hook['matches_stage0_and_uefi'](data, stage0_path=self.file('stage0'), uefi_path=self.file('uefi_esp'),
                                               board_path=self.board_toml, gop_path=self.gop_toml)[0]

    def resume_command(self):
        return shlex.join([
            'python3', 'tools/install', 'resume', '--serial', self.args.serial, '--bundle', str(self.bundle),
            '--work', str(self.work), '--execute' if self.state.get('keep_android_linux') else '--erase-android',
            *(('--next-boot', self.args.next_boot) if self.args.next_boot else ()),
        ])

    def install(self):
        # Keeping Android and Linux: no partition moves or changes and userdata and metadata are not erased; boot_a is
        # written only when it lacks this bundle's Stage 0 and UEFI, as update does.
        keep = getattr(self.args, 'keep_android_linux', False)
        self.validate_bundle()
        self.check_memory()
        need(self.manifest.get('layout') == self.args.layout, 'Bundle was built for a different layout')
        self.validate_next_boot()
        new = plan(self.table, self.args.layout, self.manifest['disk_bytes'],
                   android_gib=getattr(self.args, 'android_gib', None),
                   linux_gib=getattr(self.args, 'linux_gib', None))
        if keep:
            new = keep_partitions(self.table, new)
        # The store holds the system disk for one partition size, the one BOOT.BIN's disk is sized for.
        need(new.part(MACOS_NAME).size == self.manifest['store_bytes'],
             f'This bundle is for a {self.manifest["store_bytes"]}-byte macos partition; the plan gives '
             f'{new.part(MACOS_NAME).size}. Build one with --disk-sectors {self.table.sectors} and the --android-gib and '
             '--linux-gib given here')
        systems = LAYOUT_SYSTEMS[self.args.layout]
        print('Proposed layout (Android and Linux are kept; macOS user data will be lost):' if keep else
              'Proposed layout (all Android, Linux and macOS user data will be lost):')
        show(new)
        new.parts = [replace(p, guid=str(uuid.uuid4()).upper()) if not p.guid else p for p in new.parts]
        cmd = commands(self.table, new)
        if keep:
            # In the read-only plan too: a tablet without its identity is refused, and the kept files are shown.
            with tempfile.TemporaryDirectory() as temporary:
                self.keep_installed_files(self.work / 'kept' if self.apply else Path(temporary))
        self.preview('installer-device boot-info')
        self.preview_sensor_read()
        self.preview('sgdisk --backup=/run/gpt.bin ' + CFG['disk'])
        self.preview('download /run/gpt.bin -> ' + str(self.work / 'backup/gpt.bin'))
        self.preview('sha256sum /run/gpt.bin')
        for name in TRIPLET:
            self.preview('download /dev/disk/by-partlabel/' + name + ' -> ' +
                         str(self.work / 'backup/current' / (name + '.img')))
        if self.args.android_backup:
            self.preview('copy original host Android triplet -> ' + str(self.work / 'backup/android'))
        elif self.existing == 'stock':
            self.preview('retain current stock triplet -> ' + str(self.work / 'backup/android'))
        elif any(p.name == 'linux_rootfs' for p in self.table.parts):
            self.preview('installer-device android-archive')
            for name in TRIPLET:
                remote = '/run/linux/var/lib/piano/switch/android/' + name.removesuffix('_a') + '.img'
                self.preview('download ' + remote + ' -> ' + str(self.work / 'backup/android' / (name + '.img')))
                self.preview('sha256sum ' + remote)
            self.preview('umount /run/linux')
        when = 'when boot_a lacks this bundle\'s Stage 0 and UEFI: ' if keep else ''
        hook_mode = ('--android ' + str(self.work / 'backup/android/boot_a.img')) if 'android' in systems else '--no-android'
        self.preview(f'{when}tools/boot-hook.py {hook_mode} --stage0 stage0.bin --uefi uefi-esp.img -o ' +
                     str(self.work / 'boot-target.img'))
        self.preview('installer-device inspect')
        if cmd:
            self.preview('blockdev --setrw ' + CFG['disk'])
            self.preview(shlex.join(cmd))
            self.preview('sgdisk --verify ' + CFG['disk'])
        else:
            self.preview('GPT unchanged')
        self.preview('installer-device inspect')
        self.preview('sync; reboot-bootloader')
        for part in new.parts[len(CFG['protected']):]:
            self.preview(shlex.join([*self.fb.base, 'getvar', 'partition-size:' + part.name]))
        if not keep:
            for name in ('userdata', 'metadata'):
                self.preview(shlex.join([*self.fb.base, 'erase', name]))
        # The store's header last (system_disk.py): an installation stopped before it leaves no valid store.
        for name, file in [('macos_esp', self.work / 'esp.sparse'),
                           ('macos_nvram', self.work / 'nvram-init.sparse'),
                           (MACOS_NAME, self.file('disk')),
                           (MACOS_NAME, self.file('disk_header'))]:
            self.preview(shlex.join([*self.fb.base, '-S', '256M', 'flash', name, str(file)]))
        self.preview_device_files(new)
        self.preview(when + shlex.join([*self.fb.base, 'boot', str(self.file('uefi_esp'))]) +
                     ' (verify default system boot clears PMIC SDAM2 guard counters before flashing boot_a)')
        self.preview(when + shlex.join([*self.fb.base, '-S', '256M', 'flash', 'boot_a', str(self.work / 'boot-target.img')]) +
                     '; fastboot boot installer.img; sha256sum /dev/disk/by-partlabel/boot_a')
        self.preview_mark_boot()
        if self.args.next_boot:
            self.preview(f'installer-device set-next-boot {self.args.next_boot}')
        if 'linux' in systems and not keep:
            self.linux_next()
        if not self.apply:
            print('Read-only plan. ' + SYSTEM_DISK_LIMIT)
            if 'android' not in systems:
                print(BOOT_V4_REQUIRED)
            return
        self.verify_files(['disk', 'disk_header', 'esp', 'stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'] +
                          (['ext4_dxe'] if 'ext4_dxe' in self.manifest['files'] else []))
        live_sizes = self.boot_info()
        self.work.mkdir(parents=True, exist_ok=True)
        encode(self.file('esp'), self.work / 'esp.sparse', first_lba=new.part('macos_esp').first)
        zero_image(self.work / 'nvram-init.sparse', new.part('macos_nvram').size)
        sensor_sha256 = self.sensor_pack()
        self.identity_file()
        backup_dir = self.backup(live_sizes)
        if 'android' in systems:
            record = json.loads((backup_dir / 'backup.json').read_text())
            modified_aux = [
                name for name in ('init_boot_a', 'vendor_boot_a')
                if live_sizes[name]['sha256'] != record['android'][name]['sha256']
            ]
            need(not modified_aux,
                 f'Live {", ".join(modified_aux)} differ from stock Android; this installer does not write those '
                 'partitions. Restore stock Android first (e.g. tools/install restore-android or piano-switch) before '
                 f'installing --layout {self.args.layout}')
        rehook = not (keep and self.keeps_boot(backup_dir / 'current/boot_a.img'))
        if rehook:
            self.compose_boot_target(live_sizes['boot_a']['bytes'])
        self.state = dict(
            serial=self.args.serial,
            layout=self.args.layout,
            manifest_sha256=digest(self.bundle / 'install.json'),
            boot_bytes=live_sizes['boot_a']['bytes'],
            sensor_pack_sha256=sensor_sha256,
            verified_boot_sha256=None,
            table=asdict(new),
            completed=[],
            keep_android_linux=keep,
            rehook_boot=rehook,
        )
        self.save_state()
        self.write_table(self.table, new, cmd)
        self.finish_install(new)

    def write_table(self, expected, new, cmd):
        need(parse(self.channel.run('installer-device inspect')) == expected, 'GPT changed since planning')
        if cmd:
            self.channel.run('blockdev --setrw ' + CFG['disk'])
            self.channel.run(shlex.join(cmd))
            checked = self.channel.run('sgdisk --verify ' + CFG['disk'])
            need('No problems found' in checked, 'GPT verification failed; keep backup and stop')
        actual = parse(self.channel.run('installer-device inspect'))
        need(actual == new, 'Written GPT differs from plan')

    def reconnect(self, timeout=120):
        if self.channel:
            self.channel.close()
            self.channel = None
        self.connect(timeout=timeout)

    def trial_uefi(self):
        # Keep the Android v4 boot image intact. Xiaomi ABL can switch slots
        # if it finds the v2 maintenance image in boot_a.
        self.fb.run('boot', self.file('uefi_esp'))
        # Let ABL tear down its fastboot USB gadget before polling for the trial's return.
        time.sleep(5)
        self.wait_fastboot_slot_a(timeout=TRIAL_RECONNECT_SECONDS)
        self.reconnect()

    def save_state(self):
        path = self.work / 'install-state.json'
        temporary = path.with_suffix('.tmp')
        with temporary.open('w') as stream:
            json.dump(self.state, stream, indent=2)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.replace(path)
        fd = os.open(self.work, os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def resume(self):
        self.validate_bundle()
        self.state = json.loads((self.work / 'install-state.json').read_text())
        need(self.state['serial'] == self.args.serial and
             self.state['manifest_sha256'] == digest(self.bundle / 'install.json'),
             'Resume requires the original tablet and bundle')
        self.args.layout = self.state['layout']
        need(self.args.layout == self.manifest['layout'], 'Saved layout differs from bundle')
        keep = self.state.get('keep_android_linux', False)
        need(keep or not self.args.execute, 'This installation erases userdata and metadata; resume it with --erase-android')
        self.validate_next_boot()
        saved = self.state['table']
        new = Table(saved['sectors'], saved['last'], saved['guid'],
                    [Partition(**p) for p in saved['parts']])
        need(self.table == new, 'Live GPT differs from saved plan; restore GPT before continuing')
        need('No problems found' in self.channel.run('sgdisk --verify ' + CFG['disk']),
             'Live GPT is invalid')
        show(new)
        if self.args.next_boot:
            self.preview(f'installer-device set-next-boot {self.args.next_boot}')
        completed = self.state['completed']
        # Only resume after every erase and the large transfer have completed in order.
        prefix = [] if keep else ['erase:userdata', 'erase:metadata']
        prefix += ['flash:macos_esp', 'flash:macos_nvram', 'flash:' + MACOS_NAME]
        pending_boot = self.state.get('rehook_boot', True) and 'flash-boot:boot_a' not in completed
        refusal = None
        if completed[:len(prefix)] != prefix:
            refusal = SYSTEM_DISK_LIMIT
        elif pending_boot and 'android' not in LAYOUT_SYSTEMS[self.args.layout]:
            refusal = BOOT_V4_REQUIRED
        if not self.apply:
            print('Read-only resume plan. ' + (refusal or 'Check the saved layout and backups before continuing.'))
            return
        need(not refusal, refusal)
        self.verify_files(['disk', 'disk_header', 'esp', 'stage0', 'uefi_esp', 'uni_xnu_efi', 'unixnu_toml'] +
                          (['ext4_dxe'] if 'ext4_dxe' in self.manifest['files'] else []))
        encode(self.file('esp'), self.work / 'esp.sparse', first_lba=new.part('macos_esp').first)
        zero_image(self.work / 'nvram-init.sparse', new.part('macos_nvram').size)
        if pending_boot:
            self.compose_boot_target(self.state['boot_bytes'])
        if 'device-files:macos_esp' not in completed:
            expected = self.state.get('sensor_pack_sha256')
            if expected is None:
                # Older install states did not bind a capture to this transaction.
                self.state['sensor_pack_sha256'] = self.sensor_pack()
                self.save_state()
            else:
                sensors.staged_pack(self.work / 'sensors', expected)
        self.finish_install(new)

    def preview_sensor_read(self):
        self.preview('installer-device sensors')
        self.preview('download and verify /run/sensors/persist.tar and rom.tar when available')
        self.preview('make-piano-sensor-pack.py -> ' + str(self.work / 'sensors/piano-sensors.pack'))

    def sensor_pack(self):
        """Return the digest of this run's private capture, or None if it could not be built."""
        stage = self.work / 'sensors'
        try:
            sensors.check_stage(stage)
            stage.mkdir(mode=0o700, parents=True, exist_ok=True)
            target = stage / PurePosixPath(sensors.PACK).name
            target.unlink(missing_ok=True)
            with tempfile.TemporaryDirectory(dir=stage) as private:
                capture = Path(private)
                # Keep the host's 120 s allowance around the Linux worker's 60 s deadline (717ac7a6).
                text = self.channel.run('installer-device sensors', timeout=120)
                for name in ('persist.tar', 'rom.tar'):
                    remote = '/run/sensors/' + name
                    if name == 'rom.tar' and self.channel.run(f'if [ -f {remote} ]; then echo present; fi') != 'present':
                        need('ROM_ARCHIVE' not in text, 'Missing reported ROM archive')
                        continue
                    size = int(self.channel.run('stat -c %s ' + remote))
                    need(0 < size <= sensors.stock.MAX_ARCHIVE, 'Sensor archive exceeds transfer limit')
                    self.channel.download(remote, capture / name)
                    tokens = self.channel.run('sha256sum ' + remote).split()
                    need(tokens and re.fullmatch('[0-9a-f]{64}', tokens[0]), 'Invalid sensor archive checksum')
                    need((capture / name).stat().st_size == size and digest(capture / name) == tokens[0],
                         'Sensor archive transfer mismatch')
                pack = sensors.build(text, capture, live_rom=True, allow_unpinned_rom_sensors=getattr(
                    self.args, 'allow_unpinned_rom_sensors', False))
                checksum = digest(pack)
                pack.replace(target)
                return checksum
        except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired, tarfile.TarError) as error:
            print('WARNING No sensor pack was built: ' + ' '.join(str(error).split()), flush=True)
            print('WARNING macOS works without it, but automatic brightness and automatic rotation stay off. '
                  'To repair it later, run update with this bundle:', flush=True)
            print('WARNING   ' + shlex.join(['python3', 'tools/install', 'update', '--serial', self.args.serial,
                                           '--bundle', str(self.bundle), '--work', '/path/to/new-private-work',
                                           '--execute']), flush=True)
            return None

    def installed_sensor_pack(self, esp, backup):
        """Check old packs structurally and newer ones against their whole-file digest too."""
        if not esp.exists(sensors.PACK):
            return False
        path = '/run/esp/' + sensors.PACK
        size = int(self.channel.run('stat -c %s ' + path))
        if not 32 <= size <= sensors.stock.MAX_PACK:
            return False
        sensors.check_stage(backup)
        local = esp.fetch(sensors.PACK, backup / 'piano-sensors.pack')
        try:
            actual = sensors.validate(local.read_bytes())
        except ValueError:
            return False
        if not esp.exists(sensors.DIGEST):
            # Never classify a visibly unfinished transaction as a sidecar-free legacy installation.
            return not esp.exists(sensors.DIGEST + '.NEW') and not esp.exists(sensors.PACK + '.PREV')
        if self.channel.run('stat -c %s ' + path + '.sha256') != '65':
            return False
        saved = esp.fetch(sensors.DIGEST, backup / 'piano-sensors.pack.sha256')
        return saved.read_bytes() == (actual + '\n').encode()

    def identity_file(self):
        """The identity this installation writes to the ESP (tools/installer/identity.py), kept in --work/identity."""
        path = self.work / 'identity/IDENTITY.BIN'
        if path.is_file():
            identity.unpack(path.read_bytes())
        else:
            data = identity.generate()
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open('xb') as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
        return path

    def _esp(self, esp_device):
        return Esp(self.channel, esp_device, CFG['disk'])

    def _write_esp_bytes(self, rel, data, esp_device, *, mount=True):
        """Stage DATA in RAM, verify SHA-256, and atomically replace /run/esp/REL with sync."""
        self._esp(esp_device).write_bytes(rel, data, mount=mount)

    def _make_update_txn(self, state, *, replace_system, previous_root_code=None,
                         pre_xid=None, target_xid=None, original_esp=None,
                         target_checkpoint_block=None, target_checkpoint_sha256=None):
        return make_update_txn(
            state, self.manifest, replace_system=replace_system, previous_root_code=previous_root_code,
            pre_xid=pre_xid, target_xid=target_xid, original_esp=original_esp,
            target_checkpoint_block=target_checkpoint_block,
            target_checkpoint_sha256=target_checkpoint_sha256,
        )

    def _write_update_txn(self, state, esp_device, *, replace_system, previous_root_code=None,
                          pre_xid=None, target_xid=None, original_esp=None,
                          target_checkpoint_block=None, target_checkpoint_sha256=None, mount=True):
        payload = (json.dumps(self._make_update_txn(
            state, replace_system=replace_system, previous_root_code=previous_root_code,
            pre_xid=pre_xid, target_xid=target_xid, original_esp=original_esp,
            target_checkpoint_block=target_checkpoint_block,
            target_checkpoint_sha256=target_checkpoint_sha256,
        ), indent=2, sort_keys=True) + '\n').encode('utf-8')
        self._write_esp_bytes(UPDATE_TXN, payload, esp_device, mount=mount)

    def _remove_esp_files(self, rels, esp_device, *, mount=True, verify=False):
        self._esp(esp_device).remove(rels, mount=mount, verify=verify)

    def keep_installed_files(self, kept):
        """Before an installation that keeps Android and Linux rewrites the ESP, keep what update keeps there, the
        tablet's identity and the user's menu configuration, copied into KEPT. Every installation writes an identity, so
        an ESP without a readable one is an installation stopped before it wrote the identity back: refused."""
        kept.mkdir(parents=True, exist_ok=True)
        device = CFG['disk'] + str(self.table.part('macos_esp').number)
        with self._esp(device).mount_ro() as esp:
            existing = (esp.fetch(identity.FILE, kept / 'IDENTITY.BIN.prev').read_bytes()
                        if esp.exists(identity.FILE) else None)
            menu = esp.fetch(MENU, kept / 'unixnu.toml') if esp.exists(MENU) else None
        refusal = ('The ESP {}; an installation that keeps Android and Linux keeps the tablet\'s identity, so nothing was '
                   'written. If an earlier installation stopped after rewriting the ESP, finish it with tools/install '
                   'resume, its --bundle and --work, and --execute')
        need(existing is not None, refusal.format('has no ' + identity.FILE))
        try:
            identity.unpack(existing)
            data = existing
        except ValueError as error:
            raise ValueError(refusal.format(f'holds an unreadable {identity.FILE} ({error})')) from error
        whose = "the user's" if menu else "no menu of the user's (the bundle's stays):"
        self.preview(f'keep the identity on the ESP and {whose} {MENU}; write them back after flashing macos_esp')
        if self.apply:
            path = self.work / 'identity/IDENTITY.BIN'
            need(not path.is_file() or path.read_bytes() == data,
                 f'{path} holds another identity than this tablet\'s ESP; choose a new --work directory')
            if not path.is_file():
                path.parent.mkdir(parents=True, exist_ok=True)
                with path.open('xb') as stream:
                    stream.write(data)
                    stream.flush()
                    os.fsync(stream.fileno())

    def kept_menu(self):
        """The user's unixnu.toml that an installation keeping Android and Linux carries over, or None."""
        menu = self.work / 'kept/unixnu.toml'
        return menu if self.state.get('keep_android_linux') and menu.is_file() else None

    def device_files(self):
        """The identity and any kept menu. The sensor generation is bound separately in install-state."""
        menu = self.kept_menu()
        return [(self.identity_file(), identity.FILE)] + ([(menu, MENU)] if menu else [])

    def preview_device_files(self, table):
        esp = CFG['disk'] + str(table.part('macos_esp').number)
        files = [(self.work / 'identity/IDENTITY.BIN', identity.FILE),
                 ('recorded sensor SHA-256 (when built)', sensors.DIGEST),
                 (str(self.work / 'sensors/piano-sensors.pack') + ' (when built)', sensors.PACK)]
        self.preview('fastboot boot installer.img')
        for local, target in files:
            staged = '/run/' + PurePosixPath(target).name
            self.preview(f'upload {local} -> {staged}; sha256sum {staged}')
        self.preview(f'blockdev --setrw {CFG["disk"]}; mount -t vfat -o rw {esp} /run/esp')
        for _, target in files:
            path = '/run/esp/' + target
            self.preview(f'cp /run/{PurePosixPath(target).name} {path}.NEW && sync; sha256sum {path}.NEW')
        for _, target in files:
            path = '/run/esp/' + target
            self.preview(f'mv {path}.NEW {path} && sync; sha256sum {path}')
        self.preview('umount /run/esp; sync; reboot-bootloader')

    def write_device_files(self, table, next_boot=None):
        """Add this tablet's files to the freshly written ESP from the RAM installer, and mark boot_a and request NEXT_BOOT
        when no boot_a write follows to do it."""
        self.reconnect()
        self.install_files(self.device_files(), CFG['disk'] + str(table.part('macos_esp').number),
                           sensor_sha256=self.state.get('sensor_pack_sha256'))
        if not self.state.get('rehook_boot', True):
            self.mark_boot()
        if next_boot:
            self.channel.run('installer-device set-next-boot ' + next_boot)
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

    def install_files(self, files, esp, *, sensor_sha256=None, previous_sha256=None):
        """Publish a private snapshot of the checked sensor bytes, never an arbitrary work file."""
        target = self._esp(esp)
        need(all(rel not in (sensors.PACK, sensors.DIGEST) for _, rel in files), 'Unbound sensor pack')
        if sensor_sha256 is None:
            return target.install_files(files)
        stage = self.work / 'sensors'
        data = sensors.staged_pack(stage, sensor_sha256)
        with tempfile.TemporaryDirectory(dir=stage) as private:
            pack = Path(private) / PurePosixPath(sensors.PACK).name
            checksum = Path(private) / PurePosixPath(sensors.DIGEST).name
            sidecar = (sensor_sha256 + '\n').encode('ascii')
            pack.write_bytes(data)
            checksum.write_bytes(sidecar)
            digests = {sensors.PACK: sensor_sha256, sensors.DIGEST: hashlib.sha256(sidecar).hexdigest()}
            preserve = (sensors.PACK, previous_sha256) if previous_sha256 else None
            # Commit the verified sidecar first. Even the first pack rename must leave
            # a digest to check after a reset, since the pack checksum excludes payload bytes.
            target.install_files([*files, (checksum, sensors.DIGEST), (pack, sensors.PACK)],
                                 preserve=preserve, digests=digests)

    def wait_fastboot_slot_a(self, timeout=FASTBOOT_TIMEOUT):
        deadline = time.monotonic() + timeout
        while (remaining := deadline - time.monotonic()) > 0:
            try:
                slot = self.fb.variable('current-slot', timeout=min(remaining, FASTBOOT_TIMEOUT))
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired, RuntimeError):
                # USB may disappear during bootloader re-enumeration, or fastboot getvar may print
                # FAILED (reap_urb...) and exit 0 while the previous fastboot session is tearing down.
                time.sleep(min(2, max(0, deadline - time.monotonic())))
                continue
            need(slot == 'a', 'Active slot changed')
            return
        raise TimeoutError(f'Timed out waiting for slot-A fastboot after {timeout} s')

    def _run_uefi_trial(self, esp_device, *, systems, trial_toml_name, prefix='',
                        reconnect=False, timeout_message):
        """Write a temporary trial menu, clear SDAM boot state with a fresh nonce, RAM-boot UEFI, and check health."""
        trial_toml = self.work / trial_toml_name
        trial_toml.write_text(
            prefix + menu_config.generate_unixnu_toml(
                systems,
                board_config=self.board_toml,
                macos=menu_config.MacosEntry(args=f'{TRIAL_BOOT_ARGS} piano-reset-to=bootloader'),
            ),
            encoding='utf-8',
        )
        if reconnect:
            self.reconnect()
        self.install_files([(trial_toml, 'EFI/UniXNU/unixnu.toml')], esp_device)
        nonce = trial_nonce()
        self.channel.run(f'installer-device clear-boot-state {nonce}')
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
        try:
            self.trial_uefi()
        except TimeoutError as exc:
            raise TimeoutError(timeout_message(exc)) from None
        report = self.channel.run('installer-device check-default-boot')
        return trial_healthy(report, expected_nonce=nonce), report

    def verify_boot_target(self, table, boot_target):
        """Trial the bundle UEFI in RAM. Bind the result to the unchanged host target for readback.

        This does not cold-boot the final Stage 0 or the Android kernel from boot_a.
        """
        esp = CFG['disk'] + str(table.part('macos_esp').number)
        boot_sha = digest(boot_target)
        resume_cmd = self.resume_command()
        healthy, report = self._run_uefi_trial(
            esp,
            systems=LAYOUT_SYSTEMS[self.args.layout],
            trial_toml_name='unixnu-trial.toml',
            reconnect=True,
            timeout_message=lambda exc: (
                f'RAM UEFI trial did not return ({exc}); '
                'boot_a was NOT written. The tablet is stopped either in the '
                'UniXNU menu, inside macOS (if the timed reset did not fire), or in the RAM installer if its USB '
                'serial did not enumerate. Force a reboot to bootloader fastboot and run:\n  '
                f'{resume_cmd}'
            ),
        )
        (self.work / 'trial-boot-report.log').write_text(report, encoding='utf-8')
        try:
            self.install_files([(self.kept_menu() or self.file('unixnu_toml'), MENU)], esp)
            if not healthy:
                self.channel.run('installer-device clear-sdam-guard')
        finally:
            self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

        need(healthy,
             'RAM UEFI trial did not clear the PMIC SDAM2 guard counters and acknowledge the trial; '
             'boot_a was not written')
        need(digest(boot_target) == boot_sha, 'boot-target.img changed during the RAM UEFI trial')
        return boot_sha

    def _flash_and_verify_boot_a(self, image_path, expected_sha):
        """Flash IMAGE_PATH to boot_a, reboot into RAM Linux, and verify full SHA-256 readback."""
        need(digest(image_path) == expected_sha, f'{image_path} changed before flashing boot_a')
        self.fb.flash('boot_a', image_path)
        self.fb.run('reboot', 'bootloader')
        self.wait_fastboot_slot_a()
        self.reconnect()
        got = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[:1]
        return got == [expected_sha]

    def flash_verified_boot(self, boot_target):
        """Write the unchanged boot_a candidate once, then compare its full SHA-256."""
        want_sha = digest(boot_target)
        need(want_sha == self.state.get('verified_boot_sha256'),
             'boot-target.img changed since the RAM UEFI trial; re-run verify-boot')
        self.fb.flash('boot_a', boot_target)
        self.fb.run('reboot', 'bootloader')
        self.wait_fastboot_slot_a()
        self.reconnect()
        got = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[:1]
        if got != [want_sha]:
            resume_cmd = self.resume_command()
            restore_cmd = shlex.join([
                'python3', 'tools/install', 'restore-android', '--serial', self.args.serial,
                '--bundle', str(self.bundle), '--backup', str(self.work / 'backup'), '--erase-android',
            ])
            self.channel.reboot_bootloader()
            raise ValueError(
                'boot_a readback differed from the verified image. Stopped in fastboot. '
                f'Check the connection and backups before retrying: {resume_cmd} or {restore_cmd}'
            )
        self.mark_boot()
        if self.args.next_boot:
            self.channel.run('installer-device set-next-boot ' + self.args.next_boot)
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')

    def finish_install(self, new):
        keep = self.state.get('keep_android_linux', False)
        rehook = self.state.get('rehook_boot', True)
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
        for part in new.parts[len(CFG['protected']):]:
            size = int(self.fb.variable('partition-size:' + part.name), 16)
            need(size == part.size, f'Fastboot has stale geometry for {part.name}')
        boot_target = self.work / 'boot-target.img'
        if 'verify-boot:boot_a' in self.state['completed'] and 'flash-boot:boot_a' not in self.state['completed']:
            if self.state.get('verified_boot_sha256') != digest(boot_target):
                self.state['completed'] = [k for k in self.state['completed'] if k != 'verify-boot:boot_a']
                self.state['verified_boot_sha256'] = None
                self.save_state()
        actions = [] if keep else [('erase', name, None) for name in ('userdata', 'metadata')]
        actions += [('flash', name, file) for name, file in [
            ('macos_esp', self.work / 'esp.sparse'), ('macos_nvram', self.work / 'nvram-init.sparse'),
            (MACOS_NAME, self.file('disk'))]]
        # The store's header last, after the rest of the store is written (system_disk.py).
        actions.append(('flash-header', MACOS_NAME, self.file('disk_header')))
        # The identity always, the sensor pack when it was built: one RAM session for both.
        actions.append(('device-files', 'macos_esp', None))
        if rehook:
            actions.append(('verify-boot', 'boot_a', boot_target))
            actions.append(('flash-boot', 'boot_a', boot_target))
        for operation, name, file in actions:
            key = operation + ':' + name
            if key in self.state['completed']:
                continue
            if operation == 'erase':
                self.fb.run('erase', name)
            elif operation == 'device-files':
                self.write_device_files(new, next_boot=None if rehook else self.args.next_boot)
            elif operation == 'verify-boot':
                self.state['verified_boot_sha256'] = self.verify_boot_target(new, file)
            elif operation == 'flash-boot':
                self.flash_verified_boot(file)
            else:
                self.fb.flash(name, file)
            self.state['completed'].append(key)
            self.save_state()
        print('Installation written. UEFI trial passed and boot_a was verified by full readback. Keep the host backup.' if rehook
              else 'Installation written; boot_a already carries this bundle\'s Stage 0 and UEFI and was not written. '
                   'Keep the host backup.')
        if 'linux' in LAYOUT_SYSTEMS[self.args.layout] and not keep:
            self.linux_next()
        self.fb.run('reboot')

    def linux_next(self):
        print('Linux partitions are created; populate linux_rootfs and linux_data without rewriting boot_a:')
        print('NEXT Stage tools/boot-switch/linux/install (DESTDIR=<mounted-rootfs>) into your Ubuntu rootfs so '
              '/boot/piano is populated, then erase and flash linux_rootfs and linux_data in fastboot:')
        for name in ('linux_rootfs', 'linux_data'):
            print('  ' + shlex.join([*self.fb.base, 'erase', name]))
            print('  ' + shlex.join([*self.fb.base, '-S', '256M', 'flash', name, f'/path/to/{name}.img']))

    def installed_version(self):
        need(all(any(p.name == name and p.kind == TYPES[name] for p in self.table.parts)
                 for name in ('macos_esp', MACOS_NAME)), 'Missing typed macOS partitions')
        text = self.channel.run('installer-device version')
        print('Installed VERSION: ' + text)
        print('Candidate VERSION: ' + self.manifest['version'])
        installed = None
        for candidate in (text, *(line.strip() for line in reversed(text.splitlines()) if line.strip().startswith('{'))):
            try:
                parsed = json.loads(candidate)
            except json.JSONDecodeError:
                continue
            if isinstance(parsed, dict):
                installed = parsed
                break
        if installed is None:
            return None
        if self.manifest.get('project_sha256'):
            before = installed.get('project_sha256') if isinstance(installed, dict) else None
            print('Project image: ' + (before or 'none') +
                  ' -> ' + self.manifest['project_sha256'])
        return installed

    def macos_blocks(self, blocks, into):
        """Run INTO on the tablet over BLOCKS of the macos partition, read in block order (a pipeline's stage): its output."""
        runs = []
        for block in blocks:
            if runs and runs[-1][0] + runs[-1][1] == block:
                runs[-1][1] += 1
            else:
                runs.append([block, 1])
        listing = ''.join(f'{start} {count}\n' for start, count in runs).encode()
        self.channel.run(f"printf 'READY\\n'; head -c {len(listing)} > /run/blocks", data=listing, quiet=True)
        device = CFG['disk'] + str(self.table.part(MACOS_NAME).number)
        return self.channel.run(f'while read start count; do dd if={device} bs=4096 skip=$start count=$count 2>/dev/null; '
                                f'done < /run/blocks | {into}', timeout=600, quiet=True)

    def read_macos(self, blocks):
        """Blocks of the macos partition, read on the tablet in one command: {block: data}."""
        blocks = sorted(set(blocks))
        encoded = self.macos_blocks(blocks, 'gzip -c | base64')
        try:
            data = gzip.decompress(base64.b64decode(encoded))
        except (binascii.Error, EOFError, OSError, zlib.error) as error:
            raise RuntimeError(f'Reading the macos partition failed: {error}') from None
        page = system_disk.PAGE
        need(len(data) == page * len(blocks), 'Short read of the macos partition')
        self.blocks_read = getattr(self, 'blocks_read', 0) + len(blocks)
        return {block: data[i * page:(i + 1) * page] for i, block in enumerate(blocks)}

    def installed_system(self):
        """The installed system disk, read from the macos partition, against this bundle's (system_disk.SystemUpdate)."""
        image = self.file('disk') if 'disk' in self.manifest['files'] else None
        return system_disk.SystemUpdate(self.read_macos, self.manifest['disk_bytes'] // system_disk.PAGE, image)

    def verify_installer(self, directory):
        """Authenticate both local assets before Fastboot can execute the RAM image."""
        import lzma
        import tablet

        helper = runpy.run_path(str(REPO / 'boot/installer/installer-self-image'))
        raw = helper['source'](self.args.installer_manifest.resolve(), MIB)
        doc = json.loads(raw)
        need(isinstance(doc, dict) and tablet.parse_version(doc.get('version')), 'Invalid installer version')
        release = tablet.latest_release(version=doc['version'], manifest=raw)
        need(release, 'No authenticated installer release')
        pin = release['manifest_sha256']
        generation, files = helper['manifest'](raw, pin)
        image = helper['source'](self.args.installer_image.resolve(), files['installer.img']['size'])
        parts = helper['segments'](image, files)
        # Boot and upload exactly the verified bytes even if the download paths change.
        self.args.installer_image = directory / 'installer.img'
        self.args.installer_manifest = directory / tablet.RELEASE_MANIFEST
        self.args.installer_image.write_bytes(image)
        self.args.installer_manifest.write_bytes(raw)
        # The published image stays byte-identical. Only the private Fastboot copy
        # selects the recovery branch in /init, before ACM can race touch setup.
        decoder = lzma.LZMADecompressor(format=lzma.FORMAT_XZ, memlimit=128 * MIB)
        archive = decoder.decompress(parts['initramfs.img'], max_length=256 * MIB)
        need(decoder.eof and b"\nif ! grep -Eq '(^| )piano[.]host=1( |$)' /proc/cmdline" in archive,
             'This installer lacks host-only startup support')
        del archive
        hook = runpy.run_path(str(HOOK_TOOL))
        footer = hook['parse_avb_footer'](image)
        need(footer, 'Expected sealed installer image')
        payload = bytearray(image[:footer['original_size']])
        cmdline = parts['cmdline'].rstrip(b'\n') + b' piano.host=1'
        need(len(cmdline) < 512, 'Installer command line too long')
        payload[64:576] = cmdline.ljust(512, b'\0')
        self.host_image = directory / 'host.img'
        hook['seal_boot_image'](payload, len(image), None, AVBTOOL, self.host_image)
        self.generation = generation
        self.pending = dict(serial=self.args.serial, version=release['version'], pin=pin)
        self.installer_space = sum(map(len, parts.values())) + 4 * MIB
        self.image_sha = release['sha256']

    def update_installer(self):
        """Publish only the EFI installer. The next matching EFI boot owns confirmation."""
        import tablet

        need(self.existing in ('macos', 'linux-macos'), 'Expected an installed macOS layout')
        esp = self._esp(CFG['disk'] + str(self.table.part(ESP_NAME).number))
        directory = 'EFI/installer/' + self.generation
        self.channel.run(f'test -x {tablet.SELF_IMAGE}')

        def check_esp():
            for path in (UPDATE_TXN, tablet.STATE):
                need(not esp.exists(path), f'Interrupted operation on ESP: {path}')
            blocks, size = self.channel.run("stat -f -c '%a %S' /run/esp").split()
            free = int(blocks) * int(size)
            need(free >= 128 * MIB and free > self.installer_space, 'Insufficient free ESP space')
            return free

        with esp.mount_ro(), tempfile.TemporaryDirectory() as tmp:
            free = check_esp()
            menu = esp.fetch(MENU, Path(tmp) / 'unixnu.toml')
            menu_config.set_installer(menu.read_text(), directory)
        print(f'macos_esp ({free // MIB} MiB free): publish {directory} and update {MENU}.')
        print('Leave boot_a, super, GPT and disk.img unchanged.')
        if not self.apply:
            print('Add --execute to publish the installer and record pending EFI confirmation.')
            return

        pin = self.pending['pin']
        image, manifest = '/run/installer.img', '/run/installer-manifest.json'
        for local, remote, expected in ((self.args.installer_image, image, self.image_sha),
                                        (self.args.installer_manifest, manifest, pin)):
            self.channel.upload(local, remote)
            need(esp._checksum(remote) == expected, f'{remote} transfer mismatch')
        with esp.mount_rw():
            check_esp()
            esp.write_bytes(tablet.PENDING, json.dumps(self.pending, sort_keys=True).encode(), mount=False)
            self.channel.run(f'{tablet.SELF_IMAGE} /run/esp --from {image} --manifest {manifest} '
                             f'--manifest-sha256 {pin}', timeout=240)
        self.channel.reboot_bootloader()
        print('Reboot and choose “安装与更新” (Install and update) in the EFI menu to confirm the installer.')

    def update(self):
        """Upgrade ESP components in place, replace the System and Preboot volumes when the bundle's system is another
        (the Data volume stays), and re-hook Stage 0 / UEFI in boot_a after trial boot if needed."""
        self.validate_bundle()
        self.check_memory()
        installed = self.installed_version()
        systems = LAYOUT_SYSTEMS[self.manifest['layout']]
        need((self.existing == 'linux-macos') == ('linux' in systems), 'Linux presence differs from bundle layout')
        need(self.table.part(MACOS_NAME).size == self.manifest['store_bytes'], 'macos partition size differs from bundle')
        with self.installed_system() as system:
            return self._update_with_system(system, installed, systems)

    def _update_with_system(self, system, installed, systems):
        import esp_firmware
        firmware = esp_firmware.read_bundle(self)
        code = installed.get('root_code_sha256') if isinstance(installed, dict) else None
        reinstall = getattr(self.args, 'reinstall_system', False)
        esp_device = CFG['disk'] + str(self.table.part('macos_esp').number)
        esp = self._esp(esp_device)
        macos_device = CFG['disk'] + str(self.table.part(MACOS_NAME).number)
        has_ext4 = 'ext4_dxe' in self.manifest['files']
        prev_bin = 'EFI/DARWIN/BOOT.PREV.BIN'
        base_managed = [
            ('payload', 'EFI/DARWIN/BOOT.BIN', prev_bin),
            ('version', 'EFI/DARWIN/VERSION', None),
            ('uni_xnu_efi', 'EFI/UniXNU/UniXNU.efi', 'EFI/UniXNU/UniXNU.prev.efi'),
        ]
        if has_ext4:
            base_managed.append(('ext4_dxe', 'EFI/UniXNU/Ext4Dxe.efi', None))
        esp_prev_map = {rel: prev_rel for _, rel, prev_rel in base_managed if prev_rel}
        tracked_prev_files = tuple(dict.fromkeys([prev_bin, BOOT_PREV_ID, *(prev for _, _, prev in base_managed if prev)]))

        def read_decision(directory):
            has_txn = esp.exists(UPDATE_TXN)
            txn = None
            if has_txn:
                txn_file = esp.fetch(UPDATE_TXN, directory / 'UPDATE.TXN')
                txn = parse_update_txn(txn_file.read_text(encoding='utf-8'), self.manifest)
            decision = decide_update(
                system_differs=system.differs(),
                installed_root_code=code,
                target_root_code=self.manifest['root_code_sha256'],
                reinstall_system=reinstall,
                txn=txn,
                current_xid=system.installed_xid,
                current_checkpoint_block=system.installed_checkpoint_block,
                current_checkpoint_sha256=system.installed_checkpoint_sha256,
            )
            changed = []
            live_esp_hashes = {}
            rotate_prev_id = False
            for role, rel, prev_rel in base_managed:
                live_sha = self.channel.run(f'sha256sum {shlex.quote(f"/run/esp/{rel}")}').split()[0] if esp.exists(rel) else None
                live_esp_hashes[rel] = live_sha
                if live_sha == self.manifest['files'][role]['sha256']:
                    continue
                if live_sha is None or (role == 'payload' and decision.drop_prev):
                    prev_rel = None
                if role == 'payload' and prev_rel:
                    rotate_prev_id = _is_sha256_hex(code)
                    if not rotate_prev_id:
                        prev_rel = None
                changed.append((role, rel, prev_rel, live_sha))

            for prev_rel in tracked_prev_files:
                live_esp_hashes[prev_rel] = (
                    self.channel.run(f'sha256sum {shlex.quote(f"/run/esp/{prev_rel}")}').split()[0]
                    if esp.exists(prev_rel) else None
                )

            has_prev_id = live_esp_hashes.get(BOOT_PREV_ID) is not None
            remove_prev = decision.drop_prev
            if has_prev_id:
                prev_id_file = esp.fetch(BOOT_PREV_ID, directory / 'inspected-BOOT.PREV.ID')
                prev_id = prev_id_file.read_text(encoding='utf-8', errors='replace')
                remove_prev = remove_prev or not _prev_id_compatible(prev_id, self.manifest['root_code_sha256'])
            to_remove = []
            if remove_prev and not rotate_prev_id:
                if live_esp_hashes.get(prev_bin) is not None:
                    to_remove.append(prev_bin)
                if has_prev_id:
                    to_remove.append(BOOT_PREV_ID)
            return decision, changed, rotate_prev_id, to_remove, has_txn, txn, live_esp_hashes

        if not self.apply:
            with tempfile.TemporaryDirectory() as temporary, esp.mount_ro():
                decision, changed, rotate_prev_id, to_remove, _, _, _ = read_decision(Path(temporary))
                sync_firmware = not esp_firmware.matches(esp, firmware)
            if decision.replace_system:
                need(system.image is not None,
                     'The installed system is not this bundle\'s and this bundle carries none: run update with the '
                     'installation bundle, which replaces the system and keeps the Data volume')
                self.verify_files(['disk'])
                plan, _ = system.replace(self.manifest['store_bytes'])
                gib = (plan['metadata_blocks'] + plan['data_blocks']) * system_disk.PAGE / GIB
                print(f'System: {plan["installed"][0]} -> {plan["new"][0]}: the System and Preboot volumes are replaced in '
                      f'checkpoint {plan["xid"][1]}; the Data volume and the other volumes are not written', flush=True)
                self.preview(f'read {self.blocks_read} blocks of the macos partition (done); the installed Preboot volume was last '
                             f'written by {", ".join(plan["preboot_writers"])}')
                self.preview(f'write {plan["metadata_blocks"]} metadata and {plan["data_blocks"]} data blocks ({gib:.1f} GiB) '
                             f'into blocks free now, free the {plan["freed_blocks"]} blocks of the replaced volumes')
                for name in system_disk.UPDATE_IMAGES[:2]:
                    self.preview(f'blkstream {macos_device} {self.manifest["store_bytes"]} < {self.work / "system-update" / name}')
                self.preview('sync && echo 3 > /proc/sys/vm/drop_caches; the metadata pages and bitmap blocks written are read '
                             'back and compared (SHA-256); a difference stops here, before the commit, with the installed system '
                             'as it was')
                for name in system_disk.UPDATE_IMAGES[2:]:
                    self.preview(f'blkstream {macos_device} {self.manifest["store_bytes"]} < {self.work / "system-update" / name}')
                self.preview('sync && echo 3 > /proc/sys/vm/drop_caches; the commit superblock and its block 0 copy are read '
                             'back and compared (SHA-256) before recording SYSTEM_COMMITTED')
            elif decision.is_resuming:
                print(f'System: {system.system(system.installed)[0]}, resuming from {decision.resume_state}; '
                      'the macos partition is not written', flush=True)
            else:
                print(f'System: {system.system(system.installed)[0]}, this bundle\'s; the macos partition is not written', flush=True)
            self.preview('download /dev/disk/by-partlabel/boot_a (verify Stage 0 and board UEFI match bundle; '
                         're-hook and trial-boot if changed)')
            self.preview('when the ESP sensor pack is missing or corrupt:')
            self.preview_sensor_read()
            if sync_firmware:
                self.preview('upload and verify the complete ESP firmware generation before replacing BOOT.BIN')
            for role, rel, prev_rel, _ in changed:
                name = PurePosixPath(rel).name
                self.preview(f'upload {self.file(role)} -> /run/{name}.NEW; sha256sum /run/{name}.NEW')
                if prev_rel:
                    self.preview(f'cp /run/esp/{rel} /run/esp/{prev_rel}.NEW && sync && '
                                 f'mv /run/esp/{prev_rel}.NEW /run/esp/{prev_rel} && sync')
                    if role == 'payload' and rotate_prev_id:
                        self.preview(f'write {BOOT_PREV_ID} with the installed root code hash')
                self.preview(f'cp /run/{name}.NEW /run/esp/{rel}.NEW && sync && mv /run/esp/{rel}.NEW /run/esp/{rel} && sync')
            if to_remove:
                self.preview('remove ' + ' and '.join(to_remove))
            self.preview('when boot_a Stage 0 or board UEFI differs: re-hook boot_a in the host work directory, '
                         f'trial the bundle UEFI in RAM with "{TRIAL_BOOT_ARGS}", verify PMIC SDAM2 guard counters clear, '
                         'then flash boot_a and readback; otherwise reboot via fastboot (boot_a untouched)')
            self.preview_mark_boot()
            self.verify_files([role for role, _, _ in base_managed] + ['stage0', 'uefi_esp'])
            with tempfile.TemporaryDirectory() as temporary:
                boot_copy = Path(temporary) / 'boot_a.img'
                self.channel.download('/dev/disk/by-partlabel/boot_a', boot_copy)
                expected_boot = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[0]
                need(digest(boot_copy) == expected_boot, 'boot_a transfer mismatch while checking Stage 0')
                whole, _, err = self._inspect_boot_result(boot_copy)
                if not whole:
                    if isinstance(err, zlib.error):
                        raise ValueError('Invalid compressed kernel in boot_a') from err
                    if 'android' not in systems:
                        print('Read-only update plan. boot_a: torn (re-hook required). ' + BOOT_V4_REQUIRED)
                    elif self.args.android_backup:
                        print('boot_a: torn (re-hook required from --android-backup)')
                        print('Read-only update plan. Add --execute to apply updates; the Android partitions and the Data volume are '
                              'untouched.')
                    else:
                        print('boot_a: torn (re-hook required; supply --android-backup with the original intact boot_a.img)')
                        print('Read-only update plan. Add --execute to apply updates; the Android partitions and the Data volume are '
                              'untouched.')
                    return
                boot_ok = self.keeps_boot(boot_copy)
                if not boot_ok and 'android' not in systems:
                    print('Read-only update plan. boot_a: re-hook required. ' + BOOT_V4_REQUIRED)
                    return
                print('boot_a: unchanged' if boot_ok else 'boot_a: re-hook required')
                print('Read-only update plan. Add --execute to apply updates; the Android partitions and the Data volume are '
                      'untouched.')
                return

        self.verify_files([role for role, _, _ in base_managed] + ['stage0', 'uefi_esp'])
        backup = self.work / 'update-backup' / (time.strftime('%Y%m%dT%H%M%SZ', time.gmtime()) + f'-{time.time_ns()}')
        with tempfile.TemporaryDirectory() as temporary:
            boot_copy = Path(temporary) / 'boot_a.img'
            self.channel.download('/dev/disk/by-partlabel/boot_a', boot_copy)
            expected_boot = self.channel.run('sha256sum /dev/disk/by-partlabel/boot_a').split()[0]
            need(digest(boot_copy) == expected_boot, 'boot_a transfer mismatch while checking Stage 0')
            whole, _, err = self._inspect_boot_result(boot_copy)
            if not whole and isinstance(err, zlib.error):
                raise ValueError('Invalid compressed kernel in boot_a') from err
            if not whole and 'android' not in systems:
                raise ValueError(BOOT_V4_REQUIRED)
            if not whole:
                need(self.args.android_backup is not None,
                     'boot_a appears truncated or corrupt (possible power cut during boot_a write); '
                     'supply --android-backup with the original intact boot_a.img or run restore-android')
                fallback = self.args.android_backup / 'boot_a.img'
                need(fallback.is_file() and fallback.stat().st_size == boot_copy.stat().st_size,
                     f'Supply a full original boot_a.img in --android-backup ({boot_copy.stat().st_size} B)')
                fb_whole, fb_hooked = self.inspect_boot(fallback)
                need(fb_whole and (fb_hooked is None or fb_hooked['have_android']),
                     '--android-backup/boot_a.img is not a valid Android boot image')
                print('WARNING live boot_a is torn; re-hooking from --android-backup/boot_a.img', flush=True)
                boot_source = fallback
                boot_ok = False
            else:
                boot_ok = self.keeps_boot(boot_copy)
                boot_source = boot_copy
            if not boot_ok and 'android' not in systems:
                raise ValueError(BOOT_V4_REQUIRED)
            boot_target = None
            orig_boot_sha = None
            if not boot_ok:
                boot_backup = backup / 'boot_a.img'
                backup.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(boot_source, boot_backup)
                orig_boot_sha = digest(boot_backup)
                if whole:
                    need(orig_boot_sha == expected_boot, 'boot_a backup copy mismatch')
                self.work.mkdir(parents=True, exist_ok=True)
                boot_target = self.work / 'boot-target.img'
                runpy.run_path(str(HOOK_TOOL))['hook_boot_image'](
                    android_path=boot_backup,
                    stage0_path=self.file('stage0'),
                    uefi_path=self.file('uefi_esp'),
                    output_path=boot_target,
                    board_path=self.board_toml,
                    gop_path=self.gop_toml,
                    avbtool_path=AVBTOOL,
                )
                need(boot_target.stat().st_size == boot_copy.stat().st_size,
                     f'Re-hooked boot_a ({boot_target.stat().st_size} B) differs from live boot_a ({boot_copy.stat().st_size} B)')

        backup.mkdir(parents=True, exist_ok=True)
        # Read ESP state and UPDATE.TXN BEFORE deciding whether to replace the APFS system volumes.
        with esp.mount_ro():
            decision, changed, rotate_prev_id, to_remove, has_txn, txn, live_esp_hashes = read_decision(backup)
            sync_firmware = not esp_firmware.matches(esp, firmware)
            try:
                has_pack = self.installed_sensor_pack(esp, backup)
            except (OSError, RuntimeError, ValueError) as error:
                print(f'WARNING Sensor pack could not be verified, leaving it in place: {error}', flush=True)
                has_pack = True
            has_toml = esp.exists(MENU)
            replace = decision.replace_system
            drop_prev = decision.drop_prev
            original_esp = txn.get('original_esp') if decision.is_resuming else live_esp_hashes
            backed_up = []
            backed_up_rels = set()

            def backup_esp_file(rel, expected_sha):
                if expected_sha is None or rel in backed_up_rels:
                    return
                dst = backup / PurePosixPath(rel).name
                self.channel.download('/run/esp/' + rel, dst)
                need(digest(dst) == expected_sha, f'{rel} backup transfer mismatch')
                backed_up.append((dst, rel))
                backed_up_rels.add(rel)

            for _, rel, prev_rel, live_sha in changed:
                backup_esp_file(rel, live_sha)
                if prev_rel:
                    backup_esp_file(prev_rel, live_esp_hashes.get(prev_rel))
            if rotate_prev_id:
                backup_esp_file(BOOT_PREV_ID, live_esp_hashes.get(BOOT_PREV_ID))
            for rel in to_remove:
                backup_esp_file(rel, live_esp_hashes.get(rel))
            if boot_target is not None and has_toml:
                menu = esp.fetch(MENU, backup / 'unixnu.toml')
                need(not menu.read_bytes().startswith(b'# piano-update-trial'),
                     'An interrupted UEFI trial menu is still installed. Restore the original unixnu.toml '
                     'from the earlier update backup, or remove the trial menu if no menu existed.')

        txn_pre_xid = txn.get('pre_xid') if txn is not None else None
        txn_target_xid = txn.get('target_xid') if txn is not None else None
        txn_checkpoint_block = txn.get('target_checkpoint_block') if txn is not None else None
        txn_checkpoint_sha256 = txn.get('target_checkpoint_sha256') if txn is not None else None
        new_system = None
        if replace:
            need(system.image is not None,
                 'The installed system is not this bundle\'s and this bundle carries none: run update with the '
                 'installation bundle, which replaces the system and keeps the Data volume')
            self.verify_files(['disk'])
            plan, new_system = system.replace(self.manifest['store_bytes'])
            txn_pre_xid, txn_target_xid = plan['xid']
            txn_checkpoint_block = plan['commit_block']
            txn_checkpoint_sha256 = plan['commit_sha256']
            gib = (plan['metadata_blocks'] + plan['data_blocks']) * system_disk.PAGE / GIB
            print(f'System: {plan["installed"][0]} -> {plan["new"][0]}: the System and Preboot volumes are replaced in '
                  f'checkpoint {plan["xid"][1]}; the Data volume and the other volumes are not written', flush=True)
        elif decision.is_resuming:
            print(f'System: {system.system(system.installed)[0]}, resuming from {decision.resume_state}; '
                  'the macos partition is not written', flush=True)
        else:
            print(f'System: {system.system(system.installed)[0]}, this bundle\'s; the macos partition is not written', flush=True)

        # Finish the read-only stock transaction before any System or ESP writes.
        sensor_sha256 = None if has_pack else self.sensor_pack()
        will_mutate = bool(new_system or sync_firmware or changed or to_remove or decision.is_resuming)
        if will_mutate and not decision.skip_prepare_write:
            if not new_system:
                txn_pre_xid = txn_target_xid = None
                txn_checkpoint_block = txn_checkpoint_sha256 = None
            self._write_update_txn(
                'PREPARED', esp_device, replace_system=drop_prev, previous_root_code=code,
                pre_xid=txn_pre_xid,
                target_xid=txn_target_xid,
                target_checkpoint_block=txn_checkpoint_block,
                target_checkpoint_sha256=txn_checkpoint_sha256,
                original_esp=original_esp,
            )

        if new_system:
            self.write_system(new_system)
            self._write_update_txn(
                'SYSTEM_COMMITTED', esp_device, replace_system=True, previous_root_code=code,
                pre_xid=txn_pre_xid, target_xid=txn_target_xid,
                target_checkpoint_block=txn_checkpoint_block,
                target_checkpoint_sha256=txn_checkpoint_sha256,
                original_esp=original_esp,
            )
        elif decision.is_resuming and decision.resume_state == 'PREPARED' and drop_prev:
            self._write_update_txn(
                'SYSTEM_COMMITTED', esp_device, replace_system=True, previous_root_code=code,
                pre_xid=txn_pre_xid, target_xid=txn_target_xid,
                target_checkpoint_block=txn_checkpoint_block,
                target_checkpoint_sha256=txn_checkpoint_sha256,
                original_esp=original_esp,
            )

        if sync_firmware or changed or to_remove:
            staged_files = []
            try:
                for role, rel, _, _ in changed:
                    staged = '/run/' + PurePosixPath(rel).name + '.NEW'
                    staged_files.append(staged)
                    self.channel.upload(self.file(role), staged)
                    need(self.channel.run('sha256sum ' + shlex.quote(staged)).split()[0] == self.manifest['files'][role]['sha256'],
                         f'{rel} transfer mismatch')
                with esp.mount_rw():
                    if sync_firmware:
                        esp_firmware.publish(esp, firmware)
                    elif firmware:
                        need(esp_firmware.matches(esp, firmware), 'ESP firmware changed before BOOT.BIN update')
                    if changed:
                        self.channel.run('mkdir -p /run/esp/EFI/DARWIN /run/esp/EFI/UniXNU')
                        for role, rel, prev_rel, _ in changed:
                            staged = '/run/' + PurePosixPath(rel).name + '.NEW'
                            dst = '/run/esp/' + rel
                            dst_new = dst + '.NEW'
                            q_staged = shlex.quote(staged)
                            q_dst = shlex.quote(dst)
                            q_dst_new = shlex.quote(dst_new)
                            if prev_rel:
                                prev = '/run/esp/' + prev_rel
                                prev_new = prev + '.NEW'
                                q_prev = shlex.quote(prev)
                                q_prev_new = shlex.quote(prev_new)
                                self.channel.run(
                                    f'cp {q_dst} {q_prev_new} && sync && '
                                    f'mv {q_prev_new} {q_prev} && sync'
                                )
                                if role == 'payload' and rotate_prev_id:
                                    esp.write_bytes(
                                        BOOT_PREV_ID, (code.lower() + '\n').encode('ascii'), mount=False
                                    )
                            self.channel.run(
                                f'cp {q_staged} {q_dst_new} && sync && mv {q_dst_new} {q_dst} && sync'
                            )
                            need(self.channel.run(f'sha256sum {q_dst}').split()[0] ==
                                 self.manifest['files'][role]['sha256'], f'{rel} update readback mismatch')
                    if to_remove:
                        esp.remove(to_remove, mount=False)
            finally:
                if staged_files:
                    try:
                        self.channel.run('rm -f ' + ' '.join(shlex.quote(p) for p in staged_files))
                    except Exception as exc:
                        print(f'warning: failed to clean up staged files: {exc}', file=sys.stderr)

        if will_mutate:
            self._write_update_txn(
                'ESP_COMMITTED', esp_device, replace_system=drop_prev, previous_root_code=code,
                pre_xid=txn_pre_xid, target_xid=txn_target_xid,
                target_checkpoint_block=txn_checkpoint_block,
                target_checkpoint_sha256=txn_checkpoint_sha256,
                original_esp=original_esp,
            )

        if sensor_sha256:
            previous = backup / PurePosixPath(sensors.PACK).name
            self.install_files([], esp_device, sensor_sha256=sensor_sha256,
                               previous_sha256=digest(previous) if previous.is_file() else None)

        if boot_target is not None:
            want_boot_sha = digest(boot_target)
            recovery = (f'Restore {backup / "unixnu.toml"} to {MENU}' if has_toml else f'Remove {MENU}')
            healthy, _ = self._run_uefi_trial(
                esp_device,
                systems=LAYOUT_SYSTEMS[self.manifest['layout']],
                trial_toml_name='unixnu-update-trial.toml',
                prefix='# piano-update-trial\n',
                timeout_message=lambda exc: (
                    f'UEFI trial did not return ({exc}). boot_a is unchanged. '
                    f'{recovery} on macos_esp before retrying. ESP backups are in {backup}.'
                ),
            )
            esp = self._esp(esp_device)
            restore_or_remove_trial_menu(
                esp, MENU, has_toml=has_toml, backup_menu_path=backup / 'unixnu.toml',
                install_files=self.install_files,
            )
            if not healthy:
                # The previous BOOT.BIN is for the system replaced: with a new system, the ESP keeps this bundle's files.
                # Rollback restored a consistent state (or kept the new ESP with the new system); clear UPDATE.TXN
                # so retrying with a different fixed bundle is not blocked.
                rollback = rollback_update_esp(
                    esp=esp, install_files=self.install_files, backed_up=backed_up,
                    drop_prev=drop_prev, clear_txn=will_mutate or has_txn,
                    channel=self.channel, clear_sdam=True,
                    original_esp=original_esp, is_resuming=decision.is_resuming,
                    esp_prev_map=esp_prev_map,
                )
                self.channel.reboot_bootloader()
                need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
                detail = _esp_rollback_detail(rollback, for_boot_mismatch=False)
                need(False,
                     'UEFI trial did not clear the PMIC SDAM2 guard counters and acknowledge the trial; '
                     'boot_a was unchanged' + detail)
            self.channel.reboot_bootloader()
            need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
            need(digest(boot_target) == want_boot_sha, 'boot-target.img changed during the UEFI trial')
            if not self._flash_and_verify_boot_a(boot_target, want_boot_sha):
                print('WARNING updated boot_a readback differed; restoring original boot_a.', flush=True)
                self.channel.reboot_bootloader()
                need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
                restored_boot = self._flash_and_verify_boot_a(backup / 'boot_a.img', orig_boot_sha)
                esp = self._esp(esp_device)
                rollback = rollback_update_esp(
                    esp=esp, install_files=self.install_files, backed_up=backed_up,
                    drop_prev=drop_prev, clear_txn=(will_mutate or has_txn) and restored_boot,
                    original_esp=original_esp, is_resuming=decision.is_resuming,
                    esp_prev_map=esp_prev_map,
                )
                detail = _esp_rollback_detail(rollback, for_boot_mismatch=True)
                self.channel.reboot_bootloader()
                need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
                if not restored_boot:
                    flash_cmd = shlex.join([*self.fb.base, 'flash', 'boot_a', str(backup / 'boot_a.img')])
                    esp_note = detail if detail else '; ESP files were left unchanged'
                    need(False,
                         f'Updated boot_a readback mismatch AND original boot_a restore readback failed; '
                         f'stopped in fastboot and preserved {UPDATE_TXN} on the ESP. '
                         f'Re-flash the backup before booting: {flash_cmd}{esp_note}')
                if not rollback.complete and not rollback.skipped_for_new_system:
                    need(False,
                         f'Updated boot_a readback mismatch; restored original boot_a '
                         f'(boot_a readback verified), but stopped in fastboot because ESP rollback '
                         f'was incomplete{detail}')
                self.fb.run('reboot')
                need(False, 'Updated boot_a readback mismatch; restored original boot_a' + detail
                     + ' (boot_a readback verified)')

        if will_mutate or has_txn:
            self._remove_esp_files([UPDATE_TXN], esp_device)

        self.mark_boot()
        self.channel.reboot_bootloader()
        boot_note = ('boot_a (Stage 0/UEFI) and ESP' if boot_target is not None
                     else ('ESP boot components' if changed else 'ESP'))
        print(boot_note + (' updated' if (sync_firmware or changed or boot_target is not None) else ' unchanged') +
              ('; sensor pack added' if sensor_sha256 else '') +
              ('; the System and Preboot volumes replaced' if replace else '') +
              ('. The Data volume was not written.' if boot_target is not None
               else '. boot_a and the Data volume were not written.'))
        self.fb.run('reboot')

    def write_system(self, write):
        """Write the images that replace the System and Preboot volumes (system_disk.update_images) over the RAM
        installer's raw USB ACM stream (blkstream): the new pages, all free in the installed container, then the bitmap
        blocks that mark them present, which leave the container as it was; once the metadata pages and bitmap blocks
        read back from real storage (caches dropped) as written, the checkpoint superblock that commits the new system,
        and block 0's copy of it, which are also read back after dropping caches before recording SYSTEM_COMMITTED.
        A stop before the commit leaves the installed system, and update starts anew; a stop
        after it leaves the new system, and update with this bundle finishes the ESP."""
        target = self.work / 'system-update'
        shutil.rmtree(target, ignore_errors=True)
        target.mkdir(parents=True)
        need(shutil.disk_usage(target).free > self.file('disk').stat().st_size,
             f'{target} needs room for the system images (as much as {self.file("disk").name}); nothing was written')
        plan = write(target)
        print(f'System images: {plan["pages"]} pages and {plan["bitmap_blocks"]} bitmap blocks', flush=True)
        device = CFG['disk'] + str(self.table.part(MACOS_NAME).number)
        part_bytes = self.manifest['store_bytes']
        self.channel.run('blockdev --setrw ' + CFG['disk'])
        link_lost = False
        try:
            for name in system_disk.UPDATE_IMAGES[:2]:
                self.channel.stream_sparse(device, target / name, part_bytes, label=f'stream {name} -> {device}')
            self.channel.run('sync && echo 3 > /proc/sys/vm/drop_caches')
            blocks, expected = plan['check']
            got = self.macos_blocks(blocks, 'sha256sum').split()[:1]
            need(got == [expected], f'The macos partition does not read back what was written ({len(blocks)} metadata and bitmap '
                 'blocks); the system was not committed and the installed one is as it was. Run update again')
            for name in system_disk.UPDATE_IMAGES[2:]:
                self.channel.stream_sparse(device, target / name, part_bytes, label=f'stream {name} -> {device}')
            self.channel.run('sync && echo 3 > /proc/sys/vm/drop_caches')
            commit_blocks, expected_commit = plan['commit_check']
            got_commit = self.macos_blocks(commit_blocks, 'sha256sum').split()[:1]
            need(got_commit == [expected_commit],
                 f'The macos partition commit blocks ({len(commit_blocks)} blocks) did not read back what was written; '
                 'the system commit could not be verified. Re-run update.')
        except (ConnectionError, TimeoutError, OSError):
            link_lost = True
            raise
        finally:
            if not link_lost:
                active_exc = sys.exc_info()[0] is not None
                try:
                    self.channel.run('blockdev --setro ' + CFG['disk'])
                except Exception as exc:
                    if not active_exc:
                        raise
                    print(f'warning: failed to restore read-only mode after error: {exc}', file=sys.stderr)
        shutil.rmtree(target)

    def restore_android(self):
        backup, record, saved = validate_restore_backup(
            backup_dir=self.args.backup, serial=self.args.serial, table=self.table,
            protected_count=len(CFG['protected']), triplet=TRIPLET,
            parse_table=parse, validate_table=validate,
        )
        need(record.get('android_source'), 'The backup holds no original Android boot')
        # A backup taken after an earlier macOS install or interrupted repartition is not a stock original;
        # rebuild the stock table with userdata spanning to the end of the disk.
        original = stock(saved) if validate(saved).endswith('macos') else saved
        cmd = commands(self.table, original)
        show(original)
        self.preview(shlex.join(cmd) if cmd else 'keep the GPT, already the original')
        self.preview('fastboot erase userdata; fastboot erase metadata')
        for name in ('init_boot_a', 'vendor_boot_a', 'boot_a'):
            self.preview(shlex.join([*self.fb.base, '-S', '256M', 'flash', name, str(backup / 'android' / (name + '.img'))]))
        self.preview('fastboot reboot')
        if not self.apply:
            print('Read-only recovery plan. Add --erase-android to restore and erase Android data.')
            return
        self.write_table(self.table, original, cmd)
        self.channel.reboot_bootloader()
        need(self.fb.variable('current-slot') == 'a', 'Active slot changed')
        for name in ('userdata', 'metadata'):
            self.fb.run('erase', name)
        for name in ('init_boot_a', 'vendor_boot_a', 'boot_a'):
            self.fb.flash(name, backup / 'android' / (name + '.img'))
        self.fb.run('reboot')
        print('Original Android boot and GPT restored. Complete Android setup again.')
        print('This does not recover erased files or old Linux/macOS filesystems. Keep the bootloader unlocked.')


# The new host-only inspection and refusal reporting additions are contributed
# under BSD-2-Clause-Patent. Existing file terms remain unchanged.
class PreflightParser(argparse.ArgumentParser):
    def error(self, message):
        # argparse messages may contain private paths or serials.
        super().error('invalid or unrecognized argument: [redacted]')


def cli(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    if argv and argv[0] == 'preflight':
        p = PreflightParser(prog='tools/install preflight', allow_abbrev=False,
                            description='Read host and Fastboot diagnostics without booting an image.')
        p.add_argument('--serial', help='Select a Fastboot device')
        p.add_argument('--json', action='store_true', help='Print the report as JSON')
        p.add_argument('--show-serial', action='store_true', help='Include the private device serial')
        args = p.parse_args(argv[1:])
        from safety import preflight
        return preflight(args)

    p = argparse.ArgumentParser(description='Xiaomi Pad 8 Pro (piano) installer. Default: read-only plan.',
                                epilog='For diagnostics without booting an image, see tools/install preflight --help.')
    p.add_argument('action', nargs='?', choices=('inspect', 'install', 'resume', 'update', 'update-installer', 'restore-android'), default='install')
    p.add_argument('--serial', required=True)
    p.add_argument('--bundle', type=Path, help='Local bundle produced by tools/installer-pack')
    p.add_argument('--layout', choices=LAYOUTS, default='macos')
    p.add_argument('--android-gib', type=int, help='install: Android userdata size in GiB (default: board minimum)')
    p.add_argument('--linux-gib', type=int, help='install: total Linux (rootfs + data) size in GiB (default: 50/50 split)')
    p.add_argument('--keep-android-linux', action='store_true',
                   help='install: preview a macOS-only reinstall preserving Android and Linux (preview only)')
    p.add_argument('--next-boot', choices=menu_config.SYSTEM_ORDER,
                   help='One-shot OS to boot once after install/resume (menu default unchanged)')
    p.add_argument('--work', type=Path, default=Path('piano-install'), help='Private host backup and scratch directory')
    p.add_argument('--allow-unpinned-rom-sensors', action='store_true',
                   help='accept an unpinned sensor tree from this tablet, retaining path and size checks')
    p.add_argument('--backup', type=Path, help='Saved backup directory for restore-android')
    p.add_argument('--android-backup', type=Path, help='Original full boot_a.img/init_boot_a.img/vendor_boot_a.img')
    p.add_argument('--installer-image', type=Path, help='RAM image, required for restore without a bundle')
    p.add_argument('--installer-manifest', type=Path, help='update-installer: matching release installer-manifest.json')
    p.add_argument('--port', help='Override the USB ACM path selected by the tablet serial number')
    p.add_argument('--fastboot', default='fastboot', help='Fastboot executable')
    p.add_argument('--erase-android', action='store_true', help='Allow destructive restore-android or resume a previously transferred system disk')
    p.add_argument('--execute', action='store_true',
                   help='Apply an OS or EFI installer update or resume a previously transferred installation that keeps Android and Linux')
    p.add_argument('--reinstall-system', action='store_true',
                   help='update: replace the System and Preboot volumes with the bundle\'s even when they are the same system, '
                        'keeping the Data volume (repair)')
    args = p.parse_args(argv)
    if args.action == 'update-installer':
        if args.bundle or args.erase_android or not (args.installer_image and args.installer_manifest):
            p.error('update-installer requires --installer-image and --installer-manifest without --bundle or --erase-android')
    elif args.installer_manifest:
        p.error('--installer-manifest applies only to update-installer')
    if args.action in ('install', 'resume', 'update') and not args.bundle:
        p.error('--bundle is required')
    if args.action == 'inspect' and not (args.bundle or args.installer_image):
        p.error('inspect needs --installer-image or --bundle')
    if args.action == 'inspect' and (args.erase_android or args.execute):
        p.error('inspect is always read-only; omit --erase-android and --execute')
    if args.keep_android_linux and (args.action != 'install' or args.erase_android):
        p.error('--keep-android-linux applies only to install previews without --erase-android')
    if args.erase_android and args.action == 'update':
        p.error('update erases nothing and executes with --execute')
    if args.action == 'install' and (args.execute or args.erase_android):
        p.error(SYSTEM_DISK_LIMIT)
    if args.execute and args.action not in ('update', 'update-installer', 'resume'):
        p.error('--execute applies to update, update-installer or a resume that keeps Android and Linux')
    if args.action == 'restore-android' and (not args.backup or not (args.bundle or args.installer_image)):
        p.error('restore-android needs --backup and --bundle or --installer-image')
    if args.reinstall_system and args.action != 'update':
        p.error('--reinstall-system applies to update')
    if args.next_boot and args.action not in ('install', 'resume'):
        p.error('--next-boot applies to install and resume')
    if args.next_boot and args.action == 'install' and args.next_boot not in LAYOUT_SYSTEMS[args.layout]:
        p.error(f'--next-boot {args.next_boot} is not in layout {args.layout} '
                f'(available: {", ".join(LAYOUT_SYSTEMS[args.layout])})')
    if (args.android_gib is not None or args.linux_gib is not None) and args.action != 'install':
        p.error('--android-gib and --linux-gib apply to install')
    if args.linux_gib is not None and 'linux' not in LAYOUT_SYSTEMS[args.layout]:
        p.error(f'--linux-gib requires a Linux layout (not {args.layout})')
    if not re.fullmatch(r'[A-Za-z0-9_-]+', args.serial):
        p.error('Invalid serial')
    os.umask(0o077)
    if args.action == 'update-installer':
        with tempfile.TemporaryDirectory() as tmp:
            return run_host(args, Path(tmp))
    return run_host(args)


def run_host(args, directory=None):
    try:
        return _run_host(args, directory)
    except (ValueError, RuntimeError) as error:
        from safety import explain
        explain(error)
        raise


def _run_host(args, directory):
    app = Installer(args)
    if args.action == 'update-installer':
        app.verify_installer(directory)
    if app.apply and app.manifest and args.action in ('install', 'resume', 'update'):
        # Hash the bundle (the system disk store alone is tens of GB) before the RAM installer's session timer starts.
        app.verify_files([role for role in ('disk', 'esp', 'payload', 'version', 'stage0', 'uefi_esp',
                                            'uni_xnu_efi', 'ext4_dxe', 'unixnu_toml')
                          if role in app.manifest['files']])
    try:
        app.connect()
        try:
            getattr(app, args.action.replace('-', '_'))()
        except Exception as refusal:
            if not app.apply and (args.action == 'update-installer' or
                                  (args.action == 'update' and isinstance(refusal, ValueError))):
                try:
                    app.finish_preview()
                except Exception as exit_error:
                    raise refusal from exit_error
            raise
        if not app.apply:
            app.finish_preview()
    finally:
        if app.channel:
            app.channel.close()


if __name__ == '__main__':
    cli()
