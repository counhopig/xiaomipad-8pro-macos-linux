# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 yzddmr6
# Origin: https://github.com/yzddmr6/onepluspad-2pro-mainline
# 0d1d32e870c94e5aff06f5b5b01aa5f3372ceaaf, tools/prepare-dualboot.py (adapted).
"""Read sgdisk reports and plan the supported board layouts. No device IO."""
import importlib.util
import os
import re
import runpy
import tomllib
from dataclasses import dataclass, replace
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


def _load_layout_defs():
    path = REPO / 'boot/menu/layouts.py'
    spec = importlib.util.spec_from_file_location('_piano_shared_layouts', path)
    if spec is None or spec.loader is None:
        raise ImportError(f'Cannot load shared layout definitions from {path}')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


_LAYOUT_DEFS = _load_layout_defs()
CFG = tomllib.loads(((REPO / 'boards' / os.environ.get('BOARD', 'piano') / 'board.toml')).read_text())['installer']
SECTOR = CFG['sector_bytes']
MIB = 1024 ** 2
GIB = 1024 ** 3
ALIGN = CFG['alignment_bytes'] // SECTOR
PROTECTED_COUNT = len(CFG['protected'])
USERDATA_NUMBER = PROTECTED_COUNT + 1
MIN_DISK_SECTORS = 180 * GIB // SECTOR
DISK_PRESETS = {256: 60817408, 512: CFG['disk_sectors']}
APFS = '7C3457EF-0000-11AA-AA11-00306543ECAC'
EFI = 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B'
LINUX = '0FC63DAF-8483-4772-8E79-3D69D8477DE4'
ANDROID = '1B81E7E6-F50D-419B-A739-2AEEF8DA3335'
# Project-defined fixed GPT type GUID for the dedicated macOS NVRAM partition (RFC 4122 v4).
NVRAM = '7E0056A9-C6BC-4A77-BDBA-D5535F1C827B'
ESP_NAME = _LAYOUT_DEFS.ESP_NAME
NVRAM_NAME = _LAYOUT_DEFS.NVRAM_NAME
LINUX_ROOTFS_NAME = _LAYOUT_DEFS.LINUX_ROOTFS_NAME
MACOS_NAME = _LAYOUT_DEFS.MACOS_NAME
LAYOUT_SYSTEMS = _LAYOUT_DEFS.LAYOUTS
LAYOUTS = tuple(LAYOUT_SYSTEMS)
TYPES = {'userdata': ANDROID, LINUX_ROOTFS_NAME: LINUX, 'linux_data': LINUX,
         ESP_NAME: EFI, NVRAM_NAME: NVRAM, MACOS_NAME: APFS}


def need(condition, message):
    if not condition:
        raise ValueError(message)


def align(n):
    return (n + ALIGN - 1) // ALIGN * ALIGN


@dataclass(frozen=True)
class Partition:
    number: int
    first: int
    last: int
    name: str
    kind: str
    guid: str
    flags: str = '0000000000000000'

    @property
    def size(self):
        return (self.last - self.first + 1) * SECTOR


@dataclass
class Table:
    sectors: int
    last: int
    guid: str
    parts: list

    def part(self, name):
        found = [p for p in self.parts if p.name == name]
        need(len(found) == 1, f'Expected exactly one {name} partition')
        return found[0]


