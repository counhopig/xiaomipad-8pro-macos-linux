# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-check the IOKit names on either side of the keyboard policy subscription."""
import json
from pathlib import Path
import re
import unittest


class KeyboardService(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = Path(__file__).resolve().parents[1]
        keyboard = root.parents[2] / 'board/piano/keyboard'
        spec = json.loads((keyboard / 'ErhaiKeyboard.json').read_bytes())
        cls.io_class = spec['personalities']['PianoKeyboard']['IOClass']
        cls.driver = (keyboard / 'PianoKeyboard.cpp').read_text()
        cls.policy = (root / 'Sm8750Policy.cpp').read_text()

    def test_actual_service_and_clamshell_owner(self):
        watched = re.search(r'kWatched\[\]\s*=\s*\{\s*"([^"]+)"', self.policy)
        self.assertEqual(watched[1], self.io_class)
        lid = re.search(r'gArgs\.lid\s*=\s*bootArg\("([^"]+)"', self.driver)
        conflict = re.search(r'gArgs\.keyboardLid\s*=\s*bootArg\("([^"]+)"', self.policy)
        self.assertEqual(conflict[1], lid[1])

    def test_first_hall_reading_notifies_early_subscribers(self):
        # The worker can survey GPIO80 either before or after registerService().
        for method in ('surveyHall', 'acceptHall'):
            with self.subTest(method=method):
                body = self.driver.split(f'void PianoKeyboard::{method}(', 1)[1].split('\n}', 1)[0]
                notify = 'published("piano-keyboard-hall")'
                self.assertEqual(body.count(notify), 1)
                self.assertLess(body.index('setProperty("piano-keyboard-hall"'), body.index(notify))
                if method == 'surveyHall':
                    self.assertLess(body.index('__atomic_store_n(&gHallPresent'), body.index(notify))

    def test_keyboard_events_and_property_names(self):
        published = set(re.findall(r'\bpublished\("([^"]+)"\)', self.driver))
        reads = set(re.findall(r'numberProperty\(kb,\s*"([^"]+)"\)', self.policy))
        self.assertEqual(reads, {'piano-keyboard-attached', 'piano-keyboard-hall'})
        self.assertLessEqual(reads, published)
        # Each GPIO95 edge sends a canonical event plus a compatibility notification.
        event, value = re.search(
            r'strcmp\(name,\s*"([^"]+)"\)\s*&&\s*numberProperty\(provider,\s*"([^"]+)"\)', self.policy).groups()
        self.assertEqual(event, value)
        self.assertIn(event, published)
        self.assertEqual(event, 'piano-keyboard-status')


if __name__ == '__main__':
    unittest.main()
