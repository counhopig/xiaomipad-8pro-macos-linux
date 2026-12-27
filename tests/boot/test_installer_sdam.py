#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Verify boot/installer/device SDAM2 base64 sentinels match boot/stage0/handoff.h."""
import base64
from pathlib import Path
import re
import unittest

REPO = Path(__file__).resolve().parents[2]
HANDOFF_H = REPO / 'boot/stage0/handoff.h'
DEVICE_SH = REPO / 'boot/installer/device'


def parse_stage0_ids():
    text = HANDOFF_H.read_text()
    ids = {}
    for name, val in re.findall(r'^\s*(STAGE0_ID_[A-Z0-9_]+)\s*=\s*([0-9]+)u\b', text, re.M):
        ids[name] = int(val)
    return ids


def encode_pair_b64(val):
    return base64.b64encode(bytes([val, 0xFF ^ val])).decode('ascii')


class TestInstallerSdamSentinels(unittest.TestCase):
    def test_next_boot_sentinels_match_handoff_h(self):
        ids = parse_stage0_ids()
        text = DEVICE_SH.read_text()
        expected = {
            'android': ids['STAGE0_ID_ANDROID'],
            'macos': ids['STAGE0_ID_MACOS'],
            'linux': ids['STAGE0_ID_LINUX'],
        }
        for target, val in expected.items():
            m = re.search(
                rf"^\s*{target}\)\s*val='\\([0-7]{{3}})'\s*;\s*inv='\\([0-7]{{3}})'\s*;\s*want='([^']+)'",
                text,
                re.M,
            )
            self.assertIsNotNone(m, f'missing case branch for {target} in boot/installer/device')
            oct_val = int(m.group(1), 8)
            oct_inv = int(m.group(2), 8)
            want_b64 = m.group(3)
            self.assertEqual(oct_val, val, f'{target} value drift vs handoff.h')
            self.assertEqual(oct_inv, 0xFF ^ val, f'{target} complement mismatch')
            self.assertEqual(want_b64, encode_pair_b64(val), f'{target} base64 sentinel drift')

    def test_clear_boot_state_sentinel_matches_handoff_h(self):
        ids = parse_stage0_ids()
        text = DEVICE_SH.read_text()
        m = re.search(r'\[\s*"\$chk"\s*=\s*"([^"]+)"\s*\]', text)
        self.assertIsNotNone(m, 'missing clear-boot-state sentinel check in boot/installer/device')
        # clear-boot-state zeros guard bytes +2..+7 and writes [ANDROID, ~ANDROID] at +6..+7.
        expected_bytes = bytes([0, 0, 0, 0, 0, 0, ids['STAGE0_ID_ANDROID'], 0xFF ^ ids['STAGE0_ID_ANDROID']])
        self.assertEqual(m.group(1), base64.b64encode(expected_bytes).decode('ascii'))


if __name__ == '__main__':
    unittest.main()
