# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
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
        for byte in (0x7D, 0x7E, 0x7F):
            self.assertIn(byte, SDAM['SDAM_RESERVED'])
        bad_guard = copy.deepcopy(self.board)
        bad_guard['boot']['stage0']['sdam_stage_offset'] = 0x49  # covers 0x49, 0x4a
        with self.assertRaisesRegex(ValueError, 'reserved SDAM'):
            SDAM['validate_sdam_allocations'](bad_guard)
        bad_site = copy.deepcopy(self.board)
        bad_site['sleep']['sdam_poll_offset'] = 0x69  # covers 0x69..0x70
        with self.assertRaisesRegex(ValueError, '0x70'):
            SDAM['validate_sdam_allocations'](bad_site)
        # Stock piano firmware wipes 0x7d..0x7f across Fastboot; 0x45..0x46 persists cleanly.
        self.assertEqual(self.board['boot']['stage0']['sdam_trial_offset'], 0x45)
        for bad_off, hit in ((0x7C, '0x7d'), (0x7D, '0x7d'), (0x7E, '0x7e')):
            bad_trial = copy.deepcopy(self.board)
            bad_trial['boot']['stage0']['sdam_trial_offset'] = bad_off
            with self.assertRaisesRegex(ValueError, hit):
                SDAM['validate_sdam_allocations'](bad_trial)
        bad_trial_end = copy.deepcopy(self.board)
        bad_trial_end['boot']['stage0']['sdam_trial_offset'] = 0x7F
        with self.assertRaisesRegex(ValueError, '0x7f'):
            SDAM['validate_sdam_allocations'](bad_trial_end)
        ok_trial = copy.deepcopy(self.board)
        ok_trial['boot']['stage0']['sdam_trial_offset'] = 0x45
        SDAM['validate_sdam_allocations'](ok_trial)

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

    def test_parse_dts_cvp_strips_comments_scopes_reserved_memory_and_handles_nested_braces(self):
        # Commented-out fake cvp@ node must be ignored.
        commented = '// cvp@dead0000 { reg = <0x0 0xdead0000 0x0 0x1000>; };\n' + self.dts_text
        self.assertEqual(SDAM['parse_dts_cvp'](commented), (0x9CB00000, 0x700000))
        block_commented = '/* cvp@dead0000 { reg = <0x0 0xdead0000 0x0 0x1000>; }; */\n' + self.dts_text
        self.assertEqual(SDAM['parse_dts_cvp'](block_commented), (0x9CB00000, 0x700000))

        # Non-reserved-memory cvp@ node must be ignored.
        outside = '/ { soc { cvp@dead0000 { reg = <0x0 0xdead0000 0x0 0x1000>; }; }; };\n'
        with self.assertRaisesRegex(ValueError, 'missing cvp@'):
            SDAM['parse_dts_cvp'](outside)
        self.assertEqual(SDAM['parse_dts_cvp'](outside + self.dts_text), (0x9CB00000, 0x700000))

        # Closing brace inside a comment or nested subnode before reg must still parse.
        nested = '''
        / {
            reserved-memory {
                cvp@e0000000 {
                    /* note } */
                    sub { a = <1>; };
                    reg = <0x0 0xe0000000 0x0 0x2000>;
                };
            };
        };
        '''
        self.assertEqual(SDAM['parse_dts_cvp'](nested), (0xE0000000, 0x2000))

        # Multiple cvp@ nodes inside reserved-memory must be rejected.
        duplicate = '''
        / {
            reserved-memory {
                cvp@e0000000 { reg = <0x0 0xe0000000 0x0 0x2000>; };
                cvp@e0010000 { reg = <0x0 0xe0010000 0x0 0x2000>; };
            };
        };
        '''
        with self.assertRaisesRegex(ValueError, 'multiple cvp@'):
            SDAM['parse_dts_cvp'](duplicate)

    def test_boot_switch_efi_guid_and_esp_label_parity(self):
        import re
        layout = runpy.run_path(str(REPO / 'tools/installer/layout.py'))
        menu_layouts = runpy.run_path(str(REPO / 'boot/menu/layouts.py'))
        boot_switch_c = (REPO / 'tools/boot-switch/boot-switch.c').read_text(encoding='utf-8')
        install_sh = (REPO / 'tools/boot-switch/linux/install').read_text(encoding='utf-8')
        c_guid = re.search(r'#define\s+EFI_SYSTEM_PART_GUID\s+"([^"]+)"', boot_switch_c).group(1)
        sh_match = re.search(r'if \[ "\$esp_id" != "([0-9a-fA-F-]+) ([^"]+)" \];', install_sh)
        self.assertIsNotNone(sh_match, 'EFI GUID / label check not found in tools/boot-switch/linux/install')
        sh_guid, sh_label = sh_match.group(1), sh_match.group(2)
        expected_guid = layout['EFI'].lower()
        expected_label = menu_layouts['ESP_NAME']
        self.assertEqual(layout['ESP_NAME'], expected_label)
        self.assertEqual(c_guid.lower(), expected_guid)
        self.assertEqual(sh_guid.lower(), expected_guid)
        self.assertEqual(sh_label, expected_label)


if __name__ == '__main__':
    unittest.main()
