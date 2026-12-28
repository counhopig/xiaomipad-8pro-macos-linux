# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Metadata and allowlists for read-only piano stock collection (no stock bytes)."""
import hashlib
import os
from pathlib import Path
import re
import stat
import struct
import sys
import tomllib

PROFILE = Path(__file__).resolve().parents[1] / 'pins/stock-piano.toml'
MAX_PACK = 4 << 20
MAX_ENTRIES = 8192
# Allow one block of data padding and one ustar header per entry, plus tar record padding.
MAX_ARCHIVE = MAX_PACK + MAX_ENTRIES * 1024 + 10240
ODM = 'odm/etc/sensors/config/'
VENDOR = 'vendor/etc/sensors/'
REGISTRY = 'sensors/registry/'
OPTIONAL = ('sns_reg_version', 'parsed_file_list.csv', 'file1', 'file2')
VENDOR_FILES = ('sns_reg_config', 'sns_odp_config', 'hals.conf')
SOURCE_ROOTS = dict(vendor_a='firmware/', odm_a='firmware/', modem_a='image/peach/', bluetooth_a='image/')


def need(condition, reason):
    if not condition:
        raise ValueError(reason)


def relative(path):
    return (isinstance(path, str) and len(path.encode()) < 255 and '\\' not in path
            and path.isprintable() and all(p not in ('', '.', '..') for p in path.split('/')))


def allowed(path, rom, directory=False):
    if not relative(path):
        return False
    if rom:
        if directory:
            return any(root.startswith(path + '/') for root in (ODM, VENDOR + 'config/'))
        if path == ODM + 'json.lst' or path in (VENDOR + n for n in VENDOR_FILES):
            return True
        prefix, _, leaf = path.rpartition('/')
        return prefix + '/' in (ODM, VENDOR + 'config/') and bool(re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.-]*\.json', leaf))
    if directory and (REGISTRY + 'registry/').startswith(path + '/'):
        return True
    return path.startswith(REGISTRY + 'registry/') or (not directory and path in (REGISTRY + n for n in OPTIONAL))


def pin(row):
    need(type(row['bytes']) is int and 0 < row['bytes'] <= 16 << 20
         and re.fullmatch('[0-9a-f]{64}', row['sha256']), 'Invalid stock size or digest')


def load(path=PROFILE):
    with path.open('rb') as source:
        doc = tomllib.load(source)
    need(doc['schema'] == 1 and doc['board'] == 'piano', 'Wrong stock schema or board')
    outputs = set()
    for row in doc['firmware']:
        pin(row)
        need(row['profile'] in doc['profiles'] and row['format'] in
             ('elf', 'gmu', 'adreno_fw', 'novatek_fw', 'fs19xx_fsm', 'raw', 'text')
             and type(row['min_bytes']) is type(row['max_bytes']) is int
             and 0 < row['min_bytes'] <= row['bytes'] <= row['max_bytes'] <= 16 << 20,
             'Invalid firmware format or bounds')
        for variant in row.get('variants', ()):
            pin(variant)
            need(variant['profile'] in doc['profiles'] and row['min_bytes'] <= variant['bytes'] <= row['max_bytes'],
                 'Invalid firmware variant')
        part, source, output = row['partition'], row['source'], row['output']
        need(part in SOURCE_ROOTS and relative(source) and source.startswith(SOURCE_ROOTS[part])
             and relative(output) and output.casefold() not in outputs and row['consumer'] and row['profile']
             and type(row['required']) is bool and row['region'] in ('any', 'CN')
             and row['panel'] in ('any', 'BOE', 'CSOT'), 'Invalid firmware mapping')
        outputs.add(output.casefold())
        if row['region'] == 'CN':
            variant = row['global_variant']
            pin(variant)
            need(part == 'modem_a' and source == 'image/peach/bd_p81.elf' and variant['region'] == 'GL' and not variant['qualified']
                 and variant['source'] == 'image/peach/bd_p81gl.elf', 'Unknown WLAN variant')
    files = doc['sensors']['files']
    names = {row['path'].casefold() for row in files}
    need(len(outputs) == 17 and len(files) == len(names) == 66 and ODM + 'json.lst' in names
         and VENDOR + 'sns_reg_config' in names and sum(f['bytes'] for f in files) <= MAX_PACK,
         'Incomplete reference profile')
    for row in files:
        pin(row)
        need(allowed(row['path'], True), 'Invalid sensor mapping')
    return doc


