# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Unit tests for APFS checkpoint identity and commit readback helpers in image/system_disk.py."""
import base64
import hashlib
import io
import json
import os
import platform
import plistlib
import re
import shutil
import subprocess
from types import SimpleNamespace
from pathlib import Path
import struct
import sys
import tarfile
import tempfile
import time
import tomllib
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'image'))

import apfs_vm  # noqa: E402
import build_volumes  # noqa: E402
import system_disk  # noqa: E402
import trust_gate  # noqa: E402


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

    def test_update_recipes_merge_once_with_template(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        ordinary, managed = build_volumes.seed.SOFTWARE_UPDATE, build_volumes.seed.MANAGED_UPDATE
        originals = {path: plistlib.dumps({'Template': 1, 'Catalog': 'old'}) for path in (ordinary, managed)}
        custom = {'Catalog': ['keep'], 'AutomaticDownload': True}
        (root / 'custom').write_bytes(plistlib.dumps(custom))
        files = [dict(volume='Data', path=path, source='custom', mode=0o640) for path in (ordinary, managed)]
        for allow in (False, True):
            archive = root / f'{allow}.tar'
            if allow:
                originals[build_volumes.seed.ALLOW_UPDATES] = b''
            build_volumes.overlay(archive, 'Data', {'base': root, 'file': files}, {}, originals)
            with tarfile.open(archive) as tar:
                for path in (ordinary, managed):
                    self.assertEqual(tar.getnames().count(path), 1)
                    self.assertEqual(tar.getmember(path).mode, 0o640)
                    expected = dict(custom, Template=1)
                    if path == ordinary and not allow:
                        expected.update(dict.fromkeys(('AutomaticDownload', 'AutomaticallyInstallMacOSUpdates',
                                                       'ConfigDataInstall', 'CriticalUpdateInstall', 'SplatEnabled'), False))
                    self.assertEqual(plistlib.loads(tar.extractfile(path).read()), expected)

        with self.assertRaisesRegex(ValueError, 'duplicate update destination'):
            build_volumes.overlay(root / 'duplicate.tar', 'Data', {'base': root, 'file': files * 2}, {}, {})

    def test_data_recipe_preserves_managed_updates_and_opt_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            managed = 'Library/Managed Preferences/com.apple.SoftwareUpdate.plist'
            (root / 'custom').write_bytes(b'custom')
            (root / 'allow').touch()
            files = [{'volume': 'Data', 'path': managed, 'source': 'custom'},
                     {'volume': 'Data', 'path': 'private/var/db/piano-allow-macos-updates', 'source': 'allow'}]
            for count in (1, 2):
                archive = root / f'{count}.tar'
                build_volumes.overlay(archive, 'Data', {'base': root, 'file': files[:count]}, {}, {})
                with tarfile.open(archive) as tar:
                    self.assertEqual(tar.getnames().count(managed), 1)
                    self.assertEqual(tar.extractfile(managed).read(), b'custom')
                    self.assertEqual('Library/Preferences/com.apple.SoftwareUpdate.plist' in tar.getnames(), count == 1)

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


# Guest sizing, 128 MiB disk, and timeout match prototype ref eff4fbd
# (tools/arm64-host/scripts/apfs-qemu-experiment.py:103,117-119); the 600 s per-guest
# budget also caps native test tools (qemu --version, mkapfs, apfsck) to avoid unbounded waits.
ARM64_CPUS = 2
ARM64_MEMORY_MIB = 1024
ARM64_JOB_TIMEOUT_S = 600
ARM64_DISK_MIB = 128


def _fake_elf(machine=183, endian=1, tail=b''):
    head = bytearray(64)
    head[0:6] = bytes((0x7F, ord('E'), ord('L'), ord('F'), 2, endian))
    struct.pack_into('<H', head, 18, machine)
    return bytes(head) + tail


def _fake_arm64_image(magic=b'ARMd'):
    head = bytearray(64)
    head[56:60] = magic
    return bytes(head)


def _write_arm64_kit(root, overrides=None, release='7.0.0-56-generic', drop=()):
    kit = root / 'kit'
    kit.mkdir(exist_ok=True)
    overrides = overrides or {}
    lines = ['[guest]', f'release = "{release}"', '', '[files]']
    for name in sorted(apfs_vm.ARM64_KIT_FILES):
        if name in drop:
            continue
        if name in overrides:
            data = overrides[name]
        elif name == 'Image':
            data = _fake_arm64_image()
        elif name == 'apfs.ko':
            data = _fake_elf(tail=f'\x00vermagic={release} SMP preempt mod_unload aarch64\x00'.encode())
        else:
            data = _fake_elf(tail=name.encode())
        path = kit / name
        path.write_bytes(data)
        lines.append(f'"{name}" = "{hashlib.sha256(data).hexdigest()}"')
    lock = root / 'arm64-apfs.lock.toml'
    lock.write_text('\n'.join(lines) + '\n')
    return kit, lock


class Arm64ApfsVmTests(unittest.TestCase):
    def test_default_x86_pins_and_command_unchanged(self):
        expected_release = tomllib.loads(apfs_vm.LOCK.read_text())['guest']['release']
        clean_env = {k: v for k, v in os.environ.items() if not k.startswith('APFS_')}
        with tempfile.TemporaryDirectory() as tmp, \
             patch.dict(os.environ, clean_env, clear=True), \
             patch.object(apfs_vm.os, 'access', return_value=True):
            root = Path(tmp)
            disk = root / 'disk.img'
            disk.touch()
            tools = apfs_vm.Tools(root)
            self.assertEqual(tools.release, expected_release)
            seen = {}

            def fake_initramfs(_tools, _script, path, _binaries):
                path.write_bytes(b'cpio')
                return path

            def fake_run(command, stdout, **kwargs):
                seen['command'] = command
                seen['timeout'] = kwargs['timeout']
                stdout.write(apfs_vm.OK + '\n')
                return subprocess.CompletedProcess(command, 0)

            with patch.object(apfs_vm, 'initramfs', fake_initramfs), patch.object(apfs_vm.subprocess, 'run', fake_run):
                apfs_vm.job(tools, 'x86', 'true', [(disk, True)], root / 'x86.log')
            self.assertEqual(seen['timeout'], 7200)
            self.assertEqual(seen['command'], [
                'qemu-system-x86_64', '-enable-kvm', '-cpu', 'host', '-m', '4096', '-smp', '4',
                '-kernel', f'/boot/vmlinuz-{expected_release}', '-initrd', str(root / 'x86.initramfs'),
                '-append', 'console=ttyS0 panic=-1 loglevel=3', '-nographic', '-no-reboot',
                '-nodefaults', '-serial', 'stdio', '-drive',
                f'file={disk.resolve()},format=raw,if=virtio,cache=writeback,aio=threads,readonly=off,discard=unmap',
            ])

    def test_arm64_kit_validation_rejects_mixed_or_stale_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit, lock = _write_arm64_kit(root)
            with patch.object(apfs_vm, 'ARM64_LOCK', lock), \
                 patch.dict(os.environ, {'APFS_PREBUILT_DIR': str(root / 'nope'), 'APFS_GUEST_ROOT': str(root / 'nope')}):
                tools = apfs_vm.Arm64Tools(root / 'work', kit)
                self.assertEqual(tools.kernel(), (kit / 'Image').resolve())
                self.assertEqual(tools.module(), (kit / 'apfs.ko').resolve())
                self.assertEqual(tools.mkapfs(), (kit / 'mkapfs').resolve())
                self.assertEqual(tools.apfsck(), (kit / 'apfsck').resolve())
                self.assertEqual(tools.qemu(), (kit / 'qemu-system-aarch64').resolve())
                with self.assertRaisesRegex(apfs_vm.Failed, 'offline kit'):
                    tools.source('apfsprogs')

            with patch.object(apfs_vm, 'ARM64_LOCK', lock):
                with self.assertRaisesRegex(apfs_vm.Failed, 'does not exist'):
                    apfs_vm.Arm64Tools(root / 'work', root / 'missing-kit')

                # Stale/corrupted file fails SHA-256 verification.
                (kit / 'tar').write_bytes(_fake_elf(tail=b'tampered'))
                with self.assertRaisesRegex(apfs_vm.Failed, 'digest mismatch for tar'):
                    apfs_vm.Arm64Tools(root / 'work', kit)

                # Missing file fails verification.
                (kit / 'tar').unlink()
                with self.assertRaisesRegex(apfs_vm.Failed, 'missing regular file: tar'):
                    apfs_vm.Arm64Tools(root / 'work', kit)

            cases = [
                ('x86_64_elf', {'tar': _fake_elf(machine=62)}, 'AArch64 little-endian ELF64'),
                ('big_endian_elf', {'busybox': _fake_elf(endian=2)}, 'AArch64 little-endian ELF64'),
                ('bad_image_magic', {'Image': _fake_elf()}, 'raw AArch64 Linux Image'),
                ('wrong_vermagic', {'apfs.ko': _fake_elf(tail=b'\x00vermagic=6.14.0-29-generic SMP\x00')}, 'vermagic'),
                ('missing_vermagic', {'apfs.ko': _fake_elf(tail=b'no-vermagic')}, 'vermagic'),
            ]
            for label, overrides, pattern in cases:
                with self.subTest(case=label), tempfile.TemporaryDirectory() as sub:
                    sub_kit, sub_lock = _write_arm64_kit(Path(sub), overrides=overrides)
                    with patch.object(apfs_vm, 'ARM64_LOCK', sub_lock):
                        with self.assertRaisesRegex(apfs_vm.Failed, pattern):
                            apfs_vm.Arm64Tools(Path(sub) / 'work', sub_kit)

            with tempfile.TemporaryDirectory() as sub:
                sub_kit, sub_lock = _write_arm64_kit(Path(sub), drop=('tar',))
                with patch.object(apfs_vm, 'ARM64_LOCK', sub_lock):
                    with self.assertRaisesRegex(apfs_vm.Failed, 'required 14 kit files'):
                        apfs_vm.Arm64Tools(Path(sub) / 'work', sub_kit)

    def test_arm64_initramfs_layout_and_extra_binary_rejection(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit, lock = _write_arm64_kit(root)
            with patch.object(apfs_vm, 'ARM64_LOCK', lock):
                tools = apfs_vm.Arm64Tools(root / 'work', kit)
            with self.assertRaisesRegex(apfs_vm.Failed, 'extra guest binaries'):
                apfs_vm.initramfs(tools, 'true\n', root / 'bad.initramfs', binaries={'/usr/bin/x': kit / 'tar'})

            staged = {}

            def fake_find(cmd, cwd):
                stage = Path(cwd)
                for item in stage.rglob('*'):
                    rel = item.relative_to(stage).as_posix()
                    staged[rel] = ('link', os.readlink(item)) if item.is_symlink() else (
                        'dir' if item.is_dir() else ('file', item.stat().st_mode & 0o777, item.read_bytes()))
                return b'.\0'

            def fake_cpio(cmd, cwd, input, stdout, check):
                stdout.write(b'cpio')
                return subprocess.CompletedProcess(cmd, 0)

            with patch.object(apfs_vm.shutil, 'which', side_effect=AssertionError('must not search host PATH')), \
                 patch.object(apfs_vm.subprocess, 'check_output', fake_find), \
                 patch.object(apfs_vm.subprocess, 'run', fake_cpio):
                archive = apfs_vm.initramfs(tools, 'echo hi\n', root / 'arm64.initramfs')

            self.assertTrue(archive.is_file())
            self.assertFalse(archive.with_suffix('.d').exists())
            self.assertEqual(staged['lib/aarch64-linux-gnu'], ('link', '../usr/lib/aarch64-linux-gnu'))
            for name, guest in apfs_vm.ARM64_GUEST_BINS.items():
                self.assertEqual(staged[guest], ('file', 0o755, (kit / name).read_bytes()))
            for name in apfs_vm.ARM64_GUEST_LIBS:
                self.assertEqual(staged[f'usr/lib/aarch64-linux-gnu/{name}'], ('file', 0o644, (kit / name).read_bytes()))
            self.assertEqual(staged['apfs.ko'][2], (kit / 'apfs.ko').read_bytes())
            self.assertEqual(staged['init'], ('file', 0o755, apfs_vm.INIT.encode()))
            self.assertEqual(staged['job.sh'][2], b'echo hi\n')

    def test_arm64_job_command_and_fault_injection(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit, lock = _write_arm64_kit(root)
            with patch.object(apfs_vm, 'ARM64_LOCK', lock):
                tools = apfs_vm.Arm64Tools(root / 'work', kit)
            disk = root / 'disk.img'
            disk.touch()
            archive = root / 'work/arm64.initramfs'

            def fake_initramfs(_tools, _script, path, _binaries):
                path.write_bytes(b'cpio')
                return path

            def run_with(rc=0, output=apfs_vm.OK + '\n', *, timeout_exc=False, disks=None, ranges=None,
                         binaries=None, writable=False):
                seen = {}

                def fake_run(command, stdout, **kwargs):
                    seen['command'] = command
                    seen['timeout'] = kwargs['timeout']
                    if timeout_exc:
                        raise subprocess.TimeoutExpired(command, kwargs['timeout'])
                    stdout.write(output)
                    return subprocess.CompletedProcess(command, rc)

                with patch.object(apfs_vm, 'initramfs', fake_initramfs), patch.object(apfs_vm.subprocess, 'run', fake_run):
                    out = apfs_vm.job(
                        tools, 'arm64', 'true', [(disk, writable)] if disks is None else disks,
                        root / 'arm64.log', memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=5,
                        ranges=ranges, binaries=binaries,
                    )
                return out, seen

            for writable, ro_flag in ((True, 'off'), (False, 'on')):
                with self.subTest(writable=writable):
                    out, seen = run_with(writable=writable)
                    self.assertIn(apfs_vm.OK, out)
                    self.assertEqual(seen['timeout'], 5)
                    self.assertFalse(archive.exists())
                    self.assertEqual(seen['command'], [
                        str((kit / 'qemu-system-aarch64').resolve()), '-machine', 'virt,accel=tcg', '-cpu', 'max',
                        '-m', '1024', '-smp', '2', '-kernel', str((kit / 'Image').resolve()),
                        '-initrd', str(archive), '-append', 'console=ttyAMA0 panic=-1 loglevel=3',
                        '-no-reboot', '-nodefaults', '-nic', 'none', '-no-user-config',
                        '-monitor', 'none', '-display', 'none', '-serial', 'stdio',
                        '-drive', f'id=disk0,file={disk.resolve()},format=raw,if=none,cache=writeback,aio=threads,'
                                  f'readonly={ro_flag},discard=unmap',
                        '-device', 'virtio-blk-pci,drive=disk0,serial=apfs0',
                    ])

            comma_disk = root / 'dir,one/disk,a.img'
            comma_disk.parent.mkdir()
            comma_disk.touch()
            base = str(root.resolve()).replace(',', ',,')
            _, seen = run_with(disks=[(comma_disk, False)])
            self.assertEqual(seen['timeout'], 5)
            self.assertEqual(
                seen['command'][seen['command'].index('-drive') + 1],
                f'id=disk0,file={base}/dir,,one/disk,,a.img,format=raw,if=none,cache=writeback,aio=threads,'
                'readonly=on,discard=unmap',
            )

            for output in ('job output\r\nAPFS-JOB-OK\r\n', 'job output\nAPFS-JOB-OK\nAPFS-JOB-OK\n'):
                with self.subTest(accept=output):
                    out, seen = run_with(0, output)
                    self.assertIn(apfs_vm.OK, out)
                    self.assertEqual(seen['timeout'], 5)
                    self.assertFalse(archive.exists())
                    if '\r\n' in output:
                        self.assertIn(b'APFS-JOB-OK\r\n', (root / 'arm64.log').read_bytes())

            faults = [
                ('zero_disks', dict(disks=[]), 'single disk'),
                ('two_disks', dict(disks=[(disk, True), (disk, False)]), 'single disk'),
                ('ranges', dict(ranges={0: (0, 4096)}), 'disk ranges'),
                ('extra_binaries', dict(binaries={'/usr/bin/x': kit / 'tar'}), 'extra guest binaries'),
                ('non_regular_disk', dict(disks=[(root, False)]), 'regular image files'),
            ]
            for label, kwargs, pattern in faults:
                with self.subTest(fault=label):
                    with self.assertRaisesRegex(apfs_vm.Failed, pattern):
                        run_with(**kwargs)
                    self.assertFalse(archive.exists())

            for rc, output in (
                (1, 'APFS-JOB-OK\n'), (1, 'APFS-JOB-FAILED 1\n'),
                (0, 'booted without marker\n'), (0, 'prefix APFS-JOB-OK suffix\n'),
                (0, 'xAPFS-JOB-OK\n'), (0, ' APFS-JOB-OK\n'),
                (0, 'APFS-JOB-OKx\n'), (0, 'APFS-JOB-OK \n'),
                (0, 'APFS-JOB-FAILED 1\nAPFS-JOB-OK\n'), (0, 'APFS-JOB-OK\nAPFS-JOB-FAILED 1\n'),
                (0, 'APFS-JOB-FAILED insmod\nAPFS-JOB-OK\n'), (0, 'APFS-JOB-OK\nAPFS-JOB-FAILED insmod\n'),
                (0, 'APFS-JOB-FAILED\n'), (0, 'APFS-JOB-FAILED\nAPFS-JOB-OK\n'),
                (0, 'APFS-JOB-OK\nAPFS-JOB-FAILED\n'),
            ):
                with self.subTest(rc=rc, output=output):
                    with self.assertRaisesRegex(apfs_vm.Failed, 'helper arm64 failed'):
                        run_with(rc, output)
                    self.assertFalse(archive.exists())
            with self.subTest(reject='timeout'):
                with self.assertRaisesRegex(apfs_vm.Failed, 'no result in 5 s'):
                    run_with(timeout_exc=True)
                self.assertFalse(archive.exists())

            # Common volume_job protocol works unchanged for single disk and rejects ranges/multi-disk inputs.
            def fake_ok_run(command, stdout, **kwargs):
                stdout.write(apfs_vm.OK + '\n')
                return subprocess.CompletedProcess(command, 0)

            with patch.object(apfs_vm, 'initramfs', fake_initramfs), patch.object(apfs_vm.subprocess, 'run', fake_ok_run):
                self.assertIn(apfs_vm.OK, apfs_vm.volume_job(
                    tools, 'arm64', disk, 0, 'true', root / 'vol.log', writable=False,
                    memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=5,
                ))
                with self.assertRaisesRegex(apfs_vm.Failed, 'disk ranges'):
                    apfs_vm.volume_job(tools, 'arm64', (disk, 0, 4096), 0, 'true', root / 'vol.log')
                with self.assertRaisesRegex(apfs_vm.Failed, 'single disk'):
                    apfs_vm.volume_job(tools, 'arm64', disk, 0, 'true', root / 'vol.log', inputs={'in0': (disk, 'file')})

    def test_arm64_log_dir_creates_unique_subdirs_preserving_prior_logs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            parent = root / 'logs-parent'
            fallback_tmp = root / 'work-tmp'
            with patch.dict(os.environ, {'APFS_ARM64_LOGS': str(parent)}):
                run1 = _arm64_log_dir(fallback_tmp)
                self.assertEqual(run1.parent, parent)
                self.assertTrue(run1.name.startswith('apfs-'))
                self.assertTrue(run1.is_dir())
                (run1 / 'summary.json').write_text('{"run": 1}\n')

                run2 = _arm64_log_dir(fallback_tmp)
                self.assertNotEqual(run2, run1)
                self.assertEqual(run2.parent, parent)
                self.assertTrue(run2.name.startswith('apfs-'))
                self.assertTrue(run2.is_dir())
                self.assertEqual((run1 / 'summary.json').read_text(), '{"run": 1}\n')
                self.assertFalse((run2 / 'summary.json').exists())

            clean_env = {k: v for k, v in os.environ.items() if k != 'APFS_ARM64_LOGS'}
            with patch.dict(os.environ, clean_env, clear=True):
                fallback = _arm64_log_dir(fallback_tmp)
                self.assertEqual(fallback, fallback_tmp / 'logs')
                self.assertTrue(fallback.is_dir())

    def test_initramfs_cleanup_and_publish_semantics(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit, lock = _write_arm64_kit(root)
            with patch.object(apfs_vm, 'ARM64_LOCK', lock):
                arm_tools = apfs_vm.Arm64Tools(root / 'work', kit)

            out_dir = root / 'out'
            sentinel = out_dir / 'sample.d/sentinel'
            sentinel.parent.mkdir(parents=True)
            sentinel.write_bytes(b'do-not-delete')
            archive, fresh = out_dir / 'sample.initramfs', out_dir / 'fresh.initramfs'

            def assert_clean(expected_names):
                self.assertEqual({p.name for p in out_dir.iterdir()}, expected_names)
                self.assertEqual(sentinel.read_bytes(), b'do-not-delete')

            for payload in (b'cpio-v1', b'cpio-v2'):
                def ok_cpio(cmd, stdout, data=payload, **_):
                    stdout.write(data)
                    return subprocess.CompletedProcess(cmd, 0)

                with patch.object(apfs_vm.subprocess, 'check_output', return_value=b'.\0'), \
                     patch.object(apfs_vm.subprocess, 'run', ok_cpio):
                    self.assertEqual(apfs_vm.initramfs(arm_tools, 'echo ok\n', archive), archive)
                self.assertEqual(archive.read_bytes(), payload)
                assert_clean({'sample.d', 'sample.initramfs'})

            real_copy2 = shutil.copy2

            def fail_copy2(src, dst, *args, **kwargs):
                fail_copy2.n += 1
                if fail_copy2.n == 3:
                    raise OSError('injected copy2 failure')
                return real_copy2(src, dst, *args, **kwargs)

            def fail_cpio(exc):
                def run(cmd, stdout, **_):
                    stdout.write(b'partial-cpio-data')
                    stdout.flush()
                    raise exc
                return run

            cases = [
                ('copy2', fresh, OSError, patch.object(apfs_vm.shutil, 'copy2', fail_copy2)),
                ('find', archive, subprocess.CalledProcessError,
                 patch.object(apfs_vm.subprocess, 'check_output', side_effect=subprocess.CalledProcessError(1, ['find']))),
                ('cpio_fresh', fresh, subprocess.CalledProcessError,
                 patch.object(apfs_vm.subprocess, 'run', fail_cpio(subprocess.CalledProcessError(2, ['cpio'])))),
                ('cpio_existing', archive, subprocess.CalledProcessError,
                 patch.object(apfs_vm.subprocess, 'run', fail_cpio(subprocess.CalledProcessError(2, ['cpio'])))),
                ('cpio_interrupt', fresh, KeyboardInterrupt,
                 patch.object(apfs_vm.subprocess, 'run', fail_cpio(KeyboardInterrupt()))),
            ]
            for label, target, exc_type, ctx in cases:
                with self.subTest(case=label):
                    fail_copy2.n = 0
                    with patch.object(apfs_vm.subprocess, 'check_output', return_value=b'.\0'), ctx:
                        with self.assertRaises(exc_type):
                            apfs_vm.initramfs(arm_tools, 'echo fail\n', target)
                    self.assertFalse(fresh.exists())
                    self.assertEqual(archive.read_bytes(), b'cpio-v2')
                    assert_clean({'sample.d', 'sample.initramfs'})

    def test_real_arm64_lock_schema_digests_and_provenance(self):
        self.assertEqual(apfs_vm.ARM64_LOCK, REPO / 'pins/arm64-apfs.lock.toml')
        lock = tomllib.loads(apfs_vm.ARM64_LOCK.read_text())
        expected = {
            'Image', 'apfs.ko', 'apfsck', 'busybox', 'getfattr', 'ld-linux-aarch64.so.1',
            'libacl.so.1', 'libc.so.6', 'libpcre2-8.so.0', 'libselinux.so.1',
            'mkapfs', 'qemu-system-aarch64', 'setfattr', 'tar',
        }
        self.assertEqual(apfs_vm.ARM64_KIT_FILES, expected)
        self.assertEqual(set(lock['files']), expected)
        for name, digest in lock['files'].items():
            self.assertRegex(digest, r'^[0-9a-f]{64}$', msg=name)

        guest = lock['guest']
        self.assertEqual((guest['release'], guest['version']), ('7.0.0-56-generic', '7.0.0-56.56'))
        self.assertEqual(
            (guest['image_deb'], guest['headers_deb'], guest['common_headers_deb']),
            ('linux-image-7.0.0-56-generic_7.0.0-56.56_arm64.deb',
             'linux-headers-7.0.0-56-generic_7.0.0-56.56_arm64.deb',
             'linux-headers-7.0.0-56_7.0.0-56.56_all.deb'),
        )
        self.assertEqual(guest['config_sha256'], '1e26ab952c3936690280aaa77da4eee1dc5f57348ffb7b1510748645c0d52e95')
        for key in ('image_deb_sha256', 'headers_deb_sha256', 'common_headers_deb_sha256', 'config_sha256'):
            self.assertRegex(guest[key], r'^[0-9a-f]{64}$', msg=key)

        with tempfile.TemporaryDirectory() as tmp:
            kit = Path(tmp) / 'kit'
            kit.mkdir()
            (kit / 'Image').write_bytes(_fake_arm64_image())
            with self.assertRaisesRegex(apfs_vm.Failed, f"digest mismatch for Image:.*expected {lock['files']['Image']}"):
                apfs_vm.Arm64Tools(Path(tmp) / 'work', kit)

    def test_arm64_integration_apfsck_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            kit, lock = _write_arm64_kit(root)
            for mode in ('timeout', 'nonzero', 'success'):
                with self.subTest(mode=mode):
                    logs_parent = root / f'logs-{mode}'
                    events, seen = [], {}

                    def fake_run(cmd, **kwargs):
                        exe = Path(cmd[0]).name
                        events.append(exe)
                        if exe == 'mkapfs':
                            seen['disk'] = cmd[-1]
                            return subprocess.CompletedProcess(cmd, 0, stdout='mkapfs ok\n', stderr='')
                        if exe == 'apfsck':
                            seen['apfsck'] = (cmd, kwargs.get('timeout'))
                            if mode == 'timeout':
                                kwargs['stdout'].write('checking...\n')
                                raise subprocess.TimeoutExpired(cmd, kwargs['timeout'])
                            kwargs['stdout'].write('corrupt container\n' if mode == 'nonzero' else 'container clean\n')
                            return subprocess.CompletedProcess(cmd, 1 if mode == 'nonzero' else 0)
                        raise AssertionError(f'unexpected subprocess.run: {cmd}')

                    def fake_volume_job(_tools, name, *args, **kwargs):
                        events.append(name)
                        return {
                            'pr1-write': 'WRITER-ZERO-ENODATA-OK\nAPFS-JOB-OK\n',
                            'pr1-read-ro': 'READER-ZERO-ENODATA-OK\nREADER-VERIFY-OK\nAPFS-JOB-OK\n',
                        }[name]

                    case = Arm64ApfsIntegrationTests('test_arm64_tcg_apfs_roundtrip')
                    with patch.dict(os.environ, {'APFS_ARM64_KIT': str(kit), 'APFS_ARM64_LOGS': str(logs_parent)}), \
                         patch.object(apfs_vm, 'ARM64_LOCK', lock), \
                         patch.object(sys.modules[__name__], 'ARM64_DISK_MIB', 1), \
                         patch.object(subprocess, 'check_output', return_value='QEMU emulator version 10.2.1\n'), \
                         patch.object(subprocess, 'run', fake_run), \
                         patch.object(apfs_vm, 'volume_job', fake_volume_job):
                        if mode == 'timeout':
                            with self.assertRaises(subprocess.TimeoutExpired):
                                case.test_arm64_tcg_apfs_roundtrip()
                        elif mode == 'nonzero':
                            with self.assertRaisesRegex(AssertionError, 'corrupt container'):
                                case.test_arm64_tcg_apfs_roundtrip()
                        else:
                            case.test_arm64_tcg_apfs_roundtrip()

                    self.assertEqual(seen['apfsck'], ([str((kit / 'apfsck').resolve()), seen['disk']], 600))
                    self.assertEqual(Path(seen['disk']).name, 'apfs-sample.img')
                    log_dir, = logs_parent.glob('apfs-*')
                    apfsck_text = (log_dir / 'apfsck.log').read_text()
                    if mode == 'success':
                        self.assertEqual(events, ['mkapfs', 'pr1-write', 'apfsck', 'pr1-read-ro'])
                        self.assertIn('[apfsck rc=0]', apfsck_text)
                        self.assertEqual(json.loads((log_dir / 'summary.json').read_text())['apfsck_rc'], 0)
                    else:
                        self.assertEqual(events, ['mkapfs', 'pr1-write', 'apfsck'])
                        self.assertFalse((log_dir / 'summary.json').exists())
                        expected_tag = '[apfsck timeout after 600 s]' if mode == 'timeout' else '[apfsck rc=1]'
                        self.assertIn(expected_tag, apfsck_text)


def _arm64_log_dir(tmp):
    parent_env = os.environ.get('APFS_ARM64_LOGS')
    if parent_env:
        parent = Path(parent_env)
        parent.mkdir(parents=True, exist_ok=True)
        return Path(tempfile.mkdtemp(prefix='apfs-', dir=parent))
    log_dir = tmp / 'logs'
    log_dir.mkdir(parents=True, exist_ok=True)
    return log_dir


def _exclusion_probe_tar_b64():
    buf = io.BytesIO()
    payload = b'exclude-check\n'
    with tarfile.open(fileobj=buf, mode='w', format=tarfile.PAX_FORMAT) as archive:
        info = tarfile.TarInfo('excl.txt')
        # QEMU TCG guest starts near the Unix epoch; use mtime 0 so GNU tar does not emit a future-timestamp warning.
        info.size, info.mode, info.uid, info.gid, info.mtime = len(payload), 0o644, 501, 20, 0
        info.pax_headers = {
            'SCHILY.xattr.osx.example': 'kept',
            'SCHILY.xattr.osx.com.apple.decmpfs': 'blocked-decmpfs',
            'SCHILY.xattr.osx.com.apple.fs.symlink': 'blocked-symlink',
            'SCHILY.xattr.osx.com.apple.fs.firmlink': 'blocked-firmlink',
            'SCHILY.xattr.osx.com.apple.ResourceFork': 'blocked-resource-fork',
        }
        archive.addfile(info, io.BytesIO(payload))
    return base64.b64encode(buf.getvalue()).decode('ascii')


@unittest.skipUnless(os.environ.get('APFS_ARM64_KIT'), 'set APFS_ARM64_KIT to run the ARM64 TCG APFS integration test')
class Arm64ApfsIntegrationTests(unittest.TestCase):
    """Opt-in unprivileged ARM64 TCG synthetic single-volume APFS test (RFC #240 PR 1).

    Requires APFS_ARM64_KIT pointing to a trusted, read-only offline ARM64 kit directory matching
    pins/arm64-apfs.lock.toml. When APFS_ARM64_LOGS is set, it is treated as a parent directory
    and each run writes job/tool logs and summary.json into a unique apfs-* subdirectory beneath
    it without removing or overwriting prior runs (when unset, logs stay under the temporary
    directory):

        APFS_ARM64_KIT=/path/to/kit APFS_ARM64_LOGS=/path/to/logs \\
            python3 -m unittest tests.image.test_system_disk.Arm64ApfsIntegrationTests

    Exercises a synthetic 128 MiB APFS image only (2 vCPU, 1024 MiB RAM, 600 s timeout); does not
    claim real Apple volume, KVM, or full bundle support. Any tar warning in this test is treated
    as fatal.
    """

    def test_arm64_tcg_apfs_roundtrip(self):
        kit = Path(os.environ['APFS_ARM64_KIT'])
        with tempfile.TemporaryDirectory() as tmpdir:
            tmp = Path(tmpdir)
            log_dir = _arm64_log_dir(tmp)
            print(f'ARM64 APFS logs: {log_dir}')
            tools = apfs_vm.Arm64Tools(tmp / 'work', kit)
            qemu_ver = subprocess.check_output(
                [str(tools.qemu()), '--version'], text=True, timeout=ARM64_JOB_TIMEOUT_S,
            ).splitlines()[0]

            disk = tmp / 'apfs-sample.img'
            with disk.open('wb') as stream:
                stream.truncate(ARM64_DISK_MIB << 20)

            t0 = time.monotonic()
            mkapfs_res = subprocess.run(
                [str(tools.mkapfs()), '-L', 'PR1Sample', str(disk)],
                capture_output=True, text=True, check=False, timeout=ARM64_JOB_TIMEOUT_S,
            )
            t_mkapfs = time.monotonic() - t0
            (log_dir / 'mkapfs.log').write_text(mkapfs_res.stdout + mkapfs_res.stderr)
            self.assertEqual(mkapfs_res.returncode, 0, mkapfs_res.stdout + mkapfs_res.stderr)

            hello_sha = hashlib.sha256(b'hello-tmpfs-payload\n').hexdigest()
            tool_sha = hashlib.sha256(b'#!/bin/sh\necho ok\n').hexdigest()
            meta_sha = hashlib.sha256(b'hello-apfs-xattr\n').hexdigest()
            excl_sha = hashlib.sha256(b'exclude-check\n').hexdigest()

            tar_helper = """run_tar() {
    rm -f /tmp/tar.err
    rc=0
    /usr/bin/tar "$@" 2>/tmp/tar.err || rc=$?
    if [ -s /tmp/tar.err ]; then
        cat /tmp/tar.err >&2
        return 1
    fi
    return "$rc"
}
"""
            writer_script = build_volumes.ARCHIVE_OPTIONS + tar_helper + """test "$(cat /sys/block/vda/serial)" = apfs0
test "$(cat /sys/block/vda/ro)" = 0

mkdir -p /tmp/src/dir /tmp/src/bin /m/from-tmpfs
printf 'hello-tmpfs-payload\\n' > /tmp/src/dir/hello.txt
chmod 0640 /tmp/src/dir/hello.txt
chown 501:20 /tmp/src/dir/hello.txt
ln /tmp/src/dir/hello.txt /tmp/src/dir/hello.hard
ln -s hello.txt /tmp/src/dir/hello.sym
chmod 0750 /tmp/src/dir
chown 501:20 /tmp/src/dir
printf '#!/bin/sh\\necho ok\\n' > /tmp/src/bin/tool
chmod 0755 /tmp/src/bin/tool
chown 0:0 /tmp/src/bin/tool
run_tar -C /tmp/src -cpf /tmp/tmpfs.tar dir bin
run_tar -C /m/from-tmpfs --numeric-owner -xpf /tmp/tmpfs.tar

mkdir -p /m/.scratch/sub /m/from-apfs
printf 'hello-apfs-xattr\\n' > /m/.scratch/sub/meta.txt
chmod 0640 /m/.scratch/sub/meta.txt
chown 501:20 /m/.scratch/sub/meta.txt
ln /m/.scratch/sub/meta.txt /m/.scratch/sub/meta.hard
ln -s meta.txt /m/.scratch/sub/meta.sym
/usr/bin/setfattr -n osx.example -v sample-value /m/.scratch/sub/meta.txt
/usr/bin/setfattr -n trusted.apfs.archive_flags -v 0x01000000 /m/.scratch/sub/meta.txt
printf 'zero-flags\\n' > /m/.scratch/sub/zero.txt
chmod 0644 /m/.scratch/sub/zero.txt
/usr/bin/setfattr -n trusted.apfs.archive_flags -v 0x01000000 /m/.scratch/sub/zero.txt
/usr/bin/setfattr -n trusted.apfs.archive_flags -v 0x00000000 /m/.scratch/sub/zero.txt
if err=$(/usr/bin/getfattr --absolute-names -n trusted.apfs.archive_flags /m/.scratch/sub/zero.txt 2>&1); then
    echo "unexpected archive_flags on zero.txt: $err" >&2
    exit 1
fi
case "$err" in
    *"No such attribute"*|*"No data available"*) echo "WRITER-ZERO-ENODATA-OK" ;;
    *) echo "unexpected zero archive_flags error: $err" >&2; exit 1 ;;
esac
chmod 0750 /m/.scratch/sub
chown 501:20 /m/.scratch/sub
run_tar -C /m/.scratch -cpf /tmp/apfs.tar sub
run_tar -C /m/from-apfs --numeric-owner -xpf /tmp/apfs.tar
rm -rf /m/.scratch

mkdir -p /m/from-excl
printf '%s' "$EXCL_TAR_B64" | base64 -d > /tmp/excl.tar
run_tar -C /m/from-excl --numeric-owner -xpf /tmp/excl.tar
sync
"""
            t_w0 = time.monotonic()
            write_out = apfs_vm.volume_job(
                tools, 'pr1-write', disk, 0, writer_script, log_dir / 'write.log',
                env={'EXCL_TAR_B64': _exclusion_probe_tar_b64()}, writable=True,
                memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=ARM64_JOB_TIMEOUT_S,
            )
            t_write = time.monotonic() - t_w0
            self.assertIn('WRITER-ZERO-ENODATA-OK', write_out)
            sha_after_write = apfs_vm.sha256_file(disk)

            t_c0 = time.monotonic()
            apfsck_log = log_dir / 'apfsck.log'
            with apfsck_log.open('w') as log:
                try:
                    apfsck_res = subprocess.run(
                        [str(tools.apfsck()), str(disk)],
                        stdout=log, stderr=subprocess.STDOUT, check=False, timeout=ARM64_JOB_TIMEOUT_S,
                    )
                except subprocess.TimeoutExpired:
                    log.write(f'\n[apfsck timeout after {ARM64_JOB_TIMEOUT_S} s]\n')
                    raise
                log.write(f'\n[apfsck rc={apfsck_res.returncode}]\n')
            t_apfsck = time.monotonic() - t_c0
            self.assertEqual(apfsck_res.returncode, 0, apfsck_log.read_text(errors='replace'))
            apfsck_rc = apfsck_res.returncode
            sha_before_read = apfs_vm.sha256_file(disk)
            self.assertEqual(sha_before_read, sha_after_write)

            reader_script = build_volumes.ARCHIVE_OPTIONS + tar_helper + f"""test "$(cat /sys/block/vda/serial)" = apfs0
test "$(cat /sys/block/vda/ro)" = 1
grep -q ' /m apfs ro[, ]' /proc/mounts
if touch /m/ro-write-check 2>/dev/null; then
    echo "unexpected write on RO mount" >&2
    exit 1
fi

test "$(stat -c '%u %g %a' /m/from-tmpfs/dir)" = "501 20 750"
test "$(stat -c '%h %u %g %a' /m/from-tmpfs/dir/hello.txt)" = "2 501 20 640"
test "$(stat -c '%i' /m/from-tmpfs/dir/hello.txt)" = "$(stat -c '%i' /m/from-tmpfs/dir/hello.hard)"
test "$(readlink /m/from-tmpfs/dir/hello.sym)" = "hello.txt"
set -- $(sha256sum /m/from-tmpfs/dir/hello.txt)
test "$1" = "{hello_sha}"
test "$(stat -c '%u %g %a' /m/from-tmpfs/bin/tool)" = "0 0 755"
set -- $(sha256sum /m/from-tmpfs/bin/tool)
test "$1" = "{tool_sha}"

test "$(stat -c '%u %g %a' /m/from-apfs/sub)" = "501 20 750"
test "$(stat -c '%h %u %g %a' /m/from-apfs/sub/meta.txt)" = "2 501 20 640"
test "$(stat -c '%i' /m/from-apfs/sub/meta.txt)" = "$(stat -c '%i' /m/from-apfs/sub/meta.hard)"
test "$(readlink /m/from-apfs/sub/meta.sym)" = "meta.txt"
set -- $(sha256sum /m/from-apfs/sub/meta.txt)
test "$1" = "{meta_sha}"
meta_osx=$(/usr/bin/getfattr --absolute-names -e text -n osx.example /m/from-apfs/sub/meta.txt)
grep -qx 'osx\\.example="sample-value"' <<EOF
$meta_osx
EOF
meta_flags=$(/usr/bin/getfattr --absolute-names -e hex -n trusted.apfs.archive_flags /m/from-apfs/sub/meta.txt)
grep -qx 'trusted\\.apfs\\.archive_flags=0x01000000' <<EOF
$meta_flags
EOF
if err=$(/usr/bin/getfattr --absolute-names -n trusted.apfs.archive_flags /m/from-apfs/sub/zero.txt 2>&1); then
    echo "unexpected archive_flags on zero.txt: $err" >&2
    exit 1
fi
case "$err" in
    *"No such attribute"*|*"No data available"*) echo "READER-ZERO-ENODATA-OK" ;;
    *) echo "unexpected zero archive_flags error: $err" >&2; exit 1 ;;
esac

test "$(stat -c '%u %g %a' /m/from-excl/excl.txt)" = "501 20 644"
set -- $(sha256sum /m/from-excl/excl.txt)
test "$1" = "{excl_sha}"
excl_dump=$(/usr/bin/getfattr --absolute-names -d -m - -e text /m/from-excl/excl.txt)
grep -qx 'osx\\.example="kept"' <<EOF
$excl_dump
EOF
for forbidden in osx.com.apple.decmpfs osx.com.apple.fs.symlink osx.com.apple.fs.firmlink osx.com.apple.ResourceFork; do
    if grep -Fq "$forbidden" <<EOF
$excl_dump
EOF
    then
        echo "excluded xattr present on APFS: $forbidden" >&2
        exit 1
    fi
done

run_tar -C /m -cpf /tmp/readback.tar from-tmpfs from-apfs from-excl
echo "READER-VERIFY-OK"
"""
            t_r0 = time.monotonic()
            read_out = apfs_vm.volume_job(
                tools, 'pr1-read-ro', disk, 0, reader_script, log_dir / 'read-ro.log',
                writable=False, memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=ARM64_JOB_TIMEOUT_S,
            )
            t_read = time.monotonic() - t_r0
            self.assertIn('READER-ZERO-ENODATA-OK', read_out)
            self.assertIn('READER-VERIFY-OK', read_out)
            sha_after_read = apfs_vm.sha256_file(disk)
            self.assertEqual(sha_after_read, sha_before_read)

            summary = {
                'host': platform.platform(),
                'qemu_version': qemu_ver,
                'cpus': ARM64_CPUS,
                'memory_mib': ARM64_MEMORY_MIB,
                'job_timeout_s': ARM64_JOB_TIMEOUT_S,
                'disk_mib': ARM64_DISK_MIB,
                'apfsck_rc': apfsck_rc,
                'timings_s': {
                    'mkapfs': round(t_mkapfs, 3),
                    'write_job': round(t_write, 3),
                    'apfsck': round(t_apfsck, 3),
                    'read_ro_job': round(t_read, 3),
                    'total': round(time.monotonic() - t0, 3),
                },
                'disk_sha256': {
                    'after_write': sha_after_write,
                    'before_read': sha_before_read,
                    'after_read': sha_after_read,
                },
                'limitations': (
                    'Synthetic single-volume 128 MiB TCG test only; no real Apple volume, KVM, or full bundle '
                    'support claimed.'
                ),
            }
            (log_dir / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')


class Arm64VolumeToolsTests(unittest.TestCase):
    def _make_tools(self, root):
        kit, lock = _write_arm64_kit(root)
        with patch.object(apfs_vm, 'ARM64_LOCK', lock):
            return apfs_vm.Arm64VolumeTools(root / 'work', kit), kit

    def test_arm64_volume_tools_drives_ranges_aliases_and_binaries(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools, kit = self._make_tools(root)
            self.assertIsInstance(tools, apfs_vm.Arm64Tools)
            d = [root / f'd{i}.img' for i in range(4)]
            comma, hard = root / 'disk,1.img', root / 'd0-hard.img'
            for p in (*d, comma):
                p.write_bytes(bytes(16384))
            os.link(d[0], hard)
            archive = root / 'work/vol.initramfs'
            def fake_init(_t, _s, p, _b):
                p.write_bytes(b'cpio')
                return p

            def run_job(spec, *, ranges=None, binaries=None, rc=0, output=apfs_vm.OK + '\n', timeout_exc=False):
                seen = {}

                def fake_run(cmd, stdout, **kw):
                    seen['cmd'] = cmd
                    seen['timeout'] = kw['timeout']
                    if timeout_exc:
                        raise subprocess.TimeoutExpired(cmd, kw['timeout'])
                    stdout.write(output)
                    return subprocess.CompletedProcess(cmd, rc)

                with patch.object(apfs_vm, 'initramfs', fake_init), patch.object(apfs_vm.subprocess, 'run', fake_run):
                    try:
                        out = apfs_vm.job(tools, 'vol', 'true\n', spec, root / 'vol.log',
                                          memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=5,
                                          ranges=ranges, binaries=binaries)
                    finally:
                        if 'timeout' in seen:
                            self.assertEqual(seen['timeout'], 5)
                return out, seen['cmd']

            # 3 disks (RW, RO, RO), window on disk 0, comma-escaped path on disk 1, ordered virtio-blk-pci serials.
            out, cmd = run_job([(d[0], True), (comma, False), (d[2], False)], ranges={0: (4096, 8192)})
            self.assertTrue(apfs_vm.OK in out and not archive.exists() and cmd[cmd.index('-nic') + 1] == 'none')
            drives = [cmd[i + 1] for i, a in enumerate(cmd) if a == '-drive']
            devs = [cmd[i + 1] for i, a in enumerate(cmd) if a == '-device']
            self.assertEqual((len(drives), len(devs)), (3, 3))
            self.assertTrue(all(s in drives[0] for s in ('readonly=off', 'offset=4096', 'size=8192')))
            self.assertTrue('readonly=on' in drives[1] and str(comma.resolve()).replace(',', ',,') in drives[1])
            self.assertIn('readonly=on', drives[2])
            for i, dev in enumerate(devs):
                self.assertTrue('virtio-blk-pci' in dev and f'serial=apfs{i}' in dev)

            # Writable in non-primary position (preferences vdb) and two RO windows on same disk + verified apfsck.
            _, cmd_p = run_job([(d[0], False), (d[1], True)])
            pd = [cmd_p[i + 1] for i, a in enumerate(cmd_p) if a == '-drive']
            self.assertTrue('readonly=on' in pd[0] and 'readonly=off' in pd[1])
            apfsck_bin = {'/usr/bin/apfsck': tools.apfsck()}
            for second in (d[0], hard):
                with self.subTest(apfsck_second=second.name):
                    _, cmd_ck = run_job([(d[0], False), (second, False)], ranges={0: (0, 4096), 1: (4096, 8192)}, binaries=apfsck_bin)
                    ckd = [cmd_ck[i + 1] for i, a in enumerate(cmd_ck) if a == '-drive']
                    self.assertTrue(len(ckd) == 2 and all('readonly=on' in x for x in ckd))
                    self.assertTrue(all(s in ckd[0] for s in ('offset=0', 'size=4096'))
                                    and all(s in ckd[1] for s in ('offset=4096', 'size=8192', str(second.resolve()))))

            # volume_job protocol: cryptexes (window + 2 RO inputs) and preferences (RO primary + output vdb).
            def ok_run(c, stdout, **kw):
                stdout.write(apfs_vm.OK + '\n')
                return subprocess.CompletedProcess(c, 0)
            with patch.object(apfs_vm, 'initramfs', fake_init), patch.object(apfs_vm.subprocess, 'run', ok_run):
                self.assertIn(apfs_vm.OK, apfs_vm.volume_job(
                    tools, 'cryptex', (d[0], 4096, 8192), 2, 'true', root / 'c.log',
                    inputs={'app': (d[1], 'apfs'), 'os': (d[2], 'apfs')}))
                self.assertIn(apfs_vm.OK, apfs_vm.volume_job(
                    tools, 'pref', d[0], 0, 'true', root / 'p.log', inputs={'out': (d[1], 'output')}, writable=False))

            ro2, w2 = [(d[0], False), (d[0], False)], {0: (0, 4096), 1: (4096, 4096)}
            expected_msg = {'bin_rw': 'two read-only disk windows', 'bin_2disk': 'same disk'}
            for label, spec, rng, bins in (
                ('zero', [], None, None), ('four', [(x, False) for x in d], None, None),
                ('non_seq', d[0], None, None), ('bad_entry_short', [(d[0],)], None, None),
                ('bad_entry_long', [(d[0], False, 'extra')], None, None),
                ('bad_entry_str', [str(d[0])], None, None),
                ('writable_str', [(d[0], 'false')], None, None), ('writable_int', [(d[0], 0)], None, None),
                ('non_reg', [(root, False)], None, None), ('two_rw', [(d[0], True), (d[1], True)], None, None),
                ('same_rw', [(d[0], True), (d[0], False)], None, None),
                ('hard_rw0', [(d[0], True), (hard, False)], None, None), ('hard_rw1', [(d[0], False), (hard, True)], None, None),
                ('rng_neg_i', [(d[0], False)], {-1: (0, 512)}, None), ('rng_oob_i', [(d[0], False)], {1: (0, 512)}, None),
                ('rng_bool_i', [(d[0], False)], {True: (0, 512)}, None), ('rng_bool_o', [(d[0], False)], {0: (True, 512)}, None),
                ('rng_bool_s', [(d[0], False)], {0: (0, True)}, None), ('rng_str', [(d[0], False)], {0: ('0', 512)}, None),
                ('rng_neg_o', [(d[0], False)], {0: (-512, 512)}, None), ('rng_zero_s', [(d[0], False)], {0: (0, 0)}, None),
                ('rng_align_o', [(d[0], False)], {0: (1, 512)}, None), ('rng_align_s', [(d[0], False)], {0: (0, 513)}, None),
                ('rng_eof', [(d[0], False)], {0: (12288, 8192)}, None),
                ('bin_guest', ro2, w2, {'/tmp/apfsck': tools.apfsck()}),
                ('bin_host', ro2, w2, {str(tools.apfsck()): tools.apfsck()}),
                ('bin_src', ro2, w2, {'/usr/bin/apfsck': kit / 'tar'}),
                ('bin_extra', ro2, w2, {'/usr/bin/apfsck': tools.apfsck(), '/usr/bin/x': kit / 'tar'}),
                ('bin_1disk', [(d[0], False)], {0: (0, 4096)}, apfsck_bin),
                ('bin_rw', [(d[0], False), (d[1], True)], w2, apfsck_bin),
                ('bin_2disk', [(d[0], False), (d[1], False)], w2, apfsck_bin),
                ('bin_ovlp', ro2, {0: (0, 8192), 1: (4096, 8192)}, apfsck_bin),
                ('bin_same', ro2, {0: (0, 4096), 1: (0, 4096)}, apfsck_bin),
                ('bin_miss', ro2, {0: (0, 4096)}, apfsck_bin),
            ):
                with self.subTest(bad=label), self.assertRaisesRegex(apfs_vm.Failed, expected_msg.get(label, '')):
                    run_job(spec, ranges=rng, binaries=bins)
                self.assertFalse(archive.exists())
            multi = [(d[0], True), (d[1], False)]
            for label, rc, output in (
                ('rc1_with_ok', 1, f'{apfs_vm.OK}\n'),
                ('rc1_failed', 1, 'APFS-JOB-FAILED 1\n'),
                ('conflict_fail_then_ok', 0, f'APFS-JOB-FAILED 1\n{apfs_vm.OK}\n'),
                ('conflict_ok_then_fail', 0, f'{apfs_vm.OK}\nAPFS-JOB-FAILED 1\n'),
                ('missing_marker', 0, 'no-ok\n'),
                ('substring_marker', 0, f'prefix {apfs_vm.OK} suffix\n'),
            ):
                with self.subTest(runtime=label):
                    with self.assertRaisesRegex(apfs_vm.Failed, 'helper vol failed'):
                        run_job(multi, rc=rc, output=output)
                    self.assertFalse(archive.exists())
            with self.subTest(runtime='timeout'):
                with self.assertRaisesRegex(apfs_vm.Failed, 'no result in 5 s'):
                    run_job(multi, timeout_exc=True)
                self.assertFalse(archive.exists())

    def test_arm64_volume_tools_initramfs_guards_and_check_contract(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools, kit = self._make_tools(root)
            d0, d1 = root / 'd0.img', root / 'd1.img'
            d0.write_bytes(bytes(16384))
            d1.write_bytes(bytes(16384))
            with self.assertRaises(apfs_vm.Failed):
                apfs_vm.initramfs(tools, 'true\n', root / 'bad.initramfs', binaries={'/usr/bin/x': kit / 'tar'})
            staged = {}

            def fake_find(_cmd, cwd):
                for item in Path(cwd).rglob('*'):
                    if item.is_file() and not item.is_symlink():
                        staged[item.relative_to(cwd).as_posix()] = (item.stat().st_mode & 0o777, item.read_bytes())
                return b'.\0'

            def fake_cpio(cmd, cwd, input, stdout, check):
                stdout.write(b'cpio')
                return subprocess.CompletedProcess(cmd, 0)
            with patch.object(apfs_vm.subprocess, 'check_output', fake_find), patch.object(apfs_vm.subprocess, 'run', fake_cpio):
                archive = apfs_vm.initramfs(tools, 'true\n', root / 'ok.initramfs', binaries={'/usr/bin/apfsck': tools.apfsck()})
            self.assertTrue(archive.is_file() and staged['usr/bin/apfsck'] == (0o755, (kit / 'apfsck').read_bytes()))

            # Real two-RO-window apfsck staging via job(): injected cpio failure after partial write leaves no residue.
            work, fail_log = tools.work.parent, root / 'apfsck-cpio-fail.log'
            staged.clear()

            def fail_cpio(cmd, cwd, input, stdout, check):
                self.assertEqual(cmd[0], 'cpio')
                stdout.write(b'partial-cpio')
                stdout.flush()
                raise subprocess.CalledProcessError(2, cmd)

            with patch.object(apfs_vm.subprocess, 'check_output', fake_find), \
                 patch.object(apfs_vm.subprocess, 'run', fail_cpio):
                with self.assertRaises(subprocess.CalledProcessError):
                    apfs_vm.job(
                        tools, 'apfsck-fail', 'true\n', [(d0, False), (d0, False)], fail_log,
                        memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=5,
                        ranges={0: (0, 4096), 1: (4096, 8192)}, binaries={'/usr/bin/apfsck': tools.apfsck()},
                    )
            self.assertEqual(staged['usr/bin/apfsck'], (0o755, (kit / 'apfsck').read_bytes()))
            self.assertEqual({p.name for p in work.iterdir()}, {'tools'})
            self.assertFalse(fail_log.exists())

            # Pre-mount /sys/block/vdX/{serial,ro,size} guards fail closed before job body runs.
            captured, ran = {}, root / 'ran.flag'

            def cap_init(_t, s, p, _b):
                captured.setdefault('s', s)
                p.write_bytes(b'cpio')
                return p

            def ok_run(c, stdout, **kw):
                stdout.write(apfs_vm.OK + '\n')
                return subprocess.CompletedProcess(c, 0)

            with patch.object(apfs_vm, 'initramfs', cap_init), patch.object(apfs_vm.subprocess, 'run', ok_run):
                apfs_vm.job(tools, 'guard', f'printf ok > {apfs_vm.q(ran)}\n', [(d0, True), (d1, False)],
                            root / 'guard.log', ranges={0: (4096, 8192), 1: (0, 12288)})
            fake_sys = root / 'sys/block'
            patched = captured['s'].replace('/sys/block', apfs_vm.q(fake_sys))

            def run_guard(vda, vdb):
                ran.unlink(missing_ok=True)
                for dev, vals in (('vda', vda), ('vdb', vdb)):
                    (fake_sys / dev).mkdir(parents=True, exist_ok=True)
                    for k, v in vals.items():
                        (fake_sys / dev / k).write_text(f'{v}\n')
                return subprocess.run(['sh', '-e', '-c', patched], capture_output=True, text=True)

            ga = {'serial': 'apfs0', 'ro': '0', 'size': str(8192 // system_disk.SECTOR)}
            gb = {'serial': 'apfs1', 'ro': '1', 'size': str(12288 // system_disk.SECTOR)}
            self.assertTrue(run_guard(ga, gb).returncode == 0 and ran.exists())
            for label, va, vb in (
                ('serial_a', {**ga, 'serial': 'apfs9'}, gb), ('serial_b', ga, {**gb, 'serial': 'apfs9'}),
                ('rw_ro', {**ga, 'ro': '1'}, gb), ('ro_ro', ga, {**gb, 'ro': '0'}),
                ('size_a', {**ga, 'size': str(8192 // system_disk.SECTOR + 1)}, gb),
                ('size_b', ga, {**gb, 'size': str(12288 // system_disk.SECTOR + 1)}),
            ):
                with self.subTest(guard=label):
                    self.assertTrue(run_guard(va, vb).returncode != 0 and not ran.exists())

            # build_volumes.check() uses /usr/bin/apfsck only for Arm64VolumeTools; default Tools unchanged.
            layout = {'isc': {'offset': 0, 'size': 4096}, 'main': {'offset': 4096, 'size': 8192}}
            with patch.object(build_volumes, 'job', return_value='apfsck isc: 0\napfsck main: 0\n') as m:
                build_volumes.check(tools, d0, layout)
            self.assertEqual(m.call_args.args[3], [(d0, False), (d0, False)])
            self.assertEqual(m.call_args.kwargs['ranges'], {0: (0, 4096), 1: (4096, 8192)})
            self.assertEqual(m.call_args.kwargs['binaries'], {'/usr/bin/apfsck': tools.apfsck()})
            self.assertTrue('/usr/bin/apfsck /dev/vda' in m.call_args.args[2] and '/usr/bin/apfsck /dev/vdb' in m.call_args.args[2])
            self.assertNotIn(str(tools.apfsck()), m.call_args.args[2])
            for label, bad_out in (
                ('missing_isc', 'apfsck main: 0\n'),
                ('missing_main', 'apfsck isc: 0\n'),
                ('dup_isc', 'apfsck isc: 0\napfsck isc: 0\napfsck main: 0\n'),
                ('dup_main', 'apfsck isc: 0\napfsck main: 0\napfsck main: 0\n'),
                ('out_of_order', 'apfsck main: 0\napfsck isc: 0\n'),
                ('nonzero_isc', 'apfsck isc: 1\napfsck main: 0\n'),
                ('nonzero_main', 'apfsck isc: 0\napfsck main: 1\n'),
            ):
                with self.subTest(check=label), patch.object(build_volumes, 'job', return_value=bad_out), \
                     self.assertRaises(RuntimeError):
                    build_volumes.check(tools, d0, layout)
            host_ck = root / 'host-apfsck'
            host_ck.touch()
            x86 = apfs_vm.Tools(root / 'x86-work')
            with patch.object(x86, 'apfsck', return_value=host_ck), \
                 patch.object(build_volumes, 'job', return_value='apfsck isc: 0\napfsck main: 0\n') as mx:
                build_volumes.check(x86, d0, layout)
            self.assertEqual(mx.call_args.kwargs['binaries'], {str(host_ck): host_ck})
            self.assertIn(apfs_vm.q(host_ck), mx.call_args.args[2])

    def test_arm64_rejects_in_place_before_assembly(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools, _ = self._make_tools(root)
            logical = system_disk.store_pages(64 << 30) * system_disk.PAGE
            main_size = system_disk.geometry(logical)[1][1]
            sentinel = b'sentinel-do-not-overwrite\n'

            os_ok = root / 'os.img'
            os_ok.write_bytes(b'os-data')
            existing = root / 'existing.img'
            existing.write_bytes(sentinel)
            hardlink = root / 'existing-hard.img'
            os.link(existing, hardlink)
            symlink = root / 'existing-sym.img'
            os.symlink(existing, symlink)
            dangling = root / 'dangling.img'
            os.symlink(root / 'missing-target.img', dangling)
            os_dir = root / 'os-dir'
            os_dir.mkdir()
            os_empty = root / 'os-empty.img'
            os_empty.touch()
            os_equal = root / 'os-equal.img'
            with os_equal.open('wb') as f:
                f.truncate(main_size)
            os_over = root / 'os-over.img'
            with os_over.open('wb') as f:
                f.truncate(main_size + system_disk.PAGE)
            fresh = root / 'fresh.img'

            cases = (
                ('existing_file', existing, os_ok, None),
                ('existing_hardlink', hardlink, os_ok, None),
                ('existing_symlink', symlink, os_ok, None),
                ('dangling_symlink', dangling, os_ok, None),
                ('grown_zero', fresh, os_ok, 0),
                ('grown_nonzero', fresh, os_ok, 4096),
                ('os_none', fresh, None, None),
                ('os_missing', fresh, root / 'missing-os.img', None),
                ('os_empty', fresh, os_empty, None),
                ('os_dir', fresh, os_dir, None),
                ('os_eq_main', fresh, os_equal, None),
                ('os_gt_main', fresh, os_over, None),
            )
            for label, disk, os_src, grown in cases:
                with self.subTest(case=label), \
                     patch.object(system_disk, 'assemble', side_effect=AssertionError('assemble must not be called')) as assemble:
                    with self.assertRaises(ValueError):
                        build_volumes.system(
                            tools, disk, logical, lambda name, p=os_src: p if name == 'OS' else os_ok,
                            {}, False, tmp=root, grown=grown,
                        )
                    assemble.assert_not_called()
                    self.assertEqual(existing.read_bytes(), sentinel)
                    self.assertFalse(fresh.exists())
                    self.assertTrue(dangling.is_symlink() and not dangling.exists())

            x86 = apfs_vm.Tools(root / 'x86-work')
            with patch.object(x86, 'mkapfs', return_value=root / 'mkapfs'), \
                 patch.object(system_disk, 'assemble', side_effect=AssertionError('assemble reached')) as assemble:
                with self.assertRaises(AssertionError):
                    build_volumes.system(x86, existing, logical, lambda _: None, {}, False, tmp=root, grown=4096)
                assemble.assert_called_once()
                self.assertEqual(existing.read_bytes(), sentinel)

    def test_arm64_populate_system_forwards_mapped_root(self):
        class StopAssemble(Exception):
            pass

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools, _ = self._make_tools(root)
            logical = system_disk.store_pages(64 << 30) * system_disk.PAGE
            os_ok = root / 'os.img'
            os_ok.write_bytes(b'os-data')
            fresh = root / 'fresh.img'

            for call_kw in ({}, {'mapped_root': True}):
                with self.subTest(call_kw=call_kw), \
                     patch.object(system_disk, 'assemble', side_effect=StopAssemble) as assemble:
                    with self.assertRaises(StopAssemble):
                        build_volumes._populate_system(
                            tools, fresh, logical, lambda name: os_ok if name == 'OS' else None,
                            {}, False, tmp=root, **call_kw,
                        )
                    assemble.assert_called_once()
                    if 'mapped_root' in call_kw:
                        self.assertIn('mapped_root', assemble.call_args.kwargs)
                        self.assertIs(assemble.call_args.kwargs['mapped_root'], True)
                    else:
                        self.assertNotIn('mapped_root', assemble.call_args.kwargs)
                    self.assertFalse(fresh.exists())

    def test_arm64_volume_tools_rejects_output_and_kit_aliases_before_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools, kit = self._make_tools(root)
            work = tools.work.parent
            disk_ro, disk_rw = root / 'ro.img', root / 'rw.img'
            ro_bytes = b'RO-SENTINEL' + bytes(4096 - 11)
            rw_bytes = b'RW-SENTINEL' + bytes(4096 - 11)
            disk_ro.write_bytes(ro_bytes)
            disk_rw.write_bytes(rw_bytes)
            kit_file, kit_bytes = kit / 'tar', (kit / 'tar').read_bytes()
            sym_work = root / 'sym-work'
            os.symlink(work, sym_work)
            img_path, log_link, kit_link, ok_log = (
                work / 'alias.initramfs', root / 'alias.log', root / 'kit-alias.img', root / 'ok.log',
            )
            sentinel = b'SENTINEL-KEEP'

            def make_link(kind, src, dst):
                def _setup():
                    (os.link if kind == 'hard' else os.symlink)(src, dst)
                    return [dst]
                return _setup

            def write_sentinel(path, data=sentinel, *, link=None):
                def _setup():
                    path.write_bytes(data)
                    created = [path]
                    if link is not None:
                        kind, dst = link
                        (os.link if kind == 'hard' else os.symlink)(path, dst)
                        created.append(dst)
                    return created
                return _setup

            cases = (
                ('log_direct_ro', [(disk_ro, False)], disk_ro, None, ()),
                ('log_hard_ro', [(disk_ro, False)], log_link, make_link('hard', disk_ro, log_link), ()),
                ('log_sym_ro', [(disk_ro, False)], log_link, make_link('sym', disk_ro, log_link), ()),
                ('log_direct_rw', [(disk_rw, True), (disk_ro, False)], disk_rw, None, ()),
                ('log_hard_rw', [(disk_rw, True), (disk_ro, False)], log_link, make_link('hard', disk_rw, log_link), ()),
                ('log_sym_rw', [(disk_rw, True), (disk_ro, False)], log_link, make_link('sym', disk_rw, log_link), ()),
                ('initramfs_direct_ro', [(img_path, False)], ok_log, write_sentinel(img_path, ro_bytes), [(img_path, ro_bytes)]),
                ('initramfs_hard_ro', [(disk_ro, False)], ok_log, make_link('hard', disk_ro, img_path), ()),
                ('initramfs_sym_ro', [(disk_ro, False)], ok_log, make_link('sym', disk_ro, img_path), ()),
                ('initramfs_hard_rw', [(disk_rw, True), (disk_ro, False)], ok_log, make_link('hard', disk_rw, img_path), ()),
                ('initramfs_sym_rw', [(disk_rw, True), (disk_ro, False)], ok_log, make_link('sym', disk_rw, img_path), ()),
                ('log_initramfs_missing', [(disk_ro, False)], img_path, None, ()),
                ('log_initramfs_existing', [(disk_ro, False)], img_path, write_sentinel(img_path), [(img_path, sentinel)]),
                ('log_initramfs_sym_parent', [(disk_ro, False)], sym_work / 'alias.initramfs', None, ()),
                ('log_initramfs_hard', [(disk_ro, False)], log_link,
                 write_sentinel(img_path, link=('hard', log_link)), [(img_path, sentinel), (log_link, sentinel)]),
                ('log_sym_to_initramfs', [(disk_ro, False)], log_link,
                 write_sentinel(img_path, link=('sym', log_link)), [(img_path, sentinel)]),
                ('initramfs_sym_to_log', [(disk_ro, False)], log_link,
                 write_sentinel(log_link, link=('sym', img_path)), [(log_link, sentinel)]),
                ('log_direct_kit', [(disk_ro, False)], kit_file, None, ()),
                ('log_hard_kit', [(disk_ro, False)], log_link, make_link('hard', kit_file, log_link), ()),
                ('log_sym_kit', [(disk_ro, False)], log_link, make_link('sym', kit_file, log_link), ()),
                ('initramfs_hard_kit', [(disk_ro, False)], ok_log, make_link('hard', kit_file, img_path), ()),
                ('initramfs_sym_kit', [(disk_ro, False)], ok_log, make_link('sym', kit_file, img_path), ()),
                ('rw_direct_kit', [(kit_file, True)], ok_log, None, ()),
                ('rw_hard_kit', [(kit_link, True)], ok_log, make_link('hard', kit_file, kit_link), ()),
                ('rw_sym_kit', [(disk_ro, False), (kit_link, True)], ok_log, make_link('sym', kit_file, kit_link), ()),
            )
            for label, disks, log_path, setup, sentinels in cases:
                with self.subTest(alias=label):
                    created = []
                    try:
                        if setup:
                            created.extend(setup())
                        with patch.object(apfs_vm, 'initramfs', side_effect=AssertionError('must not stage')) as mock_init, \
                             patch.object(apfs_vm.subprocess, 'run', side_effect=AssertionError('must not launch')) as mock_run:
                            with self.assertRaises(apfs_vm.Failed):
                                apfs_vm.job(tools, 'alias', 'true\n', disks, log_path,
                                            memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=5)
                        mock_init.assert_not_called()
                        mock_run.assert_not_called()
                        self.assertEqual(disk_ro.read_bytes(), ro_bytes)
                        self.assertEqual(disk_rw.read_bytes(), rw_bytes)
                        self.assertEqual(kit_file.read_bytes(), kit_bytes)
                        self.assertFalse(ok_log.exists())
                        for path, expected in sentinels:
                            self.assertEqual(path.read_bytes(), expected)
                    finally:
                        for path in reversed(created):
                            path.unlink(missing_ok=True)


@unittest.skipUnless(
    os.environ.get('APFS_ARM64_VOLUMES') == '1' and os.environ.get('APFS_ARM64_KIT'),
    'set APFS_ARM64_VOLUMES=1 and APFS_ARM64_KIT to run the ARM64 TCG system/project volume integration test',
)
class Arm64VolumesIntegrationTests(unittest.TestCase):
    """Opt-in ARM64 TCG synthetic system() + project() integration test (RFC #240 PR 2).

    Env: APFS_ARM64_VOLUMES=1, APFS_ARM64_KIT=<offline kit>, optional APFS_ARM64_LOGS=<log parent dir>.
    Requires a host where `unshare -r` user namespaces succeed (used by system_disk.isc_container);
    does not claim unprivileged success on hosts that restrict user namespaces.
    Runs synthetic temporary sparse files only (128 MiB inputs/Project, 64 GiB partition store geometry);
    retains per-run synthetic logs (including on failure) only if APFS_ARM64_LOGS is supplied, and writes
    success-only summary.json without retaining images, overlay archives, or kit files.
    """

    def test_arm64_tcg_system_and_project_volumes(self):
        kit = Path(os.environ['APFS_ARM64_KIT'])
        with tempfile.TemporaryDirectory() as tmpdir:
            tmp = Path(tmpdir)
            log_dir, work = _arm64_log_dir(tmp), tmp / 'work'
            print(f'ARM64 volumes logs: {log_dir}')
            try:
                tools = apfs_vm.Arm64VolumeTools(work, kit)
                qemu_ver = subprocess.check_output(
                    [str(tools.qemu()), '--version'], text=True, timeout=ARM64_JOB_TIMEOUT_S).splitlines()[0]
                t0 = time.monotonic()

                def make_container(name, label, script=None, *, uuid_str=None):
                    path = tmp / f'{name}.img'
                    build_volumes.empty(path, ARM64_DISK_MIB << 20)
                    cmd = [str(tools.mkapfs()), '-L', label] + (['-u', uuid_str] if uuid_str else []) + [str(path)]
                    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, timeout=ARM64_JOB_TIMEOUT_S)
                    if script:
                        apfs_vm.volume_job(tools, f'prep-{name}', path, 0, script, log_dir / f'prep-{name}.log',
                                           writable=True, memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=ARM64_JOB_TIMEOUT_S)
                    return path

                os_img = make_container('os', 'System')
                vtools = system_disk.volume_tools(tools.mkapfs())
                # Pinned apfsprogs 1bd1c1c2 include/apfs/raw.h:330,332,1227 defines APFS_MIN_USER_INO_NUM as 16,
                # APFS_UNIFIED_ID_SPACE_MARK as 0x0800000000000000, and apfs_next_obj_id (u64) at offset 0xB0;
                # apfsck/inode.c:809-832,878-884 requires System group non-reserved inodes to be at least mark + 16,
                # and linux-apfs-rw 03187127 inode.c:1939 allocates from next_obj_id. Set next_obj_id and role S
                # on the empty System APSB before populating any files.
                img = vtools.Image(os_img)
                with img.handle, img.map:
                    (_, _, block, apsb), = vtools.Container(img).volumes()
                    struct.pack_into('<Q', apsb, 0xB0, 0x0800000000000000 + 16)
                    struct.pack_into('<H', apsb, vtools.APSB_ROLE, vtools.ROLES['S'])
                    img.put(block, apsb)
                    img.map.flush()
                apfs_vm.volume_job(tools, 'prep-os', os_img, 0, (
                    'mkdir -p System/Library/Templates/Data/private/var/db/dslocal/nodes/Default/users '
                    'System/Library/Templates/Data/Library/Apple System/Library/Templates/Data/Library/Preferences '
                    'System/Library/Templates/Data/Users System/Library/Templates/Data/Volumes usr/share Applications System/Library\n'
                    "printf '/Applications\\tApplications\\n' > usr/share/firmlinks\n"
                    "printf 'pr2-system-marker\\n' > System/Library/pr2-system-marker.txt\n"),
                    log_dir / 'prep-os.log', writable=True, memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=ARM64_JOB_TIMEOUT_S)
                os_cryptex = make_container('os-cryptex', 'OSCryptex', (
                    'mkdir -p System/Library/dyld\n'
                    "printf 'arm64e-dyld\\n' > System/Library/dyld/dyld_shared_cache_arm64e\n"
                    "printf 'x86-excluded\\n' > System/Library/dyld/dyld_shared_cache_x86_64\n"
                    "printf 'pr2-os-cryptex\\n' > System/Library/dyld/pr2-os-cryptex-marker.txt\n"))
                app_cryptex = make_container('app-cryptex', 'AppCryptex', (
                    'mkdir -p System/Applications\n'
                    "printf 'pr2-app-cryptex\\n' > System/Applications/pr2-app-cryptex-marker.txt\n"))
                t_prep = time.monotonic() - t0
                src_imgs = {'OS': os_img, 'Cryptex1,SystemOS': os_cryptex, 'Cryptex1,AppOS': app_cryptex}
                src_sha = {k: apfs_vm.sha256_file(p) for k, p in src_imgs.items()}

                recipe_dir = tmp / 'recipe'
                recipe_dir.mkdir()
                (recipe_dir / 'data.txt').write_text('pr2-data-marker\n')
                (recipe_dir / 'project.txt').write_text('pr2-project-marker\n')
                recipe = {'base': recipe_dir, 'project_mounts': ['usr/local/pr2'], 'file': [
                    {'volume': 'Data', 'path': 'Library/PR2/data-marker.txt', 'source': 'data.txt', 'mode': 0o644},
                    {'volume': 'Project', 'path': 'usr/local/pr2/project-marker.txt', 'source': 'project.txt', 'mode': 0o644},
                ]}
                partition_bytes = 64 << 30
                logical = system_disk.store_pages(partition_bytes) * system_disk.PAGE
                sys_tmp, proj_tmp, disk = work / 'sys-tmp', work / 'proj-tmp', tmp / 'disk.img'
                sys_tmp.mkdir(parents=True)
                proj_tmp.mkdir(parents=True)

                t_s0 = time.monotonic()
                layout = build_volumes.system(tools, disk, logical, src_imgs.__getitem__, recipe, in_system=False, tmp=sys_tmp)
                t_system = time.monotonic() - t_s0

                recheck_dir = log_dir / 'recheck'
                recheck_dir.mkdir(exist_ok=True)
                t_ck0 = time.monotonic()
                build_volumes.check(tools, disk, layout, work=recheck_dir)
                t_recheck = time.monotonic() - t_ck0

                self.assertEqual({k: apfs_vm.sha256_file(p) for k, p in src_imgs.items()}, src_sha)
                apfsck_statuses = dict(re.findall(r'apfsck (isc|main): (\d+)', (work / 'apfsck.log').read_text(errors='replace')))
                self.assertEqual(apfsck_statuses, {'isc': '0', 'main': '0'})
                recheck_statuses = dict(re.findall(r'apfsck (isc|main): (\d+)', (recheck_dir / 'apfsck.log').read_text(errors='replace')))
                self.assertEqual(recheck_statuses, {'isc': '0', 'main': '0'})

                isc_by_role = {v['role']: v for v in layout['isc']['volumes']}
                for name, role in system_disk.ISC_VOLUMES.items():
                    self.assertEqual(isc_by_role[vtools.ROLES[role]]['uuid'], build_volumes.UUID[name])
                mv = {v['index']: v for v in layout['main']['volumes']}
                self.assertEqual([mv[i]['role'] for i in range(4)], [vtools.ROLES[r] for r in ('S', 'D', 'B', 'V')])
                for i, name in ((1, 'Data'), (2, 'Preboot'), (3, 'VM')):
                    self.assertEqual(mv[i]['uuid'], build_volumes.UUID[name])
                self.assertEqual(mv[0]['group'], build_volumes.UUID['Data'])
                self.assertEqual(mv[1]['group'], build_volumes.UUID['Data'])

                t_p0 = time.monotonic()
                proj_disk = make_container('project', 'Project', uuid_str=build_volumes.UUID['Project'])
                build_volumes.project(tools, proj_disk, proj_tmp, recipe)
                proj_apfsck_log = log_dir / 'project-apfsck.log'
                with proj_apfsck_log.open('w') as log:
                    proj_apfsck = subprocess.run(
                        [str(tools.apfsck()), str(proj_disk)],
                        stdout=log, stderr=subprocess.STDOUT, check=False, timeout=ARM64_JOB_TIMEOUT_S,
                    )
                    log.write(f'\n[apfsck rc={proj_apfsck.returncode}]\n')
                self.assertEqual(proj_apfsck.returncode, 0, proj_apfsck_log.read_text(errors='replace'))
                t_project = time.monotonic() - t_p0

                # Fresh RO cold guests: verify System (0), Data (1), Preboot (2), VM (3), Project (0) and marker isolation.
                ro_guard = (
                    'test "$(cat /sys/block/vda/serial)" = apfs0\n'
                    'test "$(cat /sys/block/vda/ro)" = 1\n'
                    'grep -q " /m apfs ro[, ]" /proc/mounts\n'
                )
                markers = {
                    'system': 'System/Library/pr2-system-marker.txt',
                    'data': 'Library/PR2/data-marker.txt',
                    'os_cryptex': 'Cryptexes/OS/System/Library/dyld/pr2-os-cryptex-marker.txt',
                    'app_cryptex': 'Cryptexes/App/System/Applications/pr2-app-cryptex-marker.txt',
                    'project': 'usr/local/pr2/project-marker.txt',
                }

                def ro_checks(*, eq=(), dirs=(), files=(), absent=(), extra=()):
                    lines = [
                        *(f'test "$(cat {apfs_vm.q(p)})" = {apfs_vm.q(v)}' for p, v in eq),
                        *(f'test -d {apfs_vm.q(p)}' for p in dirs),
                        *(f'test -f {apfs_vm.q(p)}' for p in files),
                        *(f'test ! -e {apfs_vm.q(p)}' for p in absent),
                        *extra,
                    ]
                    return '\n'.join(lines) + '\n'

                def absent_markers(*keep):
                    return tuple(p for k, p in markers.items() if k not in keep)

                main_win = (disk, layout['main']['offset'], layout['main']['size'])
                t_r0 = time.monotonic()
                for name, target, vol, body in (
                    ('ro-system', main_win, 0, ro_checks(
                        eq=((markers['system'], 'pr2-system-marker'),),
                        absent=absent_markers('system'),
                    )),
                    ('ro-data', main_win, 1, ro_checks(
                        eq=((markers['data'], 'pr2-data-marker'),),
                        dirs=('private/var/db/dslocal/nodes/Default/users', 'Library/Apple', 'Users', 'Volumes', 'Applications'),
                        files=('private/var/db/com.apple.xpc.launchd/disabled.plist',),
                        absent=absent_markers('data'),
                    )),
                    ('ro-preboot', main_win, 2, ro_checks(
                        eq=(
                            ('Cryptexes/OS/System/Library/dyld/dyld_shared_cache_arm64e', 'arm64e-dyld'),
                            (markers['os_cryptex'], 'pr2-os-cryptex'),
                            (markers['app_cryptex'], 'pr2-app-cryptex'),
                        ),
                        absent=('Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64', *absent_markers('os_cryptex', 'app_cryptex')),
                    )),
                    ('ro-vm', main_win, 3, ro_checks(
                        absent=absent_markers(),
                        extra=('entries=$(ls -A)', 'test -z "$entries"'),
                    )),
                    ('ro-project', proj_disk, 0, ro_checks(
                        eq=((markers['project'], 'pr2-project-marker'), ('.project-mounts', 'usr/local/pr2')),
                        absent=absent_markers('project'),
                    )),
                ):
                    apfs_vm.volume_job(tools, name, target, vol, ro_guard + body, log_dir / f'{name}.log',
                                       writable=False, memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS, timeout=ARM64_JOB_TIMEOUT_S)
                t_readback = time.monotonic() - t_r0

                # Sparse store replay: compare GPT copies, APFS starts, and sparse data_ranges nonzero extents.
                t_st0 = time.monotonic()
                store_path, header_path = tmp / 'system.store.sparse', tmp / 'system.header.sparse'
                pages, present, meta_sha = system_disk.store_image(disk, store_path, partition_bytes)
                system_disk.store_header_image(header_path, partition_bytes, pages, present)
                self.assertTrue(pages == logical // system_disk.PAGE and 0 < present < pages)
                self.assertEqual(header_path.read_bytes()[40:40 + system_disk.PAGE], system_disk.store_header(pages, present))
                with disk.open('rb') as raw, system_disk.StoreImage(store_path, pages) as store:
                    for offset, expected in system_disk.gpt(logical):
                        raw.seek(offset)
                        self.assertEqual(raw.read(len(expected)), expected)
                        p0, pcount = offset // system_disk.PAGE, -(-(offset % system_disk.PAGE + len(expected)) // system_disk.PAGE)
                        buf = store.pages(p0, pcount)
                        self.assertEqual(buf[offset % system_disk.PAGE:offset % system_disk.PAGE + len(expected)], expected)
                    for cname in ('isc', 'main'):
                        p0 = layout[cname]['offset'] // system_disk.PAGE
                        raw.seek(p0 * system_disk.PAGE)
                        head = raw.read(4 * system_disk.PAGE)
                        self.assertTrue(head[32:36] == b'NXSB' and store.pages(p0, 4) == head)
                    checked_pages = 0
                    for start, end in system_disk.data_ranges(raw, logical):
                        p, p_end = start // system_disk.PAGE, min(pages, -(-end // system_disk.PAGE))
                        while p < p_end:
                            n = min(system_disk.RUN, p_end - p)
                            raw.seek(p * system_disk.PAGE)
                            self.assertEqual(store.pages(p, n), raw.read(n * system_disk.PAGE))
                            checked_pages += n
                            p += n
                    self.assertGreaterEqual(checked_pages, present)
                t_store = time.monotonic() - t_st0

                (log_dir / 'summary.json').write_text(json.dumps({
                    'host': platform.platform(), 'qemu_version': qemu_ver, 'partition_bytes': partition_bytes,
                    'logical_bytes': logical, 'store_pages': pages, 'present_pages': present,
                    'checked_sparse_pages': checked_pages, 'store_meta_sha256': meta_sha,
                    'apfsck_rc': {
                        **{k: int(v) for k, v in apfsck_statuses.items()},
                        'recheck': {k: int(v) for k, v in recheck_statuses.items()},
                        'project': proj_apfsck.returncode,
                    },
                    'source_sha256': src_sha,
                    'timings_s': {k: round(v, 3) for k, v in (
                        ('prep', t_prep), ('system', t_system), ('recheck', t_recheck), ('project', t_project),
                        ('readback', t_readback), ('store_replay', t_store), ('total', time.monotonic() - t0))},
                    'limitations': (
                        'Synthetic 128 MiB inputs and 64 GiB sparse partition geometry under ARM64 TCG only; '
                        'requires working `unshare -r` user-namespace support for system_disk.isc_container '
                        '(no unprivileged-host guarantee).'
                    ),
                }, indent=2) + '\n')
            finally:
                if work.is_dir():
                    for log_file in work.glob('*.log'):
                        (log_dir / log_file.name).write_bytes(log_file.read_bytes())


class Arm64InventoryTests(unittest.TestCase):
    def _make_inventory_tools(self, root):
        root = Path(root).resolve()
        kit, lock = _write_arm64_kit(root)
        scanner = root / 'macho-inventory'
        scanner_bytes = _fake_elf(tail=b'macho-inventory')
        scanner.write_bytes(scanner_bytes)
        scanner_sha = hashlib.sha256(scanner_bytes).hexdigest()
        with patch.object(apfs_vm, 'ARM64_LOCK', lock):
            tools = apfs_vm.Arm64InventoryTools(root / 'vm-work', kit, scanner, scanner_sha)
        return tools, kit, lock, scanner, scanner_sha

    def _fake_machinv(self, entries):
        chunks = [b'MACHINV1']
        expected = []
        for path, cpu, sub, kind, tag in entries:
            cd = bytearray(44)
            struct.pack_into('>II', cd, 0, 0xFADE0C02, 44)
            cd[37] = 2
            cd[38:44] = tag.ljust(6, b'\0')[:6]
            cdhash = hashlib.sha256(cd).digest()[:20].hex()
            sig = struct.pack('>IIIII', 0xFADE0CC0, 20 + len(cd), 1, 0, 20) + bytes(cd)
            name_b = path.encode('utf-8')
            chunks.append(struct.pack('<5I', len(name_b), cpu, sub, kind, len(sig)) + name_b + sig)
            expected.append(dict(path=path, cpu=cpu, subtype=sub, filetype=kind, hash_type=2, cdhash=cdhash))
        chunks.append(struct.pack('<5I', 0, 0, 0, 0, 0))
        return b''.join(chunks), expected

    @staticmethod
    def _drive_file(drive_arg):
        return re.search(r'file=((?:[^,]|,,)+),format=raw', drive_arg).group(1).replace(',,', ',')

    def test_arm64_inventory_tools_validation_staging_and_preexisting_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            tools, kit, lock, scanner, scanner_sha = self._make_inventory_tools(root)
            self.assertIsInstance(tools, apfs_vm.Arm64VolumeTools)
            self.assertIsInstance(tools, apfs_vm.Arm64Tools)
            scanner_bytes = scanner.read_bytes()

            # Malformed digests, architectures, and paths rejected at construction.
            wrong_sha = ('0' if scanner_sha[0] != '0' else '1') + scanner_sha[1:]
            for label, bad_sha in (
                ('wrong_sha', wrong_sha),
                ('upper_sha', scanner_sha.upper()),
                ('short_sha', scanner_sha[:-1]),
                ('non_hex', 'g' * 64),
                ('empty_sha', ''),
                ('none_sha', None),
                ('int_sha', 123),
            ):
                with self.subTest(digest=label), patch.object(apfs_vm, 'ARM64_LOCK', lock), \
                     self.assertRaises(apfs_vm.Failed):
                    apfs_vm.Arm64InventoryTools(root / 'bad-work', kit, scanner, bad_sha)

            for label, payload in (
                ('x86_64_elf', _fake_elf(machine=62)),
                ('big_endian_elf', _fake_elf(endian=2)),
                ('raw_image', _fake_arm64_image()),
                ('non_elf', b'#!/bin/sh\nexit 0\n'),
            ):
                with self.subTest(arch=label):
                    bad = root / f'bad-{label}'
                    bad.write_bytes(payload)
                    with patch.object(apfs_vm, 'ARM64_LOCK', lock), self.assertRaises(apfs_vm.Failed):
                        apfs_vm.Arm64InventoryTools(root / 'bad-work', kit, bad, hashlib.sha256(payload).hexdigest())

            for label, bad_path in (('missing', root / 'missing-scanner'), ('dir', root)):
                with self.subTest(path=label), patch.object(apfs_vm, 'ARM64_LOCK', lock), \
                     self.assertRaises(apfs_vm.Failed):
                    apfs_vm.Arm64InventoryTools(root / 'bad-work', kit, bad_path, scanner_sha)

            d0, d1, d2 = root / 'd0.img', root / 'd1.img', root / 'd2.img'
            for p in (d0, d1, d2):
                p.write_bytes(bytes(16384))
            d0_hard, d0_sym = root / 'd0-hard.img', root / 'd0-sym.img'
            os.link(d0, d0_hard)
            os.symlink(d0, d0_sym)
            scanner_copy = root / 'scanner-copy'
            scanner_copy.write_bytes(scanner_bytes)
            inv_bin = {'/usr/bin/macho-inventory': scanner}

            # Pre-existing ARM64 modes still reject the scanner binary.
            with patch.object(apfs_vm, 'ARM64_LOCK', lock):
                base_arm = apfs_vm.Arm64Tools(root / 'base-work', kit)
                vol_arm = apfs_vm.Arm64VolumeTools(root / 'vol-work', kit)
            for label, mode_tools in (('Arm64Tools', base_arm), ('Arm64VolumeTools', vol_arm)):
                with self.subTest(preexisting=label):
                    with self.assertRaises(apfs_vm.Failed):
                        apfs_vm.initramfs(mode_tools, 'true\n', root / f'{label}.initramfs', binaries=inv_bin)
                    with self.assertRaises(apfs_vm.Failed):
                        apfs_vm.job(mode_tools, 'rej', 'true\n', [(d0, False), (d1, True)],
                                    root / f'{label}.log', binaries=inv_bin)

            # Real apfs_vm.job staging fakes: valid unwindowed and disk-0 windowed invocations.
            work = tools.work.parent
            archive = work / 'inv.initramfs'

            def run_real_stage(spec, *, ranges=None, binaries=inv_bin, rc=0, output=apfs_vm.OK + '\n',
                               timeout_exc=False, cpio_fail=False):
                staged, seen = {}, {}

                def fake_find(_cmd, cwd):
                    for item in Path(cwd).rglob('*'):
                        if item.is_file() and not item.is_symlink():
                            staged[item.relative_to(cwd).as_posix()] = (item.stat().st_mode & 0o777, item.read_bytes())
                    return b'.\0'

                def fake_run(cmd, stdout, **kw):
                    if cmd[0] == 'cpio':
                        if cpio_fail:
                            stdout.write(b'partial')
                            stdout.flush()
                            raise subprocess.CalledProcessError(2, cmd)
                        stdout.write(b'cpio')
                        return subprocess.CompletedProcess(cmd, 0)
                    seen['cmd'] = cmd
                    seen['timeout'] = kw['timeout']
                    if timeout_exc:
                        raise subprocess.TimeoutExpired(cmd, kw['timeout'])
                    stdout.write(output)
                    return subprocess.CompletedProcess(cmd, rc)

                with patch.object(apfs_vm.subprocess, 'check_output', fake_find), \
                     patch.object(apfs_vm.subprocess, 'run', fake_run):
                    out = apfs_vm.job(tools, 'inv', '/usr/bin/macho-inventory /image/OS > /dev/vdb\n', spec,
                                      root / 'inv.log', memory_mib=ARM64_MEMORY_MIB, cpus=ARM64_CPUS,
                                      timeout=5, ranges=ranges, binaries=binaries)
                return out, staged, seen

            for label, rng in (('no_window', None), ('window_disk0', {0: (4096, 8192)})):
                with self.subTest(valid=label):
                    out, staged, seen = run_real_stage([(d0, False), (d1, True)], ranges=rng)
                    self.assertIn(apfs_vm.OK, out)
                    self.assertEqual(seen['timeout'], 5)
                    self.assertFalse(archive.exists())
                    self.assertEqual(staged['usr/bin/macho-inventory'], (0o755, scanner_bytes))
                    cmd = seen['cmd']
                    drives = [cmd[i + 1] for i, a in enumerate(cmd) if a == '-drive']
                    devs = [cmd[i + 1] for i, a in enumerate(cmd) if a == '-device']
                    self.assertEqual((len(drives), len(devs)), (2, 2))
                    self.assertTrue('readonly=on' in drives[0] and self._drive_file(drives[0]) == str(d0))
                    self.assertTrue('readonly=off' in drives[1] and self._drive_file(drives[1]) == str(d1))
                    self.assertNotIn('offset=', drives[1])
                    self.assertNotIn('size=', drives[1])
                    if rng is None:
                        self.assertNotIn('offset=', drives[0])
                        self.assertNotIn('size=', drives[0])
                    else:
                        self.assertTrue('offset=4096' in drives[0] and 'size=8192' in drives[0])
                    self.assertTrue('serial=apfs0' in devs[0] and 'serial=apfs1' in devs[1])
                    job_sh = staged['job.sh'][1].decode()
                    self.assertIn('/sys/block/vda/ro', job_sh)
                    self.assertIn('/sys/block/vdb/ro', job_sh)

            # Invalid binaries, disk order/modes, RO aliases, windows, and extra args rejected cleanly.
            valid_disks = [(d0, False), (d1, True)]
            bad_cases = (
                ('bad_guest_tmp', valid_disks, None, {'/tmp/macho-inventory': scanner}),
                ('bad_guest_hostpath', valid_disks, None, {str(scanner): scanner}),
                ('bad_guest_generic', valid_disks, None, {'/usr/bin/x': kit / 'tar'}),
                ('bad_src_kit', valid_disks, None, {'/usr/bin/macho-inventory': kit / 'tar'}),
                ('bad_src_copy', valid_disks, None, {'/usr/bin/macho-inventory': scanner_copy}),
                ('extra_apfsck', valid_disks, None, {'/usr/bin/macho-inventory': scanner, '/usr/bin/apfsck': tools.apfsck()}),
                ('extra_bin', valid_disks, None, {'/usr/bin/macho-inventory': scanner, '/usr/bin/x': kit / 'tar'}),
                ('one_disk_ro', [(d0, False)], None, inv_bin),
                ('one_disk_rw', [(d0, True)], None, inv_bin),
                ('three_disks', [(d0, False), (d1, True), (d2, False)], None, inv_bin),
                ('wrong_order', [(d1, True), (d0, False)], None, inv_bin),
                ('both_ro', [(d0, False), (d1, False)], None, inv_bin),
                ('both_rw', [(d0, True), (d1, True)], None, inv_bin),
                ('non_reg_0', [(root, False), (d1, True)], None, inv_bin),
                ('non_reg_1', [(d0, False), (root, True)], None, inv_bin),
                ('ro_rw_same', [(d0, False), (d0, True)], None, inv_bin),
                ('ro_rw_hard', [(d0, False), (d0_hard, True)], None, inv_bin),
                ('ro_rw_sym', [(d0, False), (d0_sym, True)], None, inv_bin),
                ('window_disk1', valid_disks, {1: (0, 4096)}, inv_bin),
                ('window_both', valid_disks, {0: (0, 4096), 1: (0, 4096)}, inv_bin),
                ('window_align', valid_disks, {0: (1, 4096)}, inv_bin),
                ('window_eof', valid_disks, {0: (12288, 8192)}, inv_bin),
            )
            for label, spec, rng, bins in bad_cases:
                with self.subTest(bad=label), self.assertRaises(apfs_vm.Failed):
                    run_real_stage(spec, ranges=rng, binaries=bins)
                self.assertFalse(archive.exists())

            # Failure cleanup on cpio error, guest failure, and timeout.
            with self.subTest(fail='cpio'), self.assertRaises(subprocess.CalledProcessError):
                run_real_stage(valid_disks, cpio_fail=True)
            self.assertEqual({p.name for p in work.iterdir()}, {'tools'})
            with self.subTest(fail='guest_rc1'), self.assertRaises(apfs_vm.Failed):
                run_real_stage(valid_disks, rc=1, output='APFS-JOB-FAILED 1\n')
            self.assertFalse(archive.exists())
            with self.subTest(fail='timeout'), self.assertRaisesRegex(apfs_vm.Failed, 'no result in 5 s'):
                run_real_stage(valid_disks, timeout_exc=True)
            self.assertFalse(archive.exists())

            # Scanner alias protection blocks writable disk, log, and initramfs aliases before staging.
            img_path, alias_link, ok_log = work / 'scan-alias.initramfs', root / 'scan-alias.link', root / 'scan-ok.log'
            alias_cases = (
                ('rw_direct', [(d0, False), (scanner, True)], ok_log, None),
                ('rw_hard', [(d0, False), (alias_link, True)], ok_log, ('hard', alias_link)),
                ('rw_sym', [(d0, False), (alias_link, True)], ok_log, ('sym', alias_link)),
                ('log_direct', valid_disks, scanner, None),
                ('log_hard', valid_disks, alias_link, ('hard', alias_link)),
                ('log_sym', valid_disks, alias_link, ('sym', alias_link)),
                ('initramfs_hard', valid_disks, ok_log, ('hard', img_path)),
                ('initramfs_sym', valid_disks, ok_log, ('sym', img_path)),
            )
            for label, spec, log_path, link_spec in alias_cases:
                with self.subTest(scanner_alias=label):
                    try:
                        if link_spec is not None:
                            kind, dst = link_spec
                            (os.link if kind == 'hard' else os.symlink)(scanner, dst)
                        with patch.object(apfs_vm, 'initramfs', side_effect=AssertionError('must not stage')) as m_init, \
                             patch.object(apfs_vm.subprocess, 'run', side_effect=AssertionError('must not launch')) as m_run:
                            with self.assertRaises(apfs_vm.Failed):
                                apfs_vm.job(tools, 'scan-alias', 'true\n', spec, log_path, binaries=inv_bin)
                        m_init.assert_not_called()
                        m_run.assert_not_called()
                        self.assertEqual(scanner.read_bytes(), scanner_bytes)
                        self.assertFalse(ok_log.exists())
                    finally:
                        if link_spec is not None:
                            link_spec[1].unlink(missing_ok=True)

    def test_trust_gate_scan_arm64_inventory_serial_and_failure_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            tools, kit, lock, scanner, scanner_sha = self._make_inventory_tools(root)
            scanner_bytes = scanner.read_bytes()
            disk = root / 'system.img'
            disk.write_bytes(bytes(16384))
            seed = root / 'data-seed.img'
            seed.write_bytes(b'seed-content')
            raw_proj = b'PROJ' + bytes(4096 - 4)
            packed = root / 'project.packed'
            packed.write_bytes(struct.pack('<8sIIQQQQ', b'DBRDISK1', 1, 4096, 4096, 1, 0, 4096) + raw_proj)
            layout = {
                'main': {
                    'offset': 4096,
                    'size': 8192,
                    'volumes': [
                        {'index': 0, 'role': 0x1},
                        {'index': 1, 'role': 0x40},
                        {'index': 2, 'role': 0x10},
                        {'index': 3, 'role': 0x8},
                    ],
                }
            }

            per_label_specs = {
                'OS': [('/image/OS/usr/bin/os-tool', 0x100000C, 0, 2, b'os0001')],
                'Preboot': [('/image/Preboot/Cryptexes/OS/bin/pre-tool', 0x100000C, 0, 2, b'pr0002')],
                'Data': [('/image/Data/Library/data-tool', 0x100000C, 0, 2, b'da0003')],
                'Project': [('/image/Project/usr/local/bin/proj-tool', 0x100000C, 0, 2, b'pj0004')],
            }
            per_label_blobs, expected_records = {}, []
            for label in ('OS', 'Preboot', 'Data', 'Project'):
                blob, recs = self._fake_machinv(per_label_specs[label])
                per_label_blobs[label] = blob
                expected_records.extend(recs)

            orig_binaries = apfs_vm._binaries
            scan_work = root / 'scan-work'
            calls = []
            pending = {}

            def make_fakes(fail_on=None):
                def fake_find(_cmd, cwd):
                    self.assertIs(apfs_vm._binaries, orig_binaries)
                    stage = Path(cwd)
                    pending['scanner'] = (
                        (stage / 'usr/bin/macho-inventory').stat().st_mode & 0o777,
                        (stage / 'usr/bin/macho-inventory').read_bytes(),
                    )
                    pending['script'] = (stage / 'job.sh').read_text()
                    return b'.\0'

                def fake_run(cmd, stdout, **kw):
                    self.assertIs(apfs_vm._binaries, orig_binaries)
                    if cmd[0] == 'cpio':
                        stdout.write(b'cpio')
                        return subprocess.CompletedProcess(cmd, 0)
                    drives = [cmd[i + 1] for i, a in enumerate(cmd) if a == '-drive']
                    script = pending['script']
                    label = next(lbl for lbl in ('OS', 'Preboot', 'Data', 'Project') if f'/image/{lbl}' in script)
                    calls.append(dict(
                        label=label, drives=drives, timeout=kw['timeout'],
                        scanner=pending['scanner'], script=script,
                        in_file=self._drive_file(drives[0]), out_file=self._drive_file(drives[1]),
                    ))
                    if label == fail_on:
                        stdout.write('APFS-JOB-FAILED 1\n')
                        return subprocess.CompletedProcess(cmd, 1)
                    with open(self._drive_file(drives[1]), 'r+b') as out:
                        out.write(per_label_blobs[label])
                    stdout.write(apfs_vm.OK + '\n')
                    return subprocess.CompletedProcess(cmd, 0)

                return fake_find, fake_run

            fake_find, fake_run = make_fakes()
            with patch.object(apfs_vm.subprocess, 'check_output', fake_find), \
                 patch.object(apfs_vm.subprocess, 'run', fake_run):
                inventory = trust_gate.scan(
                    disk, seed, scan_work, scanner, project_image=packed, tools=tools, layout=layout,
                )

            self.assertIs(apfs_vm._binaries, orig_binaries)
            self.assertEqual([c['label'] for c in calls], ['OS', 'Preboot', 'Data', 'Project'])
            self.assertEqual(len({c['out_file'] for c in calls}), 4)
            expected_vols = {'OS': 0, 'Preboot': 2, 'Data': 1}
            for call in calls:
                label = call['label']
                self.assertEqual(call['timeout'], 1800)
                self.assertEqual(call['scanner'], (0o755, scanner_bytes))
                self.assertEqual(len(call['drives']), 2)
                self.assertIn('readonly=on', call['drives'][0])
                self.assertTrue('readonly=off' in call['drives'][1]
                                and 'offset=' not in call['drives'][1] and 'size=' not in call['drives'][1])
                self.assertIn('/usr/bin/macho-inventory', call['script'])
                self.assertNotIn(str(scanner), call['script'])
                self.assertIn('/dev/vda', call['script'])
                self.assertIn('/dev/vdb', call['script'])
                if label in expected_vols:
                    self.assertEqual(call['in_file'], str(disk))
                    self.assertTrue('offset=4096' in call['drives'][0] and 'size=8192' in call['drives'][0])
                    self.assertIn(f'ro,vol={expected_vols[label]}', call['script'])
                else:
                    self.assertNotEqual(call['in_file'], str(disk))
                    self.assertTrue('offset=' not in call['drives'][0] and 'size=' not in call['drives'][0])
                    self.assertNotIn('ro,vol=', call['script'])

            self.assertEqual(inventory['records'], expected_records)
            self.assertEqual(inventory['seed_sha256'], trust_gate.file_sha256(seed))
            self.assertEqual(inventory['project_sha256'], trust_gate.file_sha256(packed))
            self.assertEqual(json.loads((scan_work / 'inventory.json').read_text()), inventory)
            root_inv = json.loads((scan_work / 'root-inventory.json').read_text())
            self.assertEqual(root_inv['records'], expected_records[:3])
            self.assertTrue((scan_work / 'non-user-executable.json').is_file())
            self.assertEqual(list(tools.work.parent.glob('*.initramfs')), [])
            self.assertEqual(list(scan_work.glob('*.initramfs')), [])
            self.assertEqual(list(scan_work.glob('scan-*.img')), [])

            # Reused inventory, wrong scanner, and pre-existing ARM64 tools are rejected without running a guest.
            reuse_file = root / 'reuse.json'
            reuse_file.write_text((scan_work / 'root-inventory.json').read_text())
            other_scanner = root / 'other-scanner'
            other_scanner.write_bytes(scanner_bytes)
            with patch.object(apfs_vm, 'ARM64_LOCK', lock):
                base_arm = apfs_vm.Arm64Tools(root / 'scan-base-work', kit)
                vol_arm = apfs_vm.Arm64VolumeTools(root / 'scan-vol-work', kit)
            def no_qemu_run(cmd, stdout, **kw):
                if cmd[0] == 'cpio':
                    stdout.write(b'cpio')
                    return subprocess.CompletedProcess(cmd, 0)
                raise AssertionError(f'must not launch guest: {cmd}')

            for label, kwargs in (
                ('reused_inventory', dict(scanner=scanner, tools=tools, root_inventory=reuse_file)),
                ('wrong_scanner', dict(scanner=other_scanner, tools=tools)),
                ('arm64_tools', dict(scanner=scanner, tools=base_arm)),
                ('arm64_volume_tools', dict(scanner=scanner, tools=vol_arm)),
            ):
                rej_work = root / f'rej-{label}'
                with self.subTest(reject=label), \
                     patch.object(apfs_vm.subprocess, 'check_output', return_value=b'.\0'), \
                     patch.object(apfs_vm.subprocess, 'run', no_qemu_run):
                    with self.assertRaises((apfs_vm.Failed, ValueError)):
                        trust_gate.scan(disk, seed, rej_work, project_image=packed, layout=layout, **kwargs)
                self.assertIs(apfs_vm._binaries, orig_binaries)
                self.assertEqual(list(kwargs['tools'].work.parent.glob('*.initramfs')), [])
                self.assertEqual(list(rej_work.glob('scan-*.img')) if rej_work.exists() else [], [])

            # Mid-scan failure cleans up initramfs and unpacked project image, leaving no output inventory JSON.
            fail_work = root / 'fail-work'
            calls.clear()
            fail_find, fail_run = make_fakes(fail_on='Preboot')
            with patch.object(apfs_vm.subprocess, 'check_output', fail_find), \
                 patch.object(apfs_vm.subprocess, 'run', fail_run):
                with self.assertRaises(apfs_vm.Failed):
                    trust_gate.scan(disk, seed, fail_work, scanner, project_image=packed, tools=tools, layout=layout)
            self.assertIs(apfs_vm._binaries, orig_binaries)
            self.assertEqual([c['label'] for c in calls], ['OS', 'Preboot'])
            self.assertEqual(list(tools.work.parent.glob('*.initramfs')), [])
            self.assertEqual(list(fail_work.glob('*.initramfs')), [])
            self.assertEqual(list(fail_work.glob('scan-*.img')), [])
            self.assertFalse((fail_work / 'inventory.json').exists())
            self.assertFalse((fail_work / 'root-inventory.json').exists())


class Arm64OwnerTests(unittest.TestCase):
    def test_mkapfs_prefix_default_mapped_and_module_isolation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mkapfs = root / 'mkapfs'
            mkapfs.write_bytes(b'mkapfs')
            default_tools, mapped_tools = system_disk.volume_tools(mkapfs), system_disk.volume_tools(mkapfs)
            self.assertIsNot(default_tools, mapped_tools)
            self.assertEqual((default_tools.MKAPFS_PREFIX, mapped_tools.MKAPFS_PREFIX), (('unshare', '-r'), ('unshare', '-r')))
            mapped_tools.MKAPFS_PREFIX = ()
            self.assertEqual(default_tools.MKAPFS_PREFIX, ('unshare', '-r'))
            for label, tools, prefix in (('default', default_tools, ['unshare', '-r']), ('mapped', mapped_tools, [])):
                with self.subTest(mode=label):
                    seen = []
                    def capture(cmd, **kw):
                        seen.append((list(cmd), kw))
                        raise StopIteration
                    with patch.object(tools.subprocess, 'run', side_effect=capture):
                        isc, vol = root / f'isc-{label}.img', root / f'vol-{label}.img'
                        with self.assertRaises(StopIteration):
                            system_disk.isc_container(tools, mkapfs, isc, build_volumes.UUID)
                        with self.assertRaises(StopIteration):
                            tools.empty_volume(vol, 'Data', False, build_volumes.UUID['Data'])
                    self.assertEqual(seen[0][0], [*prefix, str(mkapfs), '-L', 'xART', '-u', build_volumes.UUID['xART'], str(isc)])
                    self.assertEqual(seen[1][0], [*prefix, str(mkapfs), '-L', 'Data', '-u', build_volumes.UUID['Data'], str(vol)])
                    self.assertTrue(all(kw.get('check') is True and kw.get('stdout') is tools.subprocess.DEVNULL for _, kw in seen))

    def test_assemble_mapped_root_prefix_and_uid_refusal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mkapfs = root / 'mkapfs'
            mkapfs.write_bytes(b'mkapfs')
            logical = system_disk.store_pages(64 * 1024 * system_disk.MIB) * system_disk.PAGE

            for uid, gid in ((1000, 0), (0, 1000), (1000, 1000)):
                with self.subTest(uid=uid, gid=gid):
                    disk = root / f'refuse-{uid}-{gid}.img'
                    with patch.object(os, 'geteuid', return_value=uid), patch.object(os, 'getegid', return_value=gid), \
                         self.assertRaisesRegex(ValueError, 'euid/egid 0'):
                        system_disk.assemble(None, disk, logical, build_volumes.UUID, mkapfs,
                                             container=system_disk.MIB, mapped_root=True)
                    self.assertFalse(disk.exists())

            seen_tools = {}
            for mapped, expected_prefix in ((False, ('unshare', '-r')), (True, ())):
                with self.subTest(mapped_root=mapped):
                    disk = root / f'disk-{mapped}.img'
                    captured = []

                    def capture_isc(tools, mk, path, uuids):
                        captured.append((tools, mk))
                        raise StopIteration

                    with patch.object(os, 'geteuid', return_value=0), patch.object(os, 'getegid', return_value=0), \
                         patch.object(system_disk, 'isc_container', side_effect=capture_isc):
                        with self.assertRaises(StopIteration):
                            system_disk.assemble(None, disk, logical, build_volumes.UUID, mkapfs,
                                                 container=system_disk.MIB, mapped_root=mapped)
                    tools, mk = captured[0]
                    seen_tools[mapped] = tools
                    self.assertEqual((mk, tools.MKAPFS_PREFIX), (mkapfs, expected_prefix))
                    with patch.object(tools.subprocess, 'run', side_effect=StopIteration) as invoked:
                        with self.assertRaises(StopIteration):
                            tools.empty_volume(root / f'vol-{mapped}.img', 'Data', False, build_volumes.UUID['Data'])
                    self.assertEqual(invoked.call_args.args[0], [*expected_prefix, str(mkapfs), '-L', 'Data', '-u',
                                                                 build_volumes.UUID['Data'], str(root / f'vol-{mapped}.img')])
            self.assertIsNot(seen_tools[False], seen_tools[True])
            self.assertEqual(seen_tools[False].MKAPFS_PREFIX, ('unshare', '-r'))


if __name__ == '__main__':
    unittest.main()
