#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The mark on boot_a's GPT entry, on tables built in piano's /dev/sde shape (96 entries, 3 entry sectors + 1 header
sector per copy): what changes, every refusal, a power cut at every write, writes that do not read back, local O_DIRECT
flags, and remote shell execution over the RAM installer channel."""
import base64
from contextlib import closing
import contextlib
import hashlib
import io
from itertools import product
import os
from pathlib import Path
import re
import shlex
import struct
import sys
import tempfile
import unittest
from unittest import mock
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import boot_slot  # noqa: E402
from boot_slot import Damaged, Disk, RemoteDisk, mark, mark_remote, request  # noqa: E402

SECTOR = 4096
# Exact piano /dev/sde geometry from backups/gpt/gpt-sde-primary.bin.
LAST = 378879
ENTRIES = 2
BACKUP_ENTRIES = 378876
COUNT = 96
ENTRY_SIZE = 128
BOOT_A = 13
BOOT_B = 47
BOOT_A_FIRST = 77350
BOOT_A_LAST = 101925
FLASHED = 0x003F << 48   # what fastboot flash leaves on active slot A
SLOT_AT = (BOOT_A - 1) * ENTRY_SIZE + 48 + 6
COPIES = {1: ENTRIES, LAST: BACKUP_ENTRIES}


def extent(number):
    if number == BOOT_A:
        return BOOT_A_FIRST, BOOT_A_LAST
    if number == BOOT_B:
        return 259676, 284251
    return 6 + (number - 1) * 2048, 5 + number * 2048


def entries(names=None, flags=None):
    names = {BOOT_A: 'boot_a', BOOT_B: 'boot_b', **(names or {})}
    flags = {BOOT_A: FLASHED | 1, BOOT_B: 0x0082 << 48, **(flags or {})}
    rows = []
    for n in range(1, 81):
        first, last = extent(n)
        rows.append(struct.pack(
            '<16s16sQQQ72s',
            b'K' * 16,
            bytes([n]) * 16,
            first,
            last,
            flags.get(n, 0),
            names.get(n, f'part{n}').encode('utf-16-le'),
        ))
    return b''.join(rows).ljust(COUNT * ENTRY_SIZE, b'\0')


def header(lba, other, table, at=None):
    def pack(crc):
        return struct.pack(
            '<8sIIIIQQQQ16sQIII',
            b'EFI PART',
            0x10000,
            92,
            crc,
            0,
            lba,
            other,
            6,
            378872,
            b'D' * 16,
            at or COPIES[lba],
            COUNT,
            ENTRY_SIZE,
            zlib.crc32(table),
        )
    # Bytes after the header proper are the writer's own and must survive.
    return pack(zlib.crc32(pack(0))).ljust(SECTOR - 4, b'\0') + b'tail'


def image(table=None, backup=None, headers=None):
    table = table or entries()
    disk = {}
    for lba, data in ((1, table), (LAST, backup or table)):
        disk[lba] = (headers or {}).get(lba) or header(lba, LAST + 1 - lba, data)
        disk.update((COPIES[lba] + i, data[i * SECTOR:(i + 1) * SECTOR]) for i in range(len(data) // SECTOR))
    return disk


def complete(disk, lba):
    head = disk[lba]
    table = b''.join(disk[COPIES[lba] + i] for i in range(3))
    good = (
        zlib.crc32(head[:16] + bytes(4) + head[20:92]) == struct.unpack_from('<I', head, 16)[0]
        and zlib.crc32(table) == struct.unpack_from('<I', head, 88)[0]
    )
    return table if good else None


def marked_table(base=None):
    raw = bytearray(base or entries())
    raw[SLOT_AT] = boot_slot.MARKED
    return bytes(raw)


MARKED = image(marked_table())
BOOT_A_BOUNDS = (BOOT_A, BOOT_A_FIRST, BOOT_A_LAST)


class PowerCut(BaseException):
    pass


class FakeDisk:
    """In-memory disk simulating sector writes, optional cache loss, read corruption, and write failures."""

    def __init__(self, sectors, cut_after=None, fail_on=None, corrupt_read=None):
        self.sectors = dict(sectors)
        self.sector = SECTOR
        self.writes = []
        self.flushes = 0
        self.cut_after = cut_after
        self.fail_on = fail_on or set()
        self.corrupt_read = corrupt_read or {}

    def read(self, lba, count):
        out = bytearray()
        for i in range(count):
            sec = lba + i
            data = self.sectors[sec]
            if sec in self.corrupt_read:
                data = self.corrupt_read[sec](data)
            out += data
        return bytes(out)

    def write(self, lba, data):
        assert len(data) == self.sector
        if (lba, len(self.writes) + 1) in self.fail_on or lba in self.fail_on:
            raise OSError(f'simulated write error at sector {lba}')
        self.writes.append(lba)
        self.sectors[lba] = data
        if self.cut_after is not None and len(self.writes) == self.cut_after:
            raise PowerCut(lba)

    def flush(self):
        self.flushes += 1


class FakeChannel:
    """Minimal RAM installer shell channel serving piano's /dev/sde GPT and /run/esp files.

    Mirrors RemoteDisk's staged /run base64 transfer contract, supports independent iflag=direct / oflag=direct probing,
    chunked reads/writes, injected staging corruption, and injected dd failures."""

    def __init__(
        self,
        disk_sectors,
        *,
        support_direct=True,
        support_direct_read=None,
        support_direct_write=None,
        disk_ro=True,
        boot_dev='/dev/sde13',
        sector=SECTOR,
        chunk_bytes=None,
    ):
        self.sectors = dict(disk_sectors)
        self.sector = sector
        self.support_direct_read = support_direct if support_direct_read is None else support_direct_read
        self.support_direct_write = support_direct if support_direct_write is None else support_direct_write
        self.disk_ro = {'/dev/sda': True, '/dev/sde': disk_ro}
        self.boot_dev = boot_dev
        self.chunk_bytes = chunk_bytes
        self.files = {}
        self.commands = []
        self.sent_payloads = []
        self.flushed = 0
        self.fail_read_sec = set()
        self.corrupt_once = {}
        self.corrupt_stage_b64_once = None
        self.truncate_stage_b64_once = None
        self.disk_write_count = 0

    def _chunked(self, raw):
        if not self.chunk_bytes:
            return raw
        out = bytearray()
        for i in range(0, len(raw), self.chunk_bytes):
            out += raw[i:i + self.chunk_bytes]
        return bytes(out)

    def run(self, command, data=None, quiet=False, **kwargs):
        self.commands.append(command)
        if data is not None:
            self.sent_payloads.append(data)
        if command.startswith('if [ -f ') and 'cat ' in command:
            path = shlex.split(command)[3]
            return self.files.get(path, b'').decode('utf-8')
        if "printf 'READY\\n';" in command and f'> {boot_slot.HOLD}' in command:
            assert data is not None and data.isascii(), 'HOLD payload must be ASCII base64'
            raw = self._chunked(data)
            self.files[boot_slot.HOLD] = base64.b64decode(raw)
            return ''
        if 'readlink -f /dev/disk/by-partlabel/boot_a' in command:
            part = self.boot_dev.rsplit('/', 1)[-1]
            return (
                f'DEVNAME={part}\n'
                f'PARTN={BOOT_A}\n'
                f'START={BOOT_A_FIRST * (self.sector // 512)}\n'
                f'SIZE={(BOOT_A_LAST - BOOT_A_FIRST + 1) * (self.sector // 512)}\n'
                f'SECTOR={self.sector}\n'
            )
        m = re.fullmatch(r'blockdev --getro (\S+)', command)
        if m:
            dev = shlex.split(m[1])[0]
            return '1' if self.disk_ro.get(dev, True) else '0'
        m = re.fullmatch(r'blockdev --set(rw|ro) (\S+)', command)
        if m:
            dev = shlex.split(m[2])[0]
            self.disk_ro[dev] = (m[1] == 'ro')
            return ''
        if 'iflag=direct' in command and 'of=/dev/null' in command:
            return 'direct' if self.support_direct_read else 'buffered'
        if 'oflag=direct' in command and 'if=/dev/null' in command and 'of=/dev/null' in command:
            return 'direct' if self.support_direct_write else 'buffered'
        if boot_slot.STAGE_READ in command and 'dd if=' in command:
            # Must NOT pipe dd straight into base64.
            assert '| base64' not in command
            assert 'umask 077' in command
            assert f'stat -c %s {boot_slot.STAGE_READ}' in command
            dev = re.search(r'dd if=(\S+)', command)[1]
            skip = int(re.search(r'skip=(\d+)', command)[1])
            count = int(re.search(r'count=(\d+)', command)[1])
            if self.support_direct_read:
                assert 'iflag=direct' in command
            else:
                assert f'blockdev --flushbufs {dev}' in command
            raw = bytearray()
            for i in range(count):
                sec = skip + i
                if sec in self.fail_read_sec:
                    raise RuntimeError(f'dd: error reading {dev}: Input/output error')
                chunk = self.sectors[sec]
                if sec in self.corrupt_once:
                    chunk = self.corrupt_once.pop(sec)(chunk)
                raw += chunk
            encoded = base64.b64encode(self._chunked(bytes(raw))).decode('ascii')
            # Ensure staged read temp files are cleaned up on success.
            assert f'rm -f {boot_slot.STAGE_READ} {boot_slot.STAGE_ERR}' in command
            return encoded
        if "printf 'READY\\n';" in command and boot_slot.STAGE_BIN in command:
            # Must NEVER pipe raw binary directly into dd.
            assert data is not None and data.isascii(), 'RemoteDisk.write must send pure ASCII base64'
            assert '| dd ' not in command
            assert 'umask 077' in command
            assert f'stat -c %s {boot_slot.STAGE_BIN}' in command
            assert f'sha256sum {boot_slot.STAGE_BIN}' in command
            assert f'trap "rm -f {boot_slot.STAGE_B64} {boot_slot.STAGE_BIN} {boot_slot.STAGE_ERR}" EXIT' in command
            want_b64_len = int(re.search(r'head -c (\d+) > ' + re.escape(boot_slot.STAGE_B64), command)[1])
            want_len = int(re.search(r'\[ "\$got_len" = "(\d+)" \]', command)[1])
            want_sha = re.search(r'\[ "\$got_sha" = "([0-9a-f]{64})" \]', command)[1]
            seek = int(re.search(r'seek=(\d+)', command)[1])
            count = int(re.search(r'count=(\d+)', command)[1])
            assert 'conv=notrunc,fsync' in command
            if self.support_direct_write:
                assert 'oflag=direct' in command
            else:
                assert 'oflag=direct' not in command

            staged_b64 = self._chunked(data)
            if self.truncate_stage_b64_once is not None:
                staged_b64 = staged_b64[:self.truncate_stage_b64_once]
                self.truncate_stage_b64_once = None
            if len(staged_b64) != want_b64_len:
                raise RuntimeError(f'staged base64 length mismatch: {len(staged_b64)} != {want_b64_len}')
            if self.corrupt_stage_b64_once is not None:
                buf = bytearray(base64.b64decode(staged_b64))
                buf[self.corrupt_stage_b64_once] ^= 0x01
                staged_bin = bytes(buf)
                self.corrupt_stage_b64_once = None
            else:
                staged_bin = base64.b64decode(staged_b64)
            if len(staged_bin) != want_len:
                raise RuntimeError(f'staged length mismatch: {len(staged_bin)} != {want_len}')
            got_sha = hashlib.sha256(staged_bin).hexdigest()
            if got_sha != want_sha:
                raise RuntimeError(f'staged sha256 mismatch: {got_sha} != {want_sha}')
            self.disk_write_count += 1
            for i in range(count):
                self.sectors[seek + i] = staged_bin[i * self.sector:(i + 1) * self.sector]
            return ''
        if command == 'sync' or command.startswith('sync && blockdev --flushbufs '):
            self.flushed += 1
            return ''
        for src, dst in re.findall(r'cp (\S+) (\S+)\.NEW && sync && mv \2\.NEW \2', command):
            self.files[dst] = self.files[src]
            return ''
        if command.startswith('sha256sum '):
            path = shlex.split(command)[1]
            return hashlib.sha256(self.files[path]).hexdigest() + '  ' + path
        if command.startswith('rm -f '):
            for p in shlex.split(command)[2:]:
                self.files.pop(p, None)
            return ''
        return ''

    def upload(self, local, remote):
        self.commands.append(f'UPLOAD {remote}')
        self.files[remote] = Path(local).read_bytes()


class BootSlotCoreTest(unittest.TestCase):
    def test_valid_transition_changes_only_slot_byte_and_crcs(self):
        before = image()
        disk = FakeDisk(before)
        saved = []
        self.assertTrue(mark(disk, BOOT_A_BOUNDS, lambda copies: saved.append(copies)))
        self.assertEqual(len(saved), 1)
        # Backup copy is written first, then primary copy.
        self.assertEqual(disk.writes[:2], [BACKUP_ENTRIES, LAST])
        self.assertEqual(disk.writes[2:], [ENTRIES, 1])
        self.assertEqual(disk.flushes, 2)
        self.assertEqual(disk.sectors, MARKED)
        # Header tail bytes survive untouched.
        self.assertTrue(disk.sectors[1].endswith(b'tail'))
        self.assertTrue(disk.sectors[LAST].endswith(b'tail'))

    def test_already_marked_is_noop(self):
        disk = FakeDisk(MARKED)
        saved = []
        self.assertFalse(mark(disk, BOOT_A_BOUNDS, lambda copies: saved.append(copies)))
        self.assertEqual(saved, [])
        self.assertEqual(disk.writes, [])
        self.assertEqual(disk.flushes, 0)

    def test_refuses_corrupt_crc_or_mismatch_or_overlap_or_bad_bounds(self):
        base = entries()
        bad_hdr = bytearray(header(1, LAST, base))
        bad_hdr[16] ^= 1
        bad_ent = bytearray(base)
        bad_ent[0] ^= 1
        other_ent = bytearray(base)
        other_ent[128] ^= 1
        cases = [
            ('primary header crc', image(base, headers={1: bytes(bad_hdr)}), BOOT_A_BOUNDS),
            ('backup header crc', image(base, headers={LAST: header(LAST, 1, bytes(bad_ent))}), BOOT_A_BOUNDS),
            ('entries differ', image(base, backup=bytes(other_ent)), BOOT_A_BOUNDS),
            ('overlap', image(base, headers={LAST: header(LAST, 1, base, at=ENTRIES)}), BOOT_A_BOUNDS),
            ('wrong boot_a bounds', image(base), (BOOT_A, BOOT_A_FIRST, BOOT_A_LAST + 1)),
            ('wrong boot_a partn', image(base), (BOOT_A + 1, BOOT_A_FIRST, BOOT_A_LAST)),
        ]
        for label, sectors, bounds in cases:
            with self.subTest(label=label):
                disk = FakeDisk(sectors)
                saved = []
                with self.assertRaises(ValueError):
                    mark(disk, bounds, lambda copies: saved.append(copies))
                self.assertEqual(saved, [])
                self.assertEqual(disk.writes, [])
                self.assertEqual(disk.sectors, sectors)

    def test_refuses_unbootable_slot_a_even_when_active(self):
        sectors = image(entries(flags={BOOT_A: FLASHED | boot_slot.UNBOOTABLE, BOOT_B: 0x0082 << 48}))
        disk = FakeDisk(sectors)
        with self.assertRaisesRegex(ValueError, 'unbootable'):
            mark(disk, BOOT_A_BOUNDS, lambda _: self.fail('keep must not run'))
        self.assertEqual(disk.writes, [])

    def test_refuses_invalid_sector_size_and_entry_count(self):
        disk = FakeDisk(image())
        disk.sector = 512
        with self.assertRaisesRegex(ValueError, 'expected 4096'):
            mark(disk, BOOT_A_BOUNDS, lambda _: self.fail('keep must not run'))
        disk2 = FakeDisk(image())
        with self.assertRaisesRegex(ValueError, 'unexpected GPT entry count'):
            mark(disk2, BOOT_A_BOUNDS, lambda _: self.fail('keep must not run'), expected_entries=64)

    def test_refuses_inactive_slot_a_including_captured_piano_state(self):
        for label, a_flags, b_flags in [
            ('both inactive', 0x003B << 48, 0x006B << 48),
            ('both active', FLASHED, 0x006F << 48),
            ('piano backup slot-B active', 0x00F3 << 48, 0x006F << 48),
        ]:
            with self.subTest(label=label):
                sectors = image(entries(flags={BOOT_A: a_flags, BOOT_B: b_flags}))
                disk = FakeDisk(sectors)
                with self.assertRaisesRegex(ValueError, 'slot A is not the active one'):
                    mark(disk, BOOT_A_BOUNDS, lambda _: self.fail('keep must not run'))
                self.assertEqual(disk.writes, [])

    def test_keep_failure_stops_before_any_write(self):
        disk = FakeDisk(image())

        def boom(_):
            raise RuntimeError('ESP full')

        with self.assertRaisesRegex(RuntimeError, 'ESP full'):
            mark(disk, BOOT_A_BOUNDS, boom)
        self.assertEqual(disk.writes, [])

    def test_simulated_torn_readback_rolls_back(self):
        for target_lba in (BACKUP_ENTRIES, LAST, ENTRIES, 1):
            with self.subTest(corrupt_sector=target_lba):
                before = image()
                seen = {'hit': False}

                def flip_once(data, seen=seen):
                    if not seen['hit'] and data != before[target_lba]:
                        seen['hit'] = True
                        buf = bytearray(data)
                        buf[0] ^= 0xFF
                        return bytes(buf)
                    return data

                disk = FakeDisk(before, corrupt_read={target_lba: flip_once})
                with self.assertRaisesRegex(ValueError, 'put back as it was'):
                    mark(disk, BOOT_A_BOUNDS, lambda _: None)
                self.assertEqual(disk.sectors, before)

    def test_damaged_when_rollback_cannot_be_verified(self):
        before = image()
        disk = FakeDisk(before, fail_on={1})
        with self.assertRaises(Damaged):
            mark(disk, BOOT_A_BOUNDS, lambda _: None)

    def test_power_cut_at_every_write_leaves_complete_copy(self):
        for cut in range(1, 5):
            with self.subTest(cut_after=cut):
                disk = FakeDisk(image(), cut_after=cut)
                with self.assertRaises(PowerCut):
                    mark(disk, BOOT_A_BOUNDS, lambda _: None)
                primary = complete(disk.sectors, 1)
                backup = complete(disk.sectors, LAST)
                self.assertTrue(primary is not None or backup is not None)
                for found in (primary, backup):
                    if found is not None:
                        self.assertIn(found, (entries(), marked_table()))

    def test_local_disk_uses_o_direct_and_fsync(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / 'fake-sde.bin'
            path.write_bytes(b'\0' * (SECTOR * 2))
            opened = []
            synced = []
            real_open = os.open

            def spy_open(p, flags, *args):
                opened.append(flags)
                return real_open(p, flags & ~os.O_DIRECT, *args)

            with mock.patch.object(os, 'open', side_effect=spy_open), \
                 mock.patch.object(os, 'fsync', side_effect=lambda fd: synced.append(fd)):
                with closing(Disk(path, SECTOR)) as d:
                    d.write(0, b'A' * SECTOR)
                    d.flush()
                    self.assertEqual(d.read(0, 1), b'A' * SECTOR)
            self.assertEqual(opened, [os.O_RDWR | os.O_DIRECT])
            self.assertEqual(len(synced), 1)


class BootSlotRemoteTest(unittest.TestCase):
    def test_remote_marks_with_and_without_direct_io_and_saves_esp_backup(self):
        for direct in (True, False):
            with self.subTest(support_direct=direct):
                before = image()
                ch = FakeChannel(before, support_direct=direct, disk_ro=True)
                out = io.StringIO()
                with contextlib.redirect_stdout(out):
                    ok = request(ch, '/dev/sda37')
                self.assertTrue(ok)
                self.assertIn('marked as started successfully in both copies', out.getvalue())
                self.assertEqual(ch.sectors, MARKED)
                self.assertTrue(ch.disk_ro['/dev/sde'])
                self.assertTrue(ch.disk_ro['/dev/sda'])
                # Original sectors backed up on ESP before modifying GPT.
                saved_prefix = f'/run/esp/{boot_slot.SAVED}/sector-'
                self.assertEqual(ch.files[saved_prefix + '1.bin'], before[1])
                self.assertEqual(
                    ch.files[saved_prefix + f'{ENTRIES}.bin'],
                    b''.join(before[ENTRIES + i] for i in range(3)),
                )
                self.assertEqual(ch.files[saved_prefix + f'{LAST}.bin'], before[LAST])
                self.assertEqual(
                    ch.files[saved_prefix + f'{BACKUP_ENTRIES}.bin'],
                    b''.join(before[BACKUP_ENTRIES + i] for i in range(3)),
                )
                # Second run is a clean no-op.
                out2 = io.StringIO()
                with contextlib.redirect_stdout(out2):
                    self.assertTrue(request(ch, '/dev/sda37'))
                self.assertIn('already marked', out2.getvalue())

    def test_remote_refuses_wrong_disk_and_warns_without_throwing(self):
        before = image()
        ch = FakeChannel(before, boot_dev='/dev/sda13')
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            ok = request(ch, '/dev/sda37')
        self.assertFalse(ok)
        self.assertTrue(out.getvalue().startswith('WARNING'))
        self.assertIn('fastboot --set-active=a', out.getvalue())
        self.assertEqual(ch.sectors, before)

    def test_remote_damaged_sets_hold_and_refuses_later_runs(self):
        before = image()
        ch = FakeChannel(before)
        with mock.patch.object(boot_slot, 'mark', side_effect=Damaged('sector 1')):
            with self.assertRaisesRegex(RuntimeError, 'Do not restart'):
                request(ch, '/dev/sda37')
        self.assertIn('/run/installer-hold', ch.files)
        with self.assertRaisesRegex(RuntimeError, 'sector 1'):
            request(ch, '/dev/sda37')

    def test_remote_chunked_io_and_asymmetric_direct_flags(self):
        before = image()
        ch = FakeChannel(before, support_direct_read=True, support_direct_write=False, chunk_bytes=137)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertTrue(request(ch, '/dev/sda37'))
        self.assertEqual(ch.sectors, MARKED)
        self.assertTrue(all(p.isascii() for p in ch.sent_payloads))

    def test_remote_staging_sha256_and_length_mismatch_abort_before_write(self):
        for label, attr, val, pattern in (
            ('sha256 mismatch', 'corrupt_stage_b64_once', 17, 'sha256 mismatch'),
            ('truncated base64', 'truncate_stage_b64_once', 100, 'base64 length mismatch'),
        ):
            with self.subTest(label=label):
                before = image()
                ch = FakeChannel(before)
                setattr(ch, attr, val)
                with closing(RemoteDisk(ch, '/dev/sde', SECTOR)) as disk:
                    with self.assertRaisesRegex(RuntimeError, pattern):
                        disk.write(1, b'Z' * SECTOR)
                self.assertEqual(ch.disk_write_count, 0)
                self.assertEqual(ch.sectors, before)

    def test_remote_read_dd_failure_fails_closed(self):
        before = image()
        ch = FakeChannel(before)
        ch.fail_read_sec.add(1)
        with closing(RemoteDisk(ch, '/dev/sde', SECTOR)) as disk:
            with self.assertRaisesRegex(RuntimeError, 'Input/output error'):
                disk.read(1, 1)

    def test_remote_refuses_non_4096_sector_size(self):
        before = image()
        ch = FakeChannel(before, sector=512)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertFalse(request(ch, '/dev/sda37'))
        self.assertIn('expected 4096', out.getvalue())
        self.assertEqual(ch.sectors, before)


if __name__ == '__main__':
    unittest.main()
