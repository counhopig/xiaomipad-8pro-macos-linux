# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline Goodix assets. All ROM paths are relative to private read-only mounts."""
from contextlib import ExitStack, contextmanager
import os
import re
import shutil
import stat
from struct import iter_unpack, unpack_from

from snapshot_diag import opened

LIMIT = 64 << 20  # PIANO_FP_IMAGE_MAX, also cap individual library reads
SYMBOLS = 1 << 20  # bound dynamic table walks in the RAM worker
VERSION, TA = 'fingerprint_version', 'gfpia.mdt'
MODELS = {b'__asp_CAP_S_2_bin': ('cap-s-2.bin', rb'__asp_.*_bin'),
          b'DLWeightLightDubaiU4_12_10_14MisTouch': ('mistouch.bin', rb'.*MisTouch.*')}


def check(ok):
    if not ok:
        raise ValueError('Invalid fingerprint assets')


@contextmanager
def directory(path):
    with ExitStack() as stack:
        fd = stack.enter_context(opened(None, path.anchor or '.', True))
        for part in path.parts[bool(path.anchor):]:
            fd = stack.enter_context(opened(fd, part, True))
        yield fd


def entries(fd):
    with os.scandir(fd) as items:
        for i, item in enumerate(items):
            check(i < 65536)  # bound even a malformed firmware directory
            yield item.name


def read(parent, name, size=None):
    with opened(parent, name) as fd:
        info = os.fstat(fd)
        check(stat.S_ISREG(info.st_mode) and 0 < info.st_size <= LIMIT)
        check(size is None or size == info.st_size)
        with open(fd, 'rb', closefd=False) as stream:
            data = stream.read(info.st_size + 1)
        check(len(data) == info.st_size)
        return data


def span(data, start, size):
    check(0 <= start <= start + size <= len(data))
    return memoryview(data)[start:start + size]


def headers(data):
    check(64 <= len(data) <= LIMIT and data[:7] == b'\x7fELF\x02\x01\x01')
    check(unpack_from('<HHI', data, 16) == (3, 183, 1))
    start, eh, stride, count = unpack_from('<Q12xHHH', data, 32)
    check(start >= 64 and eh == 64 and stride == 56 and 1 <= count <= 64)
    table = list(iter_unpack('<IIQQQQQQ', span(data, start, count * stride)))
    for kind, _, offset, va, _, size, memory, align in table:
        check(offset + size <= LIMIT and (kind != 1 or size <= memory))
        check(align & (align - 1) == 0)
        check(kind != 1 or not align or (offset - va) % align == 0)
    return start + count * stride, table


def assemble(fd):
    # userland/fingerprint/assemble-mdt.py: packed hash follows the header segment.
    meta = read(fd, TA)
    end, table = headers(meta)
    files = {n for n in entries(fd) if re.fullmatch(r'gfpia\.b[0-9]+', n)}
    prefix = max(end, table[0][5]) if not table[0][2] else end
    # Qualcomm hash flags take precedence over the ELF type (QcomMdt.c).
    hashes = [ph[1] & (7 << 24) == 2 << 24 for ph in table]
    packed = next((i for i, ph in enumerate(table) if files and hashes[i]
                   and ph[5] and prefix + ph[5] == len(meta)), None)
    image = bytearray(meta[:prefix] if packed is not None else meta)
    embedded = len(image)
    split, needs_piece = bool(files), False
    # PT_LOAD file ranges must be ordered in the original program table.
    load_end = 0
    loads = []
    pieces = []
    for i, (kind, _, offset, _, _, size, _, _) in enumerate(table):
        if not size:
            continue
        stop = offset + size
        check(offset == 0 or offset >= end)
        if kind == 1:
            check(offset >= load_end)
            load_end = stop
            if not hashes[i]:
                loads.append((offset, stop))
        pieces.append((offset, size, i))
    check(loads and loads[-1][1] > end)

    # Sorted writes make every overlap a prefix checked below, even when
    # PT_DYNAMIC precedes its load. Neither alias advances the file boundary.
    previous = 0
    for offset, size, i in sorted(pieces):
        stop = offset + size
        if not hashes[i] and table[i][0] in (2, 0x6474e552):  # PT_DYNAMIC, PT_GNU_RELRO
            check(any(start <= offset and stop <= limit for start, limit in loads))
        else:
            check(offset >= previous)
            previous = stop
        name = f'gfpia.b{i:02d}'
        piece = meta[prefix:] if i == packed else meta[offset:stop] if stop <= embedded else None
        needs_piece |= piece is None
        if name in files:
            files.remove(name)
            external = read(fd, name, size)
            check(piece is None or piece == external)
            piece = external
        overlap = image[offset:stop]
        check(piece is not None and overlap == piece[:len(overlap)])
        if offset > len(image):
            image.extend(bytes(offset - len(image)))
        image[offset:stop] = piece
    check(not files and (not split or needs_piece))
    return image