def parse(text):
    """Accept print + info records, optionally followed by a lsblk capture."""
    def field(pattern, source=text):
        match = re.search(pattern, source, re.M)
        need(match is not None, f'Missing sgdisk field: {pattern}')
        return match[1]
    sectors = int(field(r'Disk \S+: (\d+) sectors'))
    sector = int(field(r'Sector size \(logical/physical\): (\d+)/'))
    need(sector == SECTOR, 'Expected 4096-byte logical sectors')
    last = int(field(r'last usable sector is (\d+)'))
    guid = field(r'Disk identifier \(GUID\): ([A-Fa-f0-9-]+)').upper()
    rows = re.findall(r'^\s*(\d+)\s+(\d+)\s+(\d+)\s+.*?\s+[0-9A-Fa-f]{4}\s+(\S+)\s*$', text, re.M)
    infos = {}
    for match in re.finditer(r'Partition GUID code: ([\s\S]*?)(?=Partition GUID code:|\Z)', text):
        info = 'Partition GUID code: ' + match[1]
        name = field(r"Partition name: '([^']+)'", info)
        infos[name] = (field(r'Partition GUID code: ([A-Fa-f0-9-]+)', info).upper(),
                       field(r'Partition unique GUID: ([A-Fa-f0-9-]+)', info).upper(),
                       field(r'Attribute flags: ([A-Fa-f0-9]+)', info))
    # Recorded lsblk output can supply identities for the protected prefix.
    disk_name = re.escape(Path(CFG['disk']).name)
    for line in text.splitlines():
        m = re.search(rf'\b({disk_name}\d+)\s+\d+\s+4096\s+(\S+)\s+([a-fA-F0-9-]{{36}})\s+([a-fA-F0-9-]{{36}})', line)
        if m and m[2] not in infos:
            infos[m[2]] = (m[3].upper(), m[4].upper(), '0000000000000000')
    parts = []
    for n, start, end, name in rows:
        need(name in infos, f'Missing partition identity for {name}')
        parts.append(Partition(int(n), int(start), int(end), name, *infos[name]))
    return Table(sectors, last, guid, parts)


def _protected_ab_pairs():
    """Return {base: (fixed_a, fixed_b)} for protected _a/_b pairs whose GPT type GUIDs differ."""
    by_name = {fixed['name']: fixed for fixed in CFG['protected']}
    pairs = {}
    for name, fixed_a in by_name.items():
        if name.endswith('_a'):
            fixed_b = by_name.get(name[:-2] + '_b')
            if fixed_b is not None and fixed_a['type'] != fixed_b['type']:
                pairs[name[:-2]] = (fixed_a, fixed_b)
    return pairs


def validate(table):
    need(table.sectors >= MIN_DISK_SECTORS and table.last == table.sectors - 6,
         'Only supported UFS disk geometries (>= 256 GB) are accepted')
    need([p.number for p in table.parts] == list(range(1, len(table.parts) + 1)), 'Unexpected partition numbering')
    need(len({p.name for p in table.parts}) == len(table.parts), 'Duplicate partition names')
    protected_by_name = {}
    for part, fixed in zip(table.parts, CFG['protected']):
        need((part.number, part.first, part.last, part.name) ==
             (fixed['number'], fixed['first'], fixed['last'], fixed['name']),
             f'Protected partition {part.number} differs from the supported layout')
        protected_by_name[part.name] = part
    # Qualcomm bootctrl swaps active/inactive Type GUIDs across protected _a/_b pairs on OTA slot switches.
    paired = set()
    for _, (fixed_a, fixed_b) in _protected_ab_pairs().items():
        name_a, name_b = fixed_a['name'], fixed_b['name']
        if name_a in protected_by_name and name_b in protected_by_name:
            pair = (protected_by_name[name_a].kind, protected_by_name[name_b].kind)
            expected = (fixed_a['type'], fixed_b['type'])
            swapped = (fixed_b['type'], fixed_a['type'])
            need(pair in (expected, swapped),
                 f'Protected partition pair {name_a}/{name_b} differs from the supported layout')
            paired.update((name_a, name_b))
    for part, fixed in zip(table.parts, CFG['protected']):
        if part.name not in paired:
            need(part.kind == fixed['type'],
                 f'Protected partition {part.number} differs from the supported layout')
    need(len(table.parts) >= USERDATA_NUMBER, 'Missing userdata')
    data = table.part('userdata')
    need(data.number == USERDATA_NUMBER and data.first == CFG['userdata_first_lba'] and data.kind == ANDROID,
         'userdata identity or start differs')
    for a, b in zip(table.parts, table.parts[1:]):
        need(a.first <= a.last < b.first, 'Overlapping or out-of-order partitions')
    need(table.parts[-1].last <= table.last, 'Partition exceeds the disk')
    tail = table.parts[USERDATA_NUMBER:]
    names = [p.name for p in tail]
    if not tail:
        need(data.last == table.last, 'Unrecognized stock userdata length')
        return 'stock'
    macos = [ESP_NAME, NVRAM_NAME, MACOS_NAME]
    need(names in [[LINUX_ROOTFS_NAME, 'linux_data'], macos, [LINUX_ROOTFS_NAME, 'linux_data', *macos]],
         'Unrecognized partition layout')
    need(data.size % GIB == 0 and CFG['android_gib'] * GIB <= data.size,
         'Unrecognized Android allocation')
    need(tail[0].first == align(data.last + 1) and tail[-1].last == table.last,
         'Unrecognized layout endpoints')
    for i, part in enumerate(tail):
        need(part.kind == TYPES[part.name], f'Wrong type for {part.name}')
        need(part.first % ALIGN == 0, f'Unaligned {part.name}')
        if i:
            need(part.first == tail[i-1].last + 1, 'Gaps in system allocation')
    if names[0] == LINUX_ROOTFS_NAME:
        need(tail[0].size == CFG['linux_root_gib'] * GIB, 'Unexpected Linux root size')
    if ESP_NAME in names:
        need(table.part(ESP_NAME).size == GIB, 'Unexpected ESP size')
        need(table.part(NVRAM_NAME).size == CFG['macos_nvram_mib'] * MIB, 'Unexpected NVRAM size')
        need(table.part(MACOS_NAME).size >= CFG['macos_gib'] * GIB, 'Unexpected macOS size')
    if names == [LINUX_ROOTFS_NAME, 'linux_data']:
        return 'linux'
    if names[0] == LINUX_ROOTFS_NAME:
        need(table.part('linux_data').size >= ALIGN * SECTOR, 'Unrecognized three-system allocation')
        return 'linux-macos'
    return 'macos'


