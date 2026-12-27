# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Contract test: thermal IORegistry keys read by PianoStatus match Sm8750Thermal."""
from pathlib import Path
import re
import unittest

REPO = Path(__file__).resolve().parents[3]
SYSTEM_METRICS = REPO / 'userland/menubar/SystemMetrics.m'
THERMAL_SRC = REPO / 'drivers/soc/thermal/Sm8750Thermal.cpp'


def published_thermal_keys(source: str) -> set[str]:
    keys = set(re.findall(r'\bsetProperty\(\s*"([^"]+)"', source))
    # Dynamic per-domain keys formatted via snprintf(name, sizeof(name), "cpu%u-...", d)
    # and published with setProperty(name, ...) before the next snprintf or closing brace.
    for match in re.finditer(
        r'snprintf\(\s*(\w+)\s*,\s*sizeof\(\s*\1\s*\)\s*,\s*"((?:cpu%u|gpu)-[^"]+)"',
        source,
    ):
        var, fmt = match.group(1), match.group(2)
        tail = source[match.end():]
        stops = [m.start() for pat in (r'\bsnprintf\s*\(', r'\}') if (m := re.search(pat, tail))]
        window = tail[:min(stops)] if stops else tail
        if re.search(rf'\bsetProperty\(\s*{re.escape(var)}\b', window):
            keys.add(fmt)
    return keys


def queried_thermal_keys(source: str) -> set[str]:
    keys: set[str] = set()
    keys.update(re.findall(r'"((?:cpu%u|gpu)-[^"]*-deci-c)"', source))
    keys.update(re.findall(r'snprintf\(\s*\w+\s*,\s*sizeof\(\s*\w+\s*\)\s*,\s*"(cpu%u-[^"]+)"', source))
    keys.update(re.findall(r'regReadInt64\(\s*thermal\s*,\s*CFSTR\("([^"]+)"\)', source))
    return keys


class ThermalKeysContractTest(unittest.TestCase):
    def test_menubar_thermal_keys_match_driver(self):
        published = published_thermal_keys(THERMAL_SRC.read_text(encoding='utf-8'))
        queried = queried_thermal_keys(SYSTEM_METRICS.read_text(encoding='utf-8'))
        self.assertIn('cpu%u-temp-deci-c', published)
        self.assertIn('gpu-temp-deci-c', published)
        self.assertIn('cpu%u-temp-deci-c', queried)
        self.assertIn('hottest-cpu-deci-c', queried)
        self.assertIn('cpu-speed-limit', queried)
        missing = sorted(queried - published)
        self.assertEqual(missing, [], f'SystemMetrics.m queries unpublished Sm8750Thermal keys: {missing}')

    def test_identity_and_missing_caps_survive_collection_and_rendering(self):
        src = SYSTEM_METRICS.read_text()
        view = (SYSTEM_METRICS.parent / 'StatusPopoverView.m').read_text()
        for key in ('cpu%u-current-khz', 'cpu%u-max-khz', 'cpu%u-ceiling-khz', 'cpu%u-temp-deci-c'):
            self.assertIn(key, queried_thermal_keys(src))
        self.assertIn('&out.clusters[d]', src)
        self.assertNotIn('clusterSortKey', src)
        self.assertIn('prime = details.clusters[1], perf = details.clusters[0]', view)
        self.assertIn('frequency(c.ceilingKhz)', view)
        self.assertNotIn('ceilingKhz ?:', view)
        self.assertRegex(src, r'ceilingKhz = [^;]+ : 0;')
        self.assertRegex(view, r'speedLimitValid \? [^;]+ : @"--";')
        self.assertNotIn('sm8750-dpu-refresh-hz"', src)
        self.assertIn('sm8750-dpu-refresh-mhz', src)
        self.assertIn('status_refresh_hz(milliHz)', src)
        self.assertIn('CGDisplayIsBuiltin(display)', src)
        self.assertIn('status_usb_step(step)', src)
        self.assertNotIn('_pageSize = 4096', src)

    def test_parser_does_not_bleed_into_neighbor_snprintf(self):
        src = THERMAL_SRC.read_text(encoding='utf-8')
        removed, count = re.subn(
            r'(snprintf\(\s*name\s*,\s*sizeof\(\s*name\s*\)\s*,\s*"cpu%u-temp-deci-c"\s*,\s*d\s*\);\s*)'
            r'setProperty\(\s*name\b[^;]*;',
            r'\1',
            src,
            count=1,
        )
        self.assertEqual(count, 1)
        self.assertNotIn('cpu%u-temp-deci-c', published_thermal_keys(removed))
        self.assertIn('cpu%u-boost-samples', published_thermal_keys(removed))

        brace_bounded = (
            'if (ok) {\n'
            '    snprintf(name, sizeof(name), "cpu%u-foo", d);\n'
            '}\n'
            'snprintf(name, sizeof(name), "cpu%u-bar", d);\n'
            'setProperty(name, 1, 32);\n'
        )
        self.assertEqual(published_thermal_keys(brace_bounded), {'cpu%u-bar'})

        next_snprintf_bounded = (
            'snprintf(name, sizeof(name), "cpu%u-foo", d);\n'
            'snprintf(name, sizeof(name), "cpu%u-bar", d);\n'
            'setProperty(name, 1, 32);\n'
        )
        self.assertEqual(published_thermal_keys(next_snprintf_bounded), {'cpu%u-bar'})


if __name__ == '__main__':
    unittest.main()
