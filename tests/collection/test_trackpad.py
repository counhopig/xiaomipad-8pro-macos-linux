# SPDX-License-Identifier: BSD-2-Clause-Patent
from copy import deepcopy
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
            'IOProbeScore': 100, 'TrackpadEmbedded': False, 'BuildAMDWithMTInit': True,
            'DefaultMultitouchProperties': {'ForceSupported': True, 'ActuationSupported': True,
                                            'MT Built-In': False, 'SupportsGestureScrolling': True},
        }
        self.rules = {collection['MT_RULE']: self.stock}
        self.bundles = [{'CFBundleIdentifier': collection['TOPCASE'], 'IOKitPersonalities': self.rules}]
        spec = json.loads((REPO / 'drivers/board/piano/keyboard/ErhaiKeyboard.json').read_text())
        self.bundles.append({'CFBundleIdentifier': spec['bundle'], 'IOKitPersonalities': spec['personalities']})
        self.original = deepcopy(self.stock)
        collection['add_cover_trackpad'](self.bundles)
        self.cover = self.rules['PianoCoverMultitouch']
        self.expected = {spec['bundle']}
        self.executables = self.expected | {collection['MT_DRIVER'], 'com.apple.driver.AppleMultitouchDriver'}

    def check(self):
        collection['check_trackpad'](self.bundles, self.executables, self.expected)

    def test_donor_without_transport(self):
        self.check()
        self.assertEqual(self.stock, self.original)
        self.assertNotIn('PianoCoverMultitouch', self.bundles[-1]['IOKitPersonalities'])
        self.assertGreater(self.cover['IOProbeScore'], self.stock['IOProbeScore'])
        self.assertEqual(self.cover['IOParentMatch'], {'IOProviderClass': 'PianoKeyboardMT'})

    def test_no_special_match_without_cover_driver(self):
        del self.rules['PianoCoverMultitouch']
        self.bundles.pop()
        collection['add_cover_trackpad'](self.bundles)
        self.assertEqual(self.rules, {collection['MT_RULE']: self.original})
        collection['check_trackpad'](self.bundles, self.executables, set())

    def test_missing_cover_rule(self):
        del self.rules['PianoCoverMultitouch']
        with self.assertRaisesRegex(ValueError, 'PianoCoverMultitouch'):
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
        self.cover['Transport'] = 'USB'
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
        with self.assertRaisesRegex(ValueError, 'PianoCoverMultitouch'):
            self.check()
        del self.rules['PianoCoverMultitouch']
        self.check()

    def test_requires_cover_executable(self):
        for driver in self.executables.copy():
            with self.subTest(driver=driver), self.assertRaises(ValueError):
                collection['check_trackpad'](self.bundles, self.executables - {driver}, self.expected)

    def test_cover_matching_and_capabilities(self):
        for name, bad in [('IOParentMatch', {'IOProviderClass': 'IOHIDDevice'}), ('ProductIDArray', [641]),
                          ('IOProbeScore', self.stock['IOProbeScore']), ('VendorID', 0),
                          ('IOClass', 'AppleMultitouchHIDEventDriverV2'), ('TrackpadEmbedded', True),
                          ('BuildAMDWithMTInit', False), ('CFBundleIdentifier', 'com.apple.driver.AppleMultitouchDriver'),
                          ('IOProviderClass', 'IOService'), ('DeviceUsagePairs', [])]:
            with self.subTest(name=name):
                original = self.cover[name]
                self.cover[name] = bad
                with self.assertRaisesRegex(ValueError, 'PianoCoverMultitouch'):
                    self.check()
                self.cover[name] = original
        defaults = self.cover['DefaultMultitouchProperties']
        for key in ('ForceSupported', 'ActuationSupported', 'MT Built-In', 'SupportsGestureScrolling'):
            with self.subTest(key=key):
                defaults[key] = not defaults[key]
                with self.assertRaisesRegex(ValueError, 'cover-specific'):
                    self.check()
                defaults[key] = not defaults[key]
        self.assertEqual(self.stock, self.original)
