# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for shared PMK8550 SDAM2 and CVP hardware-contract validators."""
import copy
from pathlib import Path
import runpy
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]
SDAM = runpy.run_path(str(REPO / 'tools/build-support/sdam.py'))


class HardwareContractsTest(unittest.TestCase):
    def setUp(self):
        self.board = tomllib.loads((REPO / 'boards/piano/board.toml').read_text(encoding='utf-8'))
        self.fw_pin = tomllib.loads((REPO / 'pins/firmware.lock.toml').read_text(encoding='utf-8'))['piano']
        self.dts_text = (REPO / 'boards/piano/piano.dts').read_text(encoding='utf-8')

    def test_piano_board_passes_sdam_and_cvp_validation(self):
        allocs = SDAM['validate_sdam_allocations'](self.board, source='boards/piano/board.toml')
        self.assertEqual(len(allocs), 7)
        base, size = SDAM['validate_cvp_layout'](self.board, self.fw_pin, self.dts_text, source='boards/piano/board.toml')
        self.assertEqual((base, size), (0x9CB00000, 0x700000))

    def test_sdam_rejects_reserved_firmware_bytes(self):
        self.assertIn(0x4A, SDAM['SDAM_RESERVED'])
        self.assertIn(0x70, SDAM['SDAM_RESERVED'])
        bad_guard = copy.deepcopy(self.board)
        bad_guard['boot']['stage0']['sdam_stage_offset'] = 0x49  # covers 0x49, 0x4a
        with self.assertRaisesRegex(ValueError, 'reserved SDAM'):
            SDAM['validate_sdam_allocations'](bad_guard)
        bad_site = copy.deepcopy(self.board)
        bad_site['sleep']['sdam_poll_offset'] = 0x69  # covers 0x69..0x70
        with self.assertRaisesRegex(ValueError, '0x70'):
            SDAM['validate_sdam_allocations'](bad_site)

    def test_sdam_rejects_pairwise_overlap_and_header_bytes(self):
        bad_overlap = copy.deepcopy(self.board)
        bad_overlap['boot']['stage0']['sdam_offset'] = 0x62  # overlaps USB host trace 0x62..0x65
        with self.assertRaisesRegex(ValueError, 'overlaps'):
            SDAM['validate_sdam_allocations'](bad_overlap)
        bad_poll_overlap = copy.deepcopy(self.board)
        bad_poll_overlap['boot']['stage0']['sdam_offset'] = 0x68  # overlaps sleep forensics 0x68..0x6f
        with self.assertRaisesRegex(ValueError, 'overlaps'):
            SDAM['validate_sdam_allocations'](bad_poll_overlap)
        bad_header = copy.deepcopy(self.board)
        bad_header['sleep']['sdam_poll_offset'] = 0x44
        with self.assertRaisesRegex(ValueError, '0x45'):
            SDAM['validate_sdam_allocations'](bad_header)

    def test_cvp_rejects_mismatch_overlap_and_out_of_bounds(self):
        bad_pin = dict(self.fw_pin, ramoops_base=0x9CB01000)
        with self.assertRaisesRegex(ValueError, 'base mismatch'):
            SDAM['validate_cvp_layout'](self.board, bad_pin, self.dts_text)
        bad_dts = self.dts_text.replace('cvp@9cb00000', 'cvp@9cb01000').replace(
            'reg = <0x0 0x9cb00000 0x0 0x700000>;', 'reg = <0x0 0x9cb01000 0x0 0x700000>;')
        with self.assertRaisesRegex(ValueError, 'base mismatch'):
            SDAM['validate_cvp_layout'](self.board, self.fw_pin, bad_dts)
        bad_panic = copy.deepcopy(self.board)
        bad_panic['reset']['panic_record_offset'] = 0x0800  # overlaps stage0 mailbox [0, 0x1000)
        with self.assertRaisesRegex(ValueError, 'overlaps'):
            SDAM['validate_cvp_layout'](bad_panic, self.fw_pin, self.dts_text)
        bad_console = dict(self.fw_pin, console_offset=0x600000, console_size=0x200000)
        with self.assertRaisesRegex(ValueError, 'outside CVP'):
            SDAM['validate_cvp_layout'](self.board, bad_console, self.dts_text)


if __name__ == '__main__':
    unittest.main()