def dynamic(data, table, mapped):
    (_, _, start, _, _, size, _, _), = (p for p in table if p[0] == 2)
    check(size % 16 == 0)
    tags = {}
    for key, value in iter_unpack('<QQ', span(data, start, size)):
        if not key:
            break
        if key in (4, 5, 6, 10, 11, 0x6ffffef5):
            check(key not in tags)
            tags[key] = value
    else:
        raise ValueError
    check({5, 6, 10} <= tags.keys() and (4 in tags or 0x6ffffef5 in tags))
    check(tags.get(11, 24) == 24)
    if 4 in tags:  # DT_HASH nchain
        buckets, count = unpack_from('<II', mapped(tags[4], 8))
        check(buckets > 0)
        mapped(tags[4], 8 + 4 * (buckets + count))
    else:  # DT_GNU_HASH: last nonempty chain ends with a low-bit marker
        addr = tags[0x6ffffef5]
        buckets, first, words, _ = unpack_from('<4I', mapped(addr, 16))
        check(0 < buckets <= SYMBOLS and words > 0)
        addr += 16 + words * 8
        count = max(i for i, in iter_unpack('<I', mapped(addr, buckets * 4)))
        check(count >= first)
        while count < SYMBOLS:
            word, = unpack_from('<I', mapped(addr + 4 * (buckets + count - first), 4))
            count += 1
            if word & 1:
                break
        else:
            raise ValueError
    check(0 < count <= SYMBOLS)
    return mapped(tags[6], count * 24), mapped(tags[5], tags[10])


def models(data):
    _, table = headers(data)

    def file_offset(addr, size):
        offset, = (p[2] + addr - p[3] for p in table if p[0] == 1
                   and p[3] <= addr and addr + size <= p[3] + p[5])
        return offset

    def mapped(addr, size):
        return span(data, file_offset(addr, size), size)

    for p in table:
        check(p[2] + p[5] <= len(data))
    shoff, stride, count = unpack_from('<Q10xHH', data, 40)
    if shoff or count:
        check(stride == 64 and count)
        sections = list(iter_unpack('<IIQQQQIIQQ', span(data, shoff, count * stride)))
        sym, = (s for s in sections if s[1] == 11)  # SHT_DYNSYM links its SHT_STRTAB
        check(sym[9] == 24 and sym[5] % 24 == 0 and sym[5] <= SYMBOLS * 24 and sym[6] < count)
        strings = sections[sym[6]]
        check(strings[1] == 3)
        symbols, names = (span(data, s[4], s[5]) for s in (sym, strings))
    else:
        symbols, names = dynamic(data, table, mapped)
    names = bytes(names)
    hits = {key: ([], []) for key in MODELS}  # fallback, exact
    for index, info, other, section, addr, size in iter_unpack('<IBBHQQ', symbols):
        if not section or info >> 4 not in (1, 2) or other & 3 not in (0, 3) or info & 15 not in (0, 1):
            continue
        end = names.find(b'\0', index, index + 4096)
        check(end >= 0)
        name = names[index:end]
        matched = False
        for key, (_, pattern) in MODELS.items():
            if re.fullmatch(pattern, name):
                check(not matched)
                matched = True
                matches = hits[key][name == key]
                if len(matches) < 2:  # a second match already proves ambiguity
                    matches.append((addr, size))
    result = {}
    ranges = []
    for key, (fallback, exact) in hits.items():
        (addr, size), = exact or fallback
        check(4096 <= size <= 0x124800)
        offset = file_offset(addr, size)
        for va, start, length in ranges:
            check(addr + size <= va or va + length <= addr)
            check(offset + size <= start or start + length <= offset)
        ranges.append((addr, offset, size))
        model = bytes(span(data, offset, size))
        check(model not in result.values())
        result[MODELS[key][0]] = model
    return result


@contextmanager
def optional_directory(path):
    with ExitStack() as stack:
        try:
            fd = stack.enter_context(directory(path))
        except (FileNotFoundError, NotADirectoryError):
            fd = None
        yield fd


def firmware(work):
    for base in ('modem', 'odm', 'vendor'):
        for sub in ('image', 'firmware/image', 'firmware', 'etc/firmware', ''):
            with optional_directory(work / base / sub) as fd:
                if fd is not None and TA in entries(fd):
                    return assemble(fd)
    raise ValueError


def extract(work, version):
    check(len(version) == 4)
    assets = {VERSION: version, TA: firmware(work)}
    for base in ('odm', 'vendor'):
        for sub in ('lib64/hw', 'lib64'):
            with optional_directory(work / base / sub) as fd:
                if fd is None:
                    continue
                for name in entries(fd):
                    if not re.search(r'(goodix|fingerprint|libgf).*\.so$', name, re.I):
                        continue
                    data = read(fd, name)
                    if b'__asp_' in data and b'MisTouch' in data:
                        check(len(assets) == 2)
                        assets.update(models(data))
    check(len(assets) == 4)
    for name, data in assets.items():
        with (work / name).open('xb') as stream:
            os.fchmod(stream.fileno(), 0o600)
            stream.write(data)


def publish(work, dest):
    """Rename a complete private directory over an absent or empty destination."""
    check(dest.name not in ('', '.', '..'))
    tmp = '.fp-' + os.urandom(16).hex()
    counts = {}
    with directory(dest.parent) as parent, directory(work) as source:
        os.mkdir(tmp, 0o700, dir_fd=parent)
        try:
            with opened(parent, tmp, True) as target:
                for name in (VERSION, TA, *(v[0] for v in MODELS.values())):
                    data = read(source, name, 4 if name == VERSION else None)
                    if name == TA:
                        headers(data)
                    elif name != VERSION:
                        check(4096 <= len(data) <= 0x124800)
                    fd = os.open(name, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600, dir_fd=target)
                    with open(fd, 'wb') as stream:
                        counts[name] = stream.write(data)
            os.rename(tmp, dest.name, src_dir_fd=parent, dst_dir_fd=parent)
        except BaseException:
            shutil.rmtree(tmp, dir_fd=parent)
            raise
    return counts
