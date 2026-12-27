# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The piano SEC/DXE profile has no stock partition configuration input."""
from pathlib import Path
import runpy
import unittest

ROOT = Path(__file__).resolve().parents[2]


class FirmwareProfile(unittest.TestCase):
    def test_no_stock_ffs(self):
        for name in ('firmware/piano/uefi-piano.patch', 'tools/fw-stage-profile.py',
                     'tools/boot-stage-darwin.py', 'tools/uefi-ufs-stage.py'):
            text = (ROOT / name).read_text().lower()
            for marker in ('secpart', 'a1e235de', 'include/raw.inc'):
                self.assertNotIn(marker, text, name)
        build = runpy.run_path(str(ROOT / 'tools/build'))
        self.assertNotEqual(build['firmware_version'](True), build['firmware_version'](False))


if __name__ == '__main__':
    unittest.main()
