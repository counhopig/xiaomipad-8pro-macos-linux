# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Synthetic owner inputs only. Never invoke the stock reader."""
from contextlib import redirect_stderr
import io
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from test_fp_extract import EXPECTED, REPO, fp, pil
import owner_inputs as owner


class OwnerFingerprint(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.root = self.base / 'fingerprint'
        self.enterContext(patch.object(owner, 'OWNER', self.base))
        self.enterContext(patch.dict(os.environ, PIANO_PUBLIC_PREBUILT='0'))
        self.collect = self.enterContext(patch.object(subprocess, 'run'))
        self.files = {**EXPECTED, fp.VERSION: b'VERS', fp.TA: pil()}

    def populate(self, root):
        root.mkdir()
        for name, data in self.files.items():
            (root / name).write_bytes(data)

    def skipped(self):
        with redirect_stderr(io.StringIO()) as log, owner.fingerprint() as result:
            self.assertIsNone(result)
        self.assertIn('Warning: Goodix', log.getvalue())
        self.assertNotIn(str(self.base), log.getvalue())

    def test_optional_collection_and_cleanup(self):
        self.collect.return_value.stdout = b'{"status":"warning"}'
        self.skipped()
        self.collect.side_effect = subprocess.TimeoutExpired('private', 75)
        self.skipped()

        def collect(cmd, **kwargs):
            self.assertEqual(cmd[-2], 'collect-fingerprint')
            self.populate(cmd[-1])
            return subprocess.CompletedProcess(cmd, 0, b'{"status":"ok"}')

        self.collect.side_effect = collect
        with owner.fingerprint() as archive:
            self.assertTrue(archive.is_file())
        self.assertFalse(list(self.base.iterdir()))

    def test_invalid_sets_never_fall_back(self):
        self.populate(self.root)
        self.assertEqual(owner.fingerprint_assets(self.root), self.files)
        for name, bad in [(fp.TA, pil()[:-1]), (fp.TA, b'bad'), (fp.VERSION, b'123'),
                          ('cap-s-2.bin', b'A' * 4097), ('mistouch.bin', b'B' * 0x124801),
                          ('mistouch.bin', EXPECTED['cap-s-2.bin'])]:
            with self.subTest(name=name, size=len(bad)):
                path = self.root / name
                path.write_bytes(bad)
                self.skipped()
                path.write_bytes(self.files[name])
        target = self.root / fp.TA
        other = self.base / 'outside'
        target.rename(other)
        self.skipped()
        target.symlink_to(other)
        self.skipped()
        target.unlink()
        target.hardlink_to(other)
        self.skipped()
        other.unlink()
        self.root.rename(other)
        self.root.symlink_to(other)
        self.skipped()
        self.collect.assert_not_called()

    def test_legacy_manual_tree_is_preserved(self):
        legacy = runpy.run_path(str(REPO / 'userland/fingerprint/tests/test_install.py'))
        files = legacy['fixtures'](self.root)
        self.assertEqual(len(files), 14 + 2)
        before = {name: (self.root / name).read_bytes() for name in files}
        self.skipped()
        self.collect.assert_not_called()
        self.assertEqual(before, {name: (self.root / name).read_bytes() for name in files})
