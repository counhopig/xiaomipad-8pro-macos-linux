# SPDX-License-Identifier: GPL-2.0-only
# The hw_platform and platform_subtype names and the formats of the soc0 attributes follow
# Qualcomm's Android socinfo driver: The Linux Foundation, Linaro Ltd. and Qualcomm Innovation Center.
# Origin: https://github.com/MiCode/Xiaomi_Kernel_OpenSource
# 45fb9bd6ae5ba2942fc1d53e4b6b46ef76992f71, drivers/soc/qcom/socinfo.c (tables and show functions).
"""This tablet's sensor pack: its persist registry and SoC identity with its own read-only ROM capture."""
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools'))
import stock_schema as stock

MANIFEST = stock.PROFILE
ROM = REPO / 'firmware/vendor/piano/sensors'
GENERATOR = REPO / 'drivers/soc/sensors/make-piano-sensor-pack.py'
PACK = 'EFI/UniXNU/piano-sensors.pack'
DIGEST = PACK + '.sha256'
SOC = '/sys/devices/soc0/'
ATTRS = ('hw_platform', 'platform_subtype', 'platform_subtype_id', 'platform_version', 'soc_id', 'revision')

HW_PLATFORM = {0: 'Unknown', 1: 'Surf', 2: 'FFA', 3: 'Fluid', 4: 'SVLTE_FFA', 5: 'SLVTE_SURF',
               7: 'MDM_MTP_NO_DISPLAY', 8: 'MTP', 9: 'Liquid', 10: 'Dragon', 11: 'QRD', 13: 'HRD', 14: 'DTV',
               21: 'RCM', 23: 'STP', 24: 'SBC', 25: 'ADP', 31: 'HDK', 33: 'ATP', 34: 'IDP', 36: 'WDP', 40: 'CRD'}
QRD = 11
QRD_SUBTYPE = {0: 'QRD', 1: 'SKUAA', 2: 'SKUF', 3: 'SKUAB', 5: 'SKUG'}
SUBTYPE = {0: 'Unknown', 1: 'charm', 2: 'strange', 3: 'strange_2a'}


def need(condition, message):
    if not condition:
        raise ValueError(message)


def soc0(text):
    """The Android /sys/devices/soc0 attributes from the mainline soc0 device and its qcom_socinfo debugfs
    fields, which read the same SMEM socinfo words."""
    fields = re.findall(r'^(?:SOC0|SOCINFO) (\w+) (\S+)$', text, re.M)
    values = dict(fields)
    need(len(fields) == len(values) == 5 and values.keys() == {
        'soc_id', 'revision', 'hardware_platform', 'hardware_platform_subtype', 'platform_version'
    } and all(re.fullmatch(r'[0-9]+(?:\.[0-9]+)?' if key == 'revision' else r'[0-9]+', value)
              for key, value in fields), 'Missing or ambiguous SoC identity')
    platform, subtype = int(values['hardware_platform']), int(values['hardware_platform_subtype'])
    need(platform and platform in HW_PLATFORM, 'Unknown hardware platform')
    name = (QRD_SUBTYPE if platform == QRD else SUBTYPE).get(subtype)
    need(name is not None, f'Unknown platform subtype {subtype}')
    text = dict(hw_platform=HW_PLATFORM[platform], platform_subtype=name, platform_subtype_id=str(subtype),
                platform_version=str(int(values['platform_version'])), soc_id=values['soc_id'],
                revision=values['revision'])
    return {key: (value + '\n').encode() for key, value in text.items()}


def unpack(archive, root, rom):
    """Extract only canonical, bounded regular members into a fresh private directory."""
    info = archive.lstat()
    need(stat.S_ISREG(info.st_mode) and info.st_size <= stock.MAX_ARCHIVE, 'Invalid sensor archive')
    seen = set()
    remaining = stock.MAX_PACK
    with tarfile.open(archive, mode='r:') as source:
        for member in source:
            path = member.name
            need(stock.allowed(path, rom, member.isdir()) and path.casefold() not in seen
                 and len(seen) < stock.MAX_ENTRIES, 'Unexpected or duplicate sensor archive entry')
            seen.add(path.casefold())
            need((member.isdir() and member.size == 0 or member.type in (tarfile.REGTYPE, tarfile.AREGTYPE))
                 and not member.sparse and 0 <= member.size <= remaining, 'Invalid sensor file type or size')
            if member.isdir():
                continue
            remaining -= member.size
            target = root / path
            target.parent.mkdir(parents=True, exist_ok=True)
            data = source.extractfile(member).read(member.size)
            need(len(data) == member.size, 'Truncated sensor archive')
            with target.open('xb') as stream:
                stream.write(data)


