# SPDX-License-Identifier: BSD-2-Clause-Patent
import json
from pathlib import Path
import runpy
import unittest

REPO = Path(__file__).resolve().parents[2]
collection = runpy.run_path(str(REPO / 'tools/build-support/collection.py'))


class TrackpadBinding(unittest.TestCase):
    def setUp(self):
        self.stock = {
            'CFBundleIdentifier': collection['MT_DRIVER'],
            'IOClass': 'AppleMultitouchTrackpadHIDEventDriver',
            'IOProviderClass': 'IOHIDInterface', 'VendorID': 1452, 'ProductIDArray': [613],
            'DeviceUsagePairs': [{'DeviceUsage': 2, 'DeviceUsagePage': 1}],
            'DefaultMultitouchProperties': {'ForceSupported': True, 'ActuationSupported': True},
        }
        self.rules = {collection['MT_RULE']: self.stock}
        self.bundles = [{'CFBundleIdentifier': collection['TOPCASE'], 'IOKitPersonalities': self.rules}]
        spec = json.loads((REPO / 'drivers/board/piano/keyboard/ErhaiKeyboard.json').read_text())
        self.bundles.append({'CFBundleIdentifier': spec['bundle'], 'IOKitPersonalities': spec['personalities']})
        self.cover = spec['personalities']['PianoCoverMultitouch']
        self.expected = {spec['bundle']}
        self.executables = self.expected | {collection['MT_DRIVER'], 'com.apple.driver.AppleMultitouchDriver'}

    def check(self):
        collection['check_trackpad'](self.bundles, self.executables, self.expected)

    def test_donor_without_transport(self):
        self.check()

    def test_stock_parent(self):
        self.stock['IOParentMatch'] = {'IOProviderClass': 'PianoKeyboardMT'}
        with self.assertRaises(ValueError):
            self.check()

    def test_stock_capabilities(self):
        for key in ('ForceSupported', 'ActuationSupported'):
            with self.subTest(key=key):
                self.stock['DefaultMultitouchProperties'][key] = False
                with self.assertRaises(ValueError):
                    self.check()
                self.stock['DefaultMultitouchProperties'][key] = True

    def test_transport(self):
        self.stock['Transport'] = 'USB'
        self.cover['Transport'] = 'I2C'
        self.check()
        for rule in (self.stock, self.cover):
            with self.subTest(driver=rule['IOClass']):
                previous = rule['Transport']
                rule['Transport'] = 'Bluetooth'
                with self.assertRaises(ValueError):
                    self.check()
                rule['Transport'] = previous

    def test_missing_keyboard_only_allowed_when_not_requested(self):
        self.bundles.pop()
        with self.assertRaisesRegex(ValueError, 'PianoCoverMultitouch'):
            self.check()
        self.expected.clear()
        self.check()

    def test_requires_cover_executable(self):
        self.executables.remove('com.apple.driver.AppleMultitouchDriver')
        with self.assertRaisesRegex(ValueError, 'PianoCoverMultitouch'):
            self.check()

    def test_cover_matching_and_capabilities(self):
        for name, bad in [('LocationID', 0x50544d00), ('ProductID', 613), ('VendorID', 0),
                          ('IOProviderClass', 'IOService'), ('DeviceUsagePairs', [])]:
            with self.subTest(name=name):
                original = self.cover[name]
                self.cover[name] = bad
                with self.assertRaisesRegex(ValueError, 'PianoCoverMultitouch'):
                    self.check()
                self.cover[name] = original
        for key in ('ForceSupported', 'ActuationSupported'):
            with self.subTest(name=key):
                self.cover['DefaultMultitouchProperties'][key] = True
                with self.assertRaisesRegex(ValueError, 'cover-specific'):
                    self.check()
                self.cover['DefaultMultitouchProperties'][key] = False