def plan(table, layout, disk_bytes, *, android_gib=None, linux_gib=None):
    """DISK_BYTES: the system disk the macos partition stores (0 to size the partition only)."""
    validate(table)
    need(layout in LAYOUT_SYSTEMS, 'Unknown requested layout')
    nvram_bytes = CFG['macos_nvram_mib'] * MIB
    need(nvram_bytes > 0 and nvram_bytes % (ALIGN * SECTOR) == 0, 'Invalid NVRAM size')
    android_gib = CFG['android_gib'] if android_gib is None else android_gib
    need(isinstance(android_gib, int) and android_gib >= CFG['android_gib'],
         f'android-gib must be at least {CFG["android_gib"]} GiB')
    user_last = CFG['userdata_first_lba'] + android_gib * GIB // SECTOR - 1
    need(user_last < table.last, 'Android allocation exceeds disk')
    user = replace(table.part('userdata'), last=user_last)
    cursor = align(user.last + 1)
    parts = table.parts[:PROTECTED_COUNT] + [user]
    def add(name, blocks):
        nonlocal cursor
        need(blocks > 0 and cursor + blocks - 1 <= table.last, f'No room for {name}')
        parts.append(Partition(len(parts) + 1, cursor, cursor + blocks - 1, name, TYPES[name], ''))
        cursor += blocks
    if 'linux' in LAYOUT_SYSTEMS[layout]:
        root_blocks = CFG['linux_root_gib'] * GIB // SECTOR
        if linux_gib is not None:
            need(isinstance(linux_gib, int) and linux_gib >= CFG['linux_root_gib'] + 8,
                 f'linux-gib must be at least {CFG["linux_root_gib"] + 8} GiB')
            linux_blocks = align(linux_gib * GIB // SECTOR)
        else:
            linux_blocks = ((table.last + 1 - cursor + ALIGN) // (2 * ALIGN)) * ALIGN
        add(LINUX_ROOTFS_NAME, root_blocks)
        add('linux_data', linux_blocks - root_blocks)
    else:
        need(linux_gib is None, '--linux-gib applies only to layouts with Linux')
    add(ESP_NAME, GIB // SECTOR)
    add(NVRAM_NAME, nvram_bytes // SECTOR)
    add(MACOS_NAME, table.last + 1 - cursor)
    need(parts[-1].size >= CFG['macos_gib'] * GIB, f'The macos partition needs at least {CFG["macos_gib"]} GiB')
    blocks = (disk_bytes + SECTOR - 1) // SECTOR
    required = SECTOR * (1 + (blocks + 32767) // 32768 + blocks)
    need(parts[-1].size >= required, f'The system disk store needs {required} bytes; partition has {parts[-1].size}')
    return Table(table.sectors, table.last, table.guid, parts)


def stock(table):
    """TABLE as a tablet leaves the factory: userdata last, to the end of the disk."""
    return replace(table, parts=table.parts[:PROTECTED_COUNT] + [replace(table.part('userdata'), last=table.last)])


def keep_partitions(old, new):
    """NEW for an installation that keeps Android and Linux: OLD as it is, unique GUIDs and attributes included; refused
    when NEW would move or change any partition."""
    where = lambda p: (p.number, p.first, p.last, p.name, p.kind)
    parts = []
    for p in new.parts:
        o = old.parts[p.number - 1] if p.number <= len(old.parts) else None
        need(o and where(o) == where(p),
             f'Keeping Android and Linux needs partition {p.number} ({p.name}) at {p.first}-{p.last}, where this tablet '
             f'has {f"{o.name} at {o.first}-{o.last}" if o else "none"}; pass the --android-gib and --linux-gib of its '
             'installation with a bundle built for them, or install without --keep-android-linux')
        parts.append(o)
    return replace(new, parts=parts)


def commands(old, new):
    """Use the distribution GPT writer; rewrite the entries from the first one after the protected prefix that
    changes, with the identity and flags NEW gives them. None when the table stays as it is."""
    same = PROTECTED_COUNT
    while same < min(len(old.parts), len(new.parts)) and old.parts[same] == new.parts[same]:
        same += 1
    if same == len(old.parts) == len(new.parts):
        return None
    cmd = ['sgdisk', '--set-alignment=1']
    cmd += [f'--delete={p.number}' for p in old.parts[same:]]
    for p in new.parts[same:]:
        cmd += [f'--new={p.number}:{p.first}:{p.last}', f'--typecode={p.number}:{p.kind}',
                f'--change-name={p.number}:{p.name}', f'--attributes={p.number}:=:0x{p.flags}']
        if p.guid:
            cmd += [f'--partition-guid={p.number}:{p.guid}']
    return cmd + [CFG['disk']]


def show(table):
    print('Number  First LBA      Last LBA       Bytes           Name')
    for p in table.parts:
        print(f'{p.number:6}  {p.first:13}  {p.last:13}  {p.size:14}  {p.name}')


def macos_bytes(layout, *, disk_sectors=None, last_usable_lba=None, android_gib=None, linux_gib=None):
    """The size of the macos partition an install layout gives a disk of DISK_SECTORS, in bytes."""
    sectors = CFG['disk_sectors'] if disk_sectors is None else disk_sectors
    last = (CFG['last_usable_lba'] if disk_sectors is None else sectors - 6) if last_usable_lba is None else last_usable_lba
    parts = [Partition(p['number'], p['first'], p['last'], p['name'], p['type'], '')
             for p in CFG['protected']]
    parts.append(Partition(USERDATA_NUMBER, CFG['userdata_first_lba'], last, 'userdata', ANDROID, ''))
    table = Table(sectors, last, '', parts)
    return plan(table, layout, 0, android_gib=android_gib, linux_gib=linux_gib).part(MACOS_NAME).size


def disk_capacity_mib(layout, **sizes):
    """The size of the system disk whose store fills the macos partition of an install layout, in MiB."""
    return runpy.run_path(str(REPO / 'image/system_disk.py'))['store_pages'](macos_bytes(layout, **sizes)) * SECTOR // MIB
