# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read single-device Android LP 10.0–10.2 metadata without extracting super.
Layout and sector units follow AOSP fs_mgr/liblp/include/liblp/metadata_format.h.
Only the selected slot's primary and backup are relevant after a completed OTA.
"""
from dataclasses import dataclass
from hashlib import sha256
import re
from struct import Struct, unpack_from

ATTR_READONLY = 0x1
ATTR_SLOT_SUFFIXED = 0x2
ATTR_UPDATED = 0x4
ATTR_DISABLED = 0x8
ALLOWED_ATTRS = ATTR_READONLY | ATTR_UPDATED

SECTOR = 512
PAGE = 4096
HEADER = 3 * PAGE  # reserved sector area and two geometry blocks
GEOMETRY = Struct('<II32sIII')
TABLES = (Struct('<36s4I'), Struct('<QIQI'), Struct('<36sIQ'), Struct('<QIIQ36sI'))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def checked(data, offset):
    digest = sha256(data[:offset] + bytes(32) + data[offset + 32:]).digest()
    require(data[offset:offset + 32] == digest, 'LP metadata checksum mismatch')


def parse_geometry(data):
    require(len(data) >= GEOMETRY.size, 'Truncated LP geometry')
    magic, size, _, maximum, slots, block = GEOMETRY.unpack_from(data)
    require(magic == 0x616c4467 and size == GEOMETRY.size, 'Invalid LP geometry')
    checked(data[:size], 8)
    # Piano uses 64 KiB slots. Cap hostile metadata before allocating a read buffer.
    require(0 < maximum <= 4 << 20 and maximum % SECTOR == 0 and 1 <= slots <= 3
            and SECTOR <= block <= 65536 and block & (block - 1) == 0, 'Invalid LP geometry bounds')
    return maximum, slots, block


def name(raw):
    value = raw.rstrip(b'\0').decode('ascii')
    require(re.fullmatch('[a-zA-Z0-9_.-]+', value), 'Invalid LP name')
    return value


def is_snapshot_name(value):
    return re.search('cow|snapshot', value, re.I) is not None


@dataclass(frozen=True)
class Partition:
    name: str
    extents: tuple  # physical sector, sector count in LP order

    @property
    def size(self):
        return sum(count for _, count in self.extents) * SECTOR

    @property
    def offset(self):
        require(len(self.extents) == 1, 'Fragmented partition requires device mapper')
        return self.extents[0][0] * SECTOR

    def linear(self):
        start = 0
        for physical, count in self.extents:
            yield start, count, physical
            start += count

    def dm_table(self, device):
        return [f'{start} {count} linear {device} {physical}' for start, count, physical in self.linear()]


def parse_metadata(data, geometry, device_size, slot):
    return _parse_metadata(data, geometry, device_size, slot, False)


def _parse_metadata(data, geometry, device_size, slot, cow_only):
    maximum, slots, block = geometry
    require(slot in ('a', 'b') and 'ab'.index(slot) < slots, 'Invalid LP slot')
    require(len(data) >= 128, 'Truncated LP header')
    magic, major, minor, size, _, length, checksum = unpack_from('<IHHI32sI32s', data)
    require(magic == 0x414c5030 and major == 10 and minor <= 2
            and size == (256 if minor == 2 else 128) and size + length <= min(maximum, len(data)),
            'Invalid LP header')
    checked(data[:size], 12)
    # VIRTUAL_AB_DEVICE is a capability. OVERLAYS_ACTIVE and unknown flags are unsupported.
    if minor == 2:
        require(unpack_from('<I', data, 128)[0] & ~1 == 0 and not any(data[132:256]), 'Unsupported LP flags')
    area = data[size:size + length]
    require(sha256(area).digest() == checksum, 'LP table checksum mismatch')
    tables = []
    cursor = 0
    for i, layout in enumerate(TABLES):
        offset, count, stride = unpack_from('<3I', data, 80 + i * 12)
        end = offset + count * stride
        require(offset == cursor and stride == layout.size and count <= 8192 and end <= length,
                'Invalid LP table descriptor')
        tables.append(list(layout.iter_unpack(area[offset:end])))
        cursor = end
    partitions, extents, groups, devices = tables
    require(cursor == length and len(devices) == 1, 'External or ambiguous LP block devices')
    first, alignment, skew, capacity, label, flags = devices[0]
    require(name(label) == 'super' and not flags and capacity == device_size and capacity % block == 0
            and HEADER + 2 * slots * maximum <= first * SECTOR < capacity and not skew
            and (not alignment or alignment % block == 0), 'Invalid LP block device bounds')
    limits = {}
    used = [0] * len(groups)
    for label, flags, limit in groups:
        group = name(label)
        require(not flags and group not in limits and limit <= capacity, 'Invalid LP group')
        limits[group] = limit
    cow_sectors = []
    spans = []
    assigned = set()
    result = {}
    for label, attrs, index, count, group in partitions:
        key = name(label)
        require(key not in result and key not in ('vendor', 'odm') and attrs & ~ALLOWED_ATTRS == 0
                and group < len(groups) and index + count <= len(extents), 'Invalid LP partition or snapshot')
        group_name = name(groups[group][0])
        # Completed Virtual A/B updates can leave empty COW groups and placeholders.
        if not cow_only and (is_snapshot_name(key) or is_snapshot_name(group_name)):
            require(count == 0, 'Unfinished LP snapshot')
        if group_name.endswith(('_a', '_b')):
            require(key.removesuffix('-cow').endswith(group_name[-2:]), 'LP group slot mismatch')
        rows = []
        for i in range(index, index + count):
            sectors, target, physical, source = extents[i]
            require(i not in assigned and not target and not source and sectors and physical >= first
                    and (physical + sectors) * SECTOR <= capacity and not sectors * SECTOR % block
                    and not physical * SECTOR % (alignment or block), 'Invalid or unsupported LP extent')
            assigned.add(i)
            spans.append((physical, physical + sectors))
            rows.append((physical, sectors))
        result[key] = Partition(key, tuple(rows))
        if cow_only and group_name == 'cow' and re.fullmatch('.+-cow', key) and rows:
            cow_sectors.append(rows[0][0])
        used[group] += result[key].size
        require(not limits[group_name] or used[group] <= limits[group_name], 'LP group limit exceeded')
    spans.sort()
    require(len(assigned) == len(extents) and all(a[1] <= b[0] for a, b in zip(spans, spans[1:])),
            'Unowned or overlapping LP extents')
    selected = {}
    for root in ('vendor', 'odm'):
        key = root + '_' + slot
        require(key in result and result[key].size, 'No logical partition for selected slot')
        selected[root] = result[key]
    return cow_sectors if cow_only else selected


def read_super(stream, slot):
    """Read bounded metadata from a seekable raw block device or a synthetic image."""
    return _read_super(stream, slot, False)


def diagnostic_cow_sectors(stream, slot):
    """Return only header locations, never installable mappings."""
    return _read_super(stream, slot, True)


def _read_super(stream, slot, cow_only):
    def read(offset, size):
        stream.seek(offset)
        data = stream.read(size)
        require(len(data) == size, 'Short LP metadata read')
        return data

    geometry = parse_geometry(read(PAGE, PAGE))
    require(geometry == parse_geometry(read(2 * PAGE, PAGE)), 'LP geometry copies disagree')
    maximum, slots, _ = geometry
    require(slot in ('a', 'b') and 'ab'.index(slot) < slots, 'No metadata for selected LP slot')
    offset = HEADER + 'ab'.index(slot) * maximum
    primary = read(offset, maximum)
    backup = read(offset + slots * maximum, maximum)
    devices = _parse_metadata(primary, geometry, stream.seek(0, 2), slot, cow_only)
    # Padding past the authenticated tables may differ between liblp writes.
    end = unpack_from('<I', primary, 8)[0] + unpack_from('<I', primary, 44)[0]
    require(primary[:end] == backup[:end], 'LP primary and backup disagree')
    return devices


def filesystem(first_page):
    require(len(first_page) == PAGE, 'Truncated logical superblock')
    erofs = first_page[1024:1028] == b'\xe2\xe1\xf5\xe0'
    ext4 = first_page[1080:1082] == b'\x53\xef'
    require(erofs != ext4, 'Unknown or ambiguous filesystem')
    return 'erofs' if erofs else 'ext4'
