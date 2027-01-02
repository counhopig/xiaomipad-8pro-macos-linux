# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Synthetic split image using only piano's stock file geometry."""
from struct import pack_into


def piano_mdt(source, conflict=None, dynamic_type=2, relro_offset=0x48d000):
    segments = (
        (0, 0x7000000, 0, 0x238),
        (1, 5, 0x1000, 0x48af31),
        (1, 0x4000006, 0x48c000, 0xe7),
        (1, 6, 0x48d000, 0x608),
        (1, 6, 0x48e000, 0x65d978),
        (dynamic_type, 6, 0xaec000, 0x150),
        (1, 6, 0xaec000, 0x363df),
        (0x6474e552, 6, relro_offset, 0x608),
        (0, 0x2000000, 0xb23000, 0x1058),
    )
    image = bytearray(0xb24058)
    pack_into('<16sHHIQQQIHHH', image, 0, b'\x7fELF\2\1\1', 3, 183, 1, 0, 64, 0, 0, 64, 56, 9)
    for i, (kind, flags, offset, size) in enumerate(segments):
        pack_into('<II6Q', image, 64 + 56 * i, kind, flags, offset, offset, 0, size, size, 1)
        if i not in (0, 5, 7):
            image[offset:offset + size] = bytes([i]) * size
    source.write_bytes(image[:0x238] + image[0xb23000:])
    for i, (_, _, offset, size) in enumerate(segments):
        piece = image[offset:offset + size]
        if i == conflict:
            piece[-1] ^= 1
        source.with_suffix(f'.b{i:02d}').write_bytes(piece)
    return image


def invalid_piano_headers(source):
    """Keep embedded metadata and split pieces identical for each rejection."""
    for case, index, row in (
        ('packed hash as DYNAMIC', 8, (2, 0x2000000, 0x1000, 0x1000, 0, 0x1058, 0x1058, 1)),
        ('packed hash as RELRO', 8, (0x6474e552, 0x2000000, 0x1000, 0x1000, 0, 0x1058, 0x1058, 1)),
        ('hash cannot cover RELRO', 3, (1, 0x2000006, 0x48d000, 0x48d000, 0, 0x608, 0x608, 1)),
        ('invalid RELRO alignment', 7, (0x6474e552, 6, 0x48d000, 0x48d000, 0, 0x608, 0x608, 3)),
        ('misaligned load', 3, (1, 6, 0x48d000, 0x48d001, 0, 0x608, 0x608, 4096)),
        ('empty RELRO beyond limit', 7, (0x6474e552, 6, 2**64 - 1, 0x48d000, 0, 0, 0x608, 1)),
    ):
        image = piano_mdt(source)
        pack_into('<II6Q', image, 64 + index * 56, *row)
        packed = image[0xb23000:]
        if index == 8:
            packed = image[0x1000:0x1000 + 0x1058]
            source.with_suffix('.b08').write_bytes(packed)
        if not row[5]:
            source.with_suffix(f'.b{index:02d}').unlink()
        source.write_bytes(image[:0x238] + packed)
        source.with_suffix('.b00').write_bytes(image[:0x238])
        yield case
