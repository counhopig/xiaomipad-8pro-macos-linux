# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run after build.py with the same output directory as the sole argument."""
import hashlib
from pathlib import Path
import runpy
import struct
import sys


def verify(binary):
    audit = runpy.run_path(str(Path(__file__).resolve().parents[3] / 'tools/build-support/prebuilt_audit.py'))
    data = binary.read_bytes()
    audit['scan'](binary.name, data)
    audit['validate'](binary.name, data, binary.stat().st_mode & 0o777)
    audit['macho'](binary.name, data)
    assert data[8] == 2, 'expected arm64e subtype'
    offset = 32
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        command, size = struct.unpack_from('<II', data, offset)
        if command == 0x1d:  # LC_CODE_SIGNATURE
            break
        offset += size
    else:
        raise AssertionError('missing code signature')
    start, length = struct.unpack_from('<II', data, offset + 8)
    signature = data[start:start + length]
    magic, size, count = struct.unpack_from('>III', signature)
    assert magic == 0xfade0cc0 and size <= len(signature)
    slots = dict(struct.iter_unpack('>II', signature[12:12 + 8 * count]))
    directory = signature[slots[0]:size]
    magic, size, _, flags, hashes, _, _, pages, limit, width, kind, _, shift = struct.unpack_from('>9I4B', directory)
    assert magic == 0xfade0c02 and flags & 2 and (width, kind) == (32, 2)
    stride = 1 << shift
    assert limit == start and pages == (limit + stride - 1) // stride
    assert hashes + pages * width <= size <= len(directory)
    for page in range(pages):
        chunk = data[page * stride:min((page + 1) * stride, limit)]
        index = hashes + page * width
        assert hashlib.sha256(chunk).digest() == directory[index:index + width], page
    print(f'{binary.name}: scan passed, verified {pages} ad-hoc SHA-256 pages')


if __name__ == '__main__':
    verify(Path(sys.argv[1]) / 'install/Applications/PianoStatus.app/Contents/MacOS/PianoStatus')
