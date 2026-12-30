# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Contract of all string tables, including conditional and macro lookups."""
from pathlib import Path
import re
import plistlib
import tempfile
from fixture_bundle import stage
import unittest

MENU = Path(__file__).resolve().parents[1]
ENTRY = re.compile(r'^"([^"]+)"\s*=\s*"((?:\\.|[^"\\])*)";$')
CALL = re.compile(r'\b(?:LPop|L|NSLocalizedString(?:FromTable|WithDefaultValue)?)\s*\(')
LITERAL = re.compile(r'@"((?:\\.|[^"\\])*)"')
SPEC = re.compile(r'%(?:\d+\$)?[+#0 \-]*\d*(?:\.\d+)?(?:hh|ll|[hlqztjL])?[@diuoxXfFeEgGaAcCsSp%]')


def lookups(source):
    """Collect all literal branches of the first argument, even nested ternaries."""
    keys = set()
    for match in CALL.finditer(source):
        pos, depth = match.end(), 1
        while pos < len(source) and depth:
            literal = LITERAL.match(source, pos)
            if literal:
                keys.add(literal[1])
                pos = literal.end()
                continue
            token = source[pos]
            if token == ',' and depth == 1:
                break
            depth += (token == '(') - (token == ')')
            pos += 1
    return keys


class LocalizationTest(unittest.TestCase):
    def table(self, lang):
        table = {}
        for n, line in enumerate((MENU / f'{lang}.lproj/Localizable.strings').read_text().splitlines(), 1):
            if not line.strip() or line.startswith('/*'):
                continue
            entry = ENTRY.fullmatch(line)
            self.assertIsNotNone(entry, f'{lang} line {n}')
            key, value = entry.groups()
            self.assertNotIn(key, table, f'{lang} duplicate key on line {n}')
            self.assertTrue(value.strip(), key)
            table[key] = value
        return table

    def test_fingerprint_states(self):
        states = "title checking disabled driver abi helper denied error unreachable reachable".split()
        reachable = {"en": "Broker reachable", "zh-Hans": "代理服务可连接", "zh-Hant": "代理服務可連線"}
        for lang, wording in reachable.items():
            table = self.table(lang)
            self.assertEqual(len({table["fp." + key] for key in states}), len(states))
            self.assertEqual(table["fp.reachable"], wording)
            self.assertNotIn("Touch ID", table["fp.title"])

    def test_fingerprint_management(self):
        keys = "summary enroll verify rename invalidName delete enable disable touch retry saving lift busy".split()
        for lang in ("en", "zh-Hans", "zh-Hant"):
            table = self.table(lang)
            strings = [table["fp." + k] for k in keys]
            self.assertEqual(len(set(strings)), len(keys))
            self.assertEqual(SPEC.findall(table["fp.summary"]), ["%u", "%@"])
            self.assertEqual(SPEC.findall(table["fp.lift"]), ["%u"])
            self.assertIn("63", table["fp.invalidName"])
            self.assertIn("UTF-8", table["fp.invalidName"])
            self.assertNotEqual(table["fp.invalidName"], table["fp.unreachable"])
            self.assertIn("sudo", table["fp.enable"])
            self.assertIn("sudo", table["fp.disable"])
            if lang != "en":
                for value in strings:
                    self.assertRegex(value, r"[\u4e00-\u9fff]")

    def test_osk_feedback(self):
        keys = "shown hidden on off resume paused attached attachedPause retry wait".split()
        for lang in ("en", "zh-Hans", "zh-Hant"):
            table = self.table(lang)
            labels = [table['osk.' + key] for key in keys]
            self.assertEqual(len(set(labels)), len(keys))
            if lang != "en":
                for label in labels:
                    self.assertRegex(label, r"[\u4e00-\u9fff]")

    def test_runtime_keys_and_parity(self):
        en, zh = self.table('en'), self.table('zh-Hans')
        hant = self.table('zh-Hant')
        self.assertEqual(en.keys(), hant.keys())
        keys = set()
        for source in [*MENU.glob('*.m'), *MENU.glob('*.h')]:
            keys.update(lookups(source.read_text()))
        self.assertGreater(len(keys), 100)
        self.assertEqual(en.keys(), zh.keys())
        self.assertEqual(keys - en.keys(), set(), 'missing translations')
        self.assertEqual(en.keys() - keys, set(), 'unused translations')
        for key in keys:
            with self.subTest(key=key):
                for table in (zh, hant):
                    self.assertEqual(SPEC.findall(en[key]), SPEC.findall(table[key]))
        for table in (en, zh, hant):
            self.assertNotEqual(table['osk.show'], table['osk.hide'])
            self.assertNotEqual(table['osk.protected'], table['osk.unavailable'])
            self.assertTrue(table['osk.auto'] and table['osk.hint'])
        self.assertEqual(zh['panel.mem.kv.wired'], '固定内存')
        self.assertNotIn('Free', en['panel.mem.kv.availSwap'])
        self.assertNotIn(chr(96), en['changelog.upgradeHint'])

    def test_darwin_main_bundle(self):
        with tempfile.TemporaryDirectory() as out:
            app = Path(out) / 'StatusFixture.app'
            stage(app)
            info = plistlib.loads((app / 'Contents/Info.plist').read_bytes())
            self.assertEqual(info['CFBundleExecutable'], 'popover-test')
            self.assertEqual(info['CFBundleLocalizations'], ['en', 'zh-Hans', 'zh-Hant'])
            for lang in info['CFBundleLocalizations']:
                name = f'{lang}.lproj/Localizable.strings'
                staged = app / 'Contents/Resources' / name
                self.assertEqual(staged.read_bytes(), (MENU / name).read_bytes())
                table = self.table(lang)
                self.assertIn('%@', table['mode.restore'])
                self.assertIn('%@', table['mode.confirmed'])

    def test_lookup_extraction(self):
        self.assertEqual(lookups('LPop((v & 1) ? @"one" : @"two"); L(@"key"); '
                                 'NSLocalizedString(@"macro", @"comment");'),
                         {'one', 'two', 'key', 'macro'})
        self.assertEqual(SPEC.findall('%.2f A %+.1f W %u%% 0x%x %@'), ['%.2f', '%+.1f', '%u', '%%', '%x', '%@'])


if __name__ == '__main__':
    unittest.main()
