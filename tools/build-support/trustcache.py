#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python Mach-O CDHash and v2 TrustCache bundle builder."""
from pathlib import Path
import hashlib
import struct
import uuid

PROJECT = Path(__file__).resolve().parents[2]


def cdhash(binary):
    data = Path(binary).read_bytes()
    if data[:4] != b'\xcf\xfa\xed\xfe':
        raise ValueError('Expected a thin 64-bit Mach-O')
    offset = 32
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        command, size = struct.unpack_from('<II', data, offset)
        if command == 0x1d:
            start, length = struct.unpack_from('<II', data, offset + 8)
            signature = data[start:start+length]
            magic, _, count = struct.unpack_from('>III', signature)
            if magic != 0xfade0cc0:
                raise ValueError('Missing embedded signature')
            for i in range(count):
                _, position = struct.unpack_from('>II', signature, 12 + i*8)
                kind, size = struct.unpack_from('>II', signature, position)
                if kind == 0xfade0c02 and signature[position+37] == 2:
                    return hashlib.sha256(signature[position:position+size]).digest()[:20]
            raise ValueError('Missing SHA-256 CodeDirectory')
        offset += size
    raise ValueError('Unsigned executable')


def trust_bundle(hashes, original, namespace='org.erhai.trustcache'):
    """Prepend a v2 TrustCache module for hashes to an existing TrustCache bundle."""
    unique = sorted({bytes(h) for h in hashes})
    if not unique or any(len(h) != 20 for h in unique):
        raise ValueError('Invalid executable CDHash list')
    identifier = uuid.uuid5(uuid.NAMESPACE_URL, f'{namespace}:' + ''.join(h.hex() for h in unique))
    module = struct.pack('<I16sI', 2, identifier.bytes, len(unique))
    module += b''.join(h + bytes([2, 0, 0, 0]) for h in unique)
    count, = struct.unpack_from('<I', original)
    offsets = list(struct.unpack_from(f'<{count}I', original, 4)) + [len(original)]
    existing = [original[a:b] for a, b in zip(offsets, offsets[1:])]
    if module in existing:
        return original
    modules = [module, *existing]
    cursor = 4 + 4 * len(modules)
    header = struct.pack('<I', len(modules))
    for part in modules:
        header += struct.pack('<I', cursor)
        cursor += len(part)
    return header + b''.join(modules)
