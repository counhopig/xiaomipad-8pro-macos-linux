# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Unit tests for APFS checkpoint identity and commit readback helpers in image/system_disk.py."""
import hashlib
import os
import subprocess
from types import SimpleNamespace
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
import tomllib
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))

import apfs_vm  # noqa: E402
import build_volumes  # noqa: E402
import system_disk  # noqa: E402


class IscVolumeLimitTests(unittest.TestCase):
    def test_apfsprogs_volume_limit_patch(self):
        pin = tomllib.loads(apfs_vm.LOCK.read_text())['apfsprogs']
        name = 'patches/apfsprogs-volume-limit.patch'
        self.assertIn(name, pin['patches'])
        self.assertIn('+++ b/apfsck/super.c', (apfs_vm.HERE / name).read_text())
        self.assertEqual((apfs_vm.HERE / (name + '.license')).read_text().splitlines(), [
            'SPDX-License-Identifier: GPL-2.0-only',
            'SPDX-FileCopyrightText: 2026 yzddmr6',
        ])
        self.assertIn('image/' + name, (REPO / 'NOTICE').read_text())

    @unittest.skipUnless(os.environ.get('APFSPROGS_ARCHIVE'), 'set APFSPROGS_ARCHIVE to build the pinned tools')
    def test_apfsck_isc_slots(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, APFS_PREBUILT_DIR=''):
            builder = apfs_vm.Tools(tmp)
            pin = builder.lock['apfsprogs']
            self.assertEqual(pin['archive_env'], 'APFSPROGS_ARCHIVE')
            os.environ['MAKEFLAGS'] = f'GIT_COMMIT={pin["commit"][:8]}'
            mkapfs, apfsck = builder.mkapfs(), builder.apfsck()
            tools = system_disk.volume_tools(mkapfs)
            path = Path(tmp) / 'isc.img'
            system_disk.isc_container(tools, mkapfs, path, build_volumes.UUID)
            self.assertEqual(path.stat().st_size, 1 << 30)
            image = tools.Image(path)
            with image.handle, image.map:
                cp = tools.Checkpoint(image)
                self.assertEqual(struct.unpack_from('<I', cp.sb, tools.NX_MAX_FS)[0], 4)
                subprocess.run([apfsck, path], check=True)
                for slots in (1, 101):
                    with self.subTest(slots=slots):
                        struct.pack_into('<I', cp.sb, tools.NX_MAX_FS, slots)
                        cp.put_superblock(image)  # Recompute checksums for both copies.
                        image.map.flush()
                        result = subprocess.run([apfsck, path], capture_output=True, text=True)
                        self.assertEqual(result.returncode, 1, result)
                        self.assertIn('Container superblock: bad maximum volume number.', result.stdout)


