#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The RAM layout rules boot/darwin/PianoMemoryFdt.c applies at boot: read a live flattened device tree and
render the board reservations both sides share."""
import argparse
import json
import os
from pathlib import Path
import re
import struct
import tomllib

ROOT = Path(__file__).resolve().parents[1]
PAGE = 4096
MAX_BANKS = 16
MAX_MAIN = 64
MAX_EXCLUDED = 64
MAX_OUTSIDE = 128
MAX_TEMP = 256
MAX_FDT_SIZE = 16 * 1024 * 1024


def board_dts(board=None):
    """The active board's device tree template (BOARD or --board, default piano)."""
    name = board or os.environ.get('BOARD') or 'piano'
    files = sorted((ROOT / 'boards' / name).glob('*.dts'))
    if len(files) != 1:
        raise ValueError(f'boards/{name}: expected one .dts file, found {[p.name for p in files]}')
    return files[0]


def merge(intervals):
    out = []
    for start, end in sorted(intervals):
        if start >= end:
            continue
        if out and start <= out[-1][1]:
            out[-1][1] = max(end, out[-1][1])
        else:
            out.append([start, end])
    return out


def subtract(ranges, holes):
    result = []
    for a, b in merge(ranges):
        for c, d in merge(holes):
            if d <= a or c >= b:
                continue
            if a < c:
                result.append([a, c])
            a = max(a, d)
        if a < b:
            result.append([a, b])
    return result


def nodes(blob):
    if len(blob) < 40:
        raise ValueError('Invalid flattened device tree')
    magic, size, off, strings, reserves, _, _, _, string_size, struct_size = struct.unpack_from('>10I', blob)
    if magic != 0xd00dfeed or size < 40 or size > MAX_FDT_SIZE or size > len(blob):
        raise ValueError('Invalid flattened device tree')
    if (off & 3) != 0 or (reserves & 7) != 0:
        raise ValueError('Invalid flattened device tree')
    if off > size or struct_size > size - off:
        raise ValueError('Invalid flattened device tree')
    if strings > size or string_size > size - strings:
        raise ValueError('Invalid flattened device tree')
    if reserves > size:
        raise ValueError('Invalid flattened device tree')
    reserved = []
    while True:
        if reserves > size - 16:
            raise ValueError('Invalid flattened device tree')
        a, n = struct.unpack_from('>QQ', blob, reserves)
        reserves += 16
        if a == n == 0:
            break
        if n == 0 or a > (1 << 64) - 1 - n or len(reserved) >= MAX_TEMP:
            raise ValueError('Invalid flattened device tree')
        reserved.append([a, a + n])
    struct_end = off + struct_size
    string_end = strings + string_size
    props, stack = {}, []
    while True:
        if struct_end - off < 4:
            raise ValueError('Invalid FDT structure token')
        tag, = struct.unpack_from('>I', blob, off)
        off += 4
        if tag == 1:
            end = blob.find(b'\0', off, struct_end)
            if end < 0:
                raise ValueError('Invalid FDT node name')
            stack.append(blob[off:end].decode())
            next_off = (end + 4) & ~3
            if next_off > struct_end:
                raise ValueError('Invalid FDT node name')
            off = next_off
        elif tag == 2:
            if not stack:
                raise ValueError('Invalid FDT structure token')
            stack.pop()
        elif tag == 3:
            if struct_end - off < 8:
                raise ValueError('Invalid FDT property')
            n, key_off = struct.unpack_from('>II', blob, off)
            off += 8
            if key_off >= string_size:
                raise ValueError('Invalid FDT property name')
            key_start = strings + key_off
            key_end = blob.find(b'\0', key_start, string_end)
            if key_end < 0:
                raise ValueError('Invalid FDT property name')
            key = blob[key_start:key_end].decode()
            padded = (n + 3) & ~3
            if n > struct_end - off or padded > struct_end - off:
                raise ValueError('Invalid FDT property length')
            props.setdefault('/'.join(stack), {})[key] = blob[off:off + n]
            off += padded
        elif tag == 9:
            return props, reserved
        elif tag != 4:
            raise ValueError('Invalid FDT structure token')


def pairs(data):
    return [[a, a + n] for a, n in struct.iter_unpack('>QQ', data) if n]


def board_reserved_regions(board_cfg=None, dts=None):
    """Return (ramoops_start, ramoops_size, [(start, end), ...]) for the board."""
    dts_path = Path(dts) if dts else board_dts()
    text = dts_path.read_text()
    board = text.split('reserved-memory {', 1)[1].split('\n    };', 1)[0]
    regions = []
    for cells in re.findall(r'\breg\s*=\s*<([^>]+)>', board):
        regions.extend(pairs(struct.pack('>4I', *(int(x, 0) for x in cells.split()))))
    # Android's live FDT can shorten or omit processor firmware carve-outs checked by Sm8750Adsp / Sm8750Video.
    if board_cfg is None:
        board_cfg = tomllib.loads((dts_path.parent / 'board.toml').read_text())
    adsp = board_cfg['adsp']
    for base_key, size_key in (('image_base', 'image_size'), ('dtb_base', 'dtb_size'), ('soccp_base', 'soccp_size')):
        if base_key in adsp and size_key in adsp:
            regions.append([adsp[base_key], adsp[base_key] + adsp[size_key]])
    video = board_cfg.get('video', {})
    if 'carveout_base' in video and 'carveout_size' in video:
        regions.append([video['carveout_base'], video['carveout_base'] + video['carveout_size']])
    match = re.search(r'(?:ramoops|cvp)@[0-9a-f]+\s*\{[^}]*reg\s*=\s*<([^>]+)>', text)
    if match is None:
        raise ValueError(f'{dts_path}: missing ramoops or cvp reserved-memory node')
    ra, rb = pairs(struct.pack('>4I', *(int(x, 0) for x in match[1].split())))[0]
    return ra, rb - ra, regions


