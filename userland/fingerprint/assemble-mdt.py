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
    return end, list(struct.iter_unpack('<IIQQQQQQ', data[start:end]))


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
    packed = next((i for i, ph in enumerate(table) if ph[1] & (7 << 24) == 2 << 24
                   and ph[5] and prefix + ph[5] == len(meta)), None)
    embedded = prefix if packed is not None else len(meta)
    image = bytearray(meta[:embedded])
    pieces = []
    payload = False
    for i, (kind, _, offset, _, _, size, memory, _) in enumerate(table):
        if not size:
            continue
        if offset + size > LIMIT:
            raise ValueError(f'segment {i} exceeds 64 MiB')
        if kind == 1:  # PT_LOAD, as in validate-assets.pl
            if size > memory:
                raise ValueError(f'segment {i} exceeds its memory size')
            if offset + size > end:
                payload = True
        pieces.append((offset, size, i))
    if not payload:
        raise ValueError('missing file-backed PT_LOAD payload beyond headers')

    # Sorted offsets make any overlap a prefix of the next piece.
    external = False
    for offset, size, i in sorted(pieces):
        name = f'{source.stem}.b{i:02d}'
        stop = offset + size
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
