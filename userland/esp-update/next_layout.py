# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read-only EspNextLayout.h checks on immutable regular files.

verify(image, container_bytes, record_lbas, standalone=False) returns canonical
JSON. LBAs are 4096-byte blocks relative to the input. Standalone ESPs lack
GPT identity. Record pins designate unused, zeroed FAT reserved sectors.
"""
import json
import os
import stat
from struct import iter_unpack, unpack_from
from zlib import crc32

BLOCK, CAP, EOC = 4096, 240 << 20, 0xffffff8
ESP = bytes.fromhex('28732ac11ff8d211ba4b00a0c93ec93b')
PATH = (b'EFI', b'DARWIN', b'BOOT.NEXT.BIN')


def require(ok, code):
    if not ok:
        raise ValueError(code)


def partition(read, last):
    require(11 <= last < 2**32, 'Bounds')
    headers = []
    for here, other, error in ((1, last, 'Primary'), (last, 1, 'Backup')):
        h = read(here)
        sig, rev, size, crc, pad, current, alternate, first, end, disk, table, n, width, digest = unpack_from(
            '<8sIIIIQQQQ16sQIII', h)
        require((sig, rev, size, pad, current, alternate, n, width) ==
                (b'EFI PART', 65536, 92, 0, here, other, 128, 128)
                and crc32(h[:16] + bytes(4) + h[20:92]) == crc, error)
        headers.append((table, (first, end, disk, digest)))
    (primary, geometry), (backup, mirror) = headers
    require(geometry == mirror, 'Backup')
    require(2 <= primary and primary + 4 <= first <= end < backup <= last - 4, 'Bounds')
    entries = read(primary, 4)
    require(crc32(entries) == digest and entries == read(backup, 4), 'Tables')
    used, esp = {}, None
    for kind, uid, lo, hi, name in iter_unpack('<16s16sQQ8x20s52x', entries):
        if not any(kind):
            continue
        require(first <= lo <= hi <= end, 'Bounds')
        require(any(uid) and uid not in used, 'Guid')
        require(all(hi < a or lo > b for a, b in used.values()), 'Overlap')
        used[uid] = lo, hi
        if name == 'macos_esp\0'.encode('utf-16le'):
            require(esp is None, 'DuplicateEsp')
            require(kind == ESP, 'Guid')
            esp = lo, hi - lo + 1, uid.hex()
    require(esp, 'MissingEsp')
    return esp


def directory(chunks):
    aliases, long, seq, checksum = set(), b'', 0, 0
    for chunk in chunks:
        for e, in iter_unpack('32s', chunk):
            tag, attr = e[0], e[11]
            if not tag:
                require(not long, 'Name')
                return
            if tag == 229:
                long = b''
                continue
            high, low, size = unpack_from('<H4xHI', e, 20)
            if attr == 15:
                if tag & 64:
                    seq, checksum = tag ^ 64, e[13]
                    require(not long and 1 <= seq <= 20, 'Name')
                require((long or tag & 64) and seq and tag & ~64 == seq and
                        checksum == e[13] and not (e[12] or low), 'Name')
                part = (e[1:11] + e[14:26] + e[28:]).decode('utf-16le', 'replace')
                text = part.split('\0')[0]
                require(text and text.isascii() and text.isprintable() and
                        (text == part or (tag & 64 and part == (text + '\0').ljust(13, '\uffff'))), 'Name')
                long = text.upper().encode() + long
                seq -= 1
                continue
            alias = e[:11].upper()
            require(all(32 <= c <= 126 for c in alias) and (tag == 46 or b'.' not in alias)
                    and not attr & 192, 'Name')
            if long:
                check = 0
                for c in e[:11]:
                    check = ((check >> 1) + (check << 7) + c) & 255
                require(not seq and check == checksum and len(long) <= 255 and tag != 46 and not attr & 8, 'Name')
            require(len(aliases) < 4096, 'Bounds')
            require(alias not in aliases, 'Alias')
            aliases.add(alias)
            yield alias, long, attr, high << 16 | low, size
            long = b''
    require(not long, 'Name')


def layout(read, base, blocks, uid, expected, records):
    b = read(base)
    sector, spc, reserved, copies, roots, small, media, old = unpack_from('<HBHBHHBH', b, 11)
    total, fats, flags, root, info, backup = unpack_from('<IIIIHH', b, 32)
    data = reserved + 2 * fats
    require(b[510:512] == b'\x55\xaa' and sector == BLOCK and spc and not spc & (spc-1)
            and reserved and copies == 2 and not (roots or small or old or flags) and media == 248
            and total == blocks == 1 << 18 and 0 < fats <= 256 and data < blocks
            and all(x < reserved or x == 65535 for x in (info, backup)), 'Bpb')
    limit = 2 + (blocks - data) // spc
    require(65527 <= limit <= fats * 1024 and 2 <= root < limit, 'Bpb')
    # FAT32 boot regions occupy three sectors each, including the FSInfo copy.
    for r in records:
        i = r - base
        require(3 <= i < reserved and i not in (info, backup + info)
                and not backup <= i < backup + 3, 'RecordOverlap')
        require(not any(read(r)), 'RecordUsed')
    raw = read(base + reserved, fats)
    require(raw == read(base + reserved + fats, fats), 'Mirrors')
    fat = [v & 0xfffffff for v, in iter_unpack('<I', raw[:4*limit])]
    require(fat[1] & (1 << 27), 'Dirty')
    require(fat[1] & (1 << 26), 'HardError')
    require(fat[:2] == [EOC, EOC+7], 'Bpb')
    unit, owner, found, credit = BLOCK * spc, {}, {}, {}

    def claim(start, size=None):
        chain, c = [], start
        require(owner.get(start) != start, 'Alias')
        while True:
            require(c != EOC-1, 'BadCluster')
            require(2 <= c < limit, 'Cluster')
            require(owner.get(c) != start, 'Loop')
            require(c not in owner, 'CrossLink')
            owner[c] = start
            chain.append(c)
            c = fat[c]
            if c >= EOC:
                break
        if size is not None:
            require((len(chain)-1)*unit < size, 'LongChain')
            require(size <= len(chain)*unit, 'Truncated')
        return chain

    dirs = [(claim(root), 0, 0)]
    for chain, parent, level in dirs:
        chunks = (read(base + data + (c-2)*spc, spc) for c in chain)
        for alias, long, attr, start, size in directory(chunks):
            match = level < 3 and (long == PATH[level] or (level < 2 and alias == PATH[level].ljust(11)))
            folder = bool(attr & 16)
            # Resolve recovery names before skipping labels, directories or empty files.
            recovery = None
            if level == 2 and not match:
                if alias == b'BOOT    BIN':
                    require(not long or long == b'BOOT.BIN', 'Alias')
                    recovery = b'BOOT.BIN'
                elif long in (b'BOOT.BIN', b'BOOT.PREV.BIN'):
                    recovery = long
            if attr & 8:
                require(not (match or recovery or folder or start or size), 'Name')
                continue
            if recovery:
                require(recovery not in credit and not folder and size, 'Alias')
            if alias.startswith(b'.'):
                require(level and folder and not (size or match) and
                        {b'.          ': chain[0], b'..         ': parent}.get(alias) == start, 'Name')
                continue
            if match:
                require(level not in found and (level != 2 or alias not in (b'BOOT    BIN', b'UNIXNU  EFI')), 'Alias')
                require(folder == (level < 2), 'Name')
                found[level] = start
                if level == 2:
                    require(size % BLOCK == 0, 'Alignment')
                    require(size == expected, 'Size')
            if folder:
                require(not size, 'Name')
                require(len(dirs) < 4096, 'Bounds')
                dirs.append((claim(start), chain[0] if level else 0, level+1 if match else 3))
            elif size or start:
                file = claim(start, size)
                if match:
                    require(file == list(range(start, start + len(file))), 'Fragmented')
                elif recovery:
                    credit[recovery] = min(CAP, len(file)*unit)
    require(2 in found, 'MissingPath')
    require(all(c in owner or fat[c] not in owner for c in range(2, limit)), 'CrossLink')
    # NEXT is allocated. Reserve growth to both transport caps plus one directory cluster.
    free = fat.count(0)*unit
    headroom = free + sum(credit.values()) - 2*CAP - unit
    require(headroom >= 0, 'Budget')
    return dict(esp_partition_uuid=uid, esp_lba=base, esp_blocks=blocks, cluster_bytes=unit,
                container_lba=base + data + (found[2]-2)*spc, container_bytes=expected,
                record_lbas=records, free_bytes=free, headroom_bytes=headroom)


def verify(image, container_bytes, record_lbas, *, standalone=False):
    try:
        require(type(container_bytes) is int and 0 < container_bytes <= CAP, 'Size')
        require(container_bytes % BLOCK == 0, 'Alignment')
        require(type(record_lbas) in (list, tuple) and len(record_lbas) == 2 and
                all(type(r) is int for r in record_lbas) and len(set(record_lbas)) == 2, 'Records')
        require(type(standalone) is bool and isinstance(image, (str, bytes, os.PathLike))
                and stat.S_ISREG(os.stat(image).st_mode), 'Image')
        with open(image, 'rb') as f:
            def read(lba, count=1):
                f.seek(lba * BLOCK)
                buf = f.read(count * BLOCK)
                require(len(buf) == count * BLOCK, 'ReadError')
                return buf
            blocks, tail = divmod(os.fstat(f.fileno()).st_size, BLOCK)
            require(not tail, 'Alignment')
            esp = (0, blocks, None) if standalone else partition(read, blocks-1)
            result = dict(verified=True, **layout(read, *esp, container_bytes, record_lbas))
    except (OSError, ValueError) as exc:
        result = dict(verified=False, error=str(exc) if type(exc) is ValueError else 'ReadError')
    return json.dumps(result, sort_keys=True, separators=(',', ':'))
