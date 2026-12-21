#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Require a thin arm64e bundle with a bounded chained-fixups payload."""
import argparse
import struct
from pathlib import Path

MH_MAGIC_64 = 0xFEEDFACF
CPU_TYPE_ARM64 = 0x0100000C
CPU_SUBTYPE_ARM64E = 0x80000002
MH_BUNDLE = 8
LC_DYLD_CHAINED_FIXUPS = 0x80000034


def verify_bundle(data: bytes) -> None:
    if len(data) < 32:
        raise ValueError('truncated Mach-O header')
    magic, arch, subtype, kind, count, size, _, _ = struct.unpack_from('<8I', data)
    if (magic, arch, subtype, kind) != (MH_MAGIC_64, CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64E, MH_BUNDLE):
        raise ValueError('expected thin arm64e MH_BUNDLE with cpusubtype 0x80000002')
    pos, end = 32, 32 + size
    if end > len(data) or count > size // 8:
        raise ValueError('invalid Mach-O load-command table')
    seen = False
    for _ in range(count):
        if pos + 8 > end:
            raise ValueError('truncated Mach-O load command')
        cmd, cmd_size = struct.unpack_from('<2I', data, pos)
        if cmd_size < 8 or cmd_size % 8 or pos + cmd_size > end:
            raise ValueError('invalid Mach-O load-command size')
        if cmd == LC_DYLD_CHAINED_FIXUPS:
            if seen or cmd_size != 16:
                raise ValueError('invalid or duplicate LC_DYLD_CHAINED_FIXUPS')
            payload, payload_size = struct.unpack_from('<2I', data, pos + 8)
            if payload < end or payload_size < 28 or payload + payload_size > len(data):
                raise ValueError('invalid LC_DYLD_CHAINED_FIXUPS payload')
            seen = True
        pos += cmd_size
    if pos != end:
        raise ValueError('load-command count and size disagree')
    if not seen:
        raise ValueError('missing LC_DYLD_CHAINED_FIXUPS')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('bundle', type=Path)
    args = parser.parse_args()
    try:
        verify_bundle(args.bundle.read_bytes())
    except (OSError, ValueError) as error:
        parser.exit(1, f'{args.bundle.name}: {error}\n')
    print(f'PASS: thin arm64e Mach-O with LC_DYLD_CHAINED_FIXUPS ({args.bundle.name})')


if __name__ == '__main__':
    main()
