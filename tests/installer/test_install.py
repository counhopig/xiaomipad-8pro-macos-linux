#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline acceptance: real geometry, complete unified boot-manager transactions across all four layouts, no physical device IO."""
import argparse
import base64
import contextlib
from dataclasses import replace
import hashlib
import io
import json
import os
from pathlib import Path
import re
import runpy
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
sys.path.insert(0, str(REPO / 'boot/menu'))
import config as menu_config  # noqa: E402
import esp as esp_mod  # noqa: E402
import esp_firmware  # noqa: E402
import identity  # noqa: E402
import main  # noqa: E402
import sensors  # noqa: E402
from layout import (  # noqa: E402
    ALIGN,
    CFG,
    GIB,
    LAYOUT_SYSTEMS,
    LAYOUTS,
    SECTOR,
    TYPES,
    MACOS_NAME,
    Partition,
    Table,
    commands,
    disk_capacity_mib,
    keep_partitions,
    macos_bytes,
    parse,
    plan,
    validate,
)
from sparse import MAGIC, logical_size, zero_image  # noqa: E402

SERIAL = 'FIXTURE'
GUID = '00000000-0000-0000-0000-000000000001'
RECORDED = None
LOG_DIR = None
HOOK = runpy.run_path(str(REPO / 'tools/boot-hook.py'))
AVBTOOL = REPO / 'tools/build-support/avbtool.py'
BOOT_BYTES = 4 * 1024 * 1024
AUX_BYTES = 5 * 4096


def captured(table):
    lines = [f'Disk /dev/sda: {table.sectors} sectors, 473.8 GiB',
             'Sector size (logical/physical): 4096/4096 bytes',
             'Disk identifier (GUID): ' + table.guid,
             f'First usable sector is 6, last usable sector is {table.last}']
    for p in table.parts:
        lines.append(f'{p.number:3} {p.first} {p.last} 1.0 GiB  FFFF {p.name}')
    for p in table.parts:
        lines += [f'Partition GUID code: {p.kind}', f'Partition unique GUID: {p.guid}',
                  f'First sector: {p.first}', f'Last sector: {p.last}', f'Attribute flags: {p.flags}',
                  f"Partition name: '{p.name}'"]
    return '\n'.join(lines)


def original_table():
    if RECORDED:
        return parse(RECORDED.read_text())
    # Public fixture retains only model-wide geometry; identities are synthetic. An Android, Linux and macOS install.
    parts = [Partition(p['number'], p['first'], p['last'], p['name'], p['type'], GUID)
             for p in CFG['protected']]
    for n, first, last, name in [(34, 3632128, 55798783, 'userdata'),
                                (35, 55799808, 71528447, 'linux_rootfs'),
                                (36, 71528448, 97742847, 'linux_data'),
                                (37, 97742848, 98004991, 'macos_esp'),
                                (38, 98004992, 98007039, 'macos_nvram'),
                                (39, 98007040, 124552186, MACOS_NAME)]:
        parts.append(Partition(n, first, last, name, TYPES[name], GUID))
    return Table(CFG['disk_sectors'], CFG['last_usable_lba'], GUID, parts)


def installed_table(layout='android-linux-macos', **sizes):
    """A tablet as this version installs it, with synthetic partition GUIDs."""
    table = plan(original_table(), layout, 0, **sizes)
    return replace(table, parts=[replace(p, guid=p.guid or GUID) for p in table.parts])


def earlier_layout_table():
    """The layout before the system disk: a system volume (macos_root) and Data (macos_data) where macos is now."""
    table = installed_table()
    macos = table.part(MACOS_NAME)
    split = macos.first + 48 * GIB // SECTOR
    return replace(table, parts=table.parts[:-1] + [
        Partition(macos.number, macos.first, split - 1, 'macos_root', TYPES[MACOS_NAME], GUID),
        Partition(macos.number + 1, split, macos.last, 'macos_data', TYPES[MACOS_NAME], GUID)])


def distinct(table):
    """TABLE with a unique GUID and attributes of its own for every partition, so that keeping them is observable."""
    return replace(table, parts=[replace(p, guid=f'{p.number:08X}-0000-4000-8000-000000000000', flags=f'{p.number:016X}')
                                 for p in table.parts])


def stock_table():
    table = original_table()
    return replace(table, parts=table.parts[:33] + [replace(table.part('userdata'), last=table.last)])


def sealed_boot(data, total_bytes=AUX_BYTES):
    return (data + bytes(total_bytes))[:total_bytes - 64] + b'AVBf' + bytes(60)


def sparse_fill_zero(logical_bytes):
    blocks = logical_bytes // 4096
    return struct.pack('<IHHHHIIIIHHIII', MAGIC, 1, 0, 28, 12, 4096, blocks, 1, 0, 0xCAC2, 0, blocks, 16, 0)