def mount_id(fd):
    # st_dev alone misses bind mounts on the same filesystem.
    if sys.platform == 'linux':
        for line in Path(f'/proc/self/fdinfo/{fd}').read_text().splitlines():
            if line.startswith('mnt_id:'):
                return int(line.split()[1])
        raise ValueError('Missing stock mount identity')
    return os.fstat(fd).st_dev


def read_file(root, path, limit):
    """Walk each component below a trusted mount, without following links or crossing mounts."""
    need(relative(path), 'Invalid stock path')
    fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        device = mount_id(fd)
        parts = path.split('/')
        for i, component in enumerate(parts):
            last = i == len(parts) - 1
            flags = os.O_RDONLY | os.O_NOFOLLOW | (os.O_NONBLOCK if last else os.O_DIRECTORY)
            child = os.open(component, flags, dir_fd=fd)
            os.close(fd)
            fd = child
            info = os.fstat(fd)
            need(mount_id(fd) == device, 'Stock path crosses mounts')
        need(stat.S_ISREG(info.st_mode) and 0 <= info.st_size <= limit, 'Invalid stock file type or size')
        with os.fdopen(fd, 'rb', closefd=False) as stream:
            data = stream.read(info.st_size + 1)
        need(len(data) == info.st_size, 'Short or changing stock file')
        return data
    finally:
        os.close(fd)


def elf(data, *, mdt_limit=None):
    # The WLAN board file is a plain ELF. Signed MBNs require an inline MDT hash.
    if len(data) < 52 or data[:4] != b'\x7fELF' or data[4] not in (1, 2) or data[5:7] != b'\1\1':
        return False
    wide = data[4] == 2
    if wide and len(data) < 64:
        return False
    ph, = struct.unpack_from('<Q' if wide else '<I', data, 32 if wide else 28)
    header, stride, count = struct.unpack_from('<3H', data, 52 if wide else 40)
    if (header, stride) != ((64, 56) if wide else (52, 32)) or ph < header or not 0 < count <= 128:
        return False
    end = ph + count * stride
    if end > len(data) or (mdt_limit and count > 64):
        return False
    loads = []
    hash_range = None
    for at in range(ph, end, stride):
        if wide:
            kind, flags, offset, size = struct.unpack_from('<IIQ16xQ', data, at)
        else:
            kind, offset, size, flags = struct.unpack_from('<II8xI4xI', data, at)
        if size and offset + size > len(data):
            return False
        if at == ph:
            first_offset, headers = offset, size
        if (flags & (7 << 24)) == 2 << 24:
            # Use the complete first segment, which must cover the ELF and program
            # headers. PAS 9 has a 64 KiB cap and Adreno ZAP has one 4 KiB page.
            if (hash_range is not None or first_offset or headers < end or not size or offset < headers
                    or headers + size > (mdt_limit or 65536)):
                return False
            hash_range = offset, offset + size
        elif kind == 1 and size:
            loads.append((offset, offset + size))
    if not loads:
        return False
    if hash_range is None:
        return mdt_limit is None
    # The hash can precede or follow the loads in the program header table.
    hash_start, hash_end = hash_range
    return not any(hash_start < stop and start < hash_end for start, stop in loads)


def gmu(data):
    # A830GmuFirmware::parse, including metadata before data and the four GMU ranges.
    pos = requests = 0
    payload = nonzero = False
    for _ in range(64):
        if pos + 16 > len(data):
            return False
        addr, size, kind, value = struct.unpack_from('<4I', data, pos)
        pos += 16
        if not size:
            if payload:
                return False
            if kind in (1, 7):
                requests += 1
                if not value or addr + value > 1 << 32 or requests > 32:
                    return False
            continue
        if pos + size > len(data) or (addr | size) & 3 or not any(
                lo <= addr and addr + size <= hi for lo, hi in
                ((0, 0x4000), (0x4000, 0x1000000), (0x10004000, 0x10008000), (0x60000000, 0x80000000))):
            return False
        payload = True
        nonzero |= any(data[pos:pos + size])
        pos += size
        if pos == len(data):
            return nonzero
    return False


