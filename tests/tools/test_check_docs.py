# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Unit tests for tools/check-docs.py."""
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
CHECK_DOCS = runpy.run_path(str(REPO / 'tools/check-docs.py'))


class CheckDocsTest(unittest.TestCase):
    def test_markdown_files_excludes_origin_trees_outside_drivers(self):
        files = {p.relative_to(REPO).as_posix() for p in CHECK_DOCS['markdown_files']()}
        for prefix in ('image/apfs-tools/', 'userland/metal/macOS-DroidVM/', 'userland/metal/NativeMetal/', 'userland/metal-v2/'):
            self.assertFalse(any(f.startswith(prefix) for f in files), f'ORIGIN tree not excluded: {prefix}')

    def test_resolve_allows_github_relative_and_rejects_arbitrary_escape(self):
        doc = CHECK_DOCS['Doc'](REPO / 'docs/BUILD.md')
        self.assertIsNone(CHECK_DOCS['resolve'](doc, '../../issues/1'))
        self.assertIsNone(CHECK_DOCS['resolve'](doc, '../../releases/tag/v1.0'))
        self.assertIsNone(CHECK_DOCS['resolve'](doc, '../../blob/main/README.md'))
        self.assertIsNone(CHECK_DOCS['resolve'](doc, '../../tree/main/docs'))
        for bad in (
            '../../../../etc/passwd',
            '../../blob/../../etc/passwd',
            '../../tree/main/../../../etc/passwd',
            '../../blob/main/a/../b',
            '../../issues/../evil',
        ):
            with self.subTest(target=bad):
                escaped = CHECK_DOCS['resolve'](doc, bad)
                self.assertIsInstance(escaped, tuple)
                self.assertIsNone(escaped[0])
                self.assertIn('escapes repository', escaped[1])
        self.assertFalse(CHECK_DOCS['is_github_relative']('../../blob/'))

    def test_rule_errors_reports_missing_contributing_heading(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'CONTRIBUTING.md').write_text('# Contributing\n', encoding='utf-8')
            (root / 'CONTRIBUTING.en.md').write_text('# Contributing\n', encoding='utf-8')
            g = CHECK_DOCS['rule_errors'].__globals__
            with patch.dict(g, {'ROOT': root}):
                errors = CHECK_DOCS['rule_errors']()
        self.assertTrue(errors)
        self.assertTrue(all('missing expected heading' in err for err in errors), errors)


if __name__ == '__main__':
    unittest.main()
