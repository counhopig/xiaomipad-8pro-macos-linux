# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the offline CLI with synthetic ELF64 files only."""

import hashlib
from pathlib import Path
import stat
import struct
import subprocess
import tempfile
import unittest

from piano_mdt import invalid_piano_headers, piano_mdt
from test_install import TA, fixtures

TOOL = Path(__file__).resolve().parents[1] / 'assemble-mdt.py'
HEADER = 64 + 5 * 56


class AssembleTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        # macOS TMPDIR can start with the /var symlink. Keep fixture links intact.
        self.root = Path(temp.name).resolve()
        self.source = self.root / 'test.mdt'
        self.output = self.root / 'result.mdt'
        self.output.write_bytes(b'old')
        self.header = bytearray(HEADER)
        struct.pack_into('<16sHHIQQQIHHH', self.header, 0, b'\x7fELF\2\1\1',
                         3, 183, 1, 0, 64, 0, 0, 64, 56, 5)
        self.segment(0, 0, HEADER)
        self.segment(1, 512, 4)
        self.segment(2, 800, 4)
        self.segment(3, 1024, 4)
        self.segment(4, 4096, 0)
        self.pieces = [self.root / f'test.b{i:02d}' for i in range(5)]
        for path, data in zip(self.pieces, (self.header, b'hash', b'code', b'tail')):
            path.write_bytes(data)
        self.source.write_bytes(self.header + b'hash')

    def segment(self, index, offset, size):
        struct.pack_into('<IIQQQQQQ', self.header, 64 + 56 * index,
                         int(index >= 2), (2 << 24) if index == 1 else 0,
                         offset, 0, 0, size, size or 4096, 1)

    def refresh(self):
        self.pieces[0].write_bytes(self.header)
        self.source.write_bytes(self.header + b'hash')

    def invoke(self, success=False):
        result = subprocess.run([TOOL, self.source, self.output], capture_output=True, text=True)
        if success:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertEqual(result.returncode, 2)
            self.assertNotIn('Traceback', result.stderr)
            self.assertEqual(self.output.read_bytes(), b'old')
        return result.stdout

    def expected(self):
        image = bytearray(1028)
        image[:HEADER] = self.header
        image[512:516] = b'hash'
        image[800:804] = b'code'
        image[1024:] = b'tail'
        return image

    def test_exact_image(self):
        expected = self.expected()
        self.assertEqual(self.invoke(True), f'1028 bytes SHA-256 {hashlib.sha256(expected).hexdigest()}\n')
        self.assertEqual(self.output.read_bytes(), expected)
        self.assertEqual(stat.S_IMODE(self.output.stat().st_mode), 0o600)

        fixtures(self.root)
        self.output.replace(self.root / TA)
        subprocess.run(['perl', TOOL.with_name('validate-assets.pl'), self.root],
                       check=True, capture_output=True)

    def test_short_load_memory(self):
        struct.pack_into('<Q', self.header, 64 + 2 * 56 + 40, 3)
        self.refresh()
        self.invoke()

    def test_no_load_payload(self):
        for i in (2, 3, 4):
            struct.pack_into('<I', self.header, 64 + i * 56, 0)
        self.refresh()
        self.invoke()

    def test_header_only_load(self):
        struct.pack_into('<I', self.header, 64, 1)
        for i in (2, 3):
            struct.pack_into('<I', self.header, 64 + i * 56, 0)
        self.refresh()
        self.invoke()

    def test_output_symlink(self):
        real = self.output.rename(self.root / 'real')
        self.output.symlink_to(real)
        self.invoke()
        self.assertTrue(self.output.is_symlink())

    def test_output_parent_symlink(self):
        alias = self.root / 'alias'
        alias.symlink_to(self.root)
        (self.root / 'nested').mkdir()
        self.output = alias / 'nested' / 'result.mdt'
        self.output.write_bytes(b'old')
        self.invoke()

    def test_embedded_headers_and_hash(self):
        self.pieces[0].unlink()
        self.pieces[1].unlink()
        for meta in (self.header + b'hash', self.expected()[:516]):
            self.source.write_bytes(meta)
            self.invoke(True)
            self.assertEqual(self.output.read_bytes(), self.expected())

    def test_bss_does_not_renumber(self):
        self.segment(3, 4096, 0)
        self.segment(4, 1024, 4)
        self.refresh()
        self.pieces[3].rename(self.pieces[4])
        self.invoke(True)
        self.assertEqual(self.output.read_bytes(), self.expected())

    def test_bad_segment(self):
        for data in (b'', b'abc', b'abcde'):
            self.pieces[2].write_bytes(data)
            self.invoke()
        self.pieces[2].unlink()
        self.invoke()

    def test_unexpected_files(self):
        for path in (self.pieces[4], self.root / 'test.b99', self.root / 'test.b002'):
            path.touch()
            self.invoke()
            path.unlink()

    def test_conflicting_metadata(self):
        self.pieces[1].write_bytes(b'fake')
        self.invoke()
        self.pieces[1].unlink()
        self.pieces[0].write_bytes(bytes(HEADER))
        self.invoke()

    def test_piano_aliases(self):
        expected = piano_mdt(self.source)
        self.assertEqual(self.source.stat().st_size, 4752)
        self.invoke(True)
        self.assertEqual(self.output.read_bytes(), expected)

    def test_invalid_piano_headers(self):
        for case in invalid_piano_headers(self.source):
            with self.subTest(case=case):
                self.invoke()

    def test_piano_dynamic_conflict(self):
        piano_mdt(self.source, conflict=5)
        self.invoke()

    def test_piano_relro_conflict(self):
        piano_mdt(self.source, conflict=7)
        self.invoke()

    def test_piano_relro_one_byte_outside_load(self):
        piano_mdt(self.source, relro_offset=0x48d001)
        self.invoke()

    def test_piano_overlapping_loads(self):
        piano_mdt(self.source, dynamic_type=1)
        self.invoke()

    def test_load_order_and_overlap(self):
        for offset in (700, 802):
            with self.subTest(offset=offset):
                self.segment(3, offset, 4)
                self.refresh()
                self.invoke()
        self.pieces[3].write_bytes(b'deta')
        self.invoke()

    def test_header(self):
        self.pieces[0].unlink()
        for offset, value in ((0, 0), (4, 1), (5, 2), (6, 0), (16, 2), (18, 62),
                              (20, 0), (32, 63), (32, 255), (39, 255), (52, 63),
                              (54, 32), (56, 0), (56, 65)):
            with self.subTest(offset=offset, value=value):
                bad = self.header.copy()
                bad[offset] = value
                self.source.write_bytes(bad + b'hash')
                self.invoke()
        for size in (0, 63, HEADER - 1):
            self.source.write_bytes(self.header[:size])
            self.invoke()

    def test_bounds(self):
        for start, size in ((2**26 - 3, 4), (2**64 - 1, 4), (1, 2**64 - 1)):
            self.segment(2, start, size)
            self.refresh()
            self.invoke()

    def test_symlink(self):
        for path in (self.source, self.pieces[2]):
            real = path.rename(path.with_suffix('.real'))
            path.symlink_to(real)
            self.invoke()
            path.unlink()
            real.rename(path)
        link = self.root / 'alias'
        link.symlink_to(self.root)
        self.source = link / self.source.name
        self.invoke()

    def test_complete_image(self):
        self.source.write_bytes(self.expected())
        self.invoke()
        for path in self.pieces[:4]:
            path.unlink()
        self.invoke()

    def test_replace_failure_cleans_up(self):
        self.output = self.root
        before = set(self.root.iterdir())
        result = subprocess.run([TOOL, self.source, self.output], capture_output=True)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(set(self.root.iterdir()), before)


if __name__ == '__main__':
    unittest.main()
