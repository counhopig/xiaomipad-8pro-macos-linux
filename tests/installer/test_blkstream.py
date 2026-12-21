#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host ASan+UBSan verification for boot/installer/blkstream.c and Serial.stream_sparse()."""
import contextlib
import io
import os
from pathlib import Path
import pty
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import transport
from transport import Serial

BLK_SIZE = 4096
MAGIC = b'PBLK'
OP_WRITE = 1
OP_FILL_ZERO = 2
OP_FLUSH = 3
OP_DONE = 4


def pack_frame(op, start_block, block_count, payload=b'', crc=None):
    if crc is None:
        crc = (zlib.crc32(payload) & 0xFFFFFFFF) if op == OP_WRITE else 0
    return struct.pack('<4sIQII', MAGIC, op, start_block, block_count, crc) + payload


def build_sparse(total_blocks, chunks):
    """Build an Android sparse image from (kind, block_count, payload_bytes) tuples."""
    hdr = struct.pack('<IHHHHIIII', 0xED26FF3A, 1, 0, 28, 12, BLK_SIZE, total_blocks, len(chunks), 0)
    parts = [hdr]
    for kind, count, payload in chunks:
        parts.append(struct.pack('<HHII', kind, 0, count, 12 + len(payload)))
        parts.append(payload)
    return b''.join(parts)


class BlkstreamTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        cls.binary = Path(cls._tmp.name) / 'blkstream'
        compiler = os.environ.get('CC', 'cc')
        subprocess.run(
            [
                compiler, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                '-DBLKSTREAM_HOST_TEST',
                str(REPO / 'boot/installer/blkstream.c'), '-o', str(cls.binary),
            ],
            check=True,
        )

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def run_bin(self, device, size, payload, heartbeat=None):
        cmd = [str(self.binary), str(device), str(size)]
        if heartbeat is not None:
            cmd.append(str(heartbeat))
        return subprocess.run(cmd, input=payload, capture_output=True, timeout=30)

    def test_write_fill_flush_done_and_heartbeat(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            dev = root / 'part.img'
            hb = root / 'heartbeat'
            blocks = 16
            sentinel = b'\xAA' * (blocks * BLK_SIZE)
            dev.write_bytes(sentinel)

            p0 = bytes((i * 17) & 0xFF for i in range(2 * BLK_SIZE))
            p1 = bytes((i * 31 + 7) & 0xFF for i in range(BLK_SIZE))
            stream = (
                pack_frame(OP_WRITE, 1, 2, p0) +
                pack_frame(OP_FILL_ZERO, 5, 3) +
                pack_frame(OP_FLUSH, 0, 0) +
                pack_frame(OP_WRITE, 15, 1, p1) +
                pack_frame(OP_DONE, 0, 0)
            )
            res = self.run_bin(dev, blocks * BLK_SIZE, stream, heartbeat=hb)
            self.assertEqual(res.returncode, 0, res.stderr.decode(errors='replace'))
            self.assertEqual(res.stdout, b'READY\nOK\nOK\nOK\nOK\nOK\n')
            self.assertTrue(hb.is_file())
            self.assertRegex(hb.read_text().strip(), r'^[0-9]+$')

            expected = bytearray(sentinel)
            expected[1 * BLK_SIZE:3 * BLK_SIZE] = p0
            expected[5 * BLK_SIZE:8 * BLK_SIZE] = bytes(3 * BLK_SIZE)
            expected[15 * BLK_SIZE:16 * BLK_SIZE] = p1
            self.assertEqual(dev.read_bytes(), bytes(expected))

    def test_crc_mismatch_refuses_without_writing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            dev = root / 'part.img'
            hb = root / 'heartbeat'
            original = b'\x55' * (4 * BLK_SIZE)
            dev.write_bytes(original)

            payload = b'\x11' * BLK_SIZE
            bad_crc = (zlib.crc32(payload) ^ 1) & 0xFFFFFFFF
            res = self.run_bin(dev, 4 * BLK_SIZE, pack_frame(OP_WRITE, 1, 1, payload, crc=bad_crc), heartbeat=hb)
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(res.stdout, b'READY\nERR crc\n')
            self.assertEqual(dev.read_bytes(), original)

    def test_bounds_and_protocol_rejections(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            dev = root / 'part.img'
            hb = root / 'heartbeat'
            dev.write_bytes(bytes(8 * BLK_SIZE))

            # Wrong device size
            res = self.run_bin(dev, 4 * BLK_SIZE, b'', heartbeat=hb)
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(res.stdout, b'ERR devsize\n')

            # Unaligned partition size
            res = self.run_bin(dev, 8 * BLK_SIZE + 1, b'', heartbeat=hb)
            self.assertNotEqual(res.returncode, 0)
            self.assertEqual(res.stdout, b'ERR size\n')

            cases = [
                ('bad-magic', b'NOPE' + bytes(20), b'READY\nERR magic\n'),
                ('bad-op', pack_frame(99, 0, 0), b'READY\nERR op\n'),
                ('zero-write', pack_frame(OP_WRITE, 0, 0), b'READY\nERR range\n'),
                ('too-big-write', pack_frame(OP_WRITE, 0, 1025), b'READY\nERR range\n'),
                ('oob-write', pack_frame(OP_WRITE, 7, 2), b'READY\nERR range\n'),
                ('overflow-write', pack_frame(OP_WRITE, (1 << 64) - 1, 1), b'READY\nERR range\n'),
                ('oob-zero', pack_frame(OP_FILL_ZERO, 6, 3), b'READY\nERR range\n'),
                ('nonzero-crc-zero', pack_frame(OP_FILL_ZERO, 0, 1, crc=1), b'READY\nERR range\n'),
                ('eof-before-done', b'', b'READY\nERR eof\n'),
            ]
            for label, data, expected_out in cases:
                with self.subTest(case=label):
                    res = self.run_bin(dev, 8 * BLK_SIZE, data, heartbeat=hb)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertEqual(res.stdout, expected_out)

    def test_serial_stream_sparse_end_to_end_over_server_pty(self):
        master, slave = pty.openpty()
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            # 1200 blocks = 4.6875 MiB -> exercises multi-frame RAW splitting (>1024 blocks) plus FILL, DONT_CARE, CRC32.
            total_blocks = 1200
            part_bytes = total_blocks * BLK_SIZE
            dev = root / 'macos.img'
            hb = root / 'heartbeat'
            sentinel = b'\xCC' * part_bytes
            dev.write_bytes(sentinel)

            raw_blocks = 1050
            raw_data = os.urandom(raw_blocks * BLK_SIZE)
            fill_pattern = b'\x12\x34\x56\x78'
            sparse_path = root / 'update.sparse'
            sparse_path.write_bytes(build_sparse(
                total_blocks,
                [
                    (0xCAC3, 10, b''),                # DONT_CARE: blocks 0..9 untouched
                    (0xCAC1, raw_blocks, raw_data),   # RAW: blocks 10..1059 (split 1024 + 26)
                    (0xCAC2, 40, bytes(4)),           # FILL zero: blocks 1060..1099
                    (0xCAC2, 20, fill_pattern),       # FILL non-zero: blocks 1100..1119
                    (0xCAC3, 80, b''),                # DONT_CARE: blocks 1120..1199 untouched
                    (0xCAC4, 0, bytes(4)),            # CRC32 chunk (skipped)
                ],
            ))

            server = REPO / 'boot/installer/server'
            command = ['bash', str(server)]
            if sys.platform == 'darwin':
                command = ['bash', '-c', server.read_text().replace('PATH=/bin ', 'PATH=/bin:/usr/bin ')]
            process = subprocess.Popen(command, stdin=master, stdout=master, stderr=master, start_new_session=True)
            try:
                log = io.StringIO()
                with contextlib.redirect_stdout(log):
                    serial = Serial(os.ttyname(slave))
                    serial.stream_sparse(
                        str(dev), sparse_path, part_bytes,
                        cmd=str(self.binary), heartbeat=str(hb),
                    )
                    # Framing stays completely synchronized right after binary streaming completes.
                    self.assertEqual(serial.run('echo after-stream'), 'after-stream')

                    # Device size mismatch fails cleanly before READY and leaves channel reusable.
                    wrong_sparse = root / 'wrong-size.sparse'
                    wrong_sparse.write_bytes(build_sparse(4, [(0xCAC3, 4, b'')]))
                    with self.assertRaisesRegex(RuntimeError, 'ERR devsize'):
                        serial.stream_sparse(
                            str(dev), wrong_sparse, 4 * BLK_SIZE,
                            cmd=str(self.binary), heartbeat=str(hb),
                        )
                    self.assertEqual(serial.run('echo after-error'), 'after-error')

                    # Local validation rejects size mismatch without sending any command.
                    seq_before = serial.sequence
                    with self.assertRaisesRegex(ValueError, 'differs from partition'):
                        serial.stream_sparse(str(dev), wrong_sparse, part_bytes, cmd=str(self.binary))
                    self.assertEqual(serial.sequence, seq_before)
                    serial.close()

                expected = bytearray(sentinel)
                expected[10 * BLK_SIZE:(10 + raw_blocks) * BLK_SIZE] = raw_data
                expected[1060 * BLK_SIZE:1100 * BLK_SIZE] = bytes(40 * BLK_SIZE)
                expected[1100 * BLK_SIZE:1120 * BLK_SIZE] = fill_pattern * (20 * 1024)
                self.assertEqual(dev.read_bytes(), bytes(expected))
                self.assertIn('SERIAL stream 100%', log.getvalue())
            finally:
                process.terminate()
                process.wait(timeout=5)
                os.close(master)
                os.close(slave)

    def test_installer_build_version_key_covers_stage0_boot_bytes(self):
        import runpy
        mod = runpy.run_path(str(REPO / 'tools/installer-build'))
        key = mod['installer_version'](900)
        self.assertEqual(len(key), 64)
        self.assertNotEqual(key, mod['installer_version'](600))


if __name__ == '__main__':
    unittest.main()