def make_arm64_image(tag=b'kernel', size=4096, image_size=None, efi_stub=True):
    buf = bytearray(size)
    code0 = 0xFA405A4D if efi_stub else 0xD503201F
    struct.pack_into('<IIQQQ', buf, 0, code0, 0x14000000 | ((64 - 4) // 4), 0, image_size or (2 * size), 0x0A)
    if efi_stub:
        buf[:2] = b'MZ'
    buf[56:60] = b'ARMd'
    buf[64:64 + len(tag)] = tag
    return bytes(buf)


def make_v4_android_raw(kernel, ramdisk=b'gki-ramdisk', cmdline=b'console=ttynull bootconfig'):
    hdr = bytearray(4096)
    struct.pack_into('<8sIIII', hdr, 0, b'ANDROID!', len(kernel), len(ramdisk), 0x1E0001A7, 1584)
    struct.pack_into('<I', hdr, 40, 4)
    hdr[44:44 + len(cmdline)] = cmdline
    out = bytes(hdr) + kernel + bytes(-len(kernel) % 4096)
    if ramdisk:
        out += ramdisk + bytes(-len(ramdisk) % 4096)
    return out


# This tablet's persist registry and SoC identity as the RAM installer reports them (mainline socinfo), and the
# same identity as Android's /sys/devices/soc0 shows it.
REGISTRY = {'registry/registry/sns_reg_accel': b'{"accel": 1}\n', 'registry/registry/sns_reg_als': b'\x00\x01als',
            'registry/sns_reg_version': b'4\n', 'registry/parsed_file_list.csv': b'a.json,1\n'}
SOCINFO = ('SOC0 soc_id 639\nSOC0 revision 2.0\nSOCINFO hardware_platform 8\n'
           'SOCINFO hardware_platform_subtype 0\nSOCINFO platform_version 65536')
INSTALLED_IDENTITY = identity.pack(
    bytes.fromhex('1122334455667788'), bytes.fromhex('020000000001'), 'C02ABCDEF1', 'C021234567890ABCD',
)


# The 32-byte version 1 record: magic, version 1, ECID, Wi-Fi MAC, six zero bytes, CRC-32.
VERSION_1_BODY = (b'DRID' + struct.pack('<HH', 1, 0) + bytes.fromhex('1122334455667788') + bytes.fromhex('020000000001')
                  + bytes(6))
VERSION_1_IDENTITY = VERSION_1_BODY + struct.pack('<I', zlib.crc32(VERSION_1_BODY))
ANDROID_SOC0 = dict(hw_platform=b'MTP\n', platform_subtype=b'Unknown\n', platform_subtype_id=b'0\n',
                    platform_version=b'65536\n', revision=b'2.0\n', soc_id=b'639\n')


VALID_PACK = runpy.run_path(str(sensors.GENERATOR))['pack']({
    **{sensors.SOC + k: v for k, v in ANDROID_SOC0.items()},
    '/mnt/vendor/persist/sensors/registry/registry/fixture': b'calibration',
    '/vendor/etc/sensors/sns_reg_config': b'config',
    '/vendor/etc/sensors/config/json.lst': b'list',
    '/odm/etc/sensor/config/json_list': b'legacy',
})


def fdt(banks, granted):
    """A flattened device tree holding what tools/piano-memory.py reads: two-cell address and size, the DDR regions
    and the memory ABL grants."""
    strings, body, offsets = bytearray(), bytearray(), {}
    cells = struct.pack('>I', 2)
    pairs = lambda rows: b''.join(struct.pack('>QQ', a, b - a) for a, b in rows)

    def node(name, props, *children):
        body.extend(struct.pack('>I', 1) + name.encode() + bytes(1 + -(len(name) + 1) % 4))
        for key, value in props.items():
            if key not in offsets:
                offsets[key] = len(strings)
                strings.extend(key.encode() + b'\0')
            body.extend(struct.pack('>3I', 3, len(value), offsets[key]) + value + bytes(-len(value) % 4))
        for child in children:
            child()
        body.extend(struct.pack('>I', 2))

    node('', {'#address-cells': cells, '#size-cells': cells},
         lambda: node('ddr-regions', {f'region{i}': pairs([row]) for i, row in enumerate(banks)}),
         lambda: node('memory@80001024', {'device_type': b'memory\0', 'reg': pairs(granted)}),
         lambda: node('reserved-memory', {'#address-cells': cells, '#size-cells': cells, 'ranges': b''}))
    body.extend(struct.pack('>I', 9))
    start = 40 + 16
    return (struct.pack('>10I', 0xD00DFEED, start + len(body) + len(strings), start, start + len(body), 40, 17, 16, 0,
                        len(strings), len(body)) + bytes(16) + bytes(body) + bytes(strings))


FDT_12 = fdt([(0x80000000, 0x380000000)], [(0x80000000, 0xC0000000), (0x100000000, 0x380000000)])
FDT_16 = fdt([(0x80000000, 0x480000000)], [(0x80000000, 0xC0000000), (0x100000000, 0x480000000)])


def memory_record(blob, directory):
    path = Path(directory) / 'live.dtb'
    path.write_bytes(blob)
    return runpy.run_path(str(main.MEMORY_RULES))['extract'](path)


def registry_tar():
    stream = io.BytesIO()
    with tarfile.open(fileobj=stream, mode='w') as archive:
        for name, data in sorted(REGISTRY.items()):
            info = tarfile.TarInfo('sensors/' + name)
            info.size = len(data)
            archive.addfile(info, io.BytesIO(data))
    return stream.getvalue()


def abl_target(boot):
    # Model the board's missing-AVB-footer rejection, not signature verification. The parked
    # RAM installer is read-only and its session ends in fastboot.
    if boot[-64:-60] != b'AVBf':
        return 'fastboot'
    return 'installer' if boot.startswith(b'installer') else 'system'


def sha(data):
    return hashlib.sha256(data).hexdigest()


class FakeSerial:
    def __init__(self, table, android_boot, version=None, fail_backup=False):
        self.table = table
        self.before = table
        self.commands = []
        self.files = {}
        self.version = version
        self.fail_backup = fail_backup
        self.live = {
            'boot_a': android_boot,
            'init_boot_a': sealed_boot(b'init_boot_a', AUX_BYTES),
            'vendor_boot_a': sealed_boot(b'vendor_boot_a', AUX_BYTES),
        }
        for n in main.TRIPLET:
            self.files['/dev/disk/by-partlabel/' + n] = self.live[n]
            self.files['/run/linux/var/lib/piano/switch/android/' + n.removesuffix('_a') + '.img'] = self.live[n]
        self.files['/run/esp/EFI/DARWIN/BOOT.BIN'] = b'old payload'
        self.files['/run/esp/EFI/DARWIN/VERSION'] = json.dumps(version).encode()
        self.files['/run/esp/EFI/UniXNU/UniXNU.efi'] = b'old unixnu efi'
        self.files['/run/esp/EFI/UniXNU/unixnu.toml'] = b'# customized unixnu.toml\n'
        self.files['/run/esp/' + sensors.PACK] = VALID_PACK
        self.files['/run/esp/' + identity.FILE] = INSTALLED_IDENTITY
        self.files['/sys/firmware/fdt'] = FDT_12
        self.sensors_fail = False
        self.sdam = bytearray(8)
        self.trial = bytearray(2)
        self.pstore_console = ''
        self.trial_boot_mode = 'healthy'
        self.project_id = '9'
        self.read_only = True
        self.apfs_xid = 7
        self.apfs_checkpoint_block = 107
        self.apfs_checkpoint_sha256 = sha(b'apfs-checkpoint-xid-7')
        self.apfs_pending_xid = None
        self.apfs_pending_checkpoint_block = None
        self.apfs_pending_checkpoint_sha256 = None
        self.apfs_commit_blocks = None
        self.apfs_commit_digest = None
        self.last_blocks = []

    def close(self):
        pass

    def inspect(self):
        return (f'MODEL=Xiaomi Pad 8 Pro\nCMDLINE=hwid.project={self.project_id} androidboot.serialno=FIXTURE '
                'rdinit=/init piano.installer=1\nSECTOR=4096\nTABLE\n' + captured(self.table) +
                '\nMOUNTS\nproc /proc proc rw 0 0\ntmpfs /run tmpfs rw 0 0\n')

    def run(self, command, **kwargs):
        self.commands.append(command)
        print('SERIAL ' + command)
        if command == 'blockdev --getro ' + CFG['disk']:
            return str(int(self.read_only))
        if command in ('blockdev --setrw ' + CFG['disk'], 'blockdev --setro ' + CFG['disk']):
            self.read_only = command.startswith('blockdev --setro')
        if command == 'installer-device inspect':
            return self.inspect()
        if command == 'installer-device boot-info':
            return '\n'.join(f'{n} {len(v)}\n{sha(v)}  /dev/disk/by-partlabel/{n}' for n, v in self.live.items())
        if command == 'installer-device version':
            return json.dumps(self.version)
        if command.startswith('stat -c %s /run/'):
            return str(len(self.files[command.split()[-1]]))
        if command == 'installer-device sensors':
            if self.sensors_fail:
                raise RuntimeError('SOC0 soc_id 639\nSensor read did not finish within 60 seconds\n')
            self.files['/run/sensors/persist.tar'] = registry_tar()
            return SOCINFO
        if command == 'installer-device clear-boot-state' or command.startswith('installer-device clear-boot-state '):
            parts = command.split()
            nonce = int(parts[2]) if len(parts) == 3 else 1
            self.sdam = bytearray(b'\x00\x00\x00\x00\x00\x00\x01\xfe')
            self.trial = bytearray([nonce, (~nonce) & 0xFF])
            self.pstore_console = ''
            return ''
        if command == 'installer-device clear-sdam-guard':
            self.sdam = bytearray(8)
            self.trial = bytearray(2)
            return ''
        if command.startswith('installer-device set-next-boot '):
            target = command.split()[2]
            target_id = {'android': 1, 'macos': 2, 'linux': 3}[target]
            self.sdam[0] = target_id
            self.sdam[1] = (~target_id) & 0xFF
            return ''
        if command == 'installer-device check-default-boot':
            b64 = base64.b64encode(self.sdam).decode('ascii') if self.sdam is not None else 'bad!'
            trial_b64 = base64.b64encode(self.trial).decode('ascii') if self.trial is not None else 'bad!'
            return f'SDAM_B64={b64}\nTRIAL_B64={trial_b64}\nCONSOLE\n{self.pstore_console}'
        test = re.fullmatch(r'if \[ -f (\S+) \]; then echo present; fi', command)
        if test:
            return 'present' if test[1] in self.files else ''
        copy = re.fullmatch(r'cp (\S+) (\S+\.NEW) && sync', command)
        move = re.fullmatch(r'mv (\S+\.NEW) (\S+) && sync', command)
        if copy:
            self.files[copy[2]] = self.files[copy[1]]
        if move:
            self.files[move[2]] = self.files.pop(move[1])
        directory = re.fullmatch(r'if \[ -d (\S+) \]; then echo present; fi', command)
        if directory:
            return 'present' if any(p.startswith(directory[1] + '/') for p in self.files) else ''
        if command.startswith('rm -rf /run/esp/EFI/DARWIN/firmware/'):
            for path in list(self.files):
                if path.startswith(command.split()[2] + '/'):
                    del self.files[path]
            return ''
        move_directory = re.fullmatch(r'mv (/run/esp/EFI/DARWIN/firmware/\S+) (\S+) && sync', command)
        if move_directory:
            src, dst = move_directory.groups()
            paths = [path for path in self.files if path.startswith(src + '/')]
            if not paths or any(p.startswith(dst + '/') for p in self.files):
                raise OSError(command)
            for path in paths:
                self.files[dst + path[len(src):]] = self.files.pop(path)
            return ''
        for src, dst in re.findall(r'cp (\S+) (\S+)\.NEW && sync && mv \2\.NEW \2', command):
            self.files[dst] = self.files[src]
        if command.startswith('sgdisk --backup='):
            self.files['/run/gpt.bin'] = b'fixture-gpt-backup'
        elif command.startswith('sgdisk --load-backup='):
            self.table = self.before
        elif command.startswith('sgdisk --set-alignment='):
            parts = {p.number: p for p in self.table.parts}
            new = {}
            for arg in shlex.split(command)[2:-1]:
                option, value = arg.split('=', 1)
                fields = value.split(':')
                n = int(fields[0])
                if option == '--delete':
                    del parts[n]
                elif option == '--new':
                    new[n] = dict(number=n, first=int(fields[1]), last=int(fields[2]),
                                  guid=GUID, flags='0000000000000000')
                elif option in ('--typecode', '--change-name', '--partition-guid'):
                    key = {'--typecode': 'kind', '--change-name': 'name', '--partition-guid': 'guid'}[option]
                    new[n][key] = fields[1]
                elif option == '--attributes':
                    new[n]['flags'] = fields[-1].removeprefix('0x')
            parts.update({n: Partition(**p) for n, p in new.items()})
            self.table = replace(self.table, parts=[parts[n] for n in sorted(parts)])
        elif command.startswith('sgdisk --verify'):
            return 'No problems found. 1230 free sectors available.'
        elif command.startswith("printf 'READY\\n'; head -c ") and command.endswith(' > /run/blocks'):
            blocks = []
            for line in kwargs.get('data', b'').decode('ascii').splitlines():
                start, count = map(int, line.split())
                blocks.extend(range(start, start + count))
            self.last_blocks = blocks
            return ''
        elif command.endswith('done < /run/blocks | sha256sum'):
            if self.apfs_commit_blocks is not None and self.last_blocks == self.apfs_commit_blocks:
                return self.apfs_commit_digest + '  -'
            return FakeSystem.readback + '  -'
        elif command.startswith('rm -f '):
            for path in shlex.split(command)[2:]:
                if path == '&&':
                    break
                self.files.pop(path, None)
        elif command.startswith('sha256sum '):
            path = shlex.split(command)[1]
            name = path.removeprefix('/dev/disk/by-partlabel/')
            return sha(self.live[name] if name in self.live else self.files[path]) + '  ' + path
        return ''

    def download(self, remote, local):
        self.commands.append('DOWNLOAD ' + remote)
        print('SERIAL base64 ' + remote + ' -> ' + str(local))
        name = remote.removeprefix('/dev/disk/by-partlabel/')
        data = self.live[name] if name in self.live else self.files[remote]
        Path(local).write_bytes(data[:-1] if self.fail_backup and 'boot_a' in remote else data)

    def upload(self, local, remote):
        self.commands.append('UPLOAD ' + remote)
        print('SERIAL upload ' + str(local) + ' -> ' + remote)
        self.files[remote] = Path(local).read_bytes()

    def stream_sparse(self, device, sparse_path, partition_bytes, **kwargs):
        self.commands.append(f'STREAM {device} {Path(sparse_path).name} {partition_bytes}')
        print(f'SERIAL stream {sparse_path} -> {device}')
        if Path(sparse_path).name == 'commit.sparse' and self.apfs_pending_xid is not None:
            if FakeSystem.commit_readback is None:
                self.apfs_xid = self.apfs_pending_xid
                self.apfs_checkpoint_block = self.apfs_pending_checkpoint_block
                self.apfs_checkpoint_sha256 = self.apfs_pending_checkpoint_sha256
            self.apfs_pending_xid = None
            self.apfs_pending_checkpoint_block = None
            self.apfs_pending_checkpoint_sha256 = None

    def reboot_bootloader(self):
        self.commands.append('reboot-bootloader')
        print('SERIAL reboot-bootloader')


class FakeSystem:
    """system_disk.SystemUpdate over a tablet whose macos partition holds the bundle's system (CHANGED: another one; REFUSAL:
    a layout the update refuses)."""
    changed = False
    refusal = None
    written = 'f' * 64   # the SHA-256 of the blocks the system images write before their commit
    readback = written   # and of what the macos partition reads back there
    commit_readback = None   # when set, overrides the post-commit 2-block readback digest and simulates non-persistence

    def __init__(self, installer):
        if FakeSystem.refusal:
            raise ValueError(FakeSystem.refusal)
        self._channel = installer.channel
        self.image = installer.file('disk') if 'disk' in installer.manifest['files'] else None
        self.installed = {0: 'OLD-SYSTEM' if FakeSystem.changed else 'SYSTEM', 2: 'PREBOOT'}
        self.new = {0: 'SYSTEM', 2: 'PREBOOT'} if self.image else None
        self.installed_xid = self._channel.apfs_xid
        self.installed_checkpoint_block = self._channel.apfs_checkpoint_block
        self.installed_checkpoint_sha256 = self._channel.apfs_checkpoint_sha256
        installer.blocks_read = 3

    def system(self, volumes):
        return volumes

    def differs(self):
        return self.new is not None and self.installed != self.new

    def replace(self, partition_bytes):
        target_xid = self.installed_xid + 1
        commit_block = 100 + target_xid
        commit_data = f'apfs-checkpoint-xid-{target_xid}'.encode()
        commit_sha256 = sha(commit_data)
        commit_blocks = sorted([1000, 1000 + commit_block])
        commit_digest = sha(commit_data + commit_data)
        plan = dict(installed=self.installed, new=self.new, xid=(self.installed_xid, target_xid),
                    commit_block=commit_block, commit_sha256=commit_sha256,
                    metadata_blocks=2, data_blocks=3, freed_blocks=5, preboot_writers=['linux-apfs'])

        def write(destination):
            for name in main.system_disk.UPDATE_IMAGES:
                (destination / name).write_bytes(name.encode())
            self._channel.apfs_pending_xid = target_xid
            self._channel.apfs_pending_checkpoint_block = commit_block
            self._channel.apfs_pending_checkpoint_sha256 = commit_sha256
            self._channel.apfs_commit_blocks = commit_blocks
            self._channel.apfs_commit_digest = (
                FakeSystem.commit_readback if FakeSystem.commit_readback is not None else commit_digest
            )
            return dict(plan, bitmap_blocks=1, pages=5, check=([1, 2, 9], FakeSystem.written),
                        commit_check=(commit_blocks, commit_digest))
        return plan, write

    def close(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()


class FakeFastboot:
    def __init__(self, serial):
        self.channel = serial
        self.base = ['fake-fastboot', '-s', SERIAL]
        self.commands = []
        self.trial_boots = 0

    def run(self, *args):
        self.commands.append(tuple(map(str, args)))
        print('HOST ' + shlex.join([*self.base, *map(str, args)]))
        if args[:1] == ('getvar',):
            name = args[1]
            value = {'current-slot': 'a', 'unlocked': 'yes', 'is-userspace': 'no',
                     'product': 'piano', 'slot-successful:a': 'yes', 'slot-unbootable:a': 'no',
                     'slot-retry-count:a': '0', **getattr(self, 'slot_vars', {})}.get(name)
            if name == 'partition-size:boot_a':
                value = hex(len(self.channel.live['boot_a']))
            elif name.startswith('partition-size:'):
                value = hex(self.channel.table.part(name.split(':', 1)[1]).size)
            return f'(bootloader) {name}: {value}\nOKAY'
        if args[:1] == ('boot',):
            if abl_target(self.channel.live['boot_a']) == 'fastboot':
                # This bootloader refuses `fastboot boot` while boot_a lacks an AVB footer.
                raise subprocess.CalledProcessError(1, args, "FAILED (remote: 'Failed to load/authenticate boot image: Load Error')")
            booted = Path(args[1]).read_bytes()
            if Path(args[1]).name == 'uefi_esp':
                self.trial_boots += 1
                toml_bytes = self.channel.files.get('/run/esp/EFI/UniXNU/unixnu.toml', b'')
                if f'piano-reset-after={main.TRIAL_RESET_SECONDS}'.encode() not in toml_bytes:
                    raise AssertionError(
                        f'verify_boot_target must stage piano-reset-after={main.TRIAL_RESET_SECONDS} before trial boot'
                    )
                mode = self.channel.trial_boot_mode
                xnu_logs = (
                    f'[0.100] DarwinBoot XNU entry\n'
                    f'[0.500] piano-reset-after: reset at {main.TRIAL_RESET_SECONDS} s\n'
                )
                if mode == 'healthy':
                    self.channel.sdam = bytearray(8)
                    if self.channel.trial and (self.channel.trial[0] ^ self.channel.trial[1]) == 0xFF:
                        acked = self.channel.trial[0] | 0x80
                        self.channel.trial = bytearray([acked, (~acked) & 0xFF])
                    self.channel.pstore_console = xnu_logs + '[48.200] PianoBootMailbox: trial-ack ok\n[48.201] PianoBootMailbox: clear-attempts ok\n'
                elif mode == 'terminal_recovery':
                    # Simulates PianoBootTerminal.h -> PianoWriteFastbootRebootReason()
                    # calling stage0_sdam_guard_clear() without macOS reaching boot-ok.
                    # Guard bytes become 0, but trial token stays pending (ACK bit clear).
                    self.channel.sdam = bytearray(8)
                    self.channel.pstore_console = '[0.050] UniXNULaunchDxe fastboot reason written\n'
                elif mode == 'early_crash':
                    self.channel.sdam = bytearray(b'\x00\x00\x00\x00\x00\x00\x01\xfe')
                    self.channel.pstore_console = ''
                elif mode == 'launcher_hang':
                    self.channel.sdam = bytearray(b'\x00\x00\x01\xfe\x00\x00\x01\xfe')
                    self.channel.pstore_console = '[0.020] UniXNU halted before DarwinLoader\n'
                elif mode == 'xnu_hang':
                    self.channel.sdam = bytearray(b'\x00\x00\x00\x00\x11\xee\x01\xfe')
                    self.channel.pstore_console = xnu_logs
                elif mode == 'missing_sdam':
                    self.channel.sdam = None
                elif mode == 'short_sdam':
                    self.channel.sdam = bytearray(4)
                elif mode == 'torn_clear':
                    self.channel.sdam = bytearray(7) + b'\xfe'
        if args == ('erase', 'boot_a'):
            self.channel.live['boot_a'] = bytes(4096)
        if 'flash' in args and args[-2] in self.channel.live:
            self.channel.live[args[-2]] = Path(args[-1]).read_bytes()
        if 'flash' in args and args[-2] == 'macos_esp':
            # The bundle's ESP image replaces every file the ESP held.
            for path in [path for path in self.channel.files if path.startswith('/run/esp/')]:
                del self.channel.files[path]
        return 'OKAY'

    def variable(self, name, *, timeout=None):
        return self.run('getvar', name).split(': ', 1)[1].splitlines()[0]

    def flash(self, name, path):
        self.run('-S', '256M', 'flash', name, str(path))


class MailboxReport(unittest.TestCase):
    def test_only_an_explicit_sdam_clear_passes(self):
        def ack(nonce):
            val = nonce | 0x80
            return bytes([val, (~val) & 0xFF])

        def report(raw, trial=ack(1)):
            return ('SDAM_B64=' + base64.b64encode(raw).decode('ascii') +
                    '\nTRIAL_B64=' + base64.b64encode(trial).decode('ascii') + '\nCONSOLE\n')

        good = report(bytes(8), ack(0x42))
        self.assertTrue(main.trial_healthy(good, expected_nonce=0x42))
        self.assertTrue(main.trial_healthy(report(b'\x01\xfe' + bytes(6), ack(0x42)), expected_nonce=0x42))
        self.assertFalse(main.trial_healthy(good, expected_nonce=0x43))
        for index in range(2, 8):
            broken = bytearray(8)
            broken[index] = 0xfe
            self.assertFalse(main.trial_healthy(report(broken, ack(0x42)), expected_nonce=0x42))
        for bad_trial in (bytes(2), b'\x42\xbd', b'\x80\x7f', b'\xc2\x00', b'\xff\x00', bytes(1), bytes(3)):
            with self.subTest(bad_trial=bad_trial):
                self.assertFalse(main.trial_healthy(report(bytes(8), bad_trial), expected_nonce=0x42))
        for invalid in ('', 'CONSOLE\n' + good, good + good, good.replace('=', '=!', 1),
                        good.replace('=', '=é', 1), good.replace('=', '=\n', 1),
                        'SDAM_B64=' + base64.b64encode(bytes(8)).decode('ascii') + '\nCONSOLE\n',
                        report(bytes(7)), report(bytes(9)), report(b'\0\0\0\xff' + bytes(4))):
            with self.subTest(invalid=invalid):
                self.assertFalse(main.trial_healthy(invalid))

    def test_trial_fastboot_without_macos_ack_is_rejected(self):
        # Firmware Fastboot recovery calls stage0_sdam_guard_clear(), leaving
        # SDAM_B64=AAAAAAAAAAA= (all zeros) with no macOS trial ack (either absent
        # legacy report, zeroed trial bytes, or still-pending [nonce, ~nonce]).
        cleared_no_ack = 'SDAM_B64=' + base64.b64encode(bytes(8)).decode('ascii') + '\nCONSOLE\n'
        self.assertFalse(main.trial_healthy(cleared_no_ack, expected_nonce=0x2a))
        pending_only = ('SDAM_B64=' + base64.b64encode(bytes(8)).decode('ascii') +
                        '\nTRIAL_B64=' + base64.b64encode(bytes([0x2a, (~0x2a) & 0xFF])).decode('ascii') +
                        '\nCONSOLE\n')
        self.assertFalse(main.trial_healthy(pending_only, expected_nonce=0x2a))
        zero_trial = ('SDAM_B64=' + base64.b64encode(bytes(8)).decode('ascii') +
                      '\nTRIAL_B64=' + base64.b64encode(bytes(2)).decode('ascii') +
                      '\nCONSOLE\n')
        self.assertFalse(main.trial_healthy(zero_trial, expected_nonce=0x2a))

    def test_device_mailbox_commands(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            nvmem_dir = root / 'nvmem'
            nvmem_dir.mkdir()
            dt_base = root / 'dt/soc@0/spmi@c400000'
            wrong_hdr = nvmem_dir / 'spmi_sdam0'
            wrong_hdr.mkdir()
            (dt_base / 'alt/pmic@0/nvram@7100').mkdir(parents=True)
            (wrong_hdr / 'of_node').symlink_to(dt_base / 'alt/pmic@0/nvram@7100')
            wrong_blob = bytearray(128)
            wrong_blob[0x44] = 0x02
            (wrong_hdr / 'nvmem').write_bytes(wrong_blob)

            good = nvmem_dir / 'spmi_sdam1'
            good.mkdir()
            (dt_base / 'pmic@0/nvram@7100').mkdir(parents=True)
            (good / 'of_node').symlink_to(dt_base / 'pmic@0/nvram@7100')
            nvmem_file = good / 'nvmem'
            blob = bytearray(128)
            blob[0x44] = 0x04
            blob[0x50:0x58] = b'\x00\x00\x01\xfe\x00\x00\x01\xfe'
            blob[0x45:0x47] = b'\x2a\xd5'
            nvmem_file.write_bytes(blob)

            (root / 'board').write_text(
                'SDAM_OF_SUFFIX=pmic@0/nvram@7100\n'
                'SDAM_HEADER_OFFSET=68\n'
                'SDAM_HEADER_B64=BA==\n'
                'SDAM_OFFSET=80\n'
                'SDAM_TRIAL_OFFSET=69\n'
            )
            (root / 'pstore').mkdir()
            console = root / 'pstore/console-ramoops-0'
            console.write_text('trial boot\n')
            script = (REPO / 'boot/installer/device').read_text()
            script = (
                script.replace('/etc/installer-board', './board')
                .replace('/sys/fs/pstore', 'pstore')
                .replace('/sys/bus/nvmem/devices', 'nvmem')
            )

            def run(*args, env=None):
                return subprocess.run(['sh', '-c', script, 'installer-device', *args], cwd=root,
                                      capture_output=True, env=env)

            report = run('check-default-boot')
            self.assertEqual(report.returncode, 0, report.stderr)
            text = report.stdout.decode()
            self.assertIn('SDAM_B64=' + base64.b64encode(bytes(blob[0x50:0x58])).decode('ascii') + '\n', text)
            self.assertIn('TRIAL_B64=' + base64.b64encode(bytes(blob[0x45:0x47])).decode('ascii') + '\n', text)
            self.assertEqual(text.partition('\nCONSOLE\n')[2], 'trial boot\n')
            self.assertEqual(bytes(wrong_blob), (wrong_hdr / 'nvmem').read_bytes())

            good.rename(root / 'spmi_sdam1.hidden')
            failed = run('check-default-boot')
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn(b'PMIC SDAM2 nvmem not found', failed.stderr)
            self.assertNotEqual(run('clear-boot-state').returncode, 0)
            self.assertTrue(console.exists())

            (root / 'spmi_sdam1.hidden').rename(good)
            self.assertEqual(run('clear-boot-state', '66').returncode, 0)
            self.assertEqual(nvmem_file.read_bytes()[0x50:0x58], b'\x00\x00\x00\x00\x00\x00\x01\xfe')
            self.assertEqual(nvmem_file.read_bytes()[0x45:0x47], bytes([66, (~66) & 0xFF]))
            self.assertFalse(console.exists())
            self.assertNotEqual(run('clear-boot-state', '0').returncode, 0)
            self.assertNotEqual(run('clear-boot-state', '128').returncode, 0)
            self.assertEqual(run('clear-sdam-guard').returncode, 0)
            self.assertEqual(nvmem_file.read_bytes()[0x50:0x58], b'\x00' * 8)
            self.assertEqual(nvmem_file.read_bytes()[0x45:0x47], b'\x00' * 2)

            # Seed non-zero guard counters (0x52..0x57) and boot-stage bytes (0x70..0x71).
            seeded = bytearray(nvmem_file.read_bytes())
            seeded[0x50:0x58] = b'\x00\x00\x01\xfe\x12\xed\x03\xfc'
            seeded[0x70:0x72] = b'\xb1\xb4'
            nvmem_file.write_bytes(seeded)

            for target, expected_pair in (('android', b'\x01\xfe'), ('macos', b'\x02\xfd'), ('linux', b'\x03\xfc')):
                res = run('set-next-boot', target)
                self.assertEqual(res.returncode, 0, res.stderr)
                after = nvmem_file.read_bytes()
                self.assertEqual(after[0x50:0x52], expected_pair)
                self.assertEqual(after[0x52:0x58], b'\x01\xfe\x12\xed\x03\xfc')
                self.assertEqual(after[0x70:0x72], b'\xb1\xb4')
                self.assertEqual(bytes(wrong_blob), (wrong_hdr / 'nvmem').read_bytes())

            for bad_args in (('set-next-boot',), ('set-next-boot', 'menu'), ('set-next-boot', 'bogus')):
                bad = run(*bad_args)
                self.assertNotEqual(bad.returncode, 0)
                self.assertEqual(nvmem_file.read_bytes()[0x50:0x58], b'\x03\xfc\x01\xfe\x12\xed\x03\xfc')

            good.rename(root / 'spmi_sdam1.hidden')
            missing = run('set-next-boot', 'linux')
            self.assertNotEqual(missing.returncode, 0)
            self.assertIn(b'PMIC SDAM2 nvmem not found', missing.stderr)
            (root / 'spmi_sdam1.hidden').rename(good)

            fakebin = root / 'fakebin'
            fakebin.mkdir()
            real_dd = shutil.which('dd')
            dd_shim = fakebin / 'dd'
            dd_shim.write_text(
                f'#!/bin/sh\nfor a in "$@"; do case "$a" in of=*) exit 0;; esac; done\nexec {shlex.quote(real_dd)} "$@"\n'
            )
            dd_shim.chmod(0o755)
            mismatch = run('set-next-boot', 'android', env={**os.environ, 'PATH': f'{fakebin}:{os.environ["PATH"]}'})
            self.assertNotEqual(mismatch.returncode, 0)
            self.assertIn(b'SDAM2 next-boot readback mismatch', mismatch.stderr)


class Acceptance(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._class_tmp = tempfile.TemporaryDirectory()
        cls_dir = Path(cls._class_tmp.name)
        base_board = (REPO / 'boards/piano/board.toml').read_text(encoding='utf-8')
        cls.board_toml = cls_dir / 'board.toml'
        cls.board_toml.write_text(
            base_board.replace('boot_bytes = 0x6000000', f'boot_bytes = {BOOT_BYTES:#x}'),
            encoding='utf-8',
        )
        cls.gop_toml = REPO / 'boards/piano/gop.toml'
        cls.stage0_bytes = (
            b'\x1f\x20\x03\xd5' * 4 + HOOK['STAGE0_META_MAGIC'] +
            bytes(HOOK['STAGE0_META_BYTES'] - 16 + HOOK['STAGE0_STACK_BYTES'])
        )
        splash_dtb = HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000)
        shim = make_arm64_image(b'bootshim', size=4096, image_size=4096, efi_stub=False)
        cls.uefi_esp_bytes = HOOK['write_v2_boot'](shim, b'', splash_dtb, b'', 0, (0xA8000000, 0, 0, 0))
        cls.android_kernel = make_arm64_image(b'stock-android-kernel', size=8192)
        android_path = cls_dir / 'android_boot.img'
        HOOK['seal_boot_image'](
            make_v4_android_raw(cls.android_kernel),
            BOOT_BYTES,
            dict(rollback_index=3, rollback_index_location=0, flags=0, props={'piano.stock': '1'}),
            AVBTOOL,
            android_path,
        )
        cls.android_boot_bytes = android_path.read_bytes()
        stage0_path = cls_dir / 'stage0.bin'
        stage0_path.write_bytes(cls.stage0_bytes)
        uefi_esp_path = cls_dir / 'uefi-esp.img'
        uefi_esp_path.write_bytes(cls.uefi_esp_bytes)
        hooked_macos_path = cls_dir / 'hooked_macos.img'
        HOOK['hook_boot_image'](
            android_path=None, no_android=True, stage0_path=stage0_path, uefi_path=uefi_esp_path,
            output_path=hooked_macos_path, board_path=cls.board_toml, gop_path=cls.gop_toml, avbtool_path=AVBTOOL,
        )
        cls.hooked_macos_boot = hooked_macos_path.read_bytes()
        hooked_android_path = cls_dir / 'hooked_android.img'
        HOOK['hook_boot_image'](
            android_path=android_path, no_android=False, stage0_path=stage0_path, uefi_path=uefi_esp_path,
            output_path=hooked_android_path, board_path=cls.board_toml, gop_path=cls.gop_toml, avbtool_path=AVBTOOL,
        )
        cls.hooked_android_boot = hooked_android_path.read_bytes()
        cls.installer_bytes = sealed_boot(b'installer rdinit=/init piano.installer=1', BOOT_BYTES)

    @classmethod
    def tearDownClass(cls):
        cls._class_tmp.cleanup()

    def setUp(self):
        # Outside the checkout: the sensor pack generator refuses private output inside it.
        encode_patch = patch.object(main, 'encode', return_value=None)
        encode_patch.start()
        self.addCleanup(encode_patch.stop)
        def fake_mark_boot(channel, esp_device, **_kw):
            channel.run(f'mark-boot {esp_device}')
            return True
        mark_patch = patch.object(main.boot_slot, 'request', side_effect=fake_mark_boot)
        mark_patch.start()
        self.addCleanup(mark_patch.stop)
        self.temp = tempfile.TemporaryDirectory()
        self.enterContext(patch.object(main.time, 'sleep'))
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        rom = self.root / 'sensor-rom'
        for name in ('sns_reg.conf', 'config/json.lst', 'odm-config/json_list'):
            (rom / name).parent.mkdir(parents=True, exist_ok=True)
            (rom / name).write_bytes(b'fixture\n')
        self.enterContext(patch.object(sensors, 'ROM', rom))
        self.bundle, self.manifest = self.make_bundle('macos', self.root / 'bundle')
        self.log = io.StringIO()
        system_patch = patch.object(main.Installer, 'installed_system', lambda installer: FakeSystem(installer))
        system_patch.start()
        self.addCleanup(system_patch.stop)
        FakeSystem.changed, FakeSystem.refusal, FakeSystem.readback, FakeSystem.commit_readback = (
            False, None, FakeSystem.written, None
        )

    def make_bundle(self, layout='macos', directory=None, **sizes):
        bundle = Path(directory) if directory else (self.root / f'bundle-{layout}')
        bundle.mkdir(parents=True, exist_ok=True)
        systems = LAYOUT_SYSTEMS[layout]
        roles = ['installer', 'disk', 'disk_header', 'esp', 'payload', 'version', 'stage0', 'uefi_esp', 'uni_xnu_efi',
                 'unixnu_toml']
        if 'linux' in systems:
            roles.append('ext4_dxe')
        files = {}
        for role in roles:
            path = bundle / role
            if role == 'esp':
                with path.open('wb') as stream:
                    boot = bytearray(4096)
                    struct.pack_into('<H', boot, 11, 4096)
                    struct.pack_into('<H', boot, 50, 6)
                    boot[82:90] = b'FAT32   '
                    stream.write(boot)
                    stream.seek(6 * 4096)
                    stream.write(boot)
                    stream.truncate(GIB)
            elif role in ('disk', 'disk_header'):
                path.write_bytes(sparse_fill_zero(macos_bytes(layout, **sizes)))
            elif role == 'installer':
                path.write_bytes(self.installer_bytes)
            elif role == 'stage0':
                path.write_bytes(self.stage0_bytes)
            elif role == 'uefi_esp':
                path.write_bytes(self.uefi_esp_bytes)
            elif role == 'unixnu_toml':
                path.write_text(menu_config.generate_unixnu_toml(systems, board_config=self.board_toml), encoding='utf-8')
            else:
                path.write_bytes(f'new-{role}-{layout}'.encode('ascii'))
            files[role] = dict(name=role, bytes=path.stat().st_size, sha256=main.digest(path))
        manifest = dict(
            format=2,
            layout=layout,
            version='test-new',
            disk_bytes=disk_capacity_mib(layout, **sizes) * 1024 ** 2,
            store_bytes=macos_bytes(layout, **sizes),
            root_code_sha256='c' * 64,
            files=files,
        )
        (bundle / 'install.json').write_text(json.dumps(manifest))
        return bundle, manifest

    def app(self, action='install', apply=False, layout='macos', table=None, fail=False, bundle=None, next_boot=None):
        if bundle is None and layout != 'macos' and action in ('install', 'resume', 'update'):
            bundle_dir = self.root / f'bundle-{layout}'
            if not bundle_dir.exists():
                self.make_bundle(layout, bundle_dir)
            bundle = bundle_dir
        use_bundle = bundle or self.bundle
        manifest = json.loads((use_bundle / 'install.json').read_text())
        args = argparse.Namespace(
            serial=SERIAL, fastboot='fake-fastboot', bundle=use_bundle,
            installer_image=None, port=None, layout=layout, action=action, work=self.root / (action + '-' + layout),
            erase_android=apply and action != 'update', execute=apply and action == 'update',
            android_backup=None, backup=None, next_boot=next_boot, reinstall_system=False,
        )
        version = dict(version='test-old', disk_bytes=manifest['disk_bytes'], root_code_sha256=manifest['root_code_sha256'])
        boot_img = (
            (self.hooked_android_boot if 'android' in LAYOUT_SYSTEMS[layout] else self.hooked_macos_boot)
            if action == 'update'
            else self.android_boot_bytes
        )
        if action == 'update' and table is None:
            table = installed_table(layout)
        serial = FakeSerial(table or original_table(), boot_img, version=version, fail_backup=fail)
        fb = FakeFastboot(serial)
        app = main.Installer(args, fb, serial, board_toml=self.board_toml, gop_toml=self.gop_toml)
        app.reconnect = app.connect
        return app

    def run_reconnecting_update(self, app, expected_reconnects):
        device = app.channel

        class Session:
            closed = False

            def close(self):
                self.closed = True

            def __getattr__(self, name):
                if self.closed:
                    raise AssertionError(f'{name} on closed installer channel')
                return getattr(device, name)

        del app.reconnect
        app.channel = Session()
        with patch.object(main, 'preflight'), patch.object(main, 'Serial', side_effect=lambda *a, **kw: Session()) as serial:
            try:
                self.run_app(app)
            finally:
                self.assertEqual(serial.call_count, expected_reconnects)

    def test_esp_read_only_unmount_uses_installer_applet(self):
        channel = self.app().channel
        esp = main.Esp(channel, '/dev/esp', CFG['disk'])
        with self.assertRaisesRegex(RuntimeError, 'read failed'):
            with esp.mount_ro():
                raise RuntimeError('read failed')
        self.assertEqual(channel.commands[-1], 'umount /run/esp')

    def test_esp_mount_preserves_disk_protection(self):
        self.enterContext(contextlib.redirect_stdout(self.log))
        for initial in (True, False):
            for failure in (None, 'mount', 'body', 'umount'):
                with self.subTest(initial=initial, failure=failure):
                    channel = self.app().channel
                    channel.read_only = initial
                    run = channel.run

                    def inject(command):
                        result = run(command)
                        if ((failure == 'mount' and 'mount -t vfat' in command) or
                                (failure == 'umount' and 'umount /run/esp' in command)):
                            raise RuntimeError(failure)
                        return result

                    channel.run = inject
                    esp = main.Esp(channel, '/dev/esp', CFG['disk'])
                    with self.assertRaisesRegex(RuntimeError, failure) if failure else contextlib.nullcontext():
                        with esp.mount_rw():
                            self.assertFalse(channel.read_only)
                            if failure == 'body':
                                raise RuntimeError(failure)
                    self.assertEqual(channel.read_only, initial)
                    if failure != 'mount':
                        self.assertEqual('umount /run/esp', channel.commands[-2 if initial else -1])
                    else:
                        self.assertFalse(any('umount' in cmd for cmd in channel.commands))
                    if initial:
                        self.assertEqual(channel.commands[-1], 'blockdev --setro ' + CFG['disk'])

    def run_app(self, app):
        with contextlib.redirect_stdout(self.log):
            app.connect()
            getattr(app, app.args.action.replace('-', '_'))()
        if LOG_DIR:
            (LOG_DIR / (self.id().split('.')[-1] + '.log')).write_text(self.log.getvalue())

    def writes(self, app):
        return [c for c in app.channel.commands if ('--setrw' in c or '--delete=' in c or
                '--load-backup=' in c or 'mount -t vfat -o rw' in c or c.startswith('STREAM '))] + [
                c for c in app.fb.commands if 'flash' in c or 'erase' in c]

    def test_recorded_geometry_all_four_layouts(self):
        table = original_table()
        self.assertEqual(validate(table), 'linux-macos')
        self.assertEqual(validate(stock_table()), 'stock')
        expected_class = {
            'macos': 'macos',
            'android-macos': 'macos',
            'linux-macos': 'linux-macos',
            'android-linux-macos': 'linux-macos',
        }
        for layout in LAYOUTS:
            result = plan(table, layout, 50 * GIB)
            self.assertEqual(validate(result), expected_class[layout])
            self.assertEqual(result.part('userdata').first, table.part('userdata').first)
            self.assertEqual(result.part('userdata').guid, table.part('userdata').guid)
            self.assertEqual(result.parts[:33], table.parts[:33])
            self.assertEqual(result.part('userdata').size, 16 * GIB)
            for a, b in zip(result.parts, result.parts[1:]):
                self.assertLess(a.last, b.first)
            self.assertTrue(all(p.first % ALIGN == 0 for p in result.parts[34:]))
            self.assertTrue(all(p.name in main.TYPES for p in result.parts[33:]))
            if 'linux' in LAYOUT_SYSTEMS[layout]:
                linux = sum(p.size for p in result.parts if p.name.startswith('linux_'))
                macos = sum(p.size for p in result.parts if p.name.startswith('macos'))
                self.assertLessEqual(abs(linux - macos), ALIGN * SECTOR)
            else:
                self.assertEqual(result.parts[-1].last, table.last)
        linux_only = replace(table, parts=table.parts[:35] + [replace(table.part('linux_data'), last=table.last)])
        self.assertEqual(validate(linux_only), 'linux')

    def test_every_layout_installs_into_one_macos_partition(self):
        installed = installed_table()
        self.assertEqual(validate(installed), 'linux-macos')
        with self.assertRaisesRegex(ValueError, 'Unrecognized partition layout'):
            validate(earlier_layout_table())
        for layout in LAYOUTS:
            planned = plan(installed, layout, 50 * GIB)
            names = [p.name for p in planned.parts[33:]]
            self.assertEqual(names[-3:], ['macos_esp', 'macos_nvram', MACOS_NAME])
            self.assertEqual(names.count(MACOS_NAME), 1)
            self.assertEqual(planned.part(MACOS_NAME).kind, TYPES[MACOS_NAME])
            self.assertEqual(planned.part(MACOS_NAME).last, installed.last)
            self.assertEqual(planned.part('macos_nvram').size, 8 * 1024 * 1024)
            validate(planned)
        planned = plan(original_table(), 'macos', 50 * GIB)
        wrong_type = replace(planned, parts=[replace(p, kind=TYPES['macos_esp']) if p.name == 'macos_nvram' else p
                                             for p in planned.parts])
        with self.assertRaisesRegex(ValueError, 'Wrong type for macos_nvram'):
            validate(wrong_type)
        bigger_nvram = replace(planned, parts=[
            replace(p, last=p.last + ALIGN) if p.name == 'macos_nvram'
            else replace(p, first=p.first + ALIGN) if p.name == MACOS_NAME else p for p in planned.parts])
        with self.assertRaisesRegex(ValueError, 'Unexpected NVRAM size'):
            validate(bigger_nvram)
        with patch.dict(CFG, macos_gib=planned.part(MACOS_NAME).size // GIB + 1):
            with self.assertRaisesRegex(ValueError, 'Unexpected macOS size'):
                validate(planned)

    def test_a_tablet_of_the_earlier_layout_is_refused_and_an_installed_one_installed_anew(self):
        earlier = earlier_layout_table()
        installed = installed_table()
        self.assertEqual(validate(plan(installed, 'android-linux-macos', 0)), 'linux-macos')
        # Connecting refuses the earlier layout, so inspect, update and install all stop before any write.
        app = self.app(action='inspect', table=earlier)
        with self.assertRaisesRegex(ValueError, 'Unrecognized partition layout'):
            self.run_app(app)
        self.assertFalse(self.writes(app))
        app = self.app(action='update', apply=True, table=earlier)
        with self.assertRaisesRegex(ValueError, 'Unrecognized partition layout'):
            self.run_app(app)
        self.assertFalse(self.writes(app))
        app = self.keep_app('earlier', earlier, self.hooked_android_boot)
        with self.assertRaisesRegex(ValueError, 'Unrecognized partition layout'):
            self.run_app(app)
        self.assertFalse(self.writes(app))
        # An installation over an installed tablet lays out everything after userdata anew, header last.
        app = self.app(apply=True, layout='android-linux-macos', table=installed)
        app.args.work = app.work = self.root / 'installed-install'
        self.run_app(app)
        names = [p.name for p in app.channel.table.parts]
        self.assertEqual(names[-3:], ['macos_esp', 'macos_nvram', MACOS_NAME])
        self.assertEqual(names.count(MACOS_NAME), 1)
        self.assertEqual(app.channel.table.part(MACOS_NAME).last, installed.parts[-1].last)
        self.assertEqual([c[-2] for c in app.fb.commands if 'flash' in c],
                         ['macos_esp', 'macos_nvram', MACOS_NAME, MACOS_NAME, 'boot_a'])

    def test_keeping_android_and_linux_keeps_the_table(self):
        layout = 'android-linux-macos'
        installed = distinct(installed_table())
        kept = keep_partitions(installed, plan(installed, layout, 0))
        # Every entry bit for bit (geometry, type, name, unique GUID, attributes), and nothing is written.
        self.assertEqual(kept.parts[:38], installed.parts[:38])
        macos = kept.parts[38]
        self.assertEqual((macos.number, macos.first, macos.last, macos.name, macos.kind, macos.guid),
                         (39, installed.parts[38].first, installed.last, MACOS_NAME, TYPES[MACOS_NAME], installed.parts[38].guid))
        self.assertEqual(len(kept.parts), len(installed.parts))
        self.assertEqual(keep_partitions(kept, plan(kept, layout, 0)), installed)
        self.assertIsNone(commands(installed, kept))
        # A plain install rewrites from userdata when it changes (with its identity and flags), and leaves it otherwise.
        stock = stock_table()
        fresh = plan(stock, layout, 0)
        fresh = replace(fresh, parts=fresh.parts[:34] + [replace(p, guid=GUID) for p in fresh.parts[34:]])
        cmd = commands(stock, fresh)
        self.assertEqual([a for a in cmd if a.startswith('--delete=')], ['--delete=34'])
        self.assertIn(f'--partition-guid=34:{stock.part("userdata").guid}', cmd)
        self.assertIn(f'--attributes=34:=:0x{stock.part("userdata").flags}', cmd)
        anew = plan(installed, layout, 0)
        anew = replace(anew, parts=anew.parts[:34] + [replace(p, guid=GUID) for p in anew.parts[34:]])
        self.assertEqual([a for a in commands(installed, anew) if a.startswith('--delete=')],
                         [f'--delete={n}' for n in range(35, 40)])
        # A table where the plan moves anything is refused: another Linux split or Android size (unless given), a stock
        # tablet.
        custom = distinct(plan(original_table(), layout, 0, linux_gib=100))
        self.assertEqual(keep_partitions(custom, plan(custom, layout, 0, linux_gib=100)), custom)
        larger = distinct(plan(original_table(), layout, 0, android_gib=32))
        for table, moved in ((custom, 'partition 36 \\(linux_data\\)'), (larger, 'partition 34 \\(userdata\\)'),
                             (stock_table(), 'partition 34 \\(userdata\\)')):
            with self.subTest(moved=moved), self.assertRaisesRegex(ValueError, 'Keeping Android and Linux needs ' + moved):
                keep_partitions(table, plan(table, layout, 0))

    def test_install_keeping_android_and_linux(self):
        layout = 'android-linux-macos'
        installed = distinct(installed_table())
        # boot_a with this bundle's Stage 0 and UEFI stays as it is; any other is hooked again and trial-booted first.
        for name, table, boot, rehook in (('kept', installed, self.hooked_android_boot, False),
                                          ('rehook', installed, self.android_boot_bytes, True)):
            with self.subTest(name=name):
                self.log = io.StringIO()
                app = self.app(apply=True, layout=layout, table=table, next_boot='linux')
                app.args.keep_android_linux, app.args.erase_android, app.args.execute = True, False, True
                app.args.work = app.work = self.root / ('keep-' + name)
                app.channel.live['boot_a'] = boot
                self.run_app(app)
                final = app.channel.table
                self.assertEqual(final.parts[:38], table.parts[:38])
                self.assertEqual((final.parts[38].first, final.parts[38].last, final.parts[38].name),
                                 (table.parts[38].first, table.last, MACOS_NAME))
                self.assertEqual(len(final.parts), 39)
                gpt = [c for c in app.channel.commands if c.startswith('sgdisk --set-alignment=')]
                self.assertEqual(gpt, [])
                self.assertFalse([c for c in app.fb.commands if 'erase' in c])
                self.assertEqual([c[-2] for c in app.fb.commands if 'flash' in c],
                                 ['macos_esp', 'macos_nvram', MACOS_NAME, MACOS_NAME] +
                                 ['boot_a'] * rehook)
                self.assertEqual(app.fb.trial_boots, int(rehook))
                if not rehook:
                    self.assertEqual(app.channel.live['boot_a'], boot)
                self.assertEqual(app.channel.commands[-3:],
                                 [f'mark-boot /dev/sda{table.part("macos_esp").number}',
                                  'installer-device set-next-boot linux',
                                  'reboot-bootloader'])
                self.assertEqual(app.channel.commands.count(f'mark-boot /dev/sda{table.part("macos_esp").number}'), 1)
                self.assertNotIn('NEXT Stage', self.log.getvalue())
                self.assertEqual(app.fb.commands[-1], ('reboot',))
                # The rewritten ESP ends with the tablet's identity and the user's menu, after a trial boot too.
                self.assertEqual(app.channel.files['/run/esp/' + identity.FILE], INSTALLED_IDENTITY)
                self.assertEqual(app.channel.files['/run/esp/' + main.MENU], b'# customized unixnu.toml\n')

    def keep_app(self, name, table, boot, layout='android-linux-macos', apply=True):
        app = self.app(apply=apply, layout=layout, table=table)
        app.args.keep_android_linux, app.args.erase_android, app.args.execute = True, False, apply
        app.args.work = app.work = self.root / ('keep-' + name)
        app.channel.live['boot_a'] = boot
        return app

    def test_keeping_android_and_linux_keeps_the_identity_or_refuses(self):
        tablet = identity.pack(bytes.fromhex('8877665544332211'), bytes.fromhex('020000000002'), 'C02ABCDEF2',
                               'C021234567890ABCE')
        # The tablet's identity is written back as it was. Without a menu of the user's, the ESP keeps the bundle's:
        # nothing is written over it.
        self.log = io.StringIO()
        app = self.keep_app('kept', installed_table(), self.hooked_android_boot)
        app.channel.files['/run/esp/' + identity.FILE] = tablet
        del app.channel.files['/run/esp/' + main.MENU]
        self.run_app(app)
        self.assertEqual(app.channel.files['/run/esp/' + identity.FILE], tablet)
        self.assertEqual(identity.unpack(app.channel.files['/run/esp/' + identity.FILE])[:2],
                         (bytes.fromhex('8877665544332211'), bytes.fromhex('020000000002')))
        self.assertEqual((app.work / 'identity/IDENTITY.BIN').read_bytes(), tablet)
        self.assertEqual((app.work / 'kept/IDENTITY.BIN.prev').read_bytes(), tablet)
        self.assertNotIn('/run/esp/' + main.MENU, app.channel.files)
        self.assertFalse(any(c.startswith('UPLOAD ') and 'unixnu.toml' in c for c in app.channel.commands))
        # Every installation writes an identity: an ESP without a readable one is refused, in the read-only plan
        # too, before any write.
        for name, installed in (('none', None), ('unreadable', b'not an identity')):
            for apply in (False, True):
                with self.subTest(name=name, apply=apply):
                    self.log = io.StringIO()
                    app = self.keep_app(f'{name}-{apply}', installed_table(), self.hooked_android_boot,
                                        apply=apply)
                    if installed is None:
                        del app.channel.files['/run/esp/' + identity.FILE]
                    else:
                        app.channel.files['/run/esp/' + identity.FILE] = installed
                    with self.assertRaisesRegex(ValueError, 'The ESP (has no|holds an unreadable) .*IDENTITY.BIN.*'
                                                            'nothing was written.*resume'):
                        self.run_app(app)
                    self.assertFalse(self.writes(app))
                    self.assertFalse((app.work / 'identity').exists())
        # A version 1 record is not taken either.
        app = self.keep_app('version-1', installed_table(), self.hooked_android_boot)
        app.channel.files['/run/esp/' + identity.FILE] = VERSION_1_IDENTITY
        with self.assertRaisesRegex(ValueError, 'holds an unreadable .*Not a version 2 identity file'):
            self.run_app(app)
        self.assertFalse(self.writes(app))

    def test_keeping_android_and_linux_refuses_to_add_or_drop_android(self):
        # The layout must start the systems boot_a starts: a hooked boot_a with Android and a layout without, or the
        # reverse, is refused before any write.
        for name, boot, layout, refusal in (
                ('drop', self.hooked_android_boot, 'linux-macos', 'holds the Android kernel.*would drop it'),
                ('add', self.hooked_macos_boot, 'android-linux-macos', 'has no Android kernel.*would add it')):
            with self.subTest(name=name):
                app = self.keep_app('android-' + name, installed_table(), boot, layout=layout)
                with self.assertRaisesRegex(ValueError, refusal):
                    self.run_app(app)
                self.assertFalse(self.writes(app))

    def test_resume_a_keeping_installation(self):
        # Before the store transfer, stop. After it, finish without an erase or a boot_a
        # rewrite and keep the identity and menu on the rewritten ESP.
        class Reset(Exception):
            pass

        def stop_after(app, step):
            save = app.save_state

            def wrapped():
                save()
                if app.state['completed'][-1:] == [step]:
                    raise Reset()
            app.save_state = wrapped

        for point, step in (('esp', 'flash:macos_esp'), ('store', 'flash:' + MACOS_NAME)):
            with self.subTest(point=point):
                app = self.keep_app('resume-' + point, installed_table(), self.hooked_android_boot)
                stop_after(app, step)
                with self.assertRaises(Reset):
                    self.run_app(app)
                if point == 'esp':
                    # Running the keeping installation anew is refused: the rewritten ESP has no identity yet.
                    again = self.keep_app('resume-again', app.channel.table, self.hooked_android_boot)
                    again.channel.files = dict(app.channel.files)
                    with self.assertRaisesRegex(ValueError, 'has no .*resume'):
                        self.run_app(again)
                    self.assertFalse(self.writes(again))
                resumed = self.app(action='resume', apply=True, layout='android-linux-macos', table=app.channel.table)
                resumed.args.erase_android, resumed.args.execute = False, True
                resumed.args.work = resumed.work = app.work
                resumed.channel.live = dict(app.channel.live)
                resumed.channel.files = dict(app.channel.files)
                if point == 'esp':
                    with self.assertRaisesRegex(ValueError, 'System disk transfer is preview-only'):
                        self.run_app(resumed)
                    self.assertFalse(self.writes(resumed))
                    continue
                with patch.object(main.Installer, 'compose_boot_target', side_effect=AssertionError('composed')):
                    self.run_app(resumed)
                self.assertFalse(resumed.state['rehook_boot'])
                self.assertFalse([c for c in resumed.fb.commands if 'erase' in c])
                self.assertFalse([c for c in resumed.fb.commands if 'flash' in c and c[-2] == 'boot_a'])
                self.assertEqual(resumed.fb.trial_boots, 0)
                self.assertEqual(resumed.channel.live['boot_a'], self.hooked_android_boot)
                self.assertEqual(resumed.channel.files['/run/esp/' + identity.FILE], INSTALLED_IDENTITY)
                self.assertEqual(resumed.channel.files['/run/esp/' + main.MENU], b'# customized unixnu.toml\n')

    def test_system_disk_capacity(self):
        for layout in LAYOUTS:
            capacity = disk_capacity_mib(layout)
            result = subprocess.run(
                [sys.executable, str(REPO / 'tools/installer-pack'), '--layout', layout, '--print-disk-size-mib'],
                check=True, capture_output=True, text=True,
            )
            self.assertEqual(int(result.stdout), capacity)
            # The store of a disk of that size fits the partition, and one MiB more does not.
            plan(original_table(), layout, capacity * 1024 ** 2)
            with self.assertRaisesRegex(ValueError, 'system disk store needs'):
                plan(original_table(), layout, (capacity + 1) * 1024 ** 2)
            self.assertGreater(capacity, CFG['macos_gib'] * 1024)

    def test_install_refuses_a_store_for_another_partition_size(self):
        # The store fits one partition size, the one the bundle was built for; any other is refused before a write.
        def bundle_with(name, store_bytes, sparse_bytes, header_bytes):
            bundle, manifest = self.make_bundle('macos', self.root / name)
            for role, size in (('disk', sparse_bytes), ('disk_header', header_bytes)):
                (bundle / role).write_bytes(sparse_fill_zero(size))
                manifest['files'][role].update(bytes=(bundle / role).stat().st_size, sha256=main.digest(bundle / role))
            manifest['store_bytes'] = store_bytes
            (bundle / 'install.json').write_text(json.dumps(manifest))
            return bundle
        smaller = macos_bytes('macos') - 1024 ** 2
        for bundle, refusal in ((bundle_with('store-differs', smaller, macos_bytes('macos'), smaller),
                                 'System disk store size differs'),
                                (bundle_with('header-differs', smaller, smaller, macos_bytes('macos')),
                                 'System disk store size differs'),
                                (bundle_with('other-partition', smaller, smaller, smaller),
                                 f'This bundle is for a {smaller}-byte macos .* --disk-sectors {CFG["disk_sectors"]} ')):
            with self.subTest(refusal=refusal):
                self.log = io.StringIO()
                app = self.app(apply=True, table=stock_table(), bundle=bundle)
                with self.assertRaisesRegex(ValueError, refusal):
                    self.run_app(app)
                self.assertIn(f'Disk: {CFG["disk_sectors"]} sectors', self.log.getvalue())
                self.assertFalse(self.writes(app))
                self.assertFalse([c for c in app.fb.commands if 'flash' in c])

    def test_all_four_layouts_install_single_boot_a_write_and_hook_modes(self):
        for layout in LAYOUTS:
            with self.subTest(layout=layout):
                self.log = io.StringIO()
                start_table = stock_table() if layout in ('macos', 'android-macos') else original_table()
                app = self.app(apply=True, layout=layout, table=start_table)
                app.args.work = app.work = self.root / f'full-{layout}'
                self.run_app(app)
                self.assertTrue((app.work / 'backup/android/boot_a.img').is_file())
                targets = [c[-2] for c in app.fb.commands if 'flash' in c]
                self.assertEqual(targets, ['macos_esp', 'macos_nvram', MACOS_NAME, MACOS_NAME, 'boot_a'])
                self.assertTrue((app.work / 'nvram-init.sparse').is_file())
                self.assertEqual(logical_size(app.work / 'nvram-init.sparse'), 8 * 1024 * 1024)
                self.assertEqual(app.fb.trial_boots, 1)
                self.assertEqual(app.fb.commands[-1], ('reboot',))

                written_boot = app.channel.live['boot_a']
                self.assertEqual(len(written_boot), BOOT_BYTES)
                self.assertIsNotNone(HOOK['parse_avb_footer'](written_boot))
                meta_pos = written_boot.find(main.STAGE0_META_MAGIC)
                self.assertGreater(meta_pos, 4096)
                have_android = struct.unpack_from('<I', written_boot, meta_pos + 16 + 12)[0]
                want_android = 1 if 'android' in LAYOUT_SYSTEMS[layout] else 0
                self.assertEqual(have_android, want_android)
                if want_android:
                    parsed = HOOK['read_android_v4'](written_boot)
                    self.assertEqual(parsed['kernel'], self.android_kernel)

                # Clean unixnu.toml (without trial piano-reset-after) is restored on ESP before reboot.
                esp_toml = app.channel.files['/run/esp/EFI/UniXNU/unixnu.toml'].decode('utf-8')
                self.assertNotIn(main.TRIAL_BOOT_ARGS, esp_toml)
                self.assertEqual(esp_toml, app.file('unixnu_toml').read_text(encoding='utf-8'))
                if 'linux' in LAYOUT_SYSTEMS[layout]:
                    self.assertIn('NEXT Stage tools/boot-switch/linux/install', self.log.getvalue())

    def test_android_layout_refuses_modified_init_or_vendor_boot(self):
        for layout in ('android-macos', 'android-linux-macos'):
            for aux in ('init_boot_a', 'vendor_boot_a'):
                with self.subTest(layout=layout, aux=aux):
                    app = self.app(apply=True, layout=layout)
                    app.args.work = app.work = self.root / f'mod-{layout}-{aux}'
                    app.channel.live[aux] = sealed_boot(b'ubuntu-modified-' + aux.encode(), AUX_BYTES)
                    app.channel.files['/dev/disk/by-partlabel/' + aux] = app.channel.live[aux]
                    with self.assertRaisesRegex(ValueError, f'{aux}.*differ from stock Android.*Restore stock Android first'):
                        self.run_app(app)
                    self.assertFalse(self.writes(app))

    def test_resume_reruns_trial_boot_when_boot_target_changes(self):
        app = self.app(apply=True, layout='android-macos', table=stock_table())

        class StopBeforeFlash(Exception):
            pass

        def stop_before_flash(boot_target):
            raise StopBeforeFlash()

        app.flash_verified_boot = stop_before_flash
        with self.assertRaises(StopBeforeFlash):
            self.run_app(app)
        self.assertIn('verify-boot:boot_a', app.state['completed'])
        first_sha = app.state['verified_boot_sha256']
        self.assertEqual(first_sha, main.digest(app.work / 'boot-target.img'))

        modified_board = self.root / 'modified-board.toml'
        modified_board.write_text(
            self.board_toml.read_text(encoding='utf-8')
            .replace('sdam_offset = 0x50', 'sdam_offset = 0x68')
            .replace('sdam_poll_offset = 0x68', 'sdam_poll_offset = 0x50'),
            encoding='utf-8',
        )
        resumed = self.app(action='resume', apply=True, layout='macos', table=app.channel.table, bundle=app.bundle)
        resumed.args.work = app.work
        resumed.work = app.work
        resumed.board_toml = modified_board
        resumed.channel.live = dict(app.channel.live)
        resumed.channel.files = dict(app.channel.files)
        self.run_app(resumed)
        self.assertEqual(resumed.fb.trial_boots, 1)
        new_sha = main.digest(resumed.work / 'boot-target.img')
        self.assertNotEqual(new_sha, first_sha)
        self.assertEqual(resumed.state['verified_boot_sha256'], new_sha)
        self.assertEqual(sha(resumed.channel.live['boot_a']), new_sha)

    def test_trial_boot_failure_and_readback_mismatch_protect_boot_a(self):
        for mode in ('early_crash', 'launcher_hang', 'xnu_hang', 'missing_sdam', 'short_sdam', 'torn_clear'):
            with self.subTest(mode=mode):
                app = self.app(apply=True, layout='android-macos', table=stock_table())
                app.args.work = app.work = self.root / f'trial-fail-{mode}'
                app.channel.trial_boot_mode = mode
                with self.assertRaisesRegex(ValueError, 'RAM UEFI trial did not clear the PMIC SDAM2 guard counters'):
                    self.run_app(app)
                self.assertEqual(app.channel.live['boot_a'], self.android_boot_bytes)
                self.assertFalse([c for c in app.fb.commands if 'flash' in c and c[-2] == 'boot_a'])
                self.assertIn('installer-device clear-sdam-guard', app.channel.commands)
                self.assertEqual(app.channel.sdam, bytearray(8))
                self.assertNotIn(main.TRIAL_BOOT_ARGS,
                                 app.channel.files['/run/esp/EFI/UniXNU/unixnu.toml'].decode('utf-8'))

        # Trial boot reconnect timeout explains where the tablet stopped and leaves boot_a unchanged.
        timed_out = self.app(apply=True, layout='macos', table=stock_table())
        timed_out.args.work = timed_out.work = self.root / 'trial-timeout'
        timed_out.wait_fastboot_slot_a = lambda timeout=main.TRIAL_RECONNECT_SECONDS: (_ for _ in ()).throw(
            TimeoutError('Installer USB serial did not appear')
        )
        with self.assertRaisesRegex(TimeoutError, '(?s)boot_a was NOT written.*UniXNU menu.*macOS.*RAM installer.*resume'):
            self.run_app(timed_out)
        self.assertEqual(timed_out.channel.live['boot_a'], self.android_boot_bytes)

    def test_trial_terminal_recovery_is_not_success(self):
        app = self.app(apply=True, layout='android-macos', table=stock_table())
        app.args.work = app.work = self.root / 'trial-terminal-recovery'
        app.channel.trial_boot_mode = 'terminal_recovery'
        with self.assertRaisesRegex(ValueError, 'trial'):
            self.run_app(app)
        self.assertEqual(app.channel.live['boot_a'], self.android_boot_bytes)
        self.assertFalse([c for c in app.fb.commands if 'flash' in c and c[-2] == 'boot_a'])

        # Stop in fastboot on a bad readback.
        self.log = io.StringIO()
        app = self.app(apply=True, layout='macos', table=stock_table())
        app.args.work = app.work = self.root / 'readback-fail'
        orig_run = app.channel.run
        boot_checks = 0

        def corrupt_second_boot_sha(command, **kw):
            nonlocal boot_checks
            if command == 'sha256sum /dev/disk/by-partlabel/boot_a':
                boot_checks += 1
                if boot_checks == 1:
                    return '0' * 64 + '  /dev/disk/by-partlabel/boot_a'
            return orig_run(command, **kw)

        app.channel.run = corrupt_second_boot_sha
        with self.assertRaisesRegex(ValueError, 'boot_a readback differed.*Stopped in fastboot'):
            self.run_app(app)
        self.assertEqual([c[-2] for c in app.fb.commands if 'flash' in c and c[-2] == 'boot_a'], ['boot_a'])
        self.assertFalse(any(c.startswith('mark-boot ') for c in app.channel.commands))

    def test_a_damaged_partition_table_leaves_the_tablet_running(self):
        for action in ('install', 'update'):
            with self.subTest(action=action):
                self.log = io.StringIO()
                app = self.app(action=action, apply=True, layout='linux-macos')
                app.args.work = app.work = self.root / f'damaged-{action}'
                with patch.object(main.boot_slot, 'request',
                                  side_effect=RuntimeError('Do not restart or power off the tablet')):
                    with self.assertRaisesRegex(RuntimeError, 'Do not restart'):
                        self.run_app(app)
                self.assertNotIn(('reboot',), app.fb.commands)

    def test_reset_and_resume_at_each_post_gpt_operation(self):
        # Crash at each post-GPT action boundary plus mid-verify-boot.
        def fast_sensor_pack(text, stage, **kwargs):
            pack = Path(stage) / 'piano-sensors.pack'
            pack.write_bytes(VALID_PACK)
            return pack

        with contextlib.ExitStack() as stack:
            stack.enter_context(patch.object(main.Installer, 'verify_files', return_value=None))
            stack.enter_context(patch.object(sensors, 'build', side_effect=fast_sensor_pack))
            self.addCleanup(stack.pop_all().close)

        class Reset(Exception):
            pass

        for layout in ('macos', 'android-linux-macos'):
            reference = self.app(apply=True, layout=layout)
            events = []

            def instrument(app, crash_at=None):
                active = False
                count = 0

                def bump(tag):
                    nonlocal count
                    if not active:
                        return
                    count += 1
                    if crash_at is None:
                        events.append(tag)
                    elif count == crash_at:
                        raise Reset()

                orig_run = app.channel.run
                orig_fb = app.fb.run
                orig_save = app.save_state

                def wrap_run(command, **kwargs):
                    nonlocal active
                    result = orig_run(command, **kwargs)
                    if str(command).startswith('sgdisk --set-alignment='):
                        active = True
                        bump('after-gpt')
                    return result

                def wrap_fb(*args):
                    result = orig_fb(*args)
                    if args[:1] == ('boot',) and 'uefi_esp' in str(args[1]):
                        bump('mid-verify-boot')
                    return result

                def wrap_save():
                    orig_save()
                    if active and app.state['completed'] and app.state['completed'][-1] != 'flash-boot:boot_a':
                        bump('after-' + app.state['completed'][-1])

                app.channel.run = wrap_run
                app.fb.run = wrap_fb
                app.save_state = wrap_save

            instrument(reference)
            self.run_app(reference)
            self.assertEqual(len(events), 10)
            # The store's header is flashed last, after the rest of the store.
            self.assertEqual(events.index('after-flash-header:' + MACOS_NAME), events.index('after-flash:' + MACOS_NAME) + 1)
            expected_boot = reference.channel.live['boot_a']
            shutil.rmtree(reference.work)
            for point in range(1, len(events) + 1):
                with self.subTest(layout=layout, point=events[point - 1]):
                    app = self.app(apply=True, layout=layout)
                    app.args.work = app.work = self.root / f'resume-{layout}-{point}'
                    instrument(app, point)
                    with self.assertRaises(Reset):
                        self.run_app(app)
                    self.assertEqual(app.channel.live['boot_a'], self.android_boot_bytes)
                    resumed = self.app(action='resume', apply=True, layout=layout, table=app.channel.table)
                    resumed.args.work = app.work
                    resumed.work = app.work
                    resumed.channel.live = dict(app.channel.live)
                    resumed.channel.files = dict(app.channel.files)
                    if 'flash:' + MACOS_NAME not in app.state['completed'] or 'android' not in LAYOUT_SYSTEMS[layout]:
                        message = ('System disk transfer is preview-only' if 'flash:' + MACOS_NAME not in
                                   app.state['completed'] else 'requires the Android v4')
                        with self.assertRaisesRegex(ValueError, message):
                            self.run_app(resumed)
                        self.assertFalse(self.writes(resumed))
                        self.assertEqual(resumed.channel.live, app.channel.live)
                        self.assertEqual(resumed.channel.files, app.channel.files)
                        shutil.rmtree(app.work)
                        continue
                    self.run_app(resumed)
                    self.assertEqual(resumed.channel.live['boot_a'], expected_boot)
                    self.assertFalse(any('--delete=' in c for c in resumed.channel.commands))
                    self.assertFalse(any('DOWNLOAD' in c for c in resumed.channel.commands))
                    self.assertEqual(resumed.channel.files['/run/esp/' + sensors.PACK],
                                     (app.work / 'sensors/piano-sensors.pack').read_bytes())
                    self.assertEqual(resumed.channel.files['/run/esp/' + identity.FILE],
                                     (app.work / 'identity/IDENTITY.BIN').read_bytes())
                    shutil.rmtree(app.work, ignore_errors=True)

    def test_resume_rejects_changed_table_and_bundle(self):
        app = self.app(apply=True, layout='linux-macos')
        self.run_app(app)
        bundle = app.bundle
        manifest = json.loads((bundle / 'install.json').read_text())
        for table in (original_table(), replace(app.channel.table, guid='BAD')):
            resumed = self.app(action='resume', apply=True, layout='linux-macos', table=table, bundle=bundle)
            resumed.work = app.work
            with self.assertRaisesRegex(ValueError, 'Live GPT differs'):
                self.run_app(resumed)
            self.assertFalse(self.writes(resumed))
        # --execute resumes only an installation that keeps Android and Linux.
        resumed = self.app(action='resume', apply=True, layout='linux-macos', table=app.channel.table, bundle=bundle)
        resumed.work = app.work
        resumed.args.erase_android, resumed.args.execute = False, True
        with self.assertRaisesRegex(ValueError, 'resume it with --erase-android'):
            self.run_app(resumed)
        self.assertFalse(self.writes(resumed))
        (bundle / 'install.json').write_text(json.dumps(manifest) + ' ')
        resumed = self.app(action='resume', apply=True, layout='linux-macos', table=app.channel.table, bundle=bundle)
        resumed.work = app.work
        with self.assertRaisesRegex(ValueError, 'original tablet and bundle'):
            self.run_app(resumed)
        self.assertFalse(self.writes(resumed))

    def test_reject_unknown_and_wrong_guids(self):
        table = original_table()
        for bad in (replace(table, sectors=table.sectors + 1),
                    replace(table, parts=[replace(table.parts[0], first=8)] + table.parts[1:]),
                    replace(table, parts=table.parts[:-1] + [replace(table.parts[-1], kind=GUID)]),
                    replace(table, parts=table.parts[:-1] + [replace(table.parts[-1], name='other_data')])):
            with self.assertRaises(ValueError):
                plan(bad, 'linux-macos', 50 * GIB)
        with self.assertRaisesRegex(ValueError, 'system disk store needs'):
            plan(table, 'linux-macos', 400 * GIB)

    def test_protected_ab_swapped_type_guids(self):
        base = stock_table()
        self.assertEqual(validate(base), 'stock')
        pairs = [('countrycode_a', 'countrycode_b'),
                 ('vm-bootsys_a', 'vm-bootsys_b'),
                 ('vbmeta_system_a', 'vbmeta_system_b')]
        by_name = {p.name: p for p in base.parts}

        def with_kinds(overrides):
            return replace(base, parts=[replace(p, kind=overrides[p.name]) if p.name in overrides else p
                                        for p in base.parts])

        # Swapping any individual pair or all three pairs passes validate() and stays untouched.
        all_swapped = {}
        for name_a, name_b in pairs:
            swap = {name_a: by_name[name_b].kind, name_b: by_name[name_a].kind}
            all_swapped.update(swap)
            self.assertEqual(validate(with_kinds(swap)), 'stock')
        swapped = with_kinds(all_swapped)
        self.assertEqual(validate(swapped), 'stock')

        planned = plan(swapped, 'macos', 50 * GIB)
        self.assertEqual(validate(planned), 'macos')
        self.assertEqual(planned.parts[:len(CFG['protected'])], swapped.parts[:len(CFG['protected'])])
        restored = main.stock(planned)
        self.assertEqual(validate(restored), 'stock')
        self.assertEqual(restored.parts[:len(CFG['protected'])], swapped.parts[:len(CFG['protected'])])
        cmd = commands(swapped, planned)
        self.assertIsNotNone(cmd)
        self.assertFalse(any(arg == f'--delete={by_name[n].number}'
                             or arg.startswith(f'--new={by_name[n].number}:')
                             or arg.startswith(f'--typecode={by_name[n].number}:')
                             for arg in cmd for pair in pairs for n in pair))
        self.assertIsNone(commands(swapped, restored))

        # Duplicate Type GUIDs on both slots, foreign GUIDs on either slot, and non-paired mismatches fail.
        for name_a, name_b in pairs:
            for bad in ({name_b: by_name[name_a].kind},
                        {name_a: by_name[name_b].kind},
                        {name_a: GUID},
                        {name_b: GUID}):
                with self.subTest(pair=(name_a, name_b), bad=bad):
                    with self.assertRaisesRegex(ValueError, f'{name_a}/{name_b}'):
                        validate(with_kinds(bad))
        with self.assertRaisesRegex(ValueError, 'Protected partition'):
            validate(with_kinds({'misc': GUID}))

    def test_interruption_preserves_stock_boot_and_rejects_stage0_as_android(self):
        first = self.app(apply=True, table=stock_table())
        run = first.channel.run

        def disconnect(command, **kw):
            if command.startswith('blockdev --setrw'):
                raise TimeoutError('Serial response timed out')
            return run(command, **kw)

        first.channel.run = disconnect
        with self.assertRaises(TimeoutError):
            self.run_app(first)
        self.assertEqual(first.channel.live['boot_a'], self.android_boot_bytes)
        self.assertEqual(first.channel.table, stock_table())
        originals = {n: (first.work / 'backup/android' / (n + '.img')).read_bytes() for n in main.TRIPLET}

        second = self.app(apply=True, table=stock_table())
        second.args.work = second.work = self.root / 'second'
        second.channel.live = dict(first.channel.live, boot_a=self.installer_bytes)
        with self.assertRaisesRegex(ValueError, 'RAM installer .* not the original Android boot.*--android-backup'):
            self.run_app(second)
        self.assertFalse(self.writes(second))
        self.assertFalse((second.work / 'backup/android/boot_a.img').exists())

        # Also refuse a stock GPT whose boot_a already carries Stage 0 without --android-backup.
        stage0_live = self.app(apply=True, table=stock_table())
        stage0_live.args.work = stage0_live.work = self.root / 'stage0-on-stock'
        stage0_live.channel.live['boot_a'] = sealed_boot(b'ANDROID!' + main.STAGE0_META_MAGIC, BOOT_BYTES)
        with self.assertRaisesRegex(ValueError, 'already carries Stage 0'):
            self.run_app(stage0_live)
        self.assertFalse(self.writes(stage0_live))

        third = self.app(apply=True, table=stock_table())
        third.args.work = third.work = self.root / 'third'
        third.args.android_backup = first.work / 'backup/android'
        third.channel.live = dict(first.channel.live)
        self.run_app(third)
        for name in main.TRIPLET:
            self.assertEqual((third.work / 'backup/android' / (name + '.img')).read_bytes(), originals[name])

    def test_dynamic_memory_accepts_12gb_and_16gb_and_rejects_corrupt_fdt(self):
        # One dynamic bundle serves both 12 GB and 16 GB tablets; inspect/install/update validate live FDT integrity.
        for fdt_blob in (FDT_12, FDT_16):
            app = self.app(action='inspect', apply=False, table=stock_table())
            app.channel.files['/sys/firmware/fdt'] = fdt_blob
            self.run_app(app)
            self.assertFalse(self.writes(app))
        for action, layout in (('inspect', 'macos'), ('install', 'macos'), ('install', 'linux-macos'), ('update', 'linux-macos')):
            with self.subTest(action=action, layout=layout):
                app = self.app(action=action, apply=(action != 'inspect'), layout=layout,
                               table=stock_table() if layout == 'macos' else None)
                app.args.work = app.work = self.root / f'memory-{action}-{layout}'
                app.channel.files['/sys/firmware/fdt'] = b'not-a-valid-dtb'
                with self.assertRaisesRegex(ValueError, 'cannot build a memory map'):
                    self.run_app(app)
                self.assertFalse(self.writes(app))
                self.assertFalse(app.work.exists())
                self.assertEqual(app.channel.commands[-1], 'DOWNLOAD /sys/firmware/fdt')

    def test_install_with_host_android_backup(self):
        app = self.app(apply=True, layout='linux-macos')
        backup = self.root / 'android-backup'
        backup.mkdir()
        for name, data in app.channel.live.items():
            (backup / (name + '.img')).write_bytes(data)
        app.args.android_backup = backup
        self.run_app(app)
        self.assertNotIn('installer-device android-archive', app.channel.commands)
        for name in main.TRIPLET:
            self.assertEqual((app.args.work / 'backup/android' / (name + '.img')).read_bytes(), (backup / (name + '.img')).read_bytes())

    def test_backup_failure_stops_all_writes(self):
        app = self.app(apply=True, fail=True)
        with self.assertRaisesRegex(ValueError, 'Incomplete boot_a backup'):
            self.run_app(app)
        self.assertFalse(self.writes(app))

    def test_fastboot_wait_uses_remaining_budget_and_stops_on_slot_change(self):
        app = self.app()
        with patch.object(main.time, 'monotonic', side_effect=[0, 0.25, 4.5, 5]), \
             patch.object(app.fb, 'variable', side_effect=subprocess.TimeoutExpired('getvar', 4.75)) as getvar:
            with self.assertRaisesRegex(TimeoutError, 'after 5 s'):
                app.wait_fastboot_slot_a(timeout=5)
            getvar.assert_called_once_with('current-slot', timeout=4.75)
            main.time.sleep.assert_called_once_with(0.5)
        with patch.object(main.time, 'monotonic', side_effect=[0, 0.2, 1.0, 2.0, 2.5]), \
             patch.object(app.fb, 'variable', side_effect=[RuntimeError('Missing fastboot variable current-slot'), 'a']) as getvar:
            app.wait_fastboot_slot_a(timeout=10)
            self.assertEqual(getvar.call_count, 2)
        with patch.object(app.fb, 'variable', return_value='b') as getvar:
            with self.assertRaisesRegex(ValueError, 'Active slot changed'):
                app.wait_fastboot_slot_a(timeout=main.TRIAL_RECONNECT_SECONDS)
            getvar.assert_called_once_with('current-slot', timeout=main.FASTBOOT_TIMEOUT)

    def test_slot_preflight(self):
        for override, message in [
                ({'slot-unbootable:a': 'yes'}, 'unbootable'),
                ({'slot-successful:a': 'no'}, 'no retries'),
                ({'slot-retry-count:a': 'unknown'}, 'retry count'),
                ({'product': 'other'}, 'piano')]:
            with self.subTest(override=override):
                app = self.app(action='update')
                app.fb.slot_vars = override
                with self.assertRaisesRegex(ValueError, message):
                    app.connect()
                self.assertTrue(all(c[0] == 'getvar' for c in app.fb.commands))

    def test_slot_warning_after_rehook(self):
        app = self.app(apply=True, layout='android-macos', table=stock_table())
        flash = app.fb.flash
        def emulate_abl(name, path):
            flash(name, path)
            if name == 'boot_a':
                app.fb.slot_vars = {'slot-successful:a': 'no', 'slot-retry-count:a': '7'}
        app.fb.flash = emulate_abl
        self.run_app(app)
        self.assertIn('7 retries', self.log.getvalue())
        self.assertIn('Android', self.log.getvalue())
        self.assertFalse(any('set-active' in str(c) for c in app.fb.commands))

    def test_default_install_and_update_read_only(self):
        for layout in LAYOUTS:
            self.log = io.StringIO()
            app = self.app(layout=layout)
            self.run_app(app)
            self.assertFalse(self.writes(app))
            self.assertFalse(app.work.exists())
            self.assertRegex(self.log.getvalue(), r'PLAN .* flash macos_nvram .*nvram-init\.sparse')
        app = self.app(action='update')
        self.run_app(app)
        self.assertFalse(self.writes(app))

    def test_update_layout_before_writes(self):
        for layout, systems in LAYOUT_SYSTEMS.items():
            sizes = dict(android_gib=16, linux_gib=80) if 'linux' in systems else dict(android_gib=96)
            bundle, _ = self.make_bundle(layout, self.root / 'candidate', **sizes)
            for apply in (False, True):
                for mismatch in ('Android', 'Stage0 and Android', 'Linux', 'partition size', 'memory map'):
                    with self.subTest(layout=layout, apply=apply, mismatch=mismatch):
                        app = self.app(action='update', apply=apply, layout=layout, bundle=bundle,
                                       table=installed_table(layout, **sizes))
                        if 'Android' in mismatch:
                            app.channel.live['boot_a'] = (self.hooked_macos_boot if 'android' in systems
                                                          else self.hooked_android_boot)
                            if 'Stage0' in mismatch:
                                stage = bundle / 'other-stage0'
                                stage.write_bytes(b'\xaa' + self.stage0_bytes[1:])
                                app.manifest['files']['stage0'].update(name=stage.name, sha256=main.digest(stage))
                        elif mismatch == 'Linux':
                            other = 'macos' if 'linux' in systems else 'linux-macos'
                            app.channel.table = installed_table(other, android_gib=96 if other == 'macos' else 16,
                                                                linux_gib=None if other == 'macos' else 80)
                            self.assertEqual(app.channel.table.part(MACOS_NAME).size, app.manifest['store_bytes'])
                        elif mismatch == 'partition size':
                            app.channel.table = installed_table(layout, android_gib=32)
                        else:
                            app.channel.files['/sys/firmware/fdt'] = b'not-a-valid-dtb'
                        with self.assertRaisesRegex(ValueError, mismatch.split(' and ')[-1]):
                            self.run_app(app)
                        self.assertFalse(self.writes(app))
                        self.assertFalse(app.work.exists())

    def test_update_preview_reports_rehook(self):
        for changed in (False, True):
            with self.subTest(changed=changed):
                app = self.app(action='update')
                if changed:
                    stage = app.file('stage0')
                    stage.write_bytes(b'\xaa' + self.stage0_bytes[1:])
                    app.manifest['files']['stage0']['sha256'] = main.digest(stage)
                self.log = io.StringIO()
                self.run_app(app)
                self.assertIn('boot_a: ' + ('re-hook required' if changed else 'unchanged'), self.log.getvalue())
                self.assertFalse(self.writes(app))
                self.assertFalse(app.work.exists())

    def test_update_cli_preview_exit(self):
        for case in ('success', 'gzip', 'identity', 'exit failure', 'layout'):
            with self.subTest(case=case):
                app = self.app(action='update', layout='android-linux-macos')
                if case == 'gzip':
                    bad = self.root / 'corrupt.img'
                    HOOK['seal_boot_image'](make_v4_android_raw(b'\x1f\x8btruncated'), BOOT_BYTES, None, AVBTOOL, bad)
                    app.channel.live['boot_a'] = bad.read_bytes()
                elif case == 'identity':
                    app.channel.project_id = 'other'
                elif case in ('layout', 'exit failure'):
                    FakeSystem.refusal = 'the installed system disk is laid out otherwise than this one: install anew'
                else:
                    FakeSystem.refusal = None
                if case == 'exit failure':
                    def fail_exit():
                        app.channel.commands.append('reboot-bootloader')
                        raise TimeoutError('lost link')
                    app.channel.reboot_bootloader = fail_exit
                expected = ('compressed kernel' if case == 'gzip' else 'Wrong board' if case == 'identity' else 'install anew')
                with patch.object(main, 'Fastboot', return_value=app.fb), patch.object(main, 'Serial', return_value=app.channel), \
                        patch.object(main, 'preflight'), contextlib.redirect_stdout(io.StringIO()) as log, \
                        (contextlib.nullcontext() if case == 'success' else self.assertRaisesRegex(ValueError, expected)):
                    main.cli(['update', '--serial', SERIAL, '--bundle', str(app.bundle), '--work', str(app.work)])
                self.assertEqual('Add --execute' in log.getvalue(), case == 'success')
                self.assertEqual(app.channel.commands.count('reboot-bootloader'), int(case != 'identity'))
                self.assertEqual(app.fb.commands.count(('getvar', 'current-slot')), 1 if case in ('identity', 'exit failure') else 2)
                self.assertEqual(app.channel.commands.count('DOWNLOAD /dev/disk/by-partlabel/boot_a'), int(case in ('success', 'gzip')))
                self.assertFalse(self.writes(app))
                self.assertFalse(app.work.exists())
                FakeSystem.refusal = None

    def firmware_bundle(self):
        cache = esp_firmware.CACHE
        owner, tree = self.root / 'owner', self.root / 'stage'
        blobs = {pin['path']: f'synthetic firmware {i}'.encode() for i, pin in enumerate(cache['pins']())}
        self.assertEqual(len(blobs), 17)
        pins = [dict(path=rel, size=len(data), sha256=sha(data)) for rel, data in blobs.items()]
        self.enterContext(patch.dict(cache, pins=lambda: pins))
        self.enterContext(patch.dict(cache['stage_esp'].__globals__, pins=lambda: pins))
        for rel, data in blobs.items():
            (owner / rel).parent.mkdir(parents=True, exist_ok=True)
            (owner / rel).write_bytes(data)
        cache['stage_esp'](owner, tree)

        def add(role, source, name):
            data = source.read_bytes()
            (self.bundle / name).write_bytes(data)
            entry = dict(name=name, bytes=len(data), sha256=sha(data))
            self.manifest['files'][role] = entry
            return entry

        version = {}
        esp_firmware.add_to_bundle(tree, version, add, required=True)
        self.manifest.update(version)
        (tree / 'VERSION').write_text(json.dumps(version))
        add('version', tree / 'VERSION', 'version')
        (self.bundle / 'install.json').write_text(json.dumps(self.manifest))
        return {**blobs, 'COMPLETE': (tree / esp_firmware.BASE / 'current/COMPLETE').read_bytes()}

    def test_update_firmware_publishes_and_verifies_before_boot(self):
        expected = self.firmware_bundle()
        app = self.app(action='update', apply=True)
        prefix = '/run/esp/EFI/DARWIN/firmware/current/'
        self.run_app(app)
        commands = app.channel.commands
        swap = next(i for i, cmd in enumerate(commands) if 'mv /run/esp/EFI/DARWIN/BOOT.BIN.NEW ' in cmd)
        publish = commands.index('mv /run/esp/EFI/DARWIN/firmware/update.new ' + prefix[:-1] + ' && sync')
        for rel, data in expected.items():
            self.assertEqual(app.channel.files[prefix + rel], data)
            self.assertLess(commands.index('sha256sum ' + prefix + rel, publish), swap)
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], b'old payload')

    def test_update_firmware_and_sensor_repair_are_independent(self):
        expected = self.firmware_bundle()
        prefix = '/run/esp/EFI/DARWIN/firmware/current/'
        pack = '/run/esp/' + sensors.PACK
        sidecar = '/run/esp/' + sensors.DIGEST
        boot = '/run/esp/EFI/DARWIN/BOOT.BIN'
        for case in ('both', 'sensor-only', 'capture-failed'):
            with self.subTest(case=case):
                app = self.app(action='update', apply=True)
                app.args.work = app.work = self.root / case
                remote = app.channel.files
                # A valid pack with a stale sidecar still needs repair.
                remote[sidecar] = b'0' * 64 + b'\n'
                app.channel.sensors_fail = case == 'capture-failed'
                if case == 'sensor-only':
                    remote.update({prefix + rel: data for rel, data in expected.items()})
                    remote[boot] = app.file('payload').read_bytes()
                    remote['/run/esp/EFI/DARWIN/VERSION'] = app.file('version').read_bytes()
                    remote['/run/esp/EFI/UniXNU/UniXNU.efi'] = app.file('uni_xnu_efi').read_bytes()

                self.run_app(app)
                commands = app.channel.commands
                self.assertEqual(commands.count('installer-device sensors'), 1)
                first_write = commands.index('blockdev --setrw ' + CFG['disk'])
                self.assertLess(commands.index('installer-device sensors'), first_write)
                self.assertEqual(remote[boot], app.file('payload').read_bytes())
                for rel, data in expected.items():
                    self.assertEqual(remote[prefix + rel], data)
                if case == 'sensor-only':
                    self.assertFalse(any('/firmware/update.' in cmd or 'UPDATE.TXN.NEW' in cmd for cmd in commands))
                    self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', remote)
                else:
                    swap = next(i for i, cmd in enumerate(commands) if f'mv {boot}.NEW ' in cmd)
                    self.assertLess(commands.index('sha256sum ' + prefix + 'COMPLETE'), swap)
                if case == 'capture-failed':
                    self.assertEqual(remote[pack], VALID_PACK)
                    self.assertEqual(remote[sidecar], b'0' * 64 + b'\n')
                else:
                    self.assertLess(commands.index('sha256sum /run/sensors/persist.tar'), first_write)
                    self.assertEqual(sensors.validate(remote[pack]), remote[sidecar].decode().strip())
                    self.assertNotIn(pack + '.PREV', remote)

    def test_update_firmware_skips_matching_generation(self):
        expected = self.firmware_bundle()
        app = self.app(action='update', apply=True)
        for rel, data in expected.items():
            app.channel.files['/run/esp/EFI/DARWIN/firmware/current/' + rel] = data
        self.run_app(app)
        for rel in expected:
            self.assertNotIn('UPLOAD /run/' + Path(rel).name + '.NEW', app.channel.commands)
        self.assertFalse(any('/firmware/update.' in cmd for cmd in app.channel.commands))
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())

    def test_update_firmware_missing_or_corrupt_refuses_before_writes(self):
        self.firmware_bundle()
        for case in ('missing', 'wrong digest', 'missing index', 'stripped records'):
            with self.subTest(case=case):
                app = self.app(action='update', apply=True)
                path = app.file('esp_firmware_00')
                data = path.read_bytes()
                if case == 'missing':
                    path.unlink()
                elif case == 'wrong digest':
                    path.write_bytes(b'!' * len(data))
                    app.manifest['files']['esp_firmware_00']['sha256'] = main.digest(path)
                elif case == 'missing index':
                    del app.manifest['files']['esp_firmware']
                else:
                    del app.manifest[esp_firmware.REQUIRED]
                    for role in list(app.manifest['files']):
                        if role.startswith('esp_firmware'):
                            del app.manifest['files'][role]
                with self.assertRaisesRegex(ValueError, 'firmware'):
                    self.run_app(app)
                self.assertFalse(self.writes(app))
                self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], b'old payload')
                path.write_bytes(data)

    def test_update_firmware_image_only_bundle_requires_repack(self):
        expected = self.firmware_bundle()
        app = self.app(action='update', apply=True)
        with app.file('esp').open('r+b') as image:
            image.seek(4096 * 128)
            image.write(expected['COMPLETE'])
        for role in list(app.manifest['files']):
            if role.startswith('esp_firmware'):
                del app.manifest['files'][role]
        del app.manifest[esp_firmware.REQUIRED]
        version = app.file('version')
        version.write_bytes(b'{"version":"old-packer"}')
        app.manifest['files']['version'].update(bytes=version.stat().st_size, sha256=main.digest(version))
        with self.assertRaisesRegex(ValueError, 'Image-only ESP firmware'):
            self.run_app(app)
        self.assertFalse(self.writes(app))
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], b'old payload')

    def test_update_firmware_transfer_error_leaves_current_and_boot_alone(self):
        self.firmware_bundle()
        app = self.app(action='update', apply=True)
        old = '/run/esp/EFI/DARWIN/firmware/current/COMPLETE'
        app.channel.files[old] = b'old generation'
        upload = app.channel.upload

        def corrupt(local, remote):
            upload(local, remote)
            if remote == '/run/MCU_Upgrade.bin.NEW':
                app.channel.files[remote] += b'!'

        app.channel.upload = corrupt
        with self.assertRaisesRegex(ValueError, 'transfer mismatch'):
            self.run_app(app)
        self.assertEqual(app.channel.files[old], b'old generation')
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], b'old payload')
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', app.channel.files)

    def test_update_firmware_readback_error_preserves_old_generation_and_boot(self):
        self.firmware_bundle()
        app = self.app(action='update', apply=True)
        prefix = '/run/esp/EFI/DARWIN/firmware/current/'
        app.channel.files[prefix + 'COMPLETE'] = b'old generation'
        run = app.channel.run

        def corrupt(command, **kwargs):
            if command.startswith('mv /run/esp/EFI/DARWIN/firmware/update.new '):
                run(command, **kwargs)
                app.channel.files[prefix + 'MCU_Upgrade.bin'] = b'corrupt'
                return ''
            return run(command, **kwargs)

        app.channel.run = corrupt
        with self.assertRaisesRegex(ValueError, 'firmware readback'):
            self.run_app(app)
        self.assertEqual(app.channel.files[prefix + 'COMPLETE'], b'old generation')
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], b'old payload')
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', app.channel.files)

    def test_update_keeps_data_and_root_rotates_prev_and_preserves_toml(self):
        app = self.app(action='update', apply=True, layout='android-linux-macos')
        live_boot_before = app.channel.live['boot_a']
        app.channel.files['/run/esp/EFI/UniXNU/Ext4Dxe.efi'] = b'old ext4 dxe'
        self.run_app(app)
        writes = self.writes(app)
        self.assertTrue(writes)
        self.assertNotIn('macos_nvram', str(writes))
        self.assertFalse([c for c in app.fb.commands if MACOS_NAME in c])
        # update never flashes or erases boot_a or any partition via fastboot.
        self.assertFalse(any('flash' in c or 'erase' in c for c in app.fb.commands))
        self.assertEqual(app.channel.live['boot_a'], live_boot_before)
        # Old BOOT.BIN and UniXNU.efi are rotated to .PREV; new payloads and Ext4Dxe.efi are written; unixnu.toml kept.
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], b'old payload')
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())
        self.assertEqual(app.channel.files['/run/esp/EFI/UniXNU/UniXNU.prev.efi'], b'old unixnu efi')
        self.assertEqual(app.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], app.file('uni_xnu_efi').read_bytes())
        self.assertEqual(app.channel.files['/run/esp/EFI/UniXNU/Ext4Dxe.efi'], app.file('ext4_dxe').read_bytes())
        self.assertEqual(app.channel.files['/run/esp/EFI/UniXNU/unixnu.toml'], b'# customized unixnu.toml\n')

        # Missing unixnu.toml on ESP is NOT seeded during update.
        app2 = self.app(action='update', apply=True, layout='macos', bundle=self.bundle)
        app2.args.work = app2.work = self.root / 'update-missing-toml'
        del app2.channel.files['/run/esp/EFI/UniXNU/unixnu.toml']
        self.run_app(app2)
        self.assertNotIn('/run/esp/EFI/UniXNU/unixnu.toml', app2.channel.files)
        self.assertNotIn('menu config added', self.log.getvalue())

        # Post-nvram GPT layout is also accepted by update without touching macos_nvram.
        nvram_table = plan(original_table(), 'android-linux-macos', 8 * GIB)
        nvram_table = replace(nvram_table, parts=[replace(p, guid=GUID) if not p.guid else p for p in nvram_table.parts])
        app3 = self.app(action='update', apply=True, layout='android-linux-macos', table=nvram_table)
        app3.args.work = app3.work = self.root / 'update-with-nvram'
        self.run_app(app3)
        writes3 = self.writes(app3)
        self.assertTrue(writes3)
        self.assertNotIn('macos_nvram', str(writes3))
        self.assertEqual(app3.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app3.file('payload').read_bytes())

    def test_update_refuses_legacy_boot_a(self):
        # Stock unhooked Android v4 boot_a and legacy direct v2 boot_a are refused.
        legacy_v2_path = self.root / 'legacy-v2.img'
        HOOK['seal_boot_image'](
            HOOK['write_v2_boot'](make_arm64_image(b'legacy-direct'), b'', make_arm64_image(b'dtb'), b'', 0,
                                  (0xA8000000, 0, 0, 0)),
            BOOT_BYTES, None, AVBTOOL, legacy_v2_path,
        )
        legacy_v2 = legacy_v2_path.read_bytes()
        for label, live_boot in (('stock-android', self.android_boot_bytes), ('legacy-v2', legacy_v2)):
            with self.subTest(case=label):
                app = self.app(action='update', apply=True, layout='macos', bundle=self.bundle)
                app.args.work = app.work = self.root / f'refuse-{label}'
                app.channel.live['boot_a'] = live_boot
                app.channel.files['/dev/disk/by-partlabel/boot_a'] = live_boot
                with self.assertRaisesRegex(ValueError, 'does not carry the unified Stage 0 boot image; reinstall'):
                    self.run_app(app)
                self.assertFalse(self.writes(app))

    def test_reject_standalone_v2_rehook_before_writes(self):
        for layout in ('macos', 'linux-macos'):
            with self.subTest(layout=layout):
                app = self.app(action='update', apply=True, layout=layout)
                stage = app.file('stage0')
                stage.write_bytes(b'\xaa' + self.stage0_bytes[1:])
                app.manifest['files']['stage0']['sha256'] = main.digest(stage)
                with self.assertRaisesRegex(ValueError, 'requires the Android v4'):
                    self.run_app(app)
                self.assertFalse(self.writes(app))
                self.assertFalse(app.work.exists())

    def test_update_rehooks_boot_a_when_stage0_or_uefi_changes(self):
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bad_stage0 = bytearray(self.stage0_bytes)
        bad_stage0[0] = 0xAA
        cases = (
            ('stage0-am', 'android-macos', 'stage0', bytes(bad_stage0)),
            ('uefi-am', 'android-macos', 'uefi_esp', other_uefi),
            ('uefi-alm', 'android-linux-macos', 'uefi_esp', other_uefi),
        )
        for label, target_layout, key, replacement in cases:
            with self.subTest(case=label):
                bundle, manifest = self.make_bundle(target_layout, self.root / f'bundle-{label}')
                (bundle / key).write_bytes(replacement)
                manifest['files'][key]['bytes'] = len(replacement)
                manifest['files'][key]['sha256'] = sha(replacement)
                (bundle / 'install.json').write_text(json.dumps(manifest))
                app = self.app(action='update', apply=True, layout=target_layout, bundle=bundle)
                app.args.work = app.work = self.root / f'rehook-{label}'
                live_before = app.channel.live['boot_a']
                menu = '/run/esp/' + main.MENU
                if label == 'stage0-am':
                    del app.channel.files[menu]
                original_menu = app.channel.files.get(menu)
                self.run_reconnecting_update(app, 2)
                self.assertEqual(app.channel.files.get(menu), original_menu)
                self.assertNotEqual(app.channel.live['boot_a'], live_before)
                self.assertEqual(HOOK['read_android_v4'](app.channel.live['boot_a'])['kernel'], self.android_kernel)
                flashes = [c for c in app.fb.commands if 'flash' in c]
                self.assertEqual([c[-2] for c in flashes], ['boot_a'])
                self.assertTrue(any(c and c[0] == 'boot' and c[-1].endswith('uefi_esp')
                                    for c in app.fb.commands))
                self.assertFalse([c for c in app.fb.commands if MACOS_NAME in c])
                self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], b'old payload')
                self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())

    def test_update_boot_a_rollback_and_readback_failure(self):
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-rollback')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        for mode in ('timeout', 'changed'):
            app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
            app.args.work = app.work = self.root / mode
            if mode == 'timeout':
                with patch.object(app, 'trial_uefi', side_effect=TimeoutError('offline')):
                    with self.assertRaisesRegex(TimeoutError, 'Restore .*unixnu.toml'):
                        self.run_app(app)
                with self.assertRaisesRegex(ValueError, 'interrupted UEFI trial'):
                    self.run_app(app)
            else:
                trial = app.trial_uefi
                def change_target():
                    trial()
                    (app.work / 'boot-target.img').write_bytes(b'changed')
                with patch.object(app, 'trial_uefi', side_effect=change_target):
                    with self.assertRaisesRegex(ValueError, 'changed during the UEFI trial'):
                        self.run_app(app)
            self.assertFalse([c for c in app.fb.commands if 'flash' in c])

        # A failed UEFI trial restores the old ESP files without flashing boot_a.
        for mode in ('xnu_hang', 'torn_clear'):
            app_trial_fail = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
            app_trial_fail.args.work = app_trial_fail.work = self.root / mode
            live_before = app_trial_fail.channel.live['boot_a']
            app_trial_fail.channel.trial_boot_mode = mode
            with self.assertRaisesRegex(ValueError, 'boot_a was unchanged and backed-up ESP files were restored'):
                self.run_reconnecting_update(app_trial_fail, 1)
            self.assertEqual(app_trial_fail.channel.live['boot_a'], live_before)
            self.assertEqual(app_trial_fail.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], b'old payload')
            self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in app_trial_fail.channel.files)
            self.assertEqual([c[-2] for c in app_trial_fail.fb.commands if 'flash' in c], [])

        # boot_a readback mismatch restores backup boot_a and ESP files, then raises ValueError.
        app_readback_fail = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        app_readback_fail.args.work = app_readback_fail.work = self.root / 'readback-fail'
        orig_ch_run = app_readback_fail.channel.run

        def wrong_readback(command, **kw):
            flashes = [c for c in app_readback_fail.fb.commands if 'flash' in c]
            if command == 'sha256sum /dev/disk/by-partlabel/boot_a' and len(flashes) == 1:
                return '0' * 64 + '  /dev/disk/by-partlabel/boot_a\n'
            return orig_ch_run(command, **kw)

        app_readback_fail.channel.run = wrong_readback
        with self.assertRaisesRegex(ValueError, 'Updated boot_a readback mismatch; restored original boot_a and ESP.*readback verified'):
            self.run_reconnecting_update(app_readback_fail, 3)
        self.assertEqual(app_readback_fail.channel.live['boot_a'], live_before)
        self.assertEqual(app_readback_fail.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], b'old payload')
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in app_readback_fail.channel.files)
        flashes = [c[-2] for c in app_readback_fail.fb.commands if 'flash' in c]
        self.assertEqual(flashes, ['boot_a', 'boot_a'])

        # When BOTH updated boot_a readback AND restored original boot_a readback fail,
        # UPDATE.TXN must be preserved, fastboot reboot must NOT run, and the manual flash command is printed.
        app_double_fail = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        app_double_fail.args.work = app_double_fail.work = self.root / 'readback-double-fail'
        orig_double_run = app_double_fail.channel.run

        def always_wrong_readback(command, **kw):
            flashes = [c for c in app_double_fail.fb.commands if 'flash' in c]
            if command == 'sha256sum /dev/disk/by-partlabel/boot_a' and len(flashes) >= 1:
                return '0' * 64 + '  /dev/disk/by-partlabel/boot_a\n'
            return orig_double_run(command, **kw)

        app_double_fail.channel.run = always_wrong_readback
        with self.assertRaises(ValueError) as ctx:
            self.run_reconnecting_update(app_double_fail, 3)
        msg = str(ctx.exception)
        self.assertIn('original boot_a restore readback failed', msg)
        self.assertIn('preserved EFI/DARWIN/UPDATE.TXN', msg)
        self.assertIn('flash boot_a', msg)
        self.assertIn(str(app_double_fail.work), msg)
        self.assertIn('/run/esp/EFI/DARWIN/UPDATE.TXN', app_double_fail.channel.files)
        self.assertNotIn(('reboot',), app_double_fail.fb.commands)
        self.assertEqual([c[-2] for c in app_double_fail.fb.commands if 'flash' in c], ['boot_a', 'boot_a'])

        # When updated boot_a fails readback, original boot_a restores and verifies, but ESP rollback
        # is incomplete (e.g. legacy resumed txn without original_esp), stay in fastboot instead of rebooting.
        app_mixed_esp = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        app_mixed_esp.args.work = app_mixed_esp.work = self.root / 'readback-incomplete-esp'
        app_mixed_esp.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'] = (bundle / 'payload').read_bytes()
        app_mixed_esp.channel.files['/run/esp/EFI/DARWIN/VERSION'] = (bundle / 'version').read_bytes()
        app_mixed_esp.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'] = (bundle / 'uni_xnu_efi').read_bytes()
        app_mixed_esp.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'] = json.dumps(
            main.make_update_txn('ESP_COMMITTED', manifest, replace_system=False)
        ).encode('utf-8')
        orig_mixed_run = app_mixed_esp.channel.run

        def first_flash_wrong_readback(command, **kw):
            flashes = [c for c in app_mixed_esp.fb.commands if 'flash' in c]
            if command == 'sha256sum /dev/disk/by-partlabel/boot_a' and len(flashes) == 1:
                return '0' * 64 + '  /dev/disk/by-partlabel/boot_a\n'
            return orig_mixed_run(command, **kw)

        app_mixed_esp.channel.run = first_flash_wrong_readback
        with self.assertRaises(ValueError) as ctx:
            self.run_reconnecting_update(app_mixed_esp, 3)
        msg = str(ctx.exception)
        self.assertIn('boot_a readback verified', msg)
        self.assertIn('stopped in fastboot because ESP rollback was incomplete', msg)
        self.assertIn('UPDATE.TXN was preserved', msg)
        self.assertIn('/run/esp/EFI/DARWIN/UPDATE.TXN', app_mixed_esp.channel.files)
        self.assertNotIn(('reboot',), app_mixed_esp.fb.commands)
        self.assertEqual([c[-2] for c in app_mixed_esp.fb.commands if 'flash' in c], ['boot_a', 'boot_a'])

        # With the system replaced, a failed UEFI trial leaves boot_a unchanged while keeping the new BOOT.BIN on ESP.
        FakeSystem.changed = True
        try:
            replaced = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
            replaced.args.work = replaced.work = self.root / 'trial-fail-replaced'
            replaced_live_before = replaced.channel.live['boot_a']
            replaced.channel.trial_boot_mode = 'xnu_hang'
            with self.assertRaisesRegex(ValueError, 'boot_a was unchanged; the system was replaced.*previous installation'):
                self.run_app(replaced)
            self.assertEqual(replaced.channel.live['boot_a'], replaced_live_before)
            self.assertEqual(replaced.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], replaced.file('payload').read_bytes())
            self.assertEqual([c[-2] for c in replaced.fb.commands if 'flash' in c], [])
            streams = [c.split()[2] for c in replaced.channel.commands if c.startswith('STREAM ')]
            self.assertEqual(streams, ['pages.sparse', 'bitmap.sparse', 'commit.sparse', 'copy.sparse'])
        finally:
            FakeSystem.changed = False

    def test_256gb_and_custom_android_linux_allocations(self):
        from layout import DISK_PRESETS
        s512, s256 = DISK_PRESETS[512], DISK_PRESETS[256]
        base = stock_table()
        t_in = replace(base, sectors=s256, last=s256 - 6,
                       parts=base.parts[:-1] + [replace(base.parts[-1], last=s256 - 6)])
        with self.assertRaisesRegex(ValueError, 'linux-gib applies only'):
            plan(t_in, 'macos', 8 * GIB, linux_gib=72)
        t256 = plan(t_in, 'android-linux-macos', 8 * GIB,
                    android_gib=64, linux_gib=72)
        by_name = {p.name: p for p in t256.parts}
        self.assertEqual(by_name['userdata'].size, 64 * GIB)
        self.assertEqual(by_name['linux_rootfs'].size + by_name['linux_data'].size, 72 * GIB)
        self.assertGreater(by_name[MACOS_NAME].size, 0)
        cap_512 = disk_capacity_mib('android-linux-macos', disk_sectors=s512)
        cap_256 = disk_capacity_mib('android-linux-macos', disk_sectors=s256, android_gib=64, linux_gib=72)
        self.assertLess(cap_256, cap_512)
        pack_out = subprocess.run(
            [sys.executable, str(REPO / 'tools/installer-pack'), '--layout', 'macos', '--disk-gib', '256',
             '--print-disk-size-mib'],
            check=True, capture_output=True, text=True,
        )
        self.assertEqual(int(pack_out.stdout.strip()), disk_capacity_mib('macos', disk_sectors=s256))

    def test_update_changes_the_project_image_and_keeps_data(self):
        for i, before in enumerate(('b' * 64, None)):
            self.manifest['project_sha256'] = 'a' * 64
            (self.bundle / 'install.json').write_text(json.dumps(self.manifest))
            app = self.app(action='update', apply=True, bundle=self.bundle)
            app.args.work = app.work = self.root / f'update-project-{i}'
            if before:
                app.channel.version['project_sha256'] = before
            self.run_app(app)
            writes = self.writes(app)
            self.assertTrue(writes)
            self.assertFalse([c for c in app.fb.commands if MACOS_NAME in c])
            self.assertFalse(app.fb.commands and any('flash' in c or 'erase' in c for c in app.fb.commands))
            self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())
            self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/VERSION'], app.file('version').read_bytes())
            self.assertIn('Project image: ' + (before or 'none'), self.log.getvalue())

    def test_sensor_pack_equals_the_generator_output(self):
        reference = self.root / 'reference'
        for name, data in REGISTRY.items():
            (reference / 'persist/sensors' / name).parent.mkdir(parents=True, exist_ok=True)
            (reference / 'persist/sensors' / name).write_bytes(data)
        (reference / 'soc0').mkdir()
        for name, data in ANDROID_SOC0.items():
            (reference / 'soc0' / name).write_bytes(data)
        shutil.copytree(sensors.ROM, reference / 'rom', ignore=shutil.ignore_patterns('*.license'))
        subprocess.run([sys.executable, '-I', str(sensors.GENERATOR), '--rom-config', reference / 'rom',
                        '--persist', reference / 'persist/sensors', '--soc0', reference / 'soc0',
                        '--out', reference / 'piano-sensors.pack'], check=True, capture_output=True)
        expected = (reference / 'piano-sensors.pack').read_bytes()
        for layout in ('macos', 'linux-macos'):
            app = self.app(apply=True, layout=layout, table=stock_table() if layout == 'macos' else None)
            self.run_app(app)
            self.assertEqual(app.channel.files['/run/esp/' + sensors.PACK], expected)
            self.assertIn('/opt/tools/installer/stock_device.py', (REPO / 'boot/installer/device').read_text())
            checksum = app.channel.files['/run/esp/' + sensors.DIGEST]
            self.assertEqual(checksum, (sha(expected) + '\n').encode())
            commands = app.channel.commands
            self.assertLess(commands.index('installer-device sensors'), commands.index('sgdisk --backup=/run/gpt.bin /dev/sda'))
            flashes = [c[-2] for c in app.fb.commands if 'flash' in c]
            self.assertEqual(flashes[-1], 'boot_a')

    def test_install_continues_without_a_sensor_pack(self):
        for layout in ('macos', 'linux-macos'):
            with self.subTest(layout=layout):
                self.log = io.StringIO()
                app = self.app(apply=True, layout=layout, table=stock_table() if layout == 'macos' else None)
                app.args.work = app.work = self.root / f'no-sensors-{layout}'
                stale = app.work / 'sensors/piano-sensors.pack'
                stale.parent.mkdir(parents=True)
                other = app.work / 'other-tablet'
                other.write_bytes(VALID_PACK)
                if layout == 'macos':
                    stale.write_bytes(VALID_PACK)
                else:
                    stale.symlink_to(other)
                app.channel.sensors_fail = True
                del app.channel.files['/run/esp/' + sensors.PACK]
                self.run_app(app)
                targets = [c[-2] for c in app.fb.commands if 'flash' in c]
                self.assertEqual(targets, ['macos_esp', 'macos_nvram', MACOS_NAME, MACOS_NAME, 'boot_a'])
                self.assertIn('device-files:macos_esp', app.state['completed'])
                self.assertNotIn('/run/esp/' + sensors.PACK, app.channel.files)
                self.assertNotIn('/run/esp/' + sensors.DIGEST, app.channel.files)
                self.assertIsNone(app.state['sensor_pack_sha256'])
                self.assertFalse(stale.exists() or stale.is_symlink())
                self.assertEqual(other.read_bytes(), VALID_PACK)
                self.assertFalse(any('piano-sensors.pack' in c for c in app.channel.commands))
                self.assertEqual(app.channel.files['/run/esp/' + identity.FILE],
                                 (app.work / 'identity/IDENTITY.BIN').read_bytes())
                log = self.log.getvalue()
                self.assertIn('No sensor pack was built: SOC0 soc_id 639 Sensor read did not finish', log)
                self.assertIn('automatic brightness and automatic rotation stay off', log)
                self.assertIn('WARNING   python3 tools/install update --serial FIXTURE --bundle', log)

    def test_resume_binds_pack_to_original_collection(self):
        app = self.app(apply=True, layout='android-linux-macos')
        with patch.object(app, 'write_device_files', side_effect=RuntimeError('interrupted')), \
                self.assertRaisesRegex(RuntimeError, 'interrupted'):
            self.run_app(app)
        path = app.work / 'sensors/piano-sensors.pack'
        original = path.read_bytes()
        record = app.work / 'install-state.json'
        state = json.loads(record.read_text())
        self.assertEqual(state['sensor_pack_sha256'], sha(original))
        other = app.work / 'copy'
        other.write_bytes(original)
        for case in ('modified', 'symlink', 'unbound'):
            with self.subTest(case=case):
                path.unlink(missing_ok=True)
                resumed = self.app(action='resume', apply=True, layout=app.args.layout, table=app.channel.table)
                resumed.work = resumed.args.work = app.work
                if case == 'unbound':
                    del state['sensor_pack_sha256']
                    record.write_text(json.dumps(state))
                    path.write_bytes(original)
                    resumed.channel.sensors_fail = True
                    self.run_app(resumed)
                    self.assertIn('installer-device sensors', resumed.channel.commands)
                    self.assertFalse(any('piano-sensors.pack' in c for c in resumed.channel.commands))
                    continue
                if case == 'modified':
                    path.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
                    sensors.validate(path.read_bytes())  # Payload changes evade the table checksum.
                else:
                    path.symlink_to(other)
                with self.assertRaisesRegex(ValueError, 'sensor pack'):
                    self.run_app(resumed)
                self.assertFalse(self.writes(resumed))

    def test_sensor_publish_rechecks_bytes_after_capture(self):
        app = self.app(apply=True)
        with contextlib.redirect_stdout(self.log):
            expected = app.sensor_pack()
        path = app.work / 'sensors/piano-sensors.pack'
        original = path.read_bytes()
        self.assertEqual(expected, sha(original))
        app.channel.commands.clear()
        path.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
        with self.assertRaisesRegex(ValueError, 'recorded SHA-256'):
            app.install_files([], '/dev/esp', sensor_sha256=expected)
        path.unlink()
        path.symlink_to(self.root / 'missing')
        with self.assertRaisesRegex(ValueError, 'unsafe staged sensor pack'):
            app.install_files([], '/dev/esp', sensor_sha256=expected)
        self.assertEqual(app.channel.commands, [])
        # A bit flip in either private upload copy must not redefine the expected hash.
        path.unlink()
        path.write_bytes(original)
        write = Path.write_bytes
        for suffix in ('.pack', '.sha256'):
            def flip(local, data):
                if local.suffix == suffix:
                    data = data[:-1] + bytes([data[-1] ^ 1])
                return write(local, data)

            with self.subTest(suffix=suffix), patch.object(Path, 'write_bytes', flip), \
                    contextlib.redirect_stdout(self.log), self.assertRaisesRegex(ValueError, 'transfer mismatch'):
                app.install_files([], '/dev/esp', sensor_sha256=expected)
            self.assertFalse(any('mount -t' in command for command in app.channel.commands))
            self.assertFalse(any(name.startswith('/run/stage-') for name in app.channel.files))

    def test_missing_or_malformed_archive_checksum_stops_collection(self):
        app = self.app(apply=True)
        app.channel.files['/run/sensors/rom.tar'] = b'fixture'
        run = app.channel.run
        for archive in ('persist.tar', 'rom.tar'):
            for output in ('', '   ', 'e' * 63, 'A' * 64, 'z' * 64, '0' * 65):
                def response(command, **kwargs):
                    if command == 'sha256sum /run/sensors/' + archive:
                        return output
                    return run(command, **kwargs)

                with self.subTest(archive=archive, output=output), patch.object(app.channel, 'run', side_effect=response), \
                        contextlib.redirect_stdout(self.log), patch.object(sensors, 'build') as build:
                    self.assertIsNone(app.sensor_pack())
                    build.assert_not_called()
                    self.assertEqual(list((app.work / 'sensors').iterdir()), [])
        self.assertIn('WARNING No sensor pack was built', self.log.getvalue())

    def test_update_adds_a_missing_sensor_pack(self):
        for fail in (False, True):
            with self.subTest(fail=fail):
                self.log = io.StringIO()
                app = self.app(action='update', apply=True, layout='linux-macos')
                app.args.work = app.work = self.root / f'update-pack-{fail}'
                del app.channel.files['/run/esp/' + sensors.PACK]
                app.channel.sensors_fail = fail
                self.run_app(app)
                self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())
                if fail:
                    self.assertNotIn('/run/esp/' + sensors.PACK, app.channel.files)
                    self.assertIn('No sensor pack was built', self.log.getvalue())
                else:
                    self.assertEqual(app.channel.files['/run/esp/' + sensors.PACK],
                                     (app.work / 'sensors/piano-sensors.pack').read_bytes())
                self.assertEqual(app.fb.commands[-1], ('reboot',))

    def test_update_repairs_only_the_sensor_pack_when_boot_is_current(self):
        archive = io.BytesIO()
        with tarfile.open(fileobj=archive, mode='w') as tar:
            for path in ('odm/etc/sensors/config/json.lst', 'odm/etc/sensors/config/test.json',
                         'vendor/etc/sensors/sns_reg_config', 'vendor/etc/sensors/config/test.json'):
                info = tarfile.TarInfo(path)
                info.size = 1
                tar.addfile(info, io.BytesIO(b'x'))
        for case in ('missing', 'corrupt', 'payload', 'good', 'no-capture'):
            with self.subTest(case=case):
                app = self.app(action='update', apply=True)
                app.work = app.args.work = self.root / case
                app.args.allow_unpinned_rom_sensors = True
                remote = app.channel.files
                pack = '/run/esp/' + sensors.PACK
                for name, role in (('DARWIN/BOOT.BIN', 'payload'), ('DARWIN/VERSION', 'version'),
                                   ('UniXNU/UniXNU.efi', 'uni_xnu_efi')):
                    remote['/run/esp/EFI/' + name] = app.file(role).read_bytes()
                remote['/run/sensors/rom.tar'] = archive.getvalue()
                if case == 'missing':
                    del remote[pack]
                elif case == 'payload':
                    remote[pack + '.sha256'] = (sha(VALID_PACK) + '\n').encode()
                    remote[pack] = VALID_PACK.replace(b'calibration', b'calibrati0n')
                elif case != 'good':
                    remote[pack] = b'bad header' + VALID_PACK[10:]
                app.channel.sensors_fail = case == 'no-capture'
                self.run_app(app)
                calls = app.channel.commands
                self.assertFalse(any(c.startswith(('STREAM ', 'UPLOAD ')) and 'piano-sensors.pack' not in c
                                     for c in calls))
                self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', remote)
                if case == 'good':
                    self.assertNotIn('installer-device sensors', calls)
                    self.assertEqual(remote[pack], VALID_PACK)
                elif case == 'no-capture':
                    self.assertTrue(remote[pack].startswith(b'bad header'))
                else:
                    self.assertIn('DOWNLOAD /run/sensors/rom.tar', calls)
                    self.assertIn('DOWNLOAD /run/sensors/persist.tar', calls)
                    self.assertIn(b'/odm/etc/sensors/config/json.lst', remote[pack])
                    self.assertEqual(sensors.validate(remote[pack]), remote[pack + '.sha256'].decode().strip())
                    self.assertFalse(list((app.work / 'sensors').glob('*.tar')))

    def test_interrupted_sensor_pair_preserves_previous_and_rejects_torn_first_write(self):
        pack = '/run/esp/' + sensors.PACK
        sidecar = pack + '.sha256'
        for case in ('bad-sidecar-copy', 'bad-pack-copy', 'replace', 'first', 'retry'):
            with self.subTest(case=case):
                app = self.app(action='update', apply=True)
                app.work = app.args.work = self.root / case
                channel = app.channel
                remote = channel.files
                if case == 'first':
                    del remote[pack]
                else:
                    remote[sidecar] = b'0' * 64 + b'\n'
                if case == 'retry':
                    remote[pack + '.PREV'] = VALID_PACK
                    remote[pack] = VALID_PACK.replace(b'calibration', b'calibrati0n')
                run = channel.run

                def interrupt(command, **kwargs):
                    if ((case == 'bad-sidecar-copy' and command == 'sha256sum ' + sidecar + '.NEW')
                            or (case == 'bad-pack-copy' and command == 'sha256sum ' + pack + '.NEW')):
                        return '0' * 64 + '  temporary'
                    result = run(command, **kwargs)
                    if case == 'replace' and command == f'mv {sidecar}.NEW {sidecar} && sync':
                        self.assertEqual(remote[sidecar], (sha(remote[pack + '.NEW']) + '\n').encode())
                        self.assertEqual(remote[pack], VALID_PACK)
                        raise RuntimeError('interrupted between renames')
                    if command == f'mv {pack}.NEW {pack} && sync':
                        self.assertIn('sha256sum ' + sidecar, channel.commands)
                        self.assertEqual(remote[sidecar], (sha(remote[pack]) + '\n').encode())
                        remote[pack] = remote[pack][:-1] + bytes([remote[pack][-1] ^ 1])
                        sensors.validate(remote[pack])
                        raise RuntimeError('interrupted with a flipped payload byte')
                    return result

                with patch.object(channel, 'run', side_effect=interrupt):
                    if case.startswith('bad-'):
                        with self.assertRaisesRegex(ValueError, 'temporary file'):
                            self.run_app(app)
                        self.assertEqual(remote[pack], VALID_PACK)
                        self.assertEqual(remote[sidecar], b'0' * 64 + b'\n')
                    else:
                        with self.assertRaisesRegex(RuntimeError, 'interrupted'):
                            self.run_app(app)
                        if case != 'first':
                            self.assertEqual(remote[pack + '.PREV'], VALID_PACK)
                self.assertTrue(channel.read_only)
                self.assertFalse(any(path.startswith('/run/stage-') for path in remote))
                retry = self.app(action='update', apply=True)
                retry.work = retry.args.work = self.root / (case + '-retry')
                retry.channel.files = remote
                self.run_app(retry)
                self.assertIn('installer-device sensors', retry.channel.commands)
                self.assertEqual(remote[sidecar], (sensors.validate(remote[pack]) + '\n').encode())
                self.assertNotIn(pack + '.PREV', remote)
                self.assertNotIn(sidecar + '.NEW', remote)

    def test_missing_sidecar_with_pending_generation_is_not_legacy(self):
        app = self.app(action='update', apply=True)
        esp = app._esp('/dev/esp')
        pack = '/run/esp/' + sensors.PACK
        remote = app.channel.files
        remote[pack] = VALID_PACK[:-1] + bytes([VALID_PACK[-1] ^ 1])
        sensors.validate(remote[pack])
        with contextlib.redirect_stdout(self.log), esp.mount_ro():
            for marker in ('.sha256.NEW', '.PREV'):
                remote[pack + marker] = b'pending'
                self.assertFalse(app.installed_sensor_pack(esp, self.root))
                del remote[pack + marker]

    def test_each_installation_generates_its_identity(self):
        kept = []
        for layout in ('macos', 'linux-macos', 'android-linux-macos'):
            app = self.app(apply=True, layout=layout, table=stock_table() if layout == 'macos' else None)
            app.args.work = app.work = self.root / f'identity-{len(kept)}'
            self.run_app(app)
            data = (app.work / 'identity/IDENTITY.BIN').read_bytes()
            self.assertEqual(app.channel.files['/run/esp/' + identity.FILE], data)
            ecid, mac, serial, mlb = identity.unpack(data)
            self.assertEqual(mac[0] & 3, 2)
            self.assertEqual(len(serial), identity.SERIAL_LEN)
            self.assertEqual(len(mlb), identity.MLB_LEN)
            kept.append((ecid, mac, serial, mlb))
        self.assertEqual(len(set(e for e, _, _, _ in kept)), 3)
        self.assertEqual(len(set(m for _, m, _, _ in kept)), 3)
        self.assertEqual(len(set(s for _, _, s, _ in kept)), 3)
        self.assertEqual(len(set(b for _, _, _, b in kept)), 3)

    def test_install_reuses_valid_work_identity(self):
        app = self.app(apply=True, table=stock_table())
        path = app.work / 'identity/IDENTITY.BIN'
        path.parent.mkdir(parents=True)
        data = identity.generate()
        path.write_bytes(data)
        self.run_app(app)
        self.assertEqual(path.read_bytes(), data)
        self.assertEqual(app.channel.files['/run/esp/' + identity.FILE], data)

    def test_install_rejects_invalid_work_identity(self):
        data = identity.generate()
        for case, record, error in (
            ('checksum', data[:-1] + bytes([data[-1] ^ 1]), 'Identity file checksum differs'),
            ('truncated', data[:-1], 'Not a version 2 identity file'),
            ('magic', b'BAD!' + data[4:], 'Not a version 2 identity file'),
        ):
            with self.subTest(case=case):
                app = self.app(apply=True, table=stock_table())
                app.args.work = app.work = self.root / case
                path = app.work / 'identity/IDENTITY.BIN'
                path.parent.mkdir(parents=True)
                path.write_bytes(record)
                with self.assertRaisesRegex(ValueError, error):
                    self.run_app(app)
                self.assertFalse(self.writes(app))
                self.assertEqual(path.read_bytes(), record)

    def test_update_leaves_the_identity(self):
        # Every installation writes the identity; update neither reads nor rewrites what the ESP holds.
        for case, installed in (('v2', INSTALLED_IDENTITY), ('version-1', VERSION_1_IDENTITY), ('missing', None)):
            with self.subTest(case=case):
                self.log = io.StringIO()
                app = self.app(action='update', apply=True, layout='linux-macos')
                app.args.work = app.work = self.root / f'update-identity-{case}'
                if installed is None:
                    del app.channel.files['/run/esp/' + identity.FILE]
                else:
                    app.channel.files['/run/esp/' + identity.FILE] = installed
                self.run_app(app)
                self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())
                self.assertEqual(app.channel.files.get('/run/esp/' + identity.FILE), installed)
                self.assertFalse(any(identity.FILE in c for c in app.channel.commands))
                self.assertFalse(any('IDENTITY' in c for c in app.channel.commands if c.startswith(('UPLOAD', 'cp '))))
                self.assertNotIn('identity added', self.log.getvalue())
                self.assertNotIn('identity upgraded', self.log.getvalue())
                run, = (app.work / 'update-backup').iterdir()
                self.assertFalse(list(run.glob('IDENTITY*')))
                self.assertFalse((app.work / 'identity').exists())
        # The read-only plan names no identity step.
        self.log = io.StringIO()
        app = self.app(action='update', layout='linux-macos')
        self.run_app(app)
        self.assertNotIn('IDENTITY', self.log.getvalue())
        self.assertFalse(self.writes(app))

    def test_identity_file_layout(self):
        ecid, mac = bytes.fromhex('0102030405060708'), bytes.fromhex('0a0b0c0d0e0f')
        serial, mlb = 'C02ABCDEF1', 'C021234567890ABCD'
        data = identity.pack(ecid, mac, serial, mlb)
        self.assertEqual(len(data), 64)
        self.assertEqual(data[:8], b'DRID\x02\x00\x00\x00')
        self.assertEqual(data[8:22], ecid + mac)
        self.assertEqual(data[22:28], bytes(6))
        self.assertEqual(data[28:38], serial.encode('ascii'))
        self.assertEqual(data[38:55], mlb.encode('ascii'))
        self.assertEqual(data[55:60], bytes(5))
        self.assertEqual(struct.unpack_from('<I', data, 60)[0], zlib.crc32(data[:60]))
        self.assertEqual(identity.unpack(data), (ecid, mac, serial, mlb))
        with self.assertRaisesRegex(ValueError, 'Not a version 2 identity file'):
            identity.unpack(VERSION_1_IDENTITY)
        fresh = identity.generate()
        self.assertEqual(len(fresh), identity.BYTES)
        f_ecid, f_mac, f_serial, f_mlb = identity.unpack(fresh)
        self.assertTrue(any(f_ecid))
        self.assertEqual(f_mac[0] & 3, 2)
        self.assertEqual(len(f_serial), identity.SERIAL_LEN)
        self.assertEqual(len(f_mlb), identity.MLB_LEN)
        # Each installation's identity is its own.
        a_ecid, a_mac, a_serial, a_mlb = identity.unpack(identity.generate())
        self.assertNotEqual(a_ecid, f_ecid)
        self.assertNotEqual(a_mac, f_mac)
        self.assertNotEqual(a_serial, f_serial)
        self.assertNotEqual(a_mlb, f_mlb)

        for bad in (data[:63], data[:20] + b'\xff' + data[21:], b'DRIE' + data[4:]):
            with self.assertRaises(ValueError):
                identity.unpack(bad)
        for bad_ecid, bad_mac, bad_s, bad_m in (
            (bytes(8), bytes.fromhex('020000000001'), serial, mlb),
            (b'\1' * 8, bytes.fromhex('010000000001'), serial, mlb),
            (ecid, mac, 'short', mlb),
            (ecid, mac, 'lowercase1', mlb),
            (ecid, mac, serial, 'BAD-MLB-VALUE1234'),
        ):
            with self.assertRaises(ValueError):
                identity.pack(bad_ecid, bad_mac, bad_s, bad_m)

    def test_installer_pack_native_stages_esp_for_macos_and_linux_layouts(self):
        pack_dir = self.root / 'pack-src'
        (pack_dir / 'esp-files/EFI/UniXNU').mkdir(parents=True)
        (pack_dir / 'esp-files/EFI/UniXNU/UniXNU.efi').write_bytes(b'unixnu-efi-binary')
        (pack_dir / 'esp-files/EFI/UniXNU/Ext4Dxe.efi').write_bytes(b'ext4-dxe-binary')
        stage0 = pack_dir / 'stage0.bin'
        stage0.write_bytes(self.stage0_bytes)
        uefi_esp = pack_dir / 'uefi-esp.img'
        uefi_esp.write_bytes(self.uefi_esp_bytes)
        installer_img = pack_dir / 'installer.img'
        installer_img.write_bytes(self.installer_bytes)

        for layout in ('macos', 'android-linux-macos'):
            out_dir = self.root / f'packed-{layout}'
            out_dir.mkdir()
            esp_dir = out_dir / 'esp-files'
            (esp_dir / 'EFI/UniXNU').mkdir(parents=True)
            shutil.copyfile(pack_dir / 'esp-files/EFI/UniXNU/UniXNU.efi', esp_dir / 'EFI/UniXNU/UniXNU.efi')
            if 'linux' in LAYOUT_SYSTEMS[layout]:
                shutil.copyfile(pack_dir / 'esp-files/EFI/UniXNU/Ext4Dxe.efi', esp_dir / 'EFI/UniXNU/Ext4Dxe.efi')
            disk = out_dir / 'disk.img'
            with disk.open('wb') as stream:
                stream.truncate(disk_capacity_mib(layout) * 1024 ** 2)
                stream.seek(5 * 4096)
                stream.write(b'apfs')
            # BOOT.BIN with no kernel or device tree, and the empty seed of this disk as its RAM disk.
            seed = struct.pack('<8sIIQQ', b'DBRDISK1', 1, 4096, disk.stat().st_size, 0)
            payload = out_dir / 'BOOT.BIN'
            payload.write_bytes(struct.pack('<4I1024s', 0, 0, len(seed), 0, b'') + seed)
            subprocess.run([
                sys.executable, str(REPO / 'tools/installer-pack'),
                '--native', '--inputs', str(pack_dir), '--output', str(out_dir),
                '--layout', layout, '--version', '0.4.0-test', '--disk', str(disk),
                '--root-code-sha256', 'c' * 64,
                '--payload', str(payload), '--esp-files', str(esp_dir),
                '--stage0', str(stage0), '--uefi-esp', str(uefi_esp),
                '--installer-image', str(installer_img),
            ], check=True, capture_output=True, text=True)
            manifest = json.loads((out_dir / 'install.json').read_text())
            self.assertEqual(manifest['format'], 2)
            self.assertEqual(manifest['layout'], layout)
            self.assertEqual('ext4_dxe' in manifest['files'], 'linux' in LAYOUT_SYSTEMS[layout])
            self.assertEqual((manifest['disk_bytes'], manifest['store_bytes']), (disk.stat().st_size, macos_bytes(layout)))
            self.assertEqual(logical_size(out_dir / 'disk.sparse'), macos_bytes(layout))
            # The store: a cleared header block, the bitmap and the one page that holds data; the header in an image of its own,
            # flashed after it, spanning the partition as well.
            store = (out_dir / 'disk.sparse').read_bytes()
            self.assertEqual(store[40:40 + 4096], bytes(4096))
            self.assertEqual(manifest['files']['disk_header']['name'], 'disk-header.sparse')
            header = (out_dir / 'disk-header.sparse').read_bytes()
            self.assertEqual(logical_size(out_dir / 'disk-header.sparse'), macos_bytes(layout))
            self.assertEqual(header[40:48], b'SHNGDATA')
            flags, _, present = struct.unpack_from('<IIQ', header, 40 + 64 + 8)
            self.assertEqual((flags, present), (5, 1))
            version = json.loads((out_dir / 'VERSION').read_text())
            self.assertEqual(version['disk_bytes'], disk.stat().st_size)
            self.assertEqual(version['root_code_sha256'], 'c' * 64)
            self.assertNotIn('root_inputs_sha256', version)
            self.assertNotIn('project_sha256', version)
            listing = subprocess.check_output(['mdir', '-b', '-i', str(out_dir / 'esp.fat'), '::/EFI/UniXNU'], text=True)
            self.assertIn('UniXNU.efi', listing)
            self.assertIn('unixnu.toml', listing)
            self.assertEqual('Ext4Dxe.efi' in listing, 'linux' in LAYOUT_SYSTEMS[layout])
            # A disk built for another allocation, or a BOOT.BIN built for another disk, is not packed.
            command = [sys.executable, str(REPO / 'tools/installer-pack'), '--native', '--inputs', str(pack_dir),
                       '--layout', layout, '--version', '0.4.0-test', '--root-code-sha256', 'c' * 64,
                       '--esp-files', str(esp_dir), '--stage0', str(stage0),
                       '--uefi-esp', str(uefi_esp), '--installer-image', str(installer_img)]
            other = out_dir / 'other.img'
            with other.open('wb') as stream:
                stream.truncate(disk.stat().st_size + 1024 ** 2)
            refused = subprocess.run([*command, '--output', str(self.root / f'other-{layout}'), '--disk', str(other),
                                      '--payload', str(payload)], capture_output=True, text=True)
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn(f'its system disk must be {disk_capacity_mib(layout)} MiB', refused.stderr)
            seed = struct.pack('<8sIIQQ', b'DBRDISK1', 1, 4096, other.stat().st_size, 0)
            other_payload = out_dir / 'other.bin'
            other_payload.write_bytes(struct.pack('<4I1024s', 0, 0, len(seed), 0, b'') + seed)
            refused = subprocess.run([*command, '--output', str(self.root / f'other-{layout}'), '--disk', str(disk),
                                      '--payload', str(other_payload)], capture_output=True, text=True)
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn('BOOT.BIN does not carry the empty seed of this system disk', refused.stderr)
            self.assertFalse((self.root / f'other-{layout}').exists())

    def test_execute_switch(self):
        base = ['--serial', SERIAL, '--bundle', str(self.bundle), '--work', str(self.root / 'cli')]
        for argv in (['install', *base, '--erase-android'], ['install', *base, '--keep-android-linux', '--execute'],
                     [*base, '--layout', 'android-macos', '--erase-android']):
            with patch.object(main, 'Installer') as installer, self.assertRaises(SystemExit), \
                    contextlib.redirect_stderr(io.StringIO()) as err:
                main.cli(argv)
            installer.assert_not_called()
            self.assertIn('System disk transfer is preview-only', err.getvalue())
        for argv in (['update', *base, '--execute'], ['resume', *base, '--execute']):
            with patch.object(main, 'Installer') as installer:
                main.cli(argv)
            self.assertTrue(installer.call_args[0][0].execute)
            self.assertFalse(installer.call_args[0][0].erase_android)
        for argv in (['install', *base, '--execute'], ['inspect', *base, '--execute'],
                     ['install', *base, '--keep-android-linux', '--erase-android'],
                     ['update', *base, '--keep-android-linux', '--execute'], ['update', *base, '--erase-android']):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                main.cli(argv)

    def test_next_boot_install_resume_preview_and_validation(self):
        def record_timeline(app):
            events = []
            orig_run = app.channel.run
            orig_reboot = app.channel.reboot_bootloader
            orig_fb = app.fb.run

            def wrap_run(command, **kw):
                events.append(('serial', command))
                return orig_run(command, **kw)

            def wrap_reboot():
                events.append(('serial', 'reboot-bootloader'))
                return orig_reboot()

            def wrap_fb(*args):
                events.append(('fb', tuple(map(str, args))))
                return orig_fb(*args)

            app.channel.run = wrap_run
            app.channel.reboot_bootloader = wrap_reboot
            app.fb.run = wrap_fb
            return events

        for layout, target, expected_pair in (
            ('android-linux-macos', 'linux', bytearray(b'\x03\xfc')),
            ('android-macos', 'android', bytearray(b'\x01\xfe')),
        ):
            with self.subTest(layout=layout, target=target):
                self.log = io.StringIO()
                app = self.app(apply=True, layout=layout, next_boot=target)
                app.args.work = app.work = self.root / f'next-boot-{layout}-{target}'
                events = record_timeline(app)
                self.run_app(app)
                flash_boot_idx = max(
                    i for i, e in enumerate(events) if e[0] == 'fb' and 'flash' in e[1] and 'boot_a' in e[1]
                )
                readback_idx = max(
                    i for i, e in enumerate(events) if e == ('serial', 'sha256sum /dev/disk/by-partlabel/boot_a')
                )
                mark_idx = events.index(('serial', f'mark-boot /dev/sda{app.channel.table.part("macos_esp").number}'))
                set_idx = events.index(('serial', f'installer-device set-next-boot {target}'))
                reboot_bl_idx = max(i for i, e in enumerate(events) if e == ('serial', 'reboot-bootloader'))
                reboot_idx = max(i for i, e in enumerate(events) if e == ('fb', ('reboot',)))
                self.assertLess(flash_boot_idx, readback_idx)
                self.assertLess(readback_idx, mark_idx)
                self.assertLess(mark_idx, set_idx)
                self.assertLess(set_idx, reboot_bl_idx)
                self.assertLess(reboot_bl_idx, reboot_idx)
                self.assertEqual(app.channel.sdam[:2], expected_pair)
                self.assertEqual(app.channel.sdam[2:], bytearray(6))
                esp_toml = app.channel.files['/run/esp/EFI/UniXNU/unixnu.toml'].decode('utf-8')
                self.assertIn('default = "macos"', esp_toml)

        # Without --next-boot, no set-next-boot command is sent and request bytes stay zero.
        no_next = self.app(apply=True, layout='android-linux-macos')
        no_next.args.work = no_next.work = self.root / 'no-next-boot'
        self.run_app(no_next)
        self.assertFalse(any('set-next-boot' in c for c in no_next.channel.commands))
        self.assertEqual(no_next.channel.sdam[:2], bytearray(2))

        # Resume flows: preview and apply with --next-boot linux when layout defaults to 'macos' on CLI.
        class StopBeforeFlash(Exception):
            pass

        partial = self.app(apply=True, layout='android-linux-macos')
        partial.args.work = partial.work = self.root / 'resume-next-boot'
        partial.flash_verified_boot = lambda boot_target: (_ for _ in ()).throw(StopBeforeFlash())
        with self.assertRaises(StopBeforeFlash):
            self.run_app(partial)

        self.log = io.StringIO()
        prev_resume = self.app(
            action='resume', apply=False, layout='macos',
            table=partial.channel.table, bundle=partial.bundle, next_boot='linux',
        )
        prev_resume.args.work = prev_resume.work = partial.work
        self.run_app(prev_resume)
        self.assertIn('PLAN installer-device set-next-boot linux', self.log.getvalue())
        self.assertFalse(self.writes(prev_resume))

        resumed = self.app(
            action='resume', apply=True, layout='macos',
            table=partial.channel.table, bundle=partial.bundle, next_boot='linux',
        )
        resumed.args.work = resumed.work = partial.work
        resumed.channel.live = dict(partial.channel.live)
        resumed.channel.files = dict(partial.channel.files)
        resumed_events = record_timeline(resumed)
        self.run_app(resumed)
        readback_idx = max(
            i for i, e in enumerate(resumed_events) if e == ('serial', 'sha256sum /dev/disk/by-partlabel/boot_a')
        )
        set_idx = resumed_events.index(('serial', 'installer-device set-next-boot linux'))
        reboot_idx = max(i for i, e in enumerate(resumed_events) if e == ('fb', ('reboot',)))
        self.assertLess(readback_idx, set_idx)
        self.assertLess(set_idx, reboot_idx)
        self.assertEqual(resumed.channel.sdam[:2], bytearray(b'\x03\xfc'))

        # Resume rejects --next-boot for a system not present in the saved layout without writing.
        macos_done = self.app(apply=True, layout='macos', table=stock_table())
        macos_done.args.work = macos_done.work = self.root / 'macos-done'
        self.run_app(macos_done)
        bad_resume = self.app(
            action='resume', apply=True, layout='macos',
            table=macos_done.channel.table, bundle=macos_done.bundle, next_boot='linux',
        )
        bad_resume.args.work = bad_resume.work = macos_done.work
        with self.assertRaisesRegex(ValueError, 'not in layout macos'):
            self.run_app(bad_resume)
        self.assertFalse(self.writes(bad_resume))

        # Read-only install preview prints set-next-boot only when --next-boot is given.
        self.log = io.StringIO()
        prev_with = self.app(apply=False, layout='linux-macos', next_boot='linux')
        self.run_app(prev_with)
        self.assertIn('PLAN installer-device set-next-boot linux', self.log.getvalue())
        self.assertFalse(self.writes(prev_with))
        self.assertFalse(any('set-next-boot' in c for c in prev_with.channel.commands))

        self.log = io.StringIO()
        prev_without = self.app(apply=False, layout='linux-macos')
        self.run_app(prev_without)
        self.assertNotIn('set-next-boot', self.log.getvalue())

        # Layout rejection in Installer.install() before any writes.
        for layout, bad_target in (
            ('macos', 'linux'),
            ('macos', 'android'),
            ('linux-macos', 'android'),
            ('android-macos', 'linux'),
        ):
            with self.subTest(reject_layout=layout, bad_target=bad_target):
                bad_app = self.app(apply=True, layout=layout, next_boot=bad_target)
                bad_app.args.work = bad_app.work = self.root / f'bad-{layout}-{bad_target}'
                with self.assertRaisesRegex(ValueError, f'not in layout {layout}'):
                    self.run_app(bad_app)
                self.assertFalse(self.writes(bad_app))

        # CLI validation: reject invalid layout/action/target combinations, accept valid install/resume.
        base = ['--serial', SERIAL, '--bundle', str(self.bundle), '--work', str(self.root / 'cli-nb')]
        for argv in (
            ['install', *base, '--layout', 'macos', '--next-boot', 'linux'],
            ['install', *base, '--layout', 'macos', '--next-boot', 'android'],
            ['install', *base, '--layout', 'linux-macos', '--next-boot', 'android'],
            ['install', *base, '--layout', 'android-macos', '--next-boot', 'linux'],
            ['update', *base, '--next-boot', 'macos'],
            ['inspect', *base, '--next-boot', 'macos'],
            ['restore-android', '--serial', SERIAL, '--installer-image', str(self.bundle / 'installer'),
             '--backup', str(self.root / 'cli-bk'), '--next-boot', 'macos'],
            ['install', *base, '--layout', 'android-linux-macos', '--next-boot', 'menu'],
        ):
            with self.subTest(bad_cli=argv):
                with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                    main.cli(argv)

        for argv in (
            ['install', *base, '--layout', 'android-linux-macos', '--next-boot', 'linux'],
            ['resume', *base, '--next-boot', 'linux'],
        ):
            with self.subTest(good_cli=argv):
                with patch.object(main, 'Installer') as installer:
                    main.cli(argv)
                self.assertEqual(installer.call_args[0][0].next_boot, 'linux')

    def test_update_replaces_another_system_and_keeps_the_same(self):
        # The same system: the macos partition is not written. Another one (its System volume, or the programs VERSION records,
        # or none recorded, or --reinstall-system): streams the system images over the RAM installer (never via fastboot flash),
        # drops page caches before verifying readback, then updates the ESP and removes BOOT.PREV.BIN.
        cases = [('same', None), ('volume', None), ('code', dict(root_code_sha256='d' * 64)), ('absent', {}),
                 ('reinstall', None)]
        for i, (case, version) in enumerate(cases):
            for apply in (False, True):
                with self.subTest(case=case, apply=apply):
                    FakeSystem.changed = case == 'volume'
                    app = self.app(action='update', apply=apply)
                    app.args.work = app.work = self.root / f'update-system-{i}-{apply}'
                    app.args.reinstall_system = case == 'reinstall'
                    if version is not None:
                        app.channel.version = dict(version, version='test-old', disk_bytes=self.manifest['disk_bytes'])
                    app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'older payload'
                    self.run_app(app)
                    streamed = [c.split()[2] for c in app.channel.commands if c.startswith('STREAM ')]
                    self.assertFalse([c for c in app.fb.commands if 'flash' in c and MACOS_NAME in c])
                    if case == 'same' or not apply:
                        self.assertFalse(streamed)
                        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'],
                                         b'old payload' if apply else b'older payload')
                        continue
                    self.assertIn('System: OLD-SYSTEM -> SYSTEM' if case == 'volume' else 'System: SYSTEM -> SYSTEM',
                                  self.log.getvalue())
                    self.assertEqual(streamed, ['pages.sparse', 'bitmap.sparse', 'commit.sparse', 'copy.sparse'])
                    cmds = app.channel.commands
                    bitmap_idx = next(j for j, c in enumerate(cmds) if c.startswith('STREAM ') and 'bitmap.sparse' in c)
                    drop_idx = next(j for j, c in enumerate(cmds) if j > bitmap_idx and 'drop_caches' in c)
                    check_idx = next(j for j, c in enumerate(cmds) if j > drop_idx and 'done < /run/blocks | sha256sum' in c)
                    commit_idx = next(j for j, c in enumerate(cmds) if c.startswith('STREAM ') and 'commit.sparse' in c)
                    copy_idx = next(j for j, c in enumerate(cmds) if c.startswith('STREAM ') and 'copy.sparse' in c)
                    post_drop_idx = next(j for j, c in enumerate(cmds) if j > copy_idx and 'drop_caches' in c)
                    post_check_idx = next(j for j, c in enumerate(cmds) if j > post_drop_idx and 'done < /run/blocks | sha256sum' in c)
                    self.assertLess(bitmap_idx, drop_idx)
                    self.assertLess(drop_idx, check_idx)
                    self.assertLess(check_idx, commit_idx)
                    self.assertLess(copy_idx, post_drop_idx)
                    self.assertLess(post_drop_idx, post_check_idx)
                    self.assertIn('blockdev --setro ' + CFG['disk'], cmds[post_check_idx:])
                    self.assertFalse((app.work / 'system-update').exists())
                    self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', app.channel.files)
                    self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())

    def test_update_commits_the_system_only_when_it_reads_back(self):
        FakeSystem.changed = True
        FakeSystem.readback = '0' * 64
        app = self.app(action='update', apply=True)
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'older payload'
        with self.assertRaisesRegex(ValueError, 'does not read back what was written.*not committed'):
            self.run_app(app)
        streamed = [c.split()[2] for c in app.channel.commands if c.startswith('STREAM ')]
        self.assertEqual(streamed, ['pages.sparse', 'bitmap.sparse'])
        self.assertFalse([c for c in app.fb.commands if 'flash' in c])
        self.assertEqual(app.channel.commands[-1], 'blockdev --setro ' + CFG['disk'])
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], b'older payload')

    def test_reinstall_system_removes_stale_boot_prev_even_when_esp_unchanged(self):
        app = self.app(action='update', apply=True)
        app.args.reinstall_system = True
        app.args.work = app.work = self.root / 'reinstall-esp-unchanged'
        # Make every managed ESP file match the bundle so `changed` is empty, while stale BOOT.PREV.BIN exists.
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'] = app.file('payload').read_bytes()
        app.channel.files['/run/esp/EFI/DARWIN/VERSION'] = app.file('version').read_bytes()
        app.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'] = app.file('uni_xnu_efi').read_bytes()
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'stale previous payload'
        self.run_app(app)
        streamed = [c.split()[2] for c in app.channel.commands if c.startswith('STREAM ')]
        self.assertEqual(streamed, ['pages.sparse', 'bitmap.sparse', 'commit.sparse', 'copy.sparse'])
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', app.channel.files)

    def test_update_interrupted_after_system_commit(self):
        # Power loss right after APFS checkpoint commit (copy.sparse), before ESP updates.
        FakeSystem.changed = True
        first = self.app(action='update', apply=True)
        first.args.work = first.work = self.root / 'txn-after-commit-1'
        first.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'old-system prev payload'
        orig_stream = first.channel.stream_sparse

        def cut_after_commit(device, sparse_path, partition_bytes, **kwargs):
            orig_stream(device, sparse_path, partition_bytes, **kwargs)
            if Path(sparse_path).name == 'copy.sparse':
                raise ConnectionError('simulated power loss after APFS commit')

        first.channel.stream_sparse = cut_after_commit
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' in first.channel.files)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        # Power died between copy.sparse and updating the txn marker; PREPARED with replace=True
        # must still drive full ESP completion and old-bundle cleanup on retry.
        self.assertEqual(txn['state'], 'PREPARED')
        self.assertTrue(txn['replace'])
        self.assertEqual((txn['pre_xid'], txn['target_xid']), (7, 8))
        self.assertEqual(first.channel.apfs_xid, 8)

        # Retry after reboot: APFS already holds the new system (changed = False, xid = 8).
        FakeSystem.changed = False
        retry = self.app(action='update', apply=True)
        retry.args.work = retry.work = self.root / 'txn-after-commit-2'
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.version = dict(first.channel.version)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        txn_states = []
        orig_write_txn = retry._write_update_txn

        def record_txn(state, *args, **kwargs):
            txn_states.append(state)
            return orig_write_txn(state, *args, **kwargs)

        retry._write_update_txn = record_txn
        stream_calls = []
        orig_retry_stream = retry.channel.stream_sparse

        def record_stream(*args, **kwargs):
            stream_calls.append(args)
            return orig_retry_stream(*args, **kwargs)

        retry.channel.stream_sparse = record_stream
        self.run_app(retry)
        self.assertEqual(stream_calls, [])
        self.assertEqual([c for c in retry.channel.commands if c.startswith('STREAM ')], [])
        self.assertEqual(txn_states, ['SYSTEM_COMMITTED', 'ESP_COMMITTED'])
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], retry.file('payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], retry.file('version').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], retry.file('uni_xnu_efi').read_bytes())
        self.assertFalse([p for p in retry.channel.files if p.startswith('/run/') and p.endswith('.NEW')])
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.BIN' not in retry.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.ID' not in retry.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in retry.channel.files)

    def test_update_prepared_resume_with_system_differs_replaces_and_cleans_staged(self):
        # Power loss BEFORE copy.sparse commits: UPDATE.TXN is PREPARED (replace=True) and
        # system.differs() is still True, so resume MUST still replace APFS volumes.
        FakeSystem.changed = True
        first = self.app(action='update', apply=True)
        first.args.work = first.work = self.root / 'txn-before-commit-1'
        first.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'old-system prev payload'
        orig_stream = first.channel.stream_sparse

        def cut_before_commit(device, sparse_path, partition_bytes, **kwargs):
            if Path(sparse_path).name == 'commit.sparse':
                raise ConnectionError('simulated power loss before APFS commit')
            orig_stream(device, sparse_path, partition_bytes, **kwargs)

        first.channel.stream_sparse = cut_before_commit
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual(txn['state'], 'PREPARED')
        self.assertTrue(txn['replace'])
        self.assertEqual((txn['pre_xid'], txn['target_xid']), (7, 8))
        self.assertEqual(first.channel.apfs_xid, 7)

        retry = self.app(action='update', apply=True)
        retry.args.work = retry.work = self.root / 'txn-before-commit-2'
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.version = dict(first.channel.version)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        self.run_app(retry)
        streamed = [c.split()[2] for c in retry.channel.commands if c.startswith('STREAM ')]
        self.assertEqual(streamed, ['pages.sparse', 'bitmap.sparse', 'commit.sparse', 'copy.sparse'])
        self.assertFalse([p for p in retry.channel.files if p.startswith('/run/') and p.endswith('.NEW')])
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_cleans_staged_files_on_esp_error_without_masking(self):
        FakeSystem.changed = False
        app = self.app(action='update', apply=True)
        app.args.work = app.work = self.root / 'staged-cleanup-err'
        orig_run = app.channel.run

        failed = False

        def fail_on_mv(command, **kwargs):
            nonlocal failed
            if 'mv /run/esp/EFI/DARWIN/VERSION.NEW /run/esp/EFI/DARWIN/VERSION' in command:
                failed = True
                raise RuntimeError('injected ESP write error')
            if failed and command.startswith('rm -f /run/'):
                orig_run(command, **kwargs)
                raise RuntimeError('cleanup failure must not mask original error')
            return orig_run(command, **kwargs)

        app.channel.run = fail_on_mv
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), self.assertRaisesRegex(RuntimeError, 'injected ESP write error'):
            self.run_app(app)
        self.assertIn('warning: failed to clean up staged files', stderr.getvalue())
        self.assertIn('cleanup failure must not mask original error', stderr.getvalue())
        self.assertFalse([p for p in app.channel.files if p.startswith('/run/') and p.endswith('.NEW')])

    def test_update_interrupted_after_version_write(self):
        # Power loss after writing BOOT.BIN and VERSION, before UniXNU.efi and BOOT.PREV.BIN cleanup.
        FakeSystem.changed = True
        first = self.app(action='update', apply=True)
        first.args.work = first.work = self.root / 'txn-after-version-1'
        first.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'old-system prev payload'
        orig_run = first.channel.run

        def cut_after_version(command, **kwargs):
            res = orig_run(command, **kwargs)
            if 'mv /run/esp/EFI/DARWIN/VERSION.NEW /run/esp/EFI/DARWIN/VERSION' in command:
                raise ConnectionError('simulated power loss after VERSION write')
            return res

        first.channel.run = cut_after_version
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.BIN' in first.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' in first.channel.files)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual(txn['state'], 'SYSTEM_COMMITTED')
        self.assertTrue(txn['replace'])
        self.assertEqual((txn['pre_xid'], txn['target_xid']), (7, 8))
        self.assertEqual(first.channel.apfs_xid, 8)

        # Retry: VERSION now matches manifest and APFS matches new system (naive replace == False).
        FakeSystem.changed = False
        retry = self.app(action='update', apply=True)
        retry.args.work = retry.work = self.root / 'txn-after-version-2'
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        retry.channel.version = dict(
            version=retry.manifest['version'],
            root_code_sha256=retry.manifest['root_code_sha256'],
            disk_bytes=retry.manifest['disk_bytes'],
        )
        self.run_app(retry)
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], retry.file('payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], retry.file('version').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], retry.file('uni_xnu_efi').read_bytes())
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.BIN' not in retry.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.ID' not in retry.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in retry.channel.files)

    def _same_uuid_cross_code_update(self, name):
        FakeSystem.changed = False
        app = self.app(action='update', apply=True)
        app.args.work = app.work = self.root / name
        app.channel.version = dict(
            version='test-old',
            disk_bytes=app.manifest['disk_bytes'],
            root_code_sha256='0' * 64,
        )
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'old-system prev payload'
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'] = (b'0' * 64 + b'\n')
        return app

    def test_update_same_uuid_interrupted_at_write_system_entry_retries_apfs(self):
        # Same System/Preboot UUIDs, different root_code_sha256: power loss at write_system() entry (0 writes).
        first = self._same_uuid_cross_code_update('same-uuid-entry-1')

        def cut_at_entry(_write):
            raise ConnectionError('simulated power loss at write_system entry')

        first.write_system = cut_at_entry
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual(txn['state'], 'PREPARED')
        self.assertTrue(txn['replace'])
        self.assertEqual((txn['pre_xid'], txn['target_xid']), (7, 8))
        self.assertEqual(first.channel.apfs_xid, 7)

        retry = self._same_uuid_cross_code_update('same-uuid-entry-2')
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        self.run_app(retry)
        streamed = [c.split()[2] for c in retry.channel.commands if c.startswith('STREAM ')]
        self.assertEqual(streamed, ['pages.sparse', 'bitmap.sparse', 'commit.sparse', 'copy.sparse'])
        self.assertEqual(retry.channel.apfs_xid, 8)
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], retry.file('payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], retry.file('version').read_bytes())
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.ID', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_same_uuid_interrupted_after_pages_before_commit_retries_apfs(self):
        # Same System/Preboot UUIDs, different root_code_sha256: power loss after pages/bitmap written, before commit.
        first = self._same_uuid_cross_code_update('same-uuid-pages-1')
        orig_stream = first.channel.stream_sparse

        def cut_before_commit(device, sparse_path, partition_bytes, **kwargs):
            if Path(sparse_path).name == 'commit.sparse':
                raise ConnectionError('simulated power loss after data/bitmap pages')
            orig_stream(device, sparse_path, partition_bytes, **kwargs)

        first.channel.stream_sparse = cut_before_commit
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        self.assertEqual([c.split()[2] for c in first.channel.commands if c.startswith('STREAM ')],
                         ['pages.sparse', 'bitmap.sparse'])
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual((txn['state'], txn['pre_xid'], txn['target_xid']), ('PREPARED', 7, 8))
        self.assertEqual(first.channel.apfs_xid, 7)

        retry = self._same_uuid_cross_code_update('same-uuid-pages-2')
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        self.run_app(retry)
        streamed = [c.split()[2] for c in retry.channel.commands if c.startswith('STREAM ')]
        self.assertEqual(streamed, ['pages.sparse', 'bitmap.sparse', 'commit.sparse', 'copy.sparse'])
        self.assertEqual(retry.channel.apfs_xid, 8)
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], retry.file('payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], retry.file('version').read_bytes())
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.ID', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_same_uuid_interrupted_after_commit_skips_apfs_and_advances(self):
        # Same System/Preboot UUIDs, different root_code_sha256: power loss after checkpoint commit,
        # before SYSTEM_COMMITTED is written to ESP.
        first = self._same_uuid_cross_code_update('same-uuid-after-commit-1')
        orig_stream = first.channel.stream_sparse

        def cut_after_commit(device, sparse_path, partition_bytes, **kwargs):
            orig_stream(device, sparse_path, partition_bytes, **kwargs)
            if Path(sparse_path).name == 'copy.sparse':
                raise ConnectionError('simulated power loss after APFS commit')

        first.channel.stream_sparse = cut_after_commit
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual((txn['state'], txn['pre_xid'], txn['target_xid']), ('PREPARED', 7, 8))
        self.assertEqual(first.channel.apfs_xid, 8)

        retry = self._same_uuid_cross_code_update('same-uuid-after-commit-2')
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        written_txns = []
        orig_write_txn = retry._write_update_txn

        def record_txn(state, *args, **kwargs):
            written_txns.append((state, kwargs.get('pre_xid'), kwargs.get('target_xid'),
                                 kwargs.get('target_checkpoint_block'), kwargs.get('target_checkpoint_sha256')))
            return orig_write_txn(state, *args, **kwargs)

        retry._write_update_txn = record_txn
        self.run_app(retry)
        self.assertEqual([c for c in retry.channel.commands if c.startswith('STREAM ')], [])
        expected_proof = (txn['target_checkpoint_block'], txn['target_checkpoint_sha256'])
        self.assertEqual(written_txns, [
            ('SYSTEM_COMMITTED', 7, 8, *expected_proof),
            ('ESP_COMMITTED', 7, 8, *expected_proof),
        ])
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], retry.file('payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], retry.file('version').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], retry.file('uni_xnu_efi').read_bytes())
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.ID', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_same_uuid_interrupted_after_esp_version_skips_apfs(self):
        # Same System/Preboot UUIDs, different root_code_sha256: power loss after ESP VERSION is written.
        first = self._same_uuid_cross_code_update('same-uuid-after-version-1')
        orig_run = first.channel.run

        def cut_after_version(command, **kwargs):
            res = orig_run(command, **kwargs)
            if 'mv /run/esp/EFI/DARWIN/VERSION.NEW /run/esp/EFI/DARWIN/VERSION' in command:
                raise ConnectionError('simulated power loss after VERSION write')
            return res

        first.channel.run = cut_after_version
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual((txn['state'], txn['pre_xid'], txn['target_xid']), ('SYSTEM_COMMITTED', 7, 8))
        self.assertEqual(first.channel.apfs_xid, 8)

        retry = self._same_uuid_cross_code_update('same-uuid-after-version-2')
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        retry.channel.version = dict(
            version=retry.manifest['version'],
            root_code_sha256=retry.manifest['root_code_sha256'],
            disk_bytes=retry.manifest['disk_bytes'],
        )
        self.run_app(retry)
        self.assertEqual([c for c in retry.channel.commands if c.startswith('STREAM ')], [])
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], retry.file('payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], retry.file('version').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], retry.file('uni_xnu_efi').read_bytes())
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.ID', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_replace_false_prepared_resume_clears_stale_xids(self):
        # Resuming a PREPARED (replace=False) transaction that carried stale pre_xid/target_xid
        # must rewrite PREPARED and ESP_COMMITTED without resurrecting those XIDs.
        FakeSystem.changed = False
        app = self.app(action='update', apply=True)
        app.args.work = app.work = self.root / 'stale-xids-replace-false'
        app.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'] = json.dumps(
            main.make_update_txn('PREPARED', app.manifest, replace_system=False, pre_xid=7, target_xid=8)
        ).encode('utf-8')
        written_txns = []
        orig_write_txn = app._write_update_txn

        def record_txn(state, *args, **kwargs):
            written_txns.append((state, kwargs.get('pre_xid'), kwargs.get('target_xid')))
            return orig_write_txn(state, *args, **kwargs)

        app._write_update_txn = record_txn
        self.run_app(app)
        self.assertEqual([c for c in app.channel.commands if c.startswith('STREAM ')], [])
        self.assertEqual(written_txns, [('PREPARED', None, None), ('ESP_COMMITTED', None, None)])
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', app.channel.files)

    def test_update_same_uuid_imposter_xid_fails_closed(self):
        # Same UUID, different root_code_sha256: crash at write_system() entry (XID 7, target 8),
        # then an external APFS transaction bumps live XID to 8 with a different checkpoint hash.
        first = self._same_uuid_cross_code_update('imposter-xid-1')

        def cut_at_entry(_write):
            raise ConnectionError('simulated power loss at write_system entry')

        first.write_system = cut_at_entry
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual((txn['state'], txn['pre_xid'], txn['target_xid']), ('PREPARED', 7, 8))
        self.assertEqual(txn['target_checkpoint_block'], 108)
        self.assertEqual(txn['target_checkpoint_sha256'], sha(b'apfs-checkpoint-xid-8'))
        version_before = first.channel.files['/run/esp/EFI/DARWIN/VERSION']

        retry = self._same_uuid_cross_code_update('imposter-xid-2')
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.apfs_xid = 8
        retry.channel.apfs_checkpoint_block = 108
        retry.channel.apfs_checkpoint_sha256 = sha(b'external-apfs-txn-imposter-8')
        with self.assertRaisesRegex(ValueError, '--reinstall-system'):
            self.run_app(retry)
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], version_before)
        self.assertIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)
        self.assertEqual(json.loads(retry.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])['state'], 'PREPARED')
        self.assertEqual([c for c in retry.channel.commands if c.startswith('STREAM ')], [])

    def test_update_unpersisted_commit_blocks_fails_before_system_committed(self):
        # commit.sparse and copy.sparse report success without persisting the 2 commit blocks.
        # write_system() post-commit readback must catch the mismatch before SYSTEM_COMMITTED.
        FakeSystem.changed = True
        FakeSystem.commit_readback = '0' * 64
        app = self.app(action='update', apply=True)
        app.args.work = app.work = self.root / 'unpersisted-commit-blocks'
        version_before = app.channel.files['/run/esp/EFI/DARWIN/VERSION']
        with self.assertRaisesRegex(ValueError, 'commit blocks .* did not read back'):
            self.run_app(app)
        streamed = [c.split()[2] for c in app.channel.commands if c.startswith('STREAM ')]
        self.assertEqual(streamed, ['pages.sparse', 'bitmap.sparse', 'commit.sparse', 'copy.sparse'])
        self.assertEqual(app.channel.commands[-1], 'blockdev --setro ' + CFG['disk'])
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/VERSION'], version_before)
        txn = json.loads(app.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual(txn['state'], 'PREPARED')
        self.assertEqual((txn['pre_xid'], txn['target_xid']), (7, 8))
        self.assertEqual(txn['target_checkpoint_block'], 108)
        self.assertEqual(txn['target_checkpoint_sha256'], sha(b'apfs-checkpoint-xid-8'))

    def test_update_same_uuid_genuine_post_commit_crash_resumes_without_rewrite(self):
        # Genuine commit persists matching XID, checkpoint block, and SHA-256, then crashes
        # right before SYSTEM_COMMITTED is written. Resume proves the commit cryptographically
        # and finishes ESP updates with zero APFS streams.
        first = self._same_uuid_cross_code_update('genuine-post-commit-1')
        orig_write_txn = first._write_update_txn

        def cut_before_system_committed(state, *args, **kwargs):
            if state == 'SYSTEM_COMMITTED':
                raise ConnectionError('simulated crash before SYSTEM_COMMITTED')
            return orig_write_txn(state, *args, **kwargs)

        first._write_update_txn = cut_before_system_committed
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        self.assertEqual(first.channel.apfs_xid, 8)
        self.assertEqual(first.channel.apfs_checkpoint_block, 108)
        self.assertEqual(first.channel.apfs_checkpoint_sha256, sha(b'apfs-checkpoint-xid-8'))
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual(txn['state'], 'PREPARED')

        retry = self._same_uuid_cross_code_update('genuine-post-commit-2')
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.apfs_xid = first.channel.apfs_xid
        retry.channel.apfs_checkpoint_block = first.channel.apfs_checkpoint_block
        retry.channel.apfs_checkpoint_sha256 = first.channel.apfs_checkpoint_sha256
        self.run_app(retry)
        self.assertEqual([c for c in retry.channel.commands if c.startswith('STREAM ')], [])
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], retry.file('payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], retry.file('version').read_bytes())
        self.assertNotIn('/run/esp/EFI/DARWIN/BOOT.PREV.BIN', retry.channel.files)
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_previous_bundle_without_rotation(self):
        for missing in (False, True):
            with self.subTest(missing=missing):
                self.log = io.StringIO()
                app = self.app(action='update')
                app.work = app.args.work = self.root / f'no-rotation-{missing}'
                files = app.channel.files
                prev = '/run/esp/EFI/DARWIN/BOOT.PREV.BIN'
                identity_path = '/run/esp/' + main.BOOT_PREV_ID
                files[prev] = b'previous'
                if missing:
                    del files['/run/esp/EFI/DARWIN/BOOT.BIN']
                    files[identity_path] = b'stale'
                else:
                    files['/run/esp/EFI/DARWIN/BOOT.BIN'] = app.file('payload').read_bytes()
                    files[identity_path] = app.manifest['root_code_sha256'].encode()
                self.run_app(app)
                self.assertNotIn('BOOT.PREV.BIN.NEW', self.log.getvalue())
                self.assertEqual('PLAN remove EFI/DARWIN/BOOT.PREV' in self.log.getvalue(), missing)
                self.assertFalse(self.writes(app))
                app.apply = True
                self.run_app(app)
                self.assertEqual(prev in files, not missing)
                self.assertEqual(identity_path in files, not missing)

    def test_update_retry_removes_incompatible_previous_bundle(self):
        FakeSystem.changed = False
        app = self.app(action='update', apply=True)
        app.args.work = app.work = self.root / 'cleanup-incompatible-prev'
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'] = app.file('payload').read_bytes()
        app.channel.files['/run/esp/EFI/DARWIN/VERSION'] = app.file('version').read_bytes()
        app.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'] = app.file('uni_xnu_efi').read_bytes()
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'incompatible prev payload'
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'] = (b'0' * 64 + b'\n')
        app.apply = False
        self.run_app(app)
        self.assertIn('PLAN remove EFI/DARWIN/BOOT.PREV.BIN and EFI/DARWIN/BOOT.PREV.ID', self.log.getvalue())
        self.assertNotIn('BOOT.PREV.BIN.NEW', self.log.getvalue())
        self.assertFalse(self.writes(app))
        app.apply = True
        self.run_app(app)
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.BIN' not in app.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.ID' not in app.channel.files)

    def test_update_rollback_clears_txn_and_allows_different_bundle_retry(self):
        # Bundle A triggers a boot_a re-hook whose UEFI trial fails and rolls back.
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle_a, manifest_a = self.make_bundle('android-macos', self.root / 'bundle-a-fail')
        (bundle_a / 'uefi_esp').write_bytes(other_uefi)
        manifest_a['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest_a['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle_a / 'install.json').write_text(json.dumps(manifest_a))

        first = self.app(action='update', apply=True, layout='android-macos', bundle=bundle_a)
        first.args.work = first.work = self.root / 'rollback-bundle-a'
        first.channel.trial_boot_mode = 'xnu_hang'
        live_before = first.channel.live['boot_a']
        with self.assertRaisesRegex(ValueError, 'boot_a was unchanged and backed-up ESP files were restored'):
            self.run_app(first)
        self.assertEqual(first.channel.live['boot_a'], live_before)
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in first.channel.files)

        # Switching to a different fixed bundle B (new version + new root_code_sha256)
        # must succeed without being blocked by a stale UPDATE.TXN.
        bundle_b, manifest_b = self.make_bundle('android-macos', self.root / 'bundle-b-fixed')
        manifest_b['version'] = 'fixed-bundle-b'
        manifest_b['root_code_sha256'] = 'c' * 64
        new_payload = b'fixed-payload-bundle-b'
        (bundle_b / 'payload').write_bytes(new_payload)
        manifest_b['files']['payload']['bytes'] = len(new_payload)
        manifest_b['files']['payload']['sha256'] = sha(new_payload)
        (bundle_b / 'install.json').write_text(json.dumps(manifest_b))

        FakeSystem.changed = True
        try:
            retry = self.app(action='update', apply=True, layout='android-macos', bundle=bundle_b)
            retry.args.work = retry.work = self.root / 'retry-bundle-b'
            retry.channel.files = dict(first.channel.files)
            retry.channel.live = dict(first.channel.live)
            retry.channel.version = dict(first.channel.version)
            self.run_app(retry)
            self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], new_payload)
            self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in retry.channel.files)
            self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.BIN' not in retry.channel.files)
            self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.ID' not in retry.channel.files)
        finally:
            FakeSystem.changed = False

    def test_update_esp_committed_resume_trial_fail_reports_unbacked_esp(self):
        # Earlier interrupted run already wrote the bundle's ESP files and ESP_COMMITTED (replace=False).
        # Resuming hits a failing UEFI trial with empty backed_up: output must NOT claim ESP files
        # were restored and must advise restoring from update-backup/ or retrying with a fixed bundle.
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-esp-committed-unbacked')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        FakeSystem.changed = False
        app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        app.args.work = app.work = self.root / 'esp-committed-unbacked-trial-fail'
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'] = (bundle / 'payload').read_bytes()
        app.channel.files['/run/esp/EFI/DARWIN/VERSION'] = (bundle / 'version').read_bytes()
        app.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'] = (bundle / 'uni_xnu_efi').read_bytes()
        app.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'] = json.dumps(
            main.make_update_txn('ESP_COMMITTED', manifest, replace_system=False)
        ).encode('utf-8')
        app.channel.trial_boot_mode = 'xnu_hang'
        live_before = app.channel.live['boot_a']

        with self.assertRaises(ValueError) as ctx:
            self.run_app(app)
        msg = str(ctx.exception)
        self.assertNotIn('backed-up ESP files were restored', msg)
        self.assertNotIn('and ESP files', msg)
        self.assertIn('earlier interrupted run', msg)
        self.assertIn('NOT restored by this run', msg)
        self.assertIn('update-backup/', msg)
        self.assertIn('update --execute', msg)
        self.assertEqual(app.channel.live['boot_a'], live_before)
        self.assertIn('/run/esp/EFI/DARWIN/UPDATE.TXN', app.channel.files)

    def test_update_cross_run_esp_rollback_recovers_via_prev_copy(self):
        # Run 1 updates BOOT.BIN (rotating old BOOT.BIN -> BOOT.PREV.BIN) then disconnects.
        # Run 2 resumes, updates VERSION and UniXNU.efi, hits UEFI trial failure.
        # Because BOOT.PREV.BIN matches original_esp['EFI/DARWIN/BOOT.BIN'] and Run 2 backed up
        # VERSION + UniXNU.efi, rollback recovers everything, verifies hashes, and clears UPDATE.TXN.
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-xrun-prev')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        FakeSystem.changed = False
        first = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        first.args.work = first.work = self.root / 'xrun-prev-1'
        orig_boot = first.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN']
        orig_ver = first.channel.files['/run/esp/EFI/DARWIN/VERSION']
        orig_efi = first.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi']
        orig_run = first.channel.run

        def cut_after_boot_bin(command, **kwargs):
            res = orig_run(command, **kwargs)
            if 'mv /run/esp/EFI/DARWIN/BOOT.BIN.NEW /run/esp/EFI/DARWIN/BOOT.BIN' in command:
                raise ConnectionError('simulated USB disconnect after BOOT.BIN')
            return res

        first.channel.run = cut_after_boot_bin
        with self.assertRaises(ConnectionError):
            self.run_app(first)
        txn = json.loads(first.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'])
        self.assertEqual(txn['original_esp'], {
            'EFI/DARWIN/BOOT.BIN': sha(orig_boot),
            'EFI/DARWIN/BOOT.PREV.BIN': None,
            'EFI/DARWIN/BOOT.PREV.ID': None,
            'EFI/DARWIN/VERSION': sha(orig_ver),
            'EFI/UniXNU/UniXNU.efi': sha(orig_efi),
            'EFI/UniXNU/UniXNU.prev.efi': None,
        })
        self.assertEqual(first.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], orig_boot)

        retry = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        retry.args.work = retry.work = self.root / 'xrun-prev-2'
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.version = dict(first.channel.version)
        retry.channel.trial_boot_mode = 'xnu_hang'
        with self.assertRaisesRegex(ValueError, 'backed-up ESP files were restored'):
            self.run_app(retry)
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], orig_boot)
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], orig_ver)
        self.assertEqual(retry.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], orig_efi)
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_cross_run_esp_rollback_preserves_txn_when_unrecoverable(self):
        # Run 1 updates BOOT.BIN and VERSION (no .prev copy for VERSION) then disconnects.
        # Run 2 resumes, updates UniXNU.efi, hits UEFI trial failure.
        # Because original VERSION cannot be recovered, rollback MUST NOT leave a mixed ESP
        # (must leave UniXNU.efi untouched), MUST preserve UPDATE.TXN, and MUST report incomplete rollback.
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-xrun-unrec')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        FakeSystem.changed = False
        first = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        first.args.work = first.work = self.root / 'xrun-unrec-1'
        orig_run = first.channel.run

        def cut_after_version(command, **kwargs):
            res = orig_run(command, **kwargs)
            if 'mv /run/esp/EFI/DARWIN/VERSION.NEW /run/esp/EFI/DARWIN/VERSION' in command:
                raise ConnectionError('simulated USB disconnect after VERSION')
            return res

        first.channel.run = cut_after_version
        with self.assertRaises(ConnectionError):
            self.run_app(first)

        retry = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        retry.args.work = retry.work = self.root / 'xrun-unrec-2'
        retry.channel.files = dict(first.channel.files)
        retry.channel.live = dict(first.channel.live)
        retry.channel.version = dict(first.channel.version)
        retry.channel.trial_boot_mode = 'xnu_hang'
        with self.assertRaises(ValueError) as ctx:
            self.run_app(retry)
        msg = str(ctx.exception)
        self.assertIn('incomplete', msg)
        self.assertIn('EFI/DARWIN/VERSION', msg)
        self.assertIn('UPDATE.TXN was preserved', msg)
        self.assertNotIn('backed-up ESP files were restored', msg)
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], (bundle / 'payload').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/DARWIN/VERSION'], (bundle / 'version').read_bytes())
        self.assertEqual(retry.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], (bundle / 'uni_xnu_efi').read_bytes())
        self.assertIn('/run/esp/EFI/DARWIN/UPDATE.TXN', retry.channel.files)

    def test_update_reinstall_system_post_commit_writes_fresh_prepared_txn(self):
        # Resuming SYSTEM_COMMITTED with --reinstall-system must write a fresh PREPARED txn
        # with the new (pre_xid, target_xid) before streaming the new APFS system.
        FakeSystem.changed = False
        app = self.app(action='update', apply=True)
        app.args.reinstall_system = True
        app.args.work = app.work = self.root / 'reinstall-post-commit'
        app.channel.apfs_xid = 10
        app.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'] = json.dumps(
            main.make_update_txn('SYSTEM_COMMITTED', app.manifest, replace_system=True, pre_xid=7, target_xid=8)
        ).encode('utf-8')
        events = []
        orig_write_txn = app._write_update_txn
        orig_write_system = app.write_system

        def record_txn(state, *args, **kwargs):
            events.append((state, kwargs.get('pre_xid'), kwargs.get('target_xid')))
            return orig_write_txn(state, *args, **kwargs)

        def record_system(writer):
            events.append(('WRITE_SYSTEM', None, None))
            return orig_write_system(writer)

        app._write_update_txn = record_txn
        app.write_system = record_system
        self.run_app(app)
        self.assertEqual(events, [
            ('PREPARED', 10, 11),
            ('WRITE_SYSTEM', None, None),
            ('SYSTEM_COMMITTED', 10, 11),
            ('ESP_COMMITTED', 10, 11),
        ])
        self.assertNotIn('/run/esp/EFI/DARWIN/UPDATE.TXN', app.channel.files)

    def test_update_same_system_rotation_keeps_new_compatible_prev_bundle(self):
        # When an old stale BOOT.PREV.ID exists on a same-system update whose payload
        # rotates BOOT.BIN -> BOOT.PREV.BIN with a fresh compatible BOOT.PREV.ID,
        # cleanup must not delete the newly rotated BOOT.PREV.*.
        FakeSystem.changed = False
        app = self.app(action='update', apply=True)
        app.args.work = app.work = self.root / 'rotate-replaces-stale-prev-id'
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'stale prev payload'
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'] = (b'0' * 64 + b'\n')
        app.apply = False
        self.run_app(app)
        self.assertIn('BOOT.PREV.BIN.NEW', self.log.getvalue())
        self.assertIn('PLAN write EFI/DARWIN/BOOT.PREV.ID', self.log.getvalue())
        self.assertNotIn('PLAN remove EFI/DARWIN/BOOT.PREV', self.log.getvalue())
        self.assertFalse(self.writes(app))
        app.apply = True
        self.run_app(app)
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], b'old payload')
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'],
                         (app.manifest['root_code_sha256'].lower() + '\n').encode('ascii'))
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in app.channel.files)

    def test_update_cross_version_resume_after_system_commit_skips_stream(self):
        # Cross-version upgrade (old ESP VERSION root_code_sha256 != target) interrupted
        # right after SYSTEM_COMMITTED. Retry must perform ZERO APFS STREAM writes while
        # still dropping BOOT.PREV.*, updating ESP/VERSION/boot_a, and clearing UPDATE.TXN.
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-xver-resume')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        FakeSystem.changed = False
        app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        app.args.work = app.work = self.root / 'xver-resume'
        old_root_code = '0' * 64
        app.channel.version = dict(
            version='old-version',
            root_code_sha256=old_root_code,
            disk_bytes=manifest['disk_bytes'],
        )
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = b'old-system prev payload'
        app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'] = (old_root_code + '\n').encode('ascii')
        app.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'] = json.dumps(
            main.make_update_txn('SYSTEM_COMMITTED', manifest, replace_system=True, previous_root_code=old_root_code)
        ).encode('utf-8')
        live_before = app.channel.live['boot_a']
        app.apply = False
        self.run_app(app)
        preview = self.log.getvalue()
        self.assertIn('resuming from SYSTEM_COMMITTED', preview)
        self.assertNotIn('PLAN blkstream', preview)
        self.assertNotIn('BOOT.PREV.BIN.NEW', preview)
        self.assertIn('BOOT.PREV.BIN', preview)
        self.assertIn('BOOT.PREV.ID', preview)
        self.assertFalse(self.writes(app))
        self.assertFalse(app.work.exists())
        app.apply = True
        self.run_app(app)
        streamed = [c for c in app.channel.commands if c.startswith('STREAM ')]
        self.assertEqual(streamed, [])
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'], app.file('payload').read_bytes())
        self.assertEqual(app.channel.files['/run/esp/EFI/DARWIN/VERSION'], app.file('version').read_bytes())
        self.assertEqual(app.channel.files['/run/esp/EFI/UniXNU/UniXNU.efi'], app.file('uni_xnu_efi').read_bytes())
        self.assertNotEqual(app.channel.live['boot_a'], live_before)
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.BIN' not in app.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/BOOT.PREV.ID' not in app.channel.files)
        self.assertTrue('/run/esp/EFI/DARWIN/UPDATE.TXN' not in app.channel.files)

    def test_update_refuses_txn_from_different_build_with_same_version_and_root_code(self):
        bundle_a, manifest_a = self.make_bundle('android-macos', self.root / 'bundle-txn-a')
        bundle_b, manifest_b = self.make_bundle('android-macos', self.root / 'bundle-txn-b')
        # Same version & root_code_sha256, different payload (BOOT.BIN).
        alt_payload = b'different-boot-bin-same-version'
        (bundle_b / 'payload').write_bytes(alt_payload)
        manifest_b['files']['payload']['bytes'] = len(alt_payload)
        manifest_b['files']['payload']['sha256'] = sha(alt_payload)
        (bundle_b / 'install.json').write_text(json.dumps(manifest_b))
        self.assertEqual(manifest_a['version'], manifest_b['version'])
        self.assertEqual(manifest_a['root_code_sha256'], manifest_b['root_code_sha256'])

        app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle_b)
        app.args.work = app.work = self.root / 'txn-diff-payload'
        app.channel.files['/run/esp/EFI/DARWIN/UPDATE.TXN'] = json.dumps(
            main.make_update_txn('SYSTEM_COMMITTED', manifest_a, replace_system=True)
        ).encode('utf-8')
        for execute in (False, True):
            with self.subTest(execute=execute):
                app.apply = execute
                with self.assertRaisesRegex(ValueError, 'another bundle'):
                    self.run_app(app)
                self.assertFalse(self.writes(app))

    def test_update_aborts_before_boot_a_flash_when_trial_menu_cleanup_fails(self):
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-cleanup-fail')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        for fail_mode in ('mount_fail', 'rm_fail', 'still_present'):
            with self.subTest(fail_mode=fail_mode):
                app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
                app.args.work = app.work = self.root / f'cleanup-fail-{fail_mode}'
                # No pre-existing unixnu.toml so cleanup takes the esp.remove([MENU], verify=True) branch.
                del app.channel.files['/run/esp/' + main.MENU]
                live_before = app.channel.live['boot_a']
                orig_run = app.channel.run
                trial_done = False

                def inject_failure(command, **kwargs):
                    nonlocal trial_done
                    if command == 'installer-device check-default-boot':
                        trial_done = True
                    if trial_done:
                        if fail_mode == 'mount_fail' and 'mount -t vfat -o rw' in command:
                            raise RuntimeError('simulated mount failure')
                        if fail_mode == 'rm_fail' and command == f'rm -f /run/esp/{main.MENU} && sync':
                            raise RuntimeError('simulated rm failure')
                        if fail_mode == 'still_present' and command == f'rm -f /run/esp/{main.MENU} && sync':
                            return ''  # Pretend rm silently failed without removing file.
                    return orig_run(command, **kwargs)

                app.channel.run = inject_failure
                with self.assertRaises((RuntimeError, ValueError)):
                    self.run_app(app)
                self.assertEqual(app.channel.live['boot_a'], live_before)
                self.assertFalse([c for c in app.fb.commands if 'flash' in c and c[-2] == 'boot_a'])

    def test_interrupted_trial_menu_refuses_before_writing_system(self):
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-trial-guard')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        FakeSystem.changed = True
        try:
            app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
            app.args.work = app.work = self.root / 'trial-guard-before-system'
            app.channel.files['/run/esp/' + main.MENU] = b'# piano-update-trial\ndefault = "macos"\n'
            with self.assertRaisesRegex(ValueError, 'interrupted UEFI trial'):
                self.run_app(app)
            self.assertFalse(self.writes(app))
        finally:
            FakeSystem.changed = False

    def test_root_code_identity(self):
        pack = runpy.run_path(str(REPO / 'tools/installer-pack'))
        root = self.root / 'volumes/disk.img'
        root.parent.mkdir()
        root.write_bytes(b'apfs')
        records = [dict(path='/image/OS/b', cpu=1, subtype=2, filetype=2, hash_type=2, cdhash='11'),
                   dict(path='/image/OS/a', cpu=1, subtype=3, filetype=2, hash_type=2, cdhash='22'),
                   dict(path='/image/OS/a', cpu=1, subtype=2, filetype=6, hash_type=2, cdhash='33')]
        st = root.stat()
        inventory = root.parent / 'root-inventory.json'
        inventory.write_text(json.dumps(dict(root_stat=[st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns],
                                            root_platform=sys.platform,
                                            root_sha256=hashlib.sha256(root.read_bytes()).hexdigest(), records=records)))
        expected = hashlib.sha256(json.dumps([records[2], records[1], records[0]], sort_keys=True,
                                             separators=(',', ':')).encode()).hexdigest()
        self.assertEqual(pack['root_code'](root), expected)
        os.utime(root, ns=(st.st_atime_ns, st.st_mtime_ns + 1))
        with self.assertRaisesRegex(ValueError, 'does not describe this disk.img'):
            pack['root_code'](root)
        if sys.platform == 'darwin':
            root.write_bytes(b'APFS')
            os.utime(root, ns=(st.st_atime_ns, st.st_mtime_ns))
            with self.assertRaisesRegex(ValueError, 'does not describe this disk.img'):
                pack['root_code'](root)

    def test_restore_refuses_slot_changes_before_writes(self):
        app = self.app(apply=True)
        self.run_app(app)
        live = app.channel.table
        a, b = (live.part('vbmeta_system_' + slot) for slot in 'ab')
        swapped = {a.name: replace(a, kind=b.kind), b.name: replace(b, kind=a.kind)}
        for change, reason in (
            (swapped, 'Android OTA'),
            ({a.name: replace(a, flags='0000000000000000' if int(a.flags, 16) else '0000000000000001')},
             'Android OTA'),
            ({**swapped, 'super': replace(live.part('super'), guid='00000000-0000-4000-8000-000000000000')},
             'Protected partitions differ'),
        ):
            with self.subTest(change=change):
                table = replace(live, parts=[change.get(p.name, p) for p in live.parts])
                restore = self.app(action='restore-android', apply=True, table=table)
                restore.args.backup = app.work / 'backup'
                with self.assertRaisesRegex(ValueError, reason):
                    self.run_app(restore)
                self.assertFalse(self.writes(restore))

    def test_restore_refuses_active_b_before_ram_boot(self):
        restore = self.app(action='restore-android', apply=True)
        restore.fb.slot_vars = {'current-slot': 'b'}
        with self.assertRaisesRegex(ValueError, 'Android OTA'):
            self.run_app(restore)
        self.assertFalse(any('boot' in cmd for cmd in restore.fb.commands))
        self.assertFalse(self.writes(restore))

    def test_restore_and_readonly_restore(self):
        app = self.app(apply=True)
        self.run_app(app)
        after = app.channel.table
        for apply in (False, True):
            restore = self.app(action='restore-android', apply=apply, table=after)
            restore.args.backup = app.work / 'backup'
            self.run_app(restore)
            if not apply:
                self.assertFalse(self.writes(restore))
            else:
                # The backup was saved with macOS on disk: Android gets the full stock disk back, not macOS partitions.
                self.assertEqual(restore.channel.table, stock_table())
                self.assertEqual([c[-2] for c in restore.fb.commands if 'flash' in c],
                                 ['init_boot_a', 'vendor_boot_a', 'boot_a'])

    def test_restore_stock_table_and_linux_preservation(self):
        stock_fn = main.stock
        self.assertEqual(stock_fn(original_table()), stock_table())
        self.assertEqual(stock_fn(installed_table('macos')), stock_table())
        self.assertEqual(len(stock_fn(original_table()).parts), len(CFG['protected']) + 1)

        def make_app(work_name, **kwargs):
            inst = self.app(**kwargs)
            inst.work = inst.args.work = self.root / work_name
            return inst

        # Backup taken on a Linux-only table (no macOS) preserves Linux partitions and attribute flags.
        base = original_table()
        linux_end = base.last
        linux = replace(
            base,
            parts=[
                *base.parts[:34],
                replace(base.parts[34], flags='0000000000000004'),
                replace(base.parts[35], last=linux_end, flags='0000000000000008'),
            ],
        )
        self.assertEqual(main.validate(linux), 'linux')
        first = make_app('restore-linux', apply=True, table=linux)
        self.run_app(first)
        restore = make_app('restore-linux-run', action='restore-android', apply=True, table=first.channel.table)
        restore.args.backup = first.work / 'backup'
        self.run_app(restore)
        self.assertEqual(restore.channel.table, linux)

        # Backup taken after a macOS-only install restores full stock userdata (no macOS partitions left).
        macos_only = installed_table('macos')
        self.assertEqual(main.validate(macos_only), 'macos')
        second = make_app('restore-macos-saved', apply=True, layout='macos', table=macos_only)
        second.args.android_backup = first.work / 'backup/android'
        self.run_app(second)
        restore_macos = make_app('restore-macos-run', action='restore-android', apply=True, table=second.channel.table)
        restore_macos.args.backup = second.work / 'backup'
        self.run_app(restore_macos)
        self.assertEqual(restore_macos.channel.table, stock_table())

        # Repeating restore when live GPT is already stock emits no sgdisk rewrite and still flashes the triplet.
        retry = make_app('restore-retry', action='restore-android', apply=True, table=stock_table())
        retry.args.backup = second.work / 'backup'
        self.run_app(retry)
        self.assertEqual(retry.channel.table, stock_table())
        self.assertFalse(any(c.startswith('sgdisk --set-alignment=') for c in retry.channel.commands))
        self.assertEqual([c[-2] for c in retry.fb.commands if 'flash' in c],
                         ['init_boot_a', 'vendor_boot_a', 'boot_a'])

        # Backup missing android_source is rejected.
        bad_backup = self.root / 'bad-backup'
        shutil.copytree(second.work / 'backup', bad_backup)
        rec = json.loads((bad_backup / 'backup.json').read_text())
        rec.pop('android_source', None)
        (bad_backup / 'backup.json').write_text(json.dumps(rec))
        refused = make_app('restore-no-source', action='restore-android', apply=False, table=stock_table())
        refused.args.backup = bad_backup
        with self.assertRaisesRegex(ValueError, 'no original Android boot'):
            self.run_app(refused)

    def test_esp_install_files_same_basename_distinct_paths(self):
        self.enterContext(contextlib.redirect_stdout(self.log))
        channel = self.app().channel
        esp = main.Esp(channel, '/dev/esp', CFG['disk'])
        file_a = self.root / 'a.bin'
        file_b = self.root / 'b.bin'
        file_a.write_bytes(b'alpha-payload-content')
        file_b.write_bytes(b'beta-payload-content-different')
        esp.install_files([(file_a, 'EFI/A/test.bin'), (file_b, 'EFI/B/test.bin')])
        self.assertEqual(channel.files['/run/esp/EFI/A/test.bin'], b'alpha-payload-content')
        self.assertEqual(channel.files['/run/esp/EFI/B/test.bin'], b'beta-payload-content-different')
        self.assertFalse(any(p.startswith('/run/stage-') for p in channel.files))
        uploads = [c for c in channel.commands if c.startswith('UPLOAD /run/stage-')]
        self.assertEqual(len(uploads), 2)
        self.assertEqual(len(set(uploads)), 2)

        # Staging files are also cleaned up when an exception occurs mid-batch.
        orig_run = channel.run

        def fail_on_second_copy(command):
            if 'EFI/B/test.bin.NEW' in command:
                raise RuntimeError('simulated write failure')
            return orig_run(command)

        channel.run = fail_on_second_copy
        with self.assertRaisesRegex(RuntimeError, 'simulated write failure'):
            esp.install_files([(file_a, 'EFI/A/test.bin'), (file_b, 'EFI/B/test.bin')])
        self.assertFalse(any(p.startswith('/run/stage-') for p in channel.files))

    def test_failed_temporary_readback_preserves_installed_sensor_pack(self):
        channel = self.app().channel
        esp = main.Esp(channel, '/dev/esp', CFG['disk'])
        pack = self.root / 'pack'
        pack.write_bytes(b'new')
        run = channel.run

        def corrupt(command):
            if command == 'sha256sum /run/esp/' + sensors.PACK + '.NEW':
                return '0' * 64 + '  temporary'
            return run(command)

        with patch.object(channel, 'run', side_effect=corrupt), self.assertRaisesRegex(ValueError, 'temporary file'):
            esp.install_files([(pack, sensors.PACK)])
        self.assertEqual(channel.files['/run/esp/' + sensors.PACK], VALID_PACK)
        self.assertTrue(channel.read_only)

    def test_esp_quotes_shell_metacharacters(self):
        mp = "/run/esp dir;id"
        dev = "/dev/esp;echo x"
        disk = "/dev/sda $(id)"
        rel = "EFI/BAD;id/file name.bin"
        rel_cmd = "EFI/$(touch /tmp/pwn)/it's.bin"
        commands_seen = []
        downloads = []
        uploads = []
        data = b'quoted-payload'
        digest = sha(data)

        class RecordingChannel:
            def run(self, command):
                commands_seen.append(command)
                if command.startswith('blockdev --getro '):
                    return '1'
                if command.startswith('if [ -f '):
                    return 'present'
                if command.startswith('sha256sum '):
                    return digest + '  -'
                return ''

            def download(self, remote, local):
                downloads.append(remote)
                Path(local).write_bytes(data)

            def upload(self, local, remote):
                uploads.append(remote)

        esp = main.Esp(RecordingChannel(), dev, disk, mountpoint=mp)
        with esp.mount_ro():
            self.assertTrue(esp.exists(rel))
            esp.fetch(rel, self.root / 'fetched.bin')
        with esp.mount_rw():
            esp.write_bytes(rel, data, mount=False)
            esp.remove([rel], mount=False)
        src = self.root / 'src.bin'
        src.write_bytes(data)
        esp.install_files([(src, rel_cmd)])

        q_mp = shlex.quote(mp)
        q_dev = shlex.quote(dev)
        q_disk = shlex.quote(disk)
        q_rel = shlex.quote(f'{mp}/{rel}')
        q_rel_new = shlex.quote(f'{mp}/{rel}.NEW')
        q_rel_parent = shlex.quote(f'{mp}/EFI/BAD;id')
        q_staged = shlex.quote('/run/file name.bin.NEW')
        q_cmd = shlex.quote(f'{mp}/{rel_cmd}')
        q_cmd_new = shlex.quote(f'{mp}/{rel_cmd}.NEW')
        q_cmd_parent = shlex.quote(f'{mp}/EFI/$(touch /tmp/pwn)')
        q_cmd_staged = shlex.quote("/run/stage-0-it's.bin")

        self.assertIn(f'mkdir -p {q_mp} && mount -t vfat -o ro {q_dev} {q_mp}', commands_seen)
        self.assertIn(f'umount {q_mp}', commands_seen)
        self.assertIn(f'blockdev --getro {q_disk}', commands_seen)
        self.assertIn(f'blockdev --setrw {q_disk}', commands_seen)
        self.assertIn(f'blockdev --setro {q_disk}', commands_seen)
        self.assertIn(f'mkdir -p {q_mp} && mount -t vfat -o rw {q_dev} {q_mp}', commands_seen)
        self.assertIn(f'if [ -f {q_rel} ]; then echo present; fi', commands_seen)
        self.assertIn(f'sha256sum {q_rel}', commands_seen)
        self.assertIn(f'sha256sum {q_staged}', commands_seen)
        self.assertIn(f'mkdir -p {q_rel_parent}', commands_seen)
        self.assertIn(f'cp {q_staged} {q_rel_new} && sync && mv {q_rel_new} {q_rel} && sync', commands_seen)
        self.assertIn(f'rm -f {q_staged}', commands_seen)
        self.assertIn(f'rm -f {q_rel} && sync', commands_seen)
        self.assertIn(f'sha256sum {q_cmd_staged}', commands_seen)
        self.assertIn(f'mkdir -p {q_cmd_parent}', commands_seen)
        self.assertIn(f'cp {q_cmd_staged} {q_cmd_new} && sync', commands_seen)
        self.assertLess(commands_seen.index(f'sha256sum {q_cmd_new}'),
                        commands_seen.index(f'mv {q_cmd_new} {q_cmd} && sync'))
        self.assertIn(f'sha256sum {q_cmd}', commands_seen)
        self.assertIn(f'rm -f {q_cmd_staged}', commands_seen)
        self.assertEqual(downloads, [f'{mp}/{rel}'])
        self.assertEqual(uploads, ['/run/file name.bin.NEW', "/run/stage-0-it's.bin"])

        for bad_rel in (
            '',
            '.',
            '..',
            '/etc/passwd',
            '../escape',
            'EFI/../escape',
            'EFI/.',
            'EFI/./file.bin',
            'EFI//file.bin',
            'EFI/file.bin/',
            'EFI/nul\x00file.bin',
            'EFI/nl\nfile.bin',
            'EFI/cr\rfile.bin',
        ):
            with self.subTest(bad_rel=bad_rel):
                with self.assertRaises(ValueError):
                    esp_mod._remote_rel_path(mp, bad_rel)
                with self.assertRaises(ValueError):
                    esp.exists(bad_rel)
                with self.assertRaises(ValueError):
                    esp.fetch(bad_rel, self.root / 'unused.bin')
                with self.assertRaises(ValueError):
                    esp.write_bytes(bad_rel, data, mount=False)
                with self.assertRaises(ValueError):
                    esp.install_files([(src, bad_rel)])
                with self.assertRaises(ValueError):
                    esp.remove([bad_rel], mount=False)

        for bad_ch in ('\x00', '\n', '\r'):
            with self.subTest(bad_mountpoint_char=bad_ch):
                with self.assertRaises(ValueError):
                    esp_mod._remote_rel_path(f'/run/esp{bad_ch}x', 'EFI/A/file.bin')
                with self.assertRaises(ValueError):
                    main.Esp(RecordingChannel(), dev, disk, mountpoint=f'/run/esp{bad_ch}x')
            with self.subTest(bad_device_char=bad_ch):
                with self.assertRaises(ValueError):
                    main.Esp(RecordingChannel(), f'/dev/esp{bad_ch}x', disk, mountpoint=mp)
            with self.subTest(bad_disk_char=bad_ch):
                with self.assertRaises(ValueError):
                    main.Esp(RecordingChannel(), dev, f'/dev/sda{bad_ch}x', mountpoint=mp)

    def test_esp_warns_on_cleanup_errors_without_masking(self):
        self.enterContext(contextlib.redirect_stdout(self.log))
        data = b'esp-cleanup-warning-test'
        src = self.root / 'cleanup.bin'
        src.write_bytes(data)

        # Esp.write_bytes
        channel = self.app().channel
        orig_run = channel.run

        def fail_write_and_cleanup(command):
            if 'EFI/A/one.bin.NEW' in command:
                raise RuntimeError('primary write_bytes error')
            if command.startswith('rm -f /run/one.bin.NEW'):
                raise RuntimeError('write_bytes cleanup error')
            return orig_run(command)

        channel.run = fail_write_and_cleanup
        esp = main.Esp(channel, '/dev/esp', CFG['disk'])
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr), self.assertRaisesRegex(RuntimeError, 'primary write_bytes error'):
            esp.write_bytes('EFI/A/one.bin', data)
        self.assertIn('warning: failed to clean up staged ESP file', stderr.getvalue())
        self.assertIn('write_bytes cleanup error', stderr.getvalue())

        # Esp.install_files
        channel2 = self.app().channel
        orig_run2 = channel2.run

        def fail_install_and_cleanup(command):
            if 'EFI/B/two.bin.NEW' in command:
                raise RuntimeError('primary install_files error')
            if command.startswith('rm -f /run/stage-0-two.bin'):
                raise RuntimeError('install_files cleanup error')
            return orig_run2(command)

        channel2.run = fail_install_and_cleanup
        esp2 = main.Esp(channel2, '/dev/esp', CFG['disk'])
        stderr2 = io.StringIO()
        with contextlib.redirect_stderr(stderr2), self.assertRaisesRegex(RuntimeError, 'primary install_files error'):
            esp2.install_files([(src, 'EFI/B/two.bin')])
        self.assertIn('warning: failed to clean up staged ESP file(s)', stderr2.getvalue())
        self.assertIn('install_files cleanup error', stderr2.getvalue())

    def test_installer_device_unmounts_on_success_and_failure(self):
        script_src = REPO / 'boot/installer/device'
        syntax = subprocess.run(['sh', '-n', str(script_src)], capture_output=True, text=True)
        self.assertEqual(syntax.returncode, 0, syntax.stderr)

        def make_env(case_name, *, fail_sha=False, fail_cat=False, version_present=True):
            case = self.root / f'dev-{case_name}'
            fake_bin = case / 'bin'
            run_linux = case / 'run/linux'
            run_esp = case / 'run/esp'
            partlabels = case / 'partlabels'
            log_file = case / 'ops.log'
            for d in (fake_bin, run_linux / 'var/lib/piano/switch/android', run_esp / 'EFI/DARWIN', partlabels):
                d.mkdir(parents=True)
            for img in ('boot', 'init_boot', 'vendor_boot'):
                (run_linux / 'var/lib/piano/switch/android' / f'{img}.img').write_bytes(b'1234')
            if version_present:
                (run_esp / 'EFI/DARWIN/VERSION').write_text('{"version":"test-1"}\n')
            board_cfg = case / 'installer-board'
            board_cfg.write_text('DISK=/dev/sda\n')
            patched = script_src.read_text()
            patched = patched.replace('/etc/installer-board', str(board_cfg))
            patched = patched.replace('/run/linux', str(run_linux))
            patched = patched.replace('/run/esp', str(run_esp))
            patched = patched.replace('/dev/disk/by-partlabel/', str(partlabels) + '/')
            script = case / 'device'
            script.write_text(patched)
            script.chmod(0o755)

            def add_tool(name, body):
                tool = fake_bin / name
                tool.write_text('#!/bin/sh\n' + body)
                tool.chmod(0o755)

            add_tool('sgdisk', 'echo " 12 100 200 100 MiB 8300 linux_rootfs"\necho " 13 201 300 100 MiB EF00 macos_esp"\n')
            add_tool('mount', f'echo "MOUNT $*" >> "{log_file}"\n')
            add_tool('umount', f'echo "UMOUNT $1 PWD=$(pwd)" >> "{log_file}"\n')
            add_tool('blockdev', 'echo 4\n')
            add_tool('sha256sum', 'exit 1\n' if fail_sha else 'exit 0\n')
            if fail_cat:
                add_tool('cat', 'exit 1\n')
            env = dict(os.environ, PATH=f'{fake_bin}:{os.environ.get("PATH", "")}')
            return script, log_file, run_linux, run_esp, env

        # android-archive: success unmounts with CWD outside /run/linux.
        script, log_file, run_linux, _, env = make_env('archive-ok')
        res = subprocess.run(['sh', str(script), 'android-archive'], env=env, capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        lines = log_file.read_text().splitlines()
        self.assertEqual(len([l for l in lines if l.startswith('MOUNT ')]), 1)
        umounts = [l for l in lines if l.startswith(f'UMOUNT {run_linux} ')]
        self.assertEqual(len(umounts), 1)
        self.assertNotIn(str(run_linux), umounts[0].split('PWD=', 1)[1])

        # android-archive: failure in sha256sum still unmounts via EXIT trap with CWD outside /run/linux.
        script, log_file, run_linux, _, env = make_env('archive-fail', fail_sha=True)
        res = subprocess.run(['sh', str(script), 'android-archive'], env=env, capture_output=True, text=True)
        self.assertNotEqual(res.returncode, 0)
        lines = log_file.read_text().splitlines()
        self.assertEqual(len([l for l in lines if l.startswith('MOUNT ')]), 1)
        umounts = [l for l in lines if l.startswith(f'UMOUNT {run_linux} ')]
        self.assertEqual(len(umounts), 1)
        self.assertNotIn(str(run_linux), umounts[0].split('PWD=', 1)[1])

        # version: success (with VERSION present and absent) unmounts /run/esp.
        for present, expected in ((True, '{"version":"test-1"}'), (False, 'unknown')):
            script, log_file, _, run_esp, env = make_env(f'version-ok-{present}', version_present=present)
            res = subprocess.run(['sh', str(script), 'version'], env=env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout.strip(), expected)
            lines = log_file.read_text().splitlines()
            self.assertEqual(len([l for l in lines if l.startswith('MOUNT ')]), 1)
            self.assertEqual(len([l for l in lines if l.startswith(f'UMOUNT {run_esp} ')]), 1)

        # version: failure in cat still unmounts /run/esp via EXIT trap.
        script, log_file, _, run_esp, env = make_env('version-fail', fail_cat=True)
        res = subprocess.run(['sh', str(script), 'version'], env=env, capture_output=True, text=True)
        self.assertNotEqual(res.returncode, 0)
        lines = log_file.read_text().splitlines()
        self.assertEqual(len([l for l in lines if l.startswith('MOUNT ')]), 1)
        self.assertEqual(len([l for l in lines if l.startswith(f'UMOUNT {run_esp} ')]), 1)

    def test_accepts_piano_project_id_and_rejects_unknown(self):
        for pid in ('9',):
            with self.subTest(project_id=pid):
                app = self.app(action='inspect', apply=False)
                app.channel.project_id = pid
                self.run_app(app)
                self.assertFalse(self.writes(app))
        bad = self.app(action='inspect', apply=False)
        bad.channel.project_id = '99999'
        with self.assertRaisesRegex(ValueError, 'Wrong board project ID'):
            self.run_app(bad)
        self.assertFalse(self.writes(bad))

    def test_torn_boot_a_power_cut_recovery(self):
        # Simulate a power cut mid-boot_a write: new payload truncated before AVB footer.
        torn_img = bytearray(self.android_boot_bytes)
        avb = HOOK['parse_avb_footer'](bytes(torn_img))
        torn_img[:avb['original_size'] - 4096] = self.hooked_android_boot[:avb['original_size'] - 4096]
        torn_bytes = bytes(torn_img)
        with self.assertRaises(ValueError):
            HOOK['inspect_hooked_boot'](torn_bytes)

        torn_path = self.root / 'torn_boot_a.img'
        torn_path.write_bytes(torn_bytes)
        self.assertEqual(main.Installer.inspect_boot(torn_path), (False, None))

        # keeps_boot catches ValueError, struct.error, and zlib.error on non-update actions.
        for exc in (ValueError('AVB payload digest mismatch'), struct.error('unpack'), zlib.error('bad zlib')):
            inst = self.app(action='install', apply=False, layout='android-macos')
            fake_hook = {'inspect_hooked_boot': lambda _data, e=exc: (_ for _ in ()).throw(e)}
            with patch.object(main.runpy, 'run_path', return_value=fake_hook):
                self.assertFalse(inst.keeps_boot(torn_path))

        # update keeps_boot fails closed with actionable --android-backup guidance.
        upd_check = self.app(action='update', apply=False, layout='android-macos')
        with self.assertRaisesRegex(ValueError, '--android-backup'):
            upd_check.keeps_boot(torn_path)

        bundle, _ = self.make_bundle('android-macos', self.root / 'bundle-torn', android_gib=96)
        table = installed_table('android-macos', android_gib=96)

        def make_upd(work_name, *, apply, android_backup=None):
            upd = self.app(action='update', apply=apply, layout='android-macos', bundle=bundle, table=table)
            upd.work = upd.args.work = self.root / work_name
            upd.channel.live['boot_a'] = torn_bytes
            upd.channel.files['/dev/disk/by-partlabel/boot_a'] = torn_bytes
            if android_backup is not None:
                upd.args.android_backup = android_backup
            return upd

        # update preview reports torn boot_a cleanly instead of crashing.
        bdir = self.root / 'android-orig-preview'
        bdir.mkdir()
        (bdir / 'boot_a.img').write_bytes(self.android_boot_bytes)
        for with_backup in (False, True):
            upd = make_upd(f'upd-torn-preview-{int(with_backup)}', apply=False,
                           android_backup=bdir if with_backup else None)
            self.log.seek(0)
            self.log.truncate(0)
            self.run_app(upd)
            self.assertIn('boot_a: torn', self.log.getvalue())
            self.assertFalse(self.writes(upd))

        # update --execute without --android-backup fails closed.
        with self.assertRaisesRegex(ValueError, '--android-backup'):
            self.run_app(make_upd('upd-torn-no-bk', apply=True))

        # update --execute rejects a torn --android-backup.
        torn_bk = self.root / 'torn-bk'
        torn_bk.mkdir()
        (torn_bk / 'boot_a.img').write_bytes(torn_bytes)
        with self.assertRaisesRegex(ValueError, 'not a valid Android boot image'):
            self.run_app(make_upd('upd-torn-bad-bk', apply=True, android_backup=torn_bk))

        # update --execute rejects a non-Android hooked --android-backup.
        no_android_bk = self.root / 'no-android-bk'
        no_android_bk.mkdir()
        (no_android_bk / 'boot_a.img').write_bytes(self.hooked_macos_boot)
        with self.assertRaisesRegex(ValueError, 'not a valid Android boot image'):
            self.run_app(make_upd('upd-torn-no-android-bk', apply=True, android_backup=no_android_bk))

        # update --execute with intact --android-backup recovers torn boot_a, runs trial, flashes and verifies.
        upd_ok = make_upd('upd-torn-recover', apply=True, android_backup=bdir)
        self.run_app(upd_ok)
        self.assertEqual([c[-2] for c in upd_ok.fb.commands if 'flash' in c], ['boot_a'])
        self.assertEqual(upd_ok.channel.live['boot_a'], (upd_ok.work / 'boot-target.img').read_bytes())

        # resume after power cut mid-boot_a flash (torn live boot_a, flash-boot:boot_a pending) re-flashes and verifies.
        res_app = self.app(action='install', apply=True, layout='android-macos', bundle=bundle)
        res_app.args.android_gib = 96
        res_app.work = res_app.args.work = self.root / 'install-cut-boot'
        self.run_app(res_app)
        state_path = res_app.work / 'install-state.json'
        state = json.loads(state_path.read_text())
        state['completed'] = [k for k in state['completed'] if k != 'flash-boot:boot_a']
        state_path.write_text(json.dumps(state))
        resume = self.app(action='resume', apply=True, layout='android-macos', bundle=bundle, table=res_app.channel.table)
        resume.work = resume.args.work = res_app.work
        resume.channel.live['boot_a'] = torn_bytes
        resume.channel.files['/dev/disk/by-partlabel/boot_a'] = torn_bytes
        self.run_app(resume)
        self.assertEqual([c[-2] for c in resume.fb.commands if 'flash' in c], ['boot_a'])
        self.assertEqual(resume.channel.live['boot_a'], (res_app.work / 'boot-target.img').read_bytes())


    def test_update_rollback_preserves_existing_prev_files_on_rotation_and_removal(self):
        other_shim = make_arm64_image(b'other-bootshim', size=4096, image_size=4096, efi_stub=False)
        other_uefi = HOOK['write_v2_boot'](other_shim, b'', HOOK['ensure_splash_dtb'](FDT_12, 0xFC800000, 0x2B00000),
                                           b'', 0, (0xA8000000, 0, 0, 0))
        bundle, manifest = self.make_bundle('android-macos', self.root / 'bundle-prev-preserve')
        (bundle / 'uefi_esp').write_bytes(other_uefi)
        manifest['files']['uefi_esp']['bytes'] = len(other_uefi)
        manifest['files']['uefi_esp']['sha256'] = sha(other_uefi)
        (bundle / 'install.json').write_text(json.dumps(manifest))

        FakeSystem.changed = False
        # Case A: rotation + failed UEFI trial restores BOOT.PREV.BIN, BOOT.PREV.ID, and UniXNU.prev.efi.
        rot_app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        rot_app.args.work = rot_app.work = self.root / 'prev-preserve-rot'
        orig_prev_bin = b'old-boot-prev-bin'
        orig_prev_id = (manifest['root_code_sha256'] + '\n').encode('ascii')
        orig_efi_prev = b'old-unixnu-prev-efi'
        rot_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = orig_prev_bin
        rot_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'] = orig_prev_id
        rot_app.channel.files['/run/esp/EFI/UniXNU/UniXNU.prev.efi'] = orig_efi_prev
        rot_app.channel.trial_boot_mode = 'xnu_hang'
        with self.assertRaisesRegex(ValueError, 'backed-up ESP files were restored'):
            self.run_app(rot_app)
        self.assertEqual(rot_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], orig_prev_bin)
        self.assertEqual(rot_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'], orig_prev_id)
        self.assertEqual(rot_app.channel.files['/run/esp/EFI/UniXNU/UniXNU.prev.efi'], orig_efi_prev)

        # Case B: to_remove deletion + boot_a readback mismatch restores BOOT.PREV.BIN and BOOT.PREV.ID.
        rm_app = self.app(action='update', apply=True, layout='android-macos', bundle=bundle)
        rm_app.args.work = rm_app.work = self.root / 'prev-preserve-rm'
        # Make BOOT.BIN already match bundle so rotate_prev_id stays False, and give BOOT.PREV.ID a stale id.
        rm_app.channel.files['/run/esp/EFI/DARWIN/BOOT.BIN'] = (bundle / 'payload').read_bytes()
        stale_prev_bin = b'stale-prev-bin'
        stale_prev_id = ('0' * 64 + '\n').encode('ascii')
        rm_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'] = stale_prev_bin
        rm_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'] = stale_prev_id
        rm_app.channel.files['/run/esp/EFI/UniXNU/UniXNU.prev.efi'] = orig_efi_prev
        orig_flash = rm_app._flash_and_verify_boot_a
        attempts = [0]

        def fail_first_flash(image, want_sha):
            attempts[0] += 1
            if attempts[0] == 1:
                return False
            return orig_flash(image, want_sha)

        rm_app._flash_and_verify_boot_a = fail_first_flash
        with self.assertRaisesRegex(ValueError, 'Updated boot_a readback mismatch'):
            self.run_app(rm_app)
        self.assertEqual(rm_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.BIN'], stale_prev_bin)
        self.assertEqual(rm_app.channel.files['/run/esp/EFI/DARWIN/BOOT.PREV.ID'], stale_prev_id)
        self.assertEqual(rm_app.channel.files['/run/esp/EFI/UniXNU/UniXNU.prev.efi'], orig_efi_prev)

    def test_write_system_preserves_original_error_when_setro_fails(self):
        import errno
        for orig_exc in (OSError(errno.EIO, 'disconnected'), RuntimeError('stream boom')):
            with self.subTest(exc=type(orig_exc).__name__):
                app = self.app(action='update', apply=True, layout='android-macos')
                app.args.work = app.work = self.root / f'ws-err-{type(orig_exc).__name__}'
                app.work.mkdir(parents=True, exist_ok=True)
                target_file = app.work / 'disk.sparse'
                target_file.write_bytes(b'x')
                app.file = lambda role, p=target_file: p
                app.manifest['store_bytes'] = 4096
                app.table = type('T', (), {'part': lambda _self, name: type('P', (), {'number': 9})()})()

                def fake_write(target):
                    for name in main.system_disk.UPDATE_IMAGES:
                        (target / name).write_bytes(b'')
                    return {
                        'pages': 0,
                        'bitmap_blocks': 0,
                        'check': ([], ''),
                        'commit_check': ([], ''),
                    }

                orig_run = app.channel.run

                def run_fail_setro(command, **kwargs):
                    if 'blockdev --setro' in command:
                        raise RuntimeError('channel closed')
                    return orig_run(command, **kwargs)

                app.channel.run = run_fail_setro
                def fail_stream(*a, **kw):
                    raise orig_exc
                app.channel.stream_sparse = fail_stream
                with self.assertRaises(type(orig_exc)) as ctx:
                    app.write_system(fake_write)
                self.assertIs(ctx.exception, orig_exc)


class ZeroImage(unittest.TestCase):
    def test_zero_image_fills_entire_partition_with_zeros(self):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / 'nvram.sparse'
            partition = 8 * 1024 * 1024
            zero_image(image, partition)
            raw = image.read_bytes()
            self.assertEqual(len(raw), 44)
            self.assertEqual(logical_size(image), partition)
            self.assertEqual(struct.unpack_from('<I', raw, 20)[0], 1)
            kind, _, count, size, fill = struct.unpack_from('<HHIII', raw, 28)
            self.assertEqual((kind, count, size, fill), (0xCAC2, partition // 4096, 16, 0))
            for bad in (0, 4097):
                with self.assertRaises(ValueError):
                    zero_image(image, bad)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--recorded-gpt', type=Path, help='Private sgdisk/lsblk capture; never copied into source')
    parser.add_argument('--logs', type=Path)
    args, remaining = parser.parse_known_args()
    RECORDED = args.recorded_gpt
    LOG_DIR = args.logs
    if LOG_DIR:
        LOG_DIR.mkdir(parents=True, exist_ok=True)
    (REPO / 'out').mkdir(exist_ok=True)
    unittest.main(argv=[sys.argv[0], *remaining])