class SystemDiskCheckpointTests(unittest.TestCase):
    def _store(self, pages=32768):
        bitmap_count = system_disk.bitmap_blocks(pages)
        raw = {0: system_disk.store_header(pages, 0)}
        for b in range(1, 1 + bitmap_count):
            raw[b] = bytes(system_disk.PAGE)
        return system_disk.Store(lambda nums: {n: raw[n] for n in nums}, pages), bitmap_count

    def test_commit_check_of_hashes_partition_blocks_in_sorted_order(self):
        store, bitmap_count = self._store()
        first = 100
        sb = b'\xAB' * system_disk.PAGE
        commit = {5: sb, 0: sb}
        blocks, digest = system_disk.commit_check_of(store, first, commit)
        expected_blocks = [1 + bitmap_count + first, 1 + bitmap_count + first + 5]
        self.assertEqual(blocks, expected_blocks)
        self.assertEqual(digest, hashlib.sha256(sb + sb).hexdigest())

    def test_update_images_keeps_three_tuple_return(self):
        store, bitmap_count = self._store()
        first = 0
        writes = {1: b'\x11' * system_disk.PAGE}
        commit = {0: b'\x22' * system_disk.PAGE, 2: b'\x22' * system_disk.PAGE}
        with tempfile.TemporaryDirectory() as tmp:
            changed_count, pages_written, (check_blocks, digest) = system_disk.update_images(
                store, first, writes, [], commit, (1 + bitmap_count + store.pages) * system_disk.PAGE, Path(tmp)
            )
        self.assertEqual(changed_count, 1)
        self.assertEqual(pages_written, 3)
        self.assertEqual(len(check_blocks), 4)
        self.assertEqual(len(digest), 64)

    def test_transaction_exposes_checkpoint_block(self):
        tools = system_disk.volume_tools()
        desc_base, desc_blocks = 1, 2
        data_base, data_blocks = 3, 2
        omap_block, leaf_block = 5, 6
        sm_block = 7
        cib_block = 8
        ip_bm_block = 9

        def make_nxsb(xid):
            sb = bytearray(system_disk.PAGE)
            struct.pack_into('<QQII', sb, 8, 0, xid, 0x80000000 | tools.OBJECT_TYPE_NXSB, 0)
            sb[32:36] = b'NXSB'
            struct.pack_into('<II', sb, tools.NX_DESC_BLOCKS, desc_blocks, data_blocks)
            struct.pack_into('<qq', sb, tools.NX_DESC_BASE, desc_base, data_base)
            struct.pack_into('<IIIIII', sb, tools.NX_DESC_NEXT, 0, 0, 0, 2, 0, 0)
            struct.pack_into('<Q', sb, tools.NX_OMAP, omap_block)
            struct.pack_into('<Q', sb, tools.NX_SPACEMAN, 100)
            tools.seal(sb)
            return bytes(sb)

        old_sb = make_nxsb(7)
        new_sb = make_nxsb(8)
        cpm = bytearray(system_disk.PAGE)
        struct.pack_into('<QQII', cpm, 8, desc_base, 8, tools.OBJ_PHYSICAL | tools.OBJECT_TYPE_CHECKPOINT_MAP, 0)
        struct.pack_into('<II', cpm, 32, tools.CHECKPOINT_MAP_LAST, 1)
        struct.pack_into('<IIIIQQQ', cpm, 40, 0x80000000 | 0x5, 0, system_disk.PAGE, 0, 0, 100, sm_block)
        tools.seal(cpm)

        sm = bytearray(system_disk.PAGE)
        struct.pack_into('<QQII', sm, 8, 100, 8, 0x80000000 | 0x5, 0)
        struct.pack_into('<I', sm, tools.SM_PER_CHUNK, 16)
        struct.pack_into('<II', sm, 64, 1, 0)
        struct.pack_into('<I', sm, tools.SM_IP_BM_SIZE, 1)
        struct.pack_into('<I', sm, tools.SM_DEV_ADDR, 256)
        struct.pack_into('<Q', sm, 256, cib_block)
        struct.pack_into('<Q', sm, tools.SM_IP_COUNT, 1)
        struct.pack_into('<QQ', sm, tools.SM_IP_BM_BASE, ip_bm_block, 10)
        struct.pack_into('<I', sm, tools.SM_IP_BITMAP_OFFSET, 272)
        struct.pack_into('<H', sm, 272, 0)
        tools.seal(sm)

        cib = bytearray(system_disk.PAGE)
        struct.pack_into('<QQII', cib, 8, cib_block, 8, tools.OBJ_PHYSICAL | tools.OBJECT_TYPE_CIB, 0)
        struct.pack_into('<I', cib, 36, 0)
        tools.seal(cib)

        leaf = bytearray(system_disk.PAGE)
        struct.pack_into('<QQII', leaf, 8, leaf_block, 8, tools.OBJ_PHYSICAL | 0x2, 0)
        struct.pack_into('<HHII', leaf, 32, tools.BTNODE_ROOT | 2 | tools.BTNODE_FIXED_KV_SIZE, 0, 0, 0)
        tools.seal(leaf)

        omap = bytearray(system_disk.PAGE)
        struct.pack_into('<QQII', omap, 8, omap_block, 8, tools.OBJ_PHYSICAL | tools.OBJECT_TYPE_OMAP, 0)
        struct.pack_into('<Q', omap, 48, leaf_block)
        tools.seal(omap)

        blocks = {
            0: old_sb,
            desc_base: bytes(cpm),
            desc_base + 1: new_sb,
            sm_block: bytes(sm),
            cib_block: bytes(cib),
            ip_bm_block: bytes(system_disk.PAGE),
            omap_block: bytes(omap),
            leaf_block: bytes(leaf),
        }

        class FakeSource:
            def read(self, numbers):
                return {n: blocks[n] for n in numbers}

        txn = tools.Transaction(FakeSource())
        self.assertEqual(txn.checkpoint_block, desc_base + 1)
        self.assertEqual(bytes(txn.sb), new_sb)

    def test_system_update_exposes_checkpoint_identity_and_commit_check(self):
        pages = 32768
        bitmap_count = system_disk.bitmap_blocks(pages)
        installed_sb = b'\x33' * system_disk.PAGE
        new_sb = b'\x44' * system_disk.PAGE
        commit_block = 42
        commit = {0: new_sb, commit_block: new_sb}
        writes = {10: b'\x55' * system_disk.PAGE}
        part_bytes = (1 + bitmap_count + pages) * system_disk.PAGE

        class FakeStore:
            def __init__(self, read, count):
                self.pages = count
                self.bitmap = bytearray(bitmap_count * system_disk.PAGE)

            def has(self, page):
                return 0

            def block(self, page):
                return 1 + bitmap_count + page

            def window(self, first):
                return object()

        class FakeTxn:
            def __init__(self, win):
                self.checkpoint_block = 17
                self.sb = bytearray(installed_sb)
                self.old_xid = 7
                self.xid = 8
                self.copies = []
                self.freed = []

            def volumes(self):
                return []

            def commit(self):
                return writes, commit

        class FakeTools:
            APSB_ROLE = 0
            APSB_UUID = 0
            APSB_INCOMPAT = 0

            def Transaction(self, win):
                return FakeTxn(win)

            def Volume(self, win, block, apsb, files=False):
                return object()

            def replace_volumes(self, live, sources):
                return FakeTxn(live)

            def u64(self, buf, off):
                return 7

        fake_tools = FakeTools()
        first = 10
        with patch.object(system_disk, 'Store', FakeStore), \
             patch.object(system_disk, 'main_window', return_value=first), \
             patch.object(system_disk, 'volume_tools', return_value=fake_tools), \
             patch.object(system_disk, 'volumes_of', return_value={0: (0x1, 'OLD', 0), 2: (0x10, 'PRE', 0)}):
            upd = system_disk.SystemUpdate(lambda nums: {}, pages, image=None)
            upd.new = {0: (0x1, 'NEW', 0), 2: (0x10, 'PRE', 0)}
            upd.writers = {0: [], 2: ['linux-apfs']}
            self.assertEqual(upd.installed_checkpoint_block, 17)
            self.assertEqual(upd.installed_checkpoint_sha256, hashlib.sha256(installed_sb).hexdigest())
            plan, write = upd.replace(part_bytes)
            self.assertEqual(plan['commit_block'], commit_block)
            self.assertEqual(plan['commit_sha256'], hashlib.sha256(new_sb).hexdigest())
            self.assertNotIn('commit_check', plan)
            with tempfile.TemporaryDirectory() as tmp:
                result = write(Path(tmp))
            expected_blocks = [1 + bitmap_count + first, 1 + bitmap_count + first + commit_block]
            self.assertEqual(result['commit_check'], (expected_blocks, hashlib.sha256(new_sb + new_sb).hexdigest()))

            # Reject mismatched block 0 vs checkpoint superblock copies.
            commit.clear()
            commit.update({0: b'\x66' * system_disk.PAGE, commit_block: new_sb})
            with self.assertRaisesRegex(ValueError, 'matching checkpoint superblock pair'):
                upd.replace(part_bytes)

    def test_checkpoint_scanners_reject_missing_nxsb(self):
        import importlib.util
        tools = system_disk.volume_tools()
        desc_base, desc_blocks = 1, 2
        block0 = bytearray(system_disk.PAGE)
        struct.pack_into('<QQII', block0, 8, 0, 7, 0x80000000 | tools.OBJECT_TYPE_NXSB, 0)
        block0[32:36] = b'NXSB'
        struct.pack_into('<II', block0, tools.NX_DESC_BLOCKS, desc_blocks, 2)
        struct.pack_into('<qq', block0, tools.NX_DESC_BASE, desc_base, 3)
        tools.seal(block0)
        blocks = {0: bytes(block0), 1: bytes(system_disk.PAGE), 2: bytes(system_disk.PAGE)}

        class FakeSource:
            def read(self, numbers):
                return {n: blocks[n] for n in numbers}

        with self.assertRaisesRegex(SystemExit, 'no valid NXSB'):
            tools.Transaction(FakeSource())

        grow_path = REPO / 'image/apfs-tools/scripts/grow-data-store.py'
        spec = importlib.util.spec_from_file_location('grow_data_store', grow_path)
        grow = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(grow)

        class FakeImage:
            def __init__(self, buf):
                self.map = buf

            def block(self, number, kind=None):
                return bytearray(self.map[number * system_disk.PAGE:(number + 1) * system_disk.PAGE])

        buf = bytearray(4 * system_disk.PAGE)
        buf[:system_disk.PAGE] = block0
        with self.assertRaisesRegex(SystemExit, 'no valid NXSB'):
            grow.Checkpoint(FakeImage(buf))

    def test_copy_into_raises_eof_on_zero_copy_file_range(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'src.bin'
            dst = Path(tmp) / 'dst.bin'
            src.write_bytes(b'x' * 4096)
            dst.write_bytes(b'\0' * 4096)
            with patch.object(system_disk.os, 'copy_file_range', return_value=0, create=True):
                with self.assertRaisesRegex(EOFError, 'unexpected short copy'):
                    system_disk.copy_into(src, dst, 0)

    def test_sparse_copy_without_copy_file_range(self):
        with tempfile.TemporaryDirectory() as folder:
            source, disk = Path(folder) / 'source', Path(folder) / 'disk'
            with source.open('wb') as stream:
                stream.write(b'x' * (4 * system_disk.MIB + system_disk.PAGE))
                stream.seek(6 * system_disk.MIB)
                stream.write(b'end')
            data = source.read_bytes()
            expected = bytearray(b'.' * (len(data) + 2 * system_disk.PAGE))
            disk.write_bytes(expected)
            with source.open('rb') as stream:
                for start, end in system_disk.data_ranges(stream, len(data)):
                    expected[system_disk.PAGE + start:system_disk.PAGE + end] = data[start:end]
            with patch.object(system_disk, 'os', wraps=os) as host:
                del host.copy_file_range
                system_disk.copy_into(source, disk, system_disk.PAGE)
            self.assertEqual(disk.read_bytes(), expected)

    def test_store_image_rejects_short_raw_chunks(self):
        base = 1 + system_disk.bitmap_blocks(1)
        payload = bytes(range(256)) * (system_disk.PAGE // 256)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'store.img'
            writer = system_disk.SparseWriter(path, base + 1)
            writer.put(base, payload)
            writer.close()
            with system_disk.StoreImage(path, 1) as store:
                self.assertEqual(store.pages(0, 1), payload)
            size = path.stat().st_size
            for cut in (1, system_disk.PAGE):
                with self.subTest(cut=cut), path.open('r+b') as handle:
                    handle.truncate(size - cut)
                    with system_disk.StoreImage(path, 1) as store:
                        with self.assertRaisesRegex(OSError, 'short read'):
                            store.pages(0, 1)


class VolumePermissions(unittest.TestCase):
    def test_job_resets_private_installer_umask(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        with tarfile.open(root / 'files.tar', 'w') as archive:
            archive.addfile(tarfile.TarInfo('Library/Displays/file'))
        with patch.object(apfs_vm, 'job') as job:
            apfs_vm.volume_job(None, 'Data', 'disk', 0, 'mkdir -p Cryptexes/OS\ntar -xpf files.tar', 'log')
        script = job.call_args.args[2]
        self.assertTrue(script.startswith('set -eu\nset -o pipefail\numask 022\n'))
        script = script.replace('cd /m', 'cd .')
        previous = os.umask(0o077)
        try:
            subprocess.run(['bash', '-c', 'mount() { :; }\numount() { :; }\n' + script], cwd=root, check=True)
        finally:
            os.umask(previous)
        for directory in ('Cryptexes', 'Cryptexes/OS', 'Library', 'Library/Displays'):
            self.assertEqual((root / directory).stat().st_mode & 0o777, 0o755)

    def test_overlay_parents(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        (root / 'file').write_bytes(b'test')
        for volume in ('Project', 'Data'):
            recipe = dict(base=root, project_mounts=['usr/local'], file=[
                dict(volume=volume, path='usr/local/bin/tool', source='file', uid=os.getuid(), gid=os.getgid()),
                dict(volume=volume, path='usr/local/lib/link', link='../bin/tool')])
            path = root / volume
            first = build_volumes.overlay(path, volume, recipe, {}, {})
            with tarfile.open(path) as archive:
                entries = archive.getmembers()
                dirs = [e for e in entries if e.isdir()]
                self.assertEqual(entries[:len(dirs)], dirs)
                expected = {str(p) for e in entries if not e.isdir() for p in Path(e.name).parents if p.parts}
                self.assertEqual([e.name for e in dirs], sorted(expected, key=Path))
                self.assertTrue(all((e.mode, e.uid, e.gid) == (0o755, 0, 0) for e in dirs))
                self.assertTrue(archive.getmember('usr/local/lib/link').issym())
            if volume == 'Data':
                (root / 'usr').mkdir(mode=0o700)
                subprocess.run(['tar', '--no-overwrite-dir', '-xpf', path], cwd=root, check=True)
                self.assertEqual((root / 'usr').stat().st_mode & 0o777, 0o700)
                subprocess.run(['tar', '-df', path, '--starting-file', first], cwd=root, check=True)


class GuestJobCleanup(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.disk = self.root / 'disk.img'
        self.archive = self.root / 'test.initramfs'

    def run_job(self, timeout=False):
        tools = SimpleNamespace(work=self.root / 'sub', kernel=lambda: 'vmlinuz')

        def initramfs(_tools, _script, path, _binaries):
            path.write_bytes(b'initramfs')
            return path

        def run(command, stdout, **kwargs):
            if timeout:
                raise subprocess.TimeoutExpired(command, kwargs['timeout'])
            stdout.write(apfs_vm.OK + '\n')
            return subprocess.CompletedProcess(command, 0)

        with patch.object(apfs_vm, 'initramfs', initramfs), patch.object(apfs_vm.subprocess, 'run', run):
            return apfs_vm.job(tools, 'test', 'true', [(self.disk, False)], self.root / 'guest.log', timeout=5)

    def test_timeout_removes_initramfs(self):
        self.disk.touch()
        with self.assertRaisesRegex(apfs_vm.Failed, 'no result in 5 s'):
            self.run_job(timeout=True)
        self.assertFalse(self.archive.exists())

    def test_non_regular_disk_removes_initramfs(self):
        with self.assertRaisesRegex(apfs_vm.Failed, 'regular image files'):
            self.run_job()
        self.assertFalse(self.archive.exists())

    def test_success_removes_initramfs(self):
        self.disk.touch()
        self.assertIn(apfs_vm.OK, self.run_job())
        self.assertFalse(self.archive.exists())


if __name__ == '__main__':
    unittest.main()
