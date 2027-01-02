#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Assemble an offline split Qualcomm PIL image from PREFIX.mdt and PREFIX.bNN."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import stat
import struct
import tempfile

LIMIT = 64 << 20  # PIANO_FP_IMAGE_MAX
MAX_HEADERS = 64  # QCOM_MDT_MAX_SEGMENTS


def headers(data):
    # PianoFingerprintWire.h validTaImage, plus the common MDT count bound.
    if not 64 <= len(data) <= LIMIT or data[:7] != b'\x7fELF\x02\x01\x01':
        raise ValueError('expected little-endian ELF64 version 1 within 64 MiB')
    if struct.unpack_from('<HHI', data, 16) != (3, 183, 1):
        raise ValueError('expected AArch64 ET_DYN version 1')
    start, ehsize, stride, count = struct.unpack_from('<Q12xHHH', data, 32)
    end = start + stride * count
    if (ehsize != 64 or stride != 56 or not 1 <= count <= MAX_HEADERS
            or start < 64 or end > len(data)):
        raise ValueError('invalid ELF program header table')
    table = list(struct.iter_unpack('<IIQQQQQQ', data[start:end]))
    for i, (kind, _, offset, va, _, size, memory, align) in enumerate(table):
        if offset + size > LIMIT or (kind == 1 and size > memory):
            raise ValueError(f'invalid segment {i} bounds')
        if align & (align - 1) or (kind == 1 and align and (offset - va) % align):
            raise ValueError(f'invalid segment {i} alignment')
    return end, table


def read_file(directory, name, size=None):
    def opener(path, flags):
        return os.open(path, flags | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory)

    with open(name, 'rb', opener=opener) as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_size > LIMIT:
            raise ValueError(f'{name}: expected regular file within 64 MiB')
        if size is not None and info.st_size != size:
            raise ValueError(f'{name}: expected {size} bytes')
        data = stream.read(info.st_size + 1)
        if len(data) != info.st_size:
            raise ValueError(f'{name}: size changed')
        return data


def assemble(directory, source, output):
    meta = read_file(directory, source.name)
    end, table = headers(meta)
    pattern = re.compile(re.escape(source.stem) + r'\.b[0-9]+')
    files = {name for name in os.listdir(directory) if pattern.fullmatch(name)}
    if not files:
        raise ValueError('expected split input, use a complete image directly')
    if output.is_symlink() or any(p.is_symlink() for p in output.parents):
        raise ValueError('expected an output path without symlinks')
    same_dir = os.path.samestat(os.stat(output.parent), os.fstat(directory))
    if same_dir and output.name in files | {source.name}:
        raise ValueError('unsafe output path')

    # QcomMdt.c qcom_mdt_metadata: packed hashes follow the first header segment.
    first = table[0]
    prefix = first[5] if first[2] == 0 and first[5] >= end else end
    # Qualcomm hash flags take precedence over the ELF type (QcomMdt.c).
    hashes = [ph[1] & (7 << 24) == 2 << 24 for ph in table]
    packed = next((i for i, ph in enumerate(table) if hashes[i]
                   and ph[5] and prefix + ph[5] == len(meta)), None)
    embedded = prefix if packed is not None else len(meta)
    image = bytearray(meta[:embedded])
    # PT_LOAD file ranges must be ordered in the original program table.
    load_end = 0
    loads = []
    pieces = []
    for i, (kind, _, offset, _, _, size, _, _) in enumerate(table):
        if not size:
            continue
        stop = offset + size
        if 0 < offset < end:
            raise ValueError(f'invalid segment {i} bounds')
        if kind == 1:
            if offset < load_end:
                raise ValueError(f'invalid PT_LOAD {i}')
            load_end = stop
            if not hashes[i]:
                loads.append((offset, stop))
        pieces.append((offset, size, i))
    if not loads or loads[-1][1] <= end:
        raise ValueError('missing file-backed PT_LOAD payload beyond headers')
    external = False

    # Sorted writes make every overlap a prefix checked below, even when
    # PT_DYNAMIC precedes its load. Neither alias advances the file boundary.
    previous = 0
    for offset, size, i in sorted(pieces):
        stop = offset + size
        if not hashes[i] and table[i][0] in (2, 0x6474e552):  # PT_DYNAMIC, PT_GNU_RELRO
            if not any(start <= offset and stop <= limit for start, limit in loads):
                raise ValueError(f'segment {i} outside PT_LOAD')
        else:
            if offset < previous:
                raise ValueError(f'overlapping segment {i}')
            previous = stop
        name = f'{source.stem}.b{i:02d}'
        if i == packed:
            data = meta[prefix:]
        elif stop <= embedded:
            data = meta[offset:stop]
        else:
            data = None
            external = True
        if name in files:
            files.remove(name)
            piece = read_file(directory, name, size)
            if data is not None and piece != data:
                raise ValueError(f'{name}: conflicts with metadata')
            data = piece
        if data is None:
            raise ValueError(f'missing {name}')
        overlap = image[offset:stop]
        if overlap != data[:len(overlap)]:
            raise ValueError(f'{name}: conflicting segment overlap')
        if offset > len(image):
            image.extend(bytes(offset - len(image)))
        image[offset:stop] = data
    if files or not external:
        raise ValueError('unexpected segments or already complete input')
    headers(image)
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    source, output = args.source, args.output
    try:
        if source.suffix != '.mdt' or any(p.is_symlink() for p in source.parents):
            raise ValueError('expected a .mdt path without symlinks')
        directory = os.open(source.parent, os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            image = assemble(directory, source, output)
        finally:
            os.close(directory)
        tmp = tempfile.NamedTemporaryFile(dir=output.parent, delete=False)
        try:
            with tmp:
                os.fchmod(tmp.fileno(), 0o600)
                tmp.write(image)
                tmp.flush()
                os.fsync(tmp.fileno())
            os.replace(tmp.name, output)
        except BaseException:
            Path(tmp.name).unlink(missing_ok=True)
            raise
        print(f'{len(image)} bytes SHA-256 {hashlib.sha256(image).hexdigest()}')
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
