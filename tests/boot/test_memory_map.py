#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline: the board UEFI memory map, as tools/piano-memory.py stages it for the stock ABL grant, keeps every
board carve-out reserved and hands the OS all other granted RAM."""
from pathlib import Path
import re
import subprocess
import tempfile
import runpy
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]
MEMORY = runpy.run_path(str(REPO / 'tools/piano-memory.py'))
ABL = REPO / 'tests/linux_uefi/fixtures/abl.dts'
ROW = re.compile(r'\s*\{"([^"]+)",\s*(0x[0-9a-fA-F]+)\w*,\s*(0x[0-9a-fA-F]+)\w*,\s*(.+?)\},?\s*$')
# The firmware's own exception vectors and runtime data stay out of the OS's RAM.
FIRMWARE_OWNED = {'CPU_Vectors', 'Info_Blk', 'Log_Buffer', 'RSRV0', 'Display_Demura', 'Piano_Log'}


def board_table():
    patch = (REPO / 'firmware/piano/uefi-piano.patch').read_text()
    body = patch.split('+++ b/Platforms/Xiaomi/pianoPkg/Library/MemoryMapLib/MemoryMapLib.c\n', 1)[1]
    body = body.split('\ndiff --git', 1)[0].splitlines()[1:]
    return ''.join(line[1:] + '\n' for line in body if line.startswith('+'))


def rows(text):
    """The DDR rows, (start, end, name, attributes), in address order."""
    found = []
    for line in text.splitlines():
        match = ROW.fullmatch(line)
        if match and int(match[2], 16) >= 0x80000000:
            start = int(match[2], 16)
            found.append((start, start + int(match[3], 16), match[1], match[4]))
    return sorted(found)


def usable(table):
    """Rows the OS may take once boot services exit."""
    return [(a, b, name) for a, b, name, attrs in table
            if re.search(r'\b(Conv|BsData)\b', attrs) and not attrs.startswith('NoHob')]


class MemoryMapTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.base = rows(board_table())
        with tempfile.TemporaryDirectory() as temp:
            tree = Path(temp) / 'abl.dtb'
            subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', tree, ABL], check=True)
            cls.blob = tree.read_bytes()
            cls.live = MEMORY['extract'](tree)
        cls.layout = MEMORY['physical_layout'](*(cls.live[key] for key in ('banks', 'granted', 'reserved')))
        cls.staged = rows(MEMORY['fd_map'](cls.layout, board_table())[0])
        board = tomllib.loads((REPO / 'boards/piano/board.toml').read_text())
        cls.carve_outs = sorted((base, base + size, name) for name, base, size in board['sensors']['reserved'])
        cls.processors = [(board['adsp']['image_base'], board['adsp']['image_base'] + board['adsp']['image_size']),
                          (board['adsp']['dtb_base'], board['adsp']['dtb_base'] + board['adsp']['dtb_size']),
                          (board['video']['carveout_base'], board['video']['carveout_base'] + board['video']['carveout_size'])]

    def test_rows_do_not_overlap(self):
        # SEC stops in ValidateMemoryMap when two DDR rows overlap.
        for table in (self.base, self.staged):
            for left, right in zip(table, table[1:]):
                self.assertLessEqual(left[1], right[0], f'{left[2]} overlaps {right[2]}')

    def test_processor_regions_are_reserved(self):
        # Piano keeps the ADSP image outside PIL_Reserved.
        for a, b in self.processors:
            self.assertTrue(any(x <= a < b <= y for x, y, _ in self.carve_outs))

    def test_carve_outs_stay_reserved(self):
        for a, b, name in self.carve_outs + [(a, b, 'processor region') for a, b in self.processors]:
            for x, y, row in usable(self.staged):
                self.assertFalse(x < b and a < y, f'{row} hands the OS part of {name}')

    def test_os_gets_granted_ram(self):
        offered = MEMORY['merge']([[a, b] for a, b, _ in usable(self.staged)])
        self.assertEqual(MEMORY['subtract'](offered, self.layout['granted']), [], 'the OS is offered RAM ABL does not grant')
        expected = MEMORY['subtract'](self.layout['granted'], self.layout['reserved'])
        for a, b in MEMORY['subtract'](expected, offered):
            holders = {name for x, y, name, _ in self.staged if x < b and a < y}
            self.assertTrue(holders and holders <= FIRMWARE_OWNED, f'{a:#x}..{b:#x} withheld by {holders or "no row"}')

    def test_reservations_from_abl_and_board(self):
        # ABL starts one grant mid-page. The first 2 KiB cannot be used.
        # The next two reservations come from /memreserve/ and /reserved-memory.
        # Only the board DTS supplies the ramoops range at the top of RAM.
        self.assertEqual(self.live['reserved'], [[0x81cf4800, 0x81cf5000],
                                                [0x81cf6000, 0x81cf7000],
                                                [0xa3500000, 0xa3900000],
                                                [0xbffe00000, 0xbfff00000]])
        bare = MEMORY['physical_layout'](self.live['banks'], self.live['granted'], [])
        self.assertEqual(bare['reserved'], [[0x81cf4800, 0x81cf5000], [0xbffe00000, 0xbfff00000]])
        self.assertEqual(self.live['banks'], [[0x80000000, 0x100000000],
                                             [0x880000000, 0xa00000000],
                                             [0xa00000000, 0xc00000000]])
        for a, b in self.live['reserved']:
            self.assertFalse(any(x < b and a < y for x, y, _ in usable(self.staged)))

    def test_rejects_invalid_grants_and_truncated_fdt(self):
        with self.assertRaisesRegex(ValueError, 'Invalid flattened device tree'):
            MEMORY['nodes'](self.blob[:-1])
        with self.assertRaisesRegex(ValueError, 'DDR banks overlap'):
            MEMORY['physical_layout'](self.live['banks'] * 2, self.live['granted'], [])
        with self.assertRaisesRegex(ValueError, 'inconsistent DDR banks'):
            MEMORY['physical_layout'](self.live['banks'], [[0, 4096]], [])


if __name__ == '__main__':
    unittest.main()