def validate(blob, expected=None):
    """Match SensorsLoad.sl_check and sl_contents, also requiring the canonical parent tree."""
    need(32 <= len(blob) <= stock.MAX_PACK, 'Invalid sensor pack size')
    magic, count, names, size, checksum, reserved = struct.unpack_from('<8sIIQII', blob)
    start = 32 + count * 24
    end = start + names
    need(magic == b'SSCPACK1' and not reserved and size == len(blob) and 0 < count <= stock.MAX_ENTRIES
         and 0 < names <= 1 << 20 and end <= size and blob[end - 1] == 0
         and sum(blob[32:end]) & 0xffffffff == checksum, 'Invalid sensor pack header or checksum')
    files, directories, parents = {}, set(), {'/'}
    previous = ''
    body, cursor = end, 0
    for at in range(32, start, 24):
        offset, length, index, flags = struct.unpack_from('<QQII', blob, at)
        need(index == cursor and index < names and flags <= 1, 'Invalid sensor pack entry')
        stop = blob.index(0, start + index, end)
        raw = blob[start + index:stop]
        cursor = stop + 1 - start
        path = raw.decode()
        need(path.startswith('/') and path > previous and len(raw) < 256
             and (path == '/' or stock.relative(path[1:])), 'Invalid sensor pack path')
        previous = path
        if flags:
            need(not offset and not length, 'Invalid sensor pack directory')
            directories.add(path)
        else:
            need(offset == body and length <= size - offset, 'Invalid sensor pack range')
            files[path] = blob[offset:offset + length]
            body += length
            parents.update(str(p) for p in PurePosixPath(path).parents)
    need(cursor == names and body == size and directories == parents and directories.isdisjoint(files),
         'Invalid sensor pack layout')
    need(files.get('/' + stock.VENDOR + 'sns_reg_config')
         and (files.get('/' + stock.ODM + 'json.lst') or
              (files.get('/odm/etc/sensor/config/json_list') and files.get('/' + stock.VENDOR + 'config/json.lst')))
         and any(path.startswith('/mnt/vendor/persist/sensors/registry/registry/') for path in files)
         and {p[len(SOC):] for p in files if p.startswith(SOC)} == set(ATTRS),
         'Incomplete sensor pack')
    if expected is not None:
        need(all(files[SOC + key] == value for key, value in expected.items()), 'Wrong sensor pack identity')
    return hashlib.sha256(blob).hexdigest()


def check_stage(stage):
    need(not any(p.is_symlink() for p in (stage, *stage.parents))
         and not stage.resolve().is_relative_to(REPO), 'Choose a private sensor stage outside the checkout')


def staged_pack(stage, expected):
    """Read the exact generation recorded by install, without following a replacement link."""
    check_stage(stage)
    try:
        blob = stock.read_file(stage, Path(PACK).name, stock.MAX_PACK)
    except OSError as error:
        raise ValueError('Missing or unsafe staged sensor pack') from error
    need(validate(blob) == expected, 'Staged sensor pack differs from the recorded SHA-256')
    return blob


def build(text, stage, *, allow_unpinned_rom_sensors=False, live_rom=False):
    """Publish a checked pack only after the entire private capture validates."""
    check_stage(stage)
    attrs = soc0(text)
    with tempfile.TemporaryDirectory(dir=stage) as temporary:
        root = Path(temporary)
        unpack(stage / 'persist.tar', root / 'persist', False)
        (root / 'soc0').mkdir()
        for name, value in attrs.items():
            (root / 'soc0' / name).write_bytes(value)
        archive = stage / 'rom.tar'
        if archive.exists() or archive.is_symlink():
            unpack(archive, root / 'rom', True)
            rom = ['--odm-config', root / 'rom' / stock.ODM, '--vendor-dir', root / 'rom' / stock.VENDOR]
            plural = True
        else:
            need(ROM.is_dir() and not ROM.is_symlink(), 'Missing tablet rom.tar and local Xiaomi sensor configuration')
            rom = ['--rom-config', ROM]
            # Only the legacy singular configuration uses json_list without json.lst.
            plural = not (ROM / 'odm-config/json_list').is_file() or (ROM / 'odm-config/json.lst').exists()
        pending = root / 'piano-sensors.pack'

        def generate(strict):
            manifest = ['--manifest', MANIFEST] if strict else []
            return subprocess.run([sys.executable, '-IB', GENERATOR, *rom, *manifest, '--persist', root / 'persist/sensors',
                                   '--soc0', root / 'soc0', '--out', pending],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

        if plural and allow_unpinned_rom_sensors:
            print('WARNING Using an unpinned stock sensor configuration', flush=True)
        result = generate(plural and not allow_unpinned_rom_sensors)
        if (result.returncode and live_rom and archive.exists() and not allow_unpinned_rom_sensors
                and result.stdout.strip() in ('Sensor ROM size or SHA-256 mismatch',
                                              'Sensor files do not match the manifest',
                                              'Duplicate or unexpected sensor manifest path')):
            print('NOTICE Live ROM sensors differ from the reference manifest. '
                  'Using --allow-unpinned-rom-sensors for this validated tablet archive.', flush=True)
            result = generate(False)
        need(result.returncode == 0, 'Sensor pack: ' + result.stdout.strip())
        digest = validate(stock.read_file(root, pending.name, stock.MAX_PACK), attrs)
        with pending.open('rb') as stream:
            need(hashlib.file_digest(stream, 'sha256').hexdigest() == digest, 'Sensor pack readback mismatch')
        pack = stage / pending.name
        os.replace(pending, pack)
        print(result.stdout.strip(), flush=True)
        return pack
