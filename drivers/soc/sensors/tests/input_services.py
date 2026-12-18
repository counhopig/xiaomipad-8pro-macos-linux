# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare the sensor driver and rotation agent with the tablet's IOKit providers."""
import json
from pathlib import Path
import re
import unittest


SENSORS = Path(__file__).resolve().parents[1]
BOARD = SENSORS.parents[1] / 'board/piano'
AGENT = (SENSORS / 'Sm8750Rotate/daemon/sm8750-rotated.m').read_text()


class InputServices(unittest.TestCase):
    def test_cover_conditions(self):
        spec = json.loads((BOARD / 'keyboard/PianoKeyboard.json').read_bytes())
        service = spec['personalities']['PianoKeyboard']['IOClass']
        driver = (BOARD / 'keyboard/PianoKeyboard.cpp').read_text()
        events = set(re.findall(r'\bpublished\("([^"]+)"\)', driver))
        streams = (SENSORS / 'Sm8750Sensors/Sm8750Sensors.cpp').read_text()
        self.assertEqual(re.search(r'gKeyboard\s*=\s*\{\s*"([^"]+)"', streams)[1], service)
        self.assertEqual(re.search(r'gKeyboard\s*=\s*\{\.cls\s*=\s*"([^"]+)"', AGENT)[1], service)
        reads = set(re.findall(r'property\(keyboard,\s*"([^"]+)"', streams))
        self.assertEqual(reads, {'piano-keyboard-attached', 'piano-keyboard-hall'})
        self.assertLessEqual(reads, events)
        self.assertEqual(re.search(r'#define COVER_PROPERTY "([^"]+)"', AGENT)[1], 'piano-keyboard-attached')

    def test_rotation_property(self):
        spec = json.loads((BOARD / 'touch/PianoTouch.json').read_bytes())
        service = spec['personalities']['PianoTouch']['IOClass']
        self.assertEqual(re.search(r'gTouch\s*=\s*\{\.cls\s*=\s*"([^"]+)"', AGENT)[1], service)
        header = (BOARD / 'touch/TouchRotation.h').read_text()
        key = re.search(r'#define PAT_PROPERTY "([^"]+)"', header)[1]
        self.assertEqual(re.search(r'#define TOUCH_PROPERTY "([^"]+)"', AGENT)[1], key)


if __name__ == '__main__':
    unittest.main()