def render_board_reserved_header(board_cfg=None, dts=None):
    """Generate the shared UEFI and DarwinLoader reservations."""
    ra, rsize, regions = board_reserved_regions(board_cfg, dts)
    rows = ',\n'.join(f'    {{{a:#x}ULL, {b:#x}ULL}}' for a, b in regions)
    return (
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
        '#ifndef PIANO_BOARD_RESERVED_H\n'
        '#define PIANO_BOARD_RESERVED_H\n'
        '#include "PianoMemoryFdt.h"\n\n'
        f'#define PIANO_RAMOOPS_BASE {ra:#x}ULL\n'
        f'#define PIANO_RAMOOPS_SIZE {rsize:#x}ULL\n'
        f'#define PIANO_BOARD_RESERVED_COUNT {len(regions)}U\n\n'
        'static const struct em_range kPianoBoardReserved[PIANO_BOARD_RESERVED_COUNT] = {\n'
        f'{rows}\n'
        '};\n'
        '#endif\n'
    )


def extract(path, dts=None, board_cfg=None):
    dt, retained = nodes(path.read_bytes())
    for node in ('', '/reserved-memory'):
        if any(int.from_bytes(dt[node][key], 'big') != 2 for key in ('#address-cells', '#size-cells')):
            raise ValueError('Expected two address and two size cells')
    banks = []
    for k, v in dt['/ddr-regions'].items():
        if re.fullmatch(r'region[0-9]+', k):
            banks.extend(pairs(v[:16]))
    banks.sort()
    hlos = []
    for node_path, prop in dt.items():
        if prop.get('status', b'okay\0').rstrip(b'\0') not in (b'ok', b'okay'):
            continue
        if node_path.count('/') == 1 and prop.get('device_type') == b'memory\0':
            hlos.extend(pairs(prop['reg']))
        if node_path.startswith('/reserved-memory/') and node_path.count('/') == 2 and 'reg' in prop:
            retained.extend(pairs(prop['reg']))
    layout = physical_layout(banks, hlos, retained, dts=dts, board_cfg=board_cfg)
    return {name: layout[name] for name in ('banks', 'granted', 'reserved')}


def physical_layout(banks, hlos, reserved, dts=None, board_cfg=None):
    retained = list(reserved)
    for rows in (banks, hlos, reserved):
        if any(type(a) is not int or type(b) is not int or not 0 <= a < b < 1 << 64 for a, b in rows):
            raise ValueError('A RAM interval has invalid endpoints')
    banks = sorted(banks)
    if any(b > c for (_, b), (c, _) in zip(banks, banks[1:])):
        raise ValueError('DDR banks overlap')
    # Include the board's firmware display, hypervisor, processor and console reservations
    # even when ABL omits or shortens their named nodes in the live Linux FDT.
    _, _, fixed = board_reserved_regions(board_cfg=board_cfg, dts=dts)
    retained.extend(fixed)
    if len(hlos) > MAX_TEMP or len(retained) > MAX_TEMP:
        raise ValueError('Map exceeds temporary range capacity')
    hlos = merge(hlos)
    if not banks or not hlos or subtract(hlos, banks):
        raise ValueError('Missing or inconsistent DDR banks and ABL grants')
    held = merge([[a & -PAGE, (b + PAGE - 1) & -PAGE] for a, b in retained])
    free = merge([[(a + PAGE - 1) & -PAGE, b & -PAGE] for a, b in subtract(hlos, held)])
    low = [row for row in free if row[1] <= 1 << 32]
    high = [row for row in free if row[0] >= 1 << 32]
    if len(low) + len(high) != len(free) or not high:
        raise ValueError('Unexpected low/high DDR layout')
    span = [high[0][0], high[-1][1]]
    excluded = subtract([span], high)
    if (len(banks) > MAX_BANKS or len(high) > MAX_MAIN or
            len(excluded) > MAX_EXCLUDED or len(low) > MAX_OUTSIDE):
        raise ValueError("Map exceeds the XNU DDR, main, excluded, or outside range capacity")
    if span[0] % (2 << 20):
        raise ValueError('The first high grant is not 2 MiB aligned')
    return dict(banks=banks, granted=hlos, reserved=subtract(hlos, free), main=high,
                excluded=excluded, outside=low)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--fdt', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--board', help='board name under boards/ (default: $BOARD or piano)')
    args = p.parse_args()
    info = extract(args.fdt, board_dts(args.board))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(info, indent=2) + '\n')
    print(args.output)