def novatek(data):
    # Mirror Nt36532::parseImage, including the cascaded header and overlay records.
    end = int.from_bytes(data[:4], 'little')
    if end < 0x30 or end > len(data) or end % 16:
        return False
    for stop in range(len(data) // 4096 * 4096, 0, -4096):
        if data[stop - 3:stop] in (b'NVT', b'MOD'):
            if sum(data[stop - 4096:stop - 4094]) != 255:
                return False
            break
    else:
        return False
    cascade = bool(data[0x20] & 2)
    count = (end // 2 - 0x30 + 15) // 16 + 1 if cascade else (end - 0x30) // 16
    overlay = data[0x28] & 15 if data[0x28] & 16 else 0
    if count < 0 or count + overlay > 30:
        return False
    for pos in (0, 12):
        offset, _, size = struct.unpack_from('<3I', data, pos)
        if not size or offset + (size + 4) // 4 * 4 > len(data):
            return False
    dlm = offset
    header = False
    for i in range(count + overlay):
        if i >= count:
            pos = dlm + (i - count) * 16
        elif not header:
            pos = 0x30 + i * 16
        elif cascade:
            pos = end - 16
        if pos + 16 > len(data):
            return False
        size, offset = struct.unpack_from('<II', data, pos + 4)
        if offset + size > len(data):
            return False
        header |= bool(size and offset < end)
    return True


def valid_format(row, data):
    fmt = row['format']
    if fmt == 'elf':
        if row['output'].endswith('.mbn'):
            return elf(data, mdt_limit=4096 if row['consumer'] == 'Sm8750Gpu' else 65536)
        return elf(data)
    if fmt == 'gmu':
        return gmu(data)
    if fmt == 'adreno_fw':
        # Stock SQE/AQE have a zero first word. The first payload word is the version.
        return len(data) % 4 == 0 and any(data[4:8])
    if fmt == 'novatek_fw':
        return novatek(data)
    if fmt == 'fs19xx_fsm':
        size, expected = struct.unpack_from('<HH', data, 22)
        crc = 0
        for b in data[26:]:
            crc ^= b
            for _ in range(8):
                crc = (crc >> 1) ^ (0xa001 if crc & 1 else 0)
        count = int.from_bytes(data[26:28], 'little')
        return size == len(data) and expected == crc and count > 0 and 28 + count * 4 <= len(data)
    if fmt == 'text':
        text = data.decode('utf-8')
        return bool(text.strip()) and all(c.isprintable() or c in '\r\n\t' for c in text)
    if row['consumer'] == 'WN8030':
        length, checksum = struct.unpack_from('<II', data, 0x7ff0)
        return (data[0x7fc0:0x7fc7] == b'NANO IC' and 0 < length <= 65536 and not length % 4
                and 0x8000 + length <= len(data) and sum(data[0x8000:0x8000 + length]) == checksum)
    if row['consumer'] == 'Sm8750Bluetooth':
        return data[0] == 2 and int.from_bytes(data[1:4], 'little') == len(data) - 4
    return fmt == 'raw' and any(data)


def identify(row, data):
    digest = hashlib.sha256(data).hexdigest()
    if 'format' not in row:
        need((len(data), digest) == (row['bytes'], row['sha256']), 'Stock firmware differs from its pin')
    else:
        need(row['min_bytes'] <= len(data) <= row['max_bytes'] and valid_format(row, data),
             f"Invalid stock format or size for {row['output']}")
    for item in (row, *row.get('variants', ())):
        if (len(data), digest) == (item['bytes'], item['sha256']):
            return dict(size=len(data), sha256=digest, profile=item.get('profile', 'pinned'))
    return dict(size=len(data), sha256=digest, profile='owner-stock')


def firmware(root, row, hwc=''):
    limit = row.get('max_bytes', row['bytes'])
    variant = row.get('global_variant')
    region = (hwc or '').upper()
    if variant and region not in ('', 'UNKNOWN'):
        selected = row if region == 'CN' else variant
        data = read_file(root, selected['source'], limit)
    else:
        try:
            data = read_file(root, row['source'], limit)
        except FileNotFoundError:
            if not variant:
                raise
            data = read_file(root, variant['source'], limit)
    identify(row, data)
    return data


def inventory(files):
    return dict(schema=1, board='piano', files={e['path']: e['sha256'] for e in files},
                sizes={e['path']: e['size'] for e in files})
