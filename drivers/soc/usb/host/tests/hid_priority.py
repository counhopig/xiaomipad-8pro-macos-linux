# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check host HID fallback matching against Apple's DriverKit probe score."""
import json
from pathlib import Path
import unittest


class HostHid(unittest.TestCase):
    def test_host_fallbacks(self):
        stack = json.loads(Path(__file__).parents[1].joinpath('Sm8750UsbHostStackA2.json').read_text())
        matches = list(stack['personalities'].values())
        for match in matches:
            self.assertEqual(match['IOParentMatch'], {'IOProviderClass': 'Sm8750UsbHostNub'})
            self.assertIn(match['CFBundleIdentifier'], stack['libraries'])
        interfaces = [m for m in matches if m['IOClass'] == 'IOUSBHostHIDDevice']
        self.assertCountEqual([m['bInterfaceSubClass'] for m in interfaces], [0, 1])
        for match in interfaces:
            self.assertEqual(match['IOProviderClass'], 'IOUSBHostInterface')
            self.assertEqual(match['bInterfaceClass'], 3)
            self.assertEqual(match['IOProbeScore'], 0)
            self.assertLess(match['IOProbeScore'], 1)  # Apple DriverKit HID
            self.assertEqual(match['HIDDefaultBehavior'], '')

        events, = [m for m in matches if m['IOClass'] == 'IOHIDEventDriver']
        self.assertEqual(events['IOProviderClass'], 'IOHIDInterface')
        self.assertEqual(events['IOPropertyMatch'], {'Transport': 'USB'})
        self.assertEqual(events['IOProbeScore'], 2000)
        usages = {(u['DeviceUsagePage'], u['DeviceUsage']) for u in events['DeviceUsagePairs']}
        self.assertTrue({(1, 6), (1, 2), (12, 1)} <= usages)  # keyboard, mouse, consumer


if __name__ == '__main__':
    unittest.main()
