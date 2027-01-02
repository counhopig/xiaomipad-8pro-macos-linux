#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests for the shared product cache, scoped board keys, userland stamps and the system disk's store image."""
import ast
from contextlib import redirect_stdout
import errno
import fcntl
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import tomllib
import unittest
import zipfile
from unittest.mock import Mock, patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
sys.path.insert(0, str(REPO / 'tools/build-support'))
sys.path.insert(0, str(REPO / 'image'))
import product_cache
import root_inputs
import system_disk


def cloned_repo(base, copy_dirs):
    """Create a lightweight repository copy where copy_dirs and the top-level files are real copies and the other
    directories, .git included, are symlinks: the build keys list the sources through git, which reads no
    .gitignore through a symlink."""
    dest = Path(base) / 'repo'
    dest.mkdir()
    copy_set = set(copy_dirs)
    for entry in REPO.iterdir():
        target = dest / entry.name
        if entry.is_file():
            shutil.copyfile(entry, target)
        elif entry.name in copy_set:
            shutil.copytree(entry, target, ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
        else:
            target.symlink_to(entry, target_is_directory=True)
    return dest


class ProductCacheTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_default_cache_is_inputs_products(self):
        inputs = self.root / 'inputs'
        inputs.mkdir()
        self.assertEqual(product_cache.resolve(inputs), (inputs / 'products').resolve())

    def test_separate_writable_cache_leaves_inputs_unchanged(self):
        inputs = self.root / 'inputs'
        inputs.mkdir()
        build = runpy.run_path(str(REPO / 'tools/build'))
        cache = self.root / 'private'
        archive = self.root / 'mesa.tar'
        source = self.root / 'source'
        source.write_bytes(b'archive')
        pin = dict(filename=archive.name, url=source.as_uri(), sha256=build['digest'](source))
        with patch.dict(os.environ, PIANO_BUILD_CACHE=str(cache)):
            self.assertEqual(product_cache.resolve(inputs), cache / 'products')
            self.assertIn(f'{cache}/compile-cache:/compile-cache', build['compile_cache_args'](inputs))
            build['stage_file'](pin, inputs, archive)
            self.assertEqual(archive.read_bytes(), source.read_bytes())
            self.assertEqual(list(inputs.iterdir()), [])
        archive.unlink()
        build['stage_file'](pin, inputs, archive)
        self.assertEqual((inputs / archive.name).read_bytes(), source.read_bytes())

    def test_store_restore_isolation_hardlinks_and_corruption_eviction(self):
        cache = self.root / 'cache'
        src = self.root / 'src'
        (src / 'tree/sub').mkdir(parents=True)
        (src / 'tree/sub/tool').write_bytes(b'binary')
        (src / 'tree/sub/tool').chmod(0o755)
        (src / 'tree/link').symlink_to('sub/tool')
        (src / 'tree/dirlink').symlink_to('sub')
        (src / 'tree/dangling').symlink_to('does/not/exist')
        big = src / 'big.img'
        with big.open('wb') as stream:
            stream.write(b'head')
            stream.seek(8 * 1024 * 1024)
            stream.write(b'tail')
        items = [('tree', src / 'tree'), ('big.img', big)]
        key = 'a' * 64
        self.assertTrue(product_cache.store_tree(
            cache, 'sample', key, items, metadata={'tag': 1},
            hardlink_items=('big.img',), sparse_items=('big.img',), private=True,
        ))
        # Second store for the same key is a no-op.
        self.assertTrue(product_cache.store_tree(
            cache, 'sample', key, items, metadata={'tag': 2}, hardlink_items=('big.img',), private=True,
        ))
        # Cached artifact is stored read-only on an independent inode (CoW reflink or copy, never a shared hardlink).
        cached_big = cache / 'sample' / key / 'big.img'
        self.assertEqual(cached_big.stat().st_mode & 0o777, 0o400)
        self.assertNotEqual(cached_big.stat().st_ino, big.stat().st_ino)
        with self.assertRaises(PermissionError):
            cached_big.open('r+b')
        manifest = json.loads((cache / 'sample' / key / '.complete').read_text())
        self.assertEqual(manifest['format'], 2)
        self.assertEqual(manifest['files']['big.img']['sha256'], hashlib.sha256(big.read_bytes()).hexdigest())
        self.assertEqual(manifest['files']['tree/sub/tool']['sha256'], hashlib.sha256(b'binary').hexdigest())

        dst = self.root / 'dst'
        meta = product_cache.restore_tree(
            cache, 'sample', key, [('tree', dst / 'tree'), ('big.img', dst / 'big.img')],
            hardlink_items=('big.img',), sparse_items=('big.img',), private=True,
        )
        self.assertEqual(meta, {'tag': 1})
        self.assertNotEqual((dst / 'big.img').stat().st_ino, cached_big.stat().st_ino)
        self.assertNotEqual((dst / 'big.img').stat().st_ino, big.stat().st_ino)
        self.assertEqual((dst / 'big.img').stat().st_mode & 0o777, 0o600)
        self.assertEqual(os.readlink(dst / 'tree/link'), 'sub/tool')
        self.assertEqual(os.readlink(dst / 'tree/dirlink'), 'sub')
        self.assertEqual(os.readlink(dst / 'tree/dangling'), 'does/not/exist')
        self.assertTrue((dst / 'tree/sub/tool').stat().st_mode & 0o100)
        # Copied files are independent and writable: mutating the restored copy must not affect the cache.
        self.assertNotEqual((dst / 'tree/sub/tool').stat().st_ino, (cache / 'sample' / key / 'tree/sub/tool').stat().st_ino)
        (dst / 'tree/sub/tool').write_bytes(b'mutated')
        self.assertEqual((cache / 'sample' / key / 'tree/sub/tool').read_bytes(), b'binary')

        # Corrupt entry (missing payload file with .complete still present): restore misses AND deletes it,
        # allowing a subsequent store_tree to republish cleanly instead of staying a miss forever.
        entry = cache / 'sample' / key
        (entry / 'tree/sub/tool').unlink()
        self.assertIsNone(product_cache.restore_tree(cache, 'sample', key, [('tree', dst / 't2'), ('big.img', dst / 'b2')]))
        self.assertFalse(entry.exists())
        self.assertTrue(product_cache.store_tree(cache, 'sample', key, items, metadata={'tag': 3}, private=True))
        self.assertEqual(product_cache.restore_tree(cache, 'sample', key, [('big.img', dst / 'b3')], private=True), {'tag': 3})

        # Existing entry without .complete must not make a later store_tree raise; it is replaced cleanly.
        (entry / '.complete').unlink()
        self.assertTrue(product_cache.store_tree(cache, 'sample', key, items, metadata={'tag': 4}, private=True))
        self.assertEqual(product_cache.restore_tree(cache, 'sample', key, [('big.img', dst / 'b4')], private=True), {'tag': 4})

    def test_reflink_isolation_digest_corruption_and_format_v1_miss(self):
        cache = self.root / 'cache'
        src = self.root / 'item.bin'
        src.write_bytes(b'1111')
        key = 'c' * 64
        self.assertTrue(product_cache.store_tree(
            cache, 'sample', key, [('item.bin', src)], hardlink_items=('item.bin',),
        ))
        cached = cache / 'sample' / key / 'item.bin'
        dst1 = self.root / 'dst1.bin'
        self.assertEqual(product_cache.restore_tree(
            cache, 'sample', key, [('item.bin', dst1)], hardlink_items=('item.bin',),
        ), {})
        # Mutating the restored workspace file in-place with identical length must NOT corrupt the cache.
        self.assertNotEqual(dst1.stat().st_ino, cached.stat().st_ino)
        dst1.chmod(0o644)
        dst1.write_bytes(b'2222')
        self.assertEqual(cached.read_bytes(), b'1111')
        dst2 = self.root / 'dst2.bin'
        self.assertEqual(product_cache.restore_tree(
            cache, 'sample', key, [('item.bin', dst2)], hardlink_items=('item.bin',),
        ), {})
        self.assertEqual(dst2.read_bytes(), b'1111')

        # Corrupting the cached file in-place with identical length must fail SHA-256 verification and evict the entry.
        cached.chmod(0o644)
        cached.write_bytes(b'2222')
        dst3 = self.root / 'dst3.bin'
        self.assertIsNone(product_cache.restore_tree(
            cache, 'sample', key, [('item.bin', dst3)], hardlink_items=('item.bin',),
        ))
        self.assertFalse((cache / 'sample' / key).exists())
        self.assertFalse(dst3.exists())

        # Legacy format-1 cache manifest cleanly misses and is evicted.
        legacy_key = 'd' * 64
        legacy_entry = cache / 'sample' / legacy_key
        legacy_entry.mkdir(parents=True)
        (legacy_entry / 'item.bin').write_bytes(b'1111')
        (legacy_entry / '.complete').write_text(json.dumps({
            'format': 1,
            'category': 'sample',
            'key': legacy_key,
            'files': {'item.bin': {'type': 'file', 'size': 4, 'mode': 0o644}},
            'metadata': {},
        }))
        dst4 = self.root / 'dst4.bin'
        self.assertIsNone(product_cache.restore_tree(cache, 'sample', legacy_key, [('item.bin', dst4)]))
        self.assertFalse(legacy_entry.exists())
        self.assertFalse(dst4.exists())

    def test_clone_fallback_exec_bit_and_verify_entry_hardening(self):
        import errno
        cache = self.root / 'cache'
        exe = self.root / 'tool'
        exe.write_bytes(b'exec')
        exe.chmod(0o755)
        key = 'e' * 64
        # ENOSYS / ETXTBSY from FICLONE fall back cleanly to copy without raising.
        for code in (errno.ENOSYS, errno.ETXTBSY):
            dst = self.root / f'clone-{code}'
            with patch.object(product_cache.fcntl, 'ioctl', side_effect=OSError(code, 'fallback')):
                self.assertFalse(product_cache._clone_file(exe, dst))
            self.assertFalse(dst.exists())
        # hardlink_items= preserves exec bit on cached artifact (both public and private).
        self.assertTrue(product_cache.store_tree(cache, 'exec', key, [('tool', exe)], hardlink_items=('tool',)))
        cached_exe = cache / 'exec' / key / 'tool'
        self.assertEqual(cached_exe.stat().st_mode & 0o777, 0o555)
        restored_exe = self.root / 'restored-tool'
        self.assertEqual(product_cache.restore_tree(cache, 'exec', key, [('tool', restored_exe)], hardlink_items=('tool',)), {})
        self.assertEqual(restored_exe.stat().st_mode & 0o777, 0o755)

        good_sha = hashlib.sha256(b'ok').hexdigest()

        def make_entry(name, manifest_obj, extra_setup=None):
            entry = cache / 'bad' / name
            if entry.exists():
                shutil.rmtree(entry)
            entry.mkdir(parents=True)
            (entry / 'f').write_bytes(b'ok')
            if extra_setup:
                extra_setup(entry)
            (entry / '.complete').write_text(json.dumps(manifest_obj))
            return entry

        base = {'format': 2, 'files': {'f': {'type': 'file', 'size': 2, 'sha256': good_sha}}}
        # Non-dict manifest, bool format, bool size, negative size, non-str symlink target.
        self.assertIsNone(product_cache._verify_entry(make_entry('nondict', []), ('f',)))
        self.assertIsNone(product_cache._verify_entry(make_entry('boolfmt', dict(base, format=True)), ('f',)))
        self.assertIsNone(product_cache._verify_entry(
            make_entry('boolsize', {'format': 2, 'files': {'f': {'type': 'file', 'size': True, 'sha256': good_sha}}}), ('f',)))
        self.assertIsNone(product_cache._verify_entry(
            make_entry('negsize', {'format': 2, 'files': {'f': {'type': 'file', 'size': -1, 'sha256': good_sha}}}), ('f',)))
        self.assertIsNone(product_cache._verify_entry(
            make_entry('badlink', {'format': 2, 'files': {'s': {'type': 'symlink', 'target': 123}}}), ('s',)))
        # Path traversal, leading slash, and ASCII control-char keys rejected.
        self.assertIsNone(product_cache._verify_entry(
            make_entry('trav', {'format': 2, 'files': {'../escape': {'type': 'file', 'size': 2, 'sha256': good_sha}}}), ()))
        self.assertIsNone(product_cache._verify_entry(
            make_entry('abs', {'format': 2, 'files': {'/etc/passwd': {'type': 'file', 'size': 2, 'sha256': good_sha}}}), ()))
        self.assertIsNone(product_cache._verify_entry(
            make_entry('ctrl', {'format': 2, 'files': {'f\n': {'type': 'file', 'size': 2, 'sha256': good_sha}}}), ()))
        self.assertIsNone(product_cache._verify_entry(
            make_entry('nul', {'format': 2, 'files': {'f\x00': {'type': 'file', 'size': 2, 'sha256': good_sha}}}), ()))
        # Intermediate symlink parent component rejected.
        outside = self.root / 'outside'
        outside.mkdir()
        (outside / 'f').write_bytes(b'ok')
        sym_entry = make_entry(
            'symparent',
            {'format': 2, 'files': {'sub/f': {'type': 'file', 'size': 2, 'sha256': good_sha}}},
            extra_setup=lambda e: (e / 'sub').symlink_to(outside),
        )
        self.assertIsNone(product_cache._verify_entry(sym_entry, ('sub',)))
        # Unhashed extra file inside a cached directory root rejected.
        extra_entry = make_entry(
            'extradir',
            {'format': 2, 'files': {'d/f': {'type': 'file', 'size': 2, 'sha256': good_sha}}},
            extra_setup=lambda e: ((e / 'd').mkdir(), (e / 'd/f').write_bytes(b'ok'), (e / 'd/extra').write_bytes(b'evil')),
        )
        self.assertIsNone(product_cache._verify_entry(extra_entry, ('d',)))

    def test_restore_tree_evicts_corrupt_manifest_scalar_types_and_modes(self):
        cache = self.root / 'cache'
        good_sha = hashlib.sha256(b'ok').hexdigest()
        cases = [
            ('floatfmt', {'format': 2.0, 'files': {'f': {'type': 'file', 'size': 2, 'sha256': good_sha}}}),
            ('floatsize', {'format': 2, 'files': {'f': {'type': 'file', 'size': 2.0, 'sha256': good_sha}}}),
            ('strmode', {'format': 2, 'files': {'f': {'type': 'file', 'size': 2, 'mode': '755', 'sha256': good_sha}}}),
            ('boolmode', {'format': 2, 'files': {'f': {'type': 'file', 'size': 2, 'mode': True, 'sha256': good_sha}}}),
            ('floatmode', {'format': 2, 'files': {'f': {'type': 'file', 'size': 2, 'mode': 420.0, 'sha256': good_sha}}}),
            ('negmode', {'format': 2, 'files': {'f': {'type': 'file', 'size': 2, 'mode': -1, 'sha256': good_sha}}}),
            ('bigmode', {'format': 2, 'files': {'f': {'type': 'file', 'size': 2, 'mode': 0o1000, 'sha256': good_sha}}}),
        ]
        for idx, (name, manifest_obj) in enumerate(cases):
            with self.subTest(case=name):
                key = f'{idx:x}' * 64
                entry = cache / 'bad' / key
                entry.mkdir(parents=True)
                (entry / 'f').write_bytes(b'ok')
                (entry / '.complete').write_text(json.dumps(manifest_obj))
                dst = self.root / f'restored-{name}'
                self.assertIsNone(product_cache.restore_tree(cache, 'bad', key, [('f', dst)]))
                self.assertFalse(entry.exists())
                self.assertFalse(dst.exists())

    def test_restore_tree_does_not_delete_entry_on_concurrent_file_not_found(self):
        cache = self.root / 'cache'
        src = self.root / 'file.bin'
        src.write_bytes(b'payload')
        key = 'c' * 64
        self.assertTrue(product_cache.store_tree(cache, 'sample', key, [('file.bin', src)]))
        entry = cache / 'sample' / key
        with patch.object(product_cache, '_place_file', side_effect=FileNotFoundError('replaced mid-restore')):
            self.assertIsNone(product_cache.restore_tree(cache, 'sample', key, [('file.bin', self.root / 'out.bin')]))
        self.assertTrue((entry / '.complete').is_file())
        self.assertTrue((entry / 'file.bin').is_file())

    def test_store_tree_is_best_effort_on_oserror(self):
        cache = self.root / 'ro-cache'
        cache.mkdir()
        src = self.root / 'file.bin'
        src.write_bytes(b'payload')
        key = 'b' * 64
        # Unwritable cache root: returns False, does not raise.
        cache.chmod(0o500)
        self.addCleanup(lambda: cache.chmod(0o700))
        self.assertFalse(product_cache.store_tree(cache, 'sample', key, [('file.bin', src)]))
        # Simulated ENOSPC during copy: returns False and leaves no .tmp-* behind.
        cache.chmod(0o700)
        with patch.object(product_cache.shutil, 'copyfile', side_effect=OSError(28, 'No space left on device')):
            self.assertFalse(product_cache.store_tree(cache, 'sample', key, [('file.bin', src)]))
        self.assertFalse(list((cache / 'sample').glob('.tmp-*')))

    def test_prune_keeps_newest_two_per_category_and_cleans_stale_tmp(self):
        cache = self.root / 'cache'
        src = self.root / 'item.bin'
        src.write_bytes(b'x')

        def put(cat, k, mtime):
            self.assertTrue(product_cache.store_tree(cache, cat, k, [('item.bin', src)]))
            os.utime(cache / cat / k / '.complete', (mtime, mtime))

        k1, k2, k3 = '1' * 64, '2' * 64, '3' * 64
        # Flat category: k1 oldest, k2 middle, k3 newest -> touching k1 via restore_tree makes k1 newest!
        put('root', k1, 1000)
        put('root', k2, 2000)
        put('root', k3, 3000)
        self.assertIsNotNone(product_cache.restore_tree(cache, 'root', k1, [('item.bin', self.root / 'hit.bin')]))
        # Nested categories under drivers/ must be pruned per leaf category, never deleting sibling driver categories.
        put('drivers/gpu', k1, 1000)
        put('drivers/gpu', k2, 2000)
        put('drivers/gpu', k3, 3000)
        put('drivers/thermal', k1, 1000)
        put('drivers/thermal', k2, 2000)
        put('drivers/thermal', k3, 3000)
        # Incomplete entry (no .complete) and dead .tmp-* dir should be removed; flock-held .tmp-* must survive.
        incomplete = cache / 'root' / ('4' * 64)
        incomplete.mkdir(parents=True)
        dead_tmp = cache / 'root' / '.tmp-dead-1234'
        dead_tmp.mkdir(parents=True)
        old_ts = time.time() - (product_cache.STALE_TMP_GRACE_SEC + 60)
        os.utime(dead_tmp, (old_ts, old_ts))
        fresh_tmp = cache / 'root' / '.tmp-fresh-9999'
        fresh_tmp.mkdir(parents=True)
        live_tmp = cache / 'root' / '.tmp-live-5678'
        live_tmp.mkdir(parents=True)
        os.utime(live_tmp, (old_ts, old_ts))
        fd = os.open(live_tmp, os.O_RDONLY)
        self.addCleanup(os.close, fd)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)

        product_cache.prune(cache, keep=2)

        # In root: k1 (touched by hit) and k3 (newest) survive; k2, incomplete, and aged dead_tmp are gone;
        # live_tmp (locked) and fresh_tmp (within grace window) stay.
        self.assertTrue((cache / 'root' / k1).is_dir())
        self.assertTrue((cache / 'root' / k3).is_dir())
        self.assertFalse((cache / 'root' / k2).exists())
        self.assertFalse(incomplete.exists())
        self.assertFalse(dead_tmp.exists())
        self.assertTrue(fresh_tmp.is_dir())
        self.assertTrue(live_tmp.is_dir())
        # Both nested driver categories kept their own 2 newest entries.
        self.assertEqual(sorted(p.name for p in (cache / 'drivers/gpu').iterdir()), [k2, k3])
        self.assertEqual(sorted(p.name for p in (cache / 'drivers/thermal').iterdir()), [k2, k3])

    def test_remove_stale_tmp_does_not_leak_fd_when_locked(self):
        import errno
        cache = self.root / 'cache'
        locked_tmp = cache / 'root' / '.tmp-locked-1234'
        locked_tmp.mkdir(parents=True)
        old_ts = time.time() - (product_cache.STALE_TMP_GRACE_SEC + 60)
        os.utime(locked_tmp, (old_ts, old_ts))
        fd = os.open(locked_tmp, os.O_RDONLY)
        self.addCleanup(os.close, fd)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)

        before = len(os.listdir('/proc/self/fd'))
        for _ in range(100):
            product_cache.prune(cache, keep=2)
        after_prune = len(os.listdir('/proc/self/fd'))
        self.assertEqual(after_prune, before)
        self.assertTrue(locked_tmp.is_dir())

        for _ in range(100):
            product_cache._remove_stale_tmp(locked_tmp)
        after_direct = len(os.listdir('/proc/self/fd'))
        self.assertEqual(after_direct, before)
        self.assertTrue(locked_tmp.is_dir())

        with patch.object(product_cache.fcntl, 'flock', side_effect=OSError(errno.EIO, 'flock error')):
            for _ in range(100):
                product_cache._remove_stale_tmp(locked_tmp)
        after_oserror = len(os.listdir('/proc/self/fd'))
        self.assertEqual(after_oserror, before)
        self.assertTrue(locked_tmp.is_dir())


class SystemDiskStoreTest(unittest.TestCase):
    """The Android sparse image a bundle installs on the macos partition: the system disk's store, written in one pass."""
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def decode(self, image):
        """(total blocks, {block: bytes} of the RAW chunks, chunk types) of an Android sparse image."""
        data = image.read_bytes()
        magic, _, _, _, _, page, total, chunks, _ = struct.unpack_from('<IHHHHIIII', data)
        self.assertEqual((magic, page), (system_disk.SPARSE_MAGIC, 4096))
        blocks, kinds, at, block = {}, [], 28, 0
        for _ in range(chunks):
            kind, _, count, size = struct.unpack_from('<HHII', data, at)
            kinds.append(kind)
            if kind == system_disk.RAW:
                for i in range(count):
                    blocks[block + i] = data[at + 12 + i * 4096:at + 12 + (i + 1) * 4096]
            at += size
            block += count
        self.assertEqual((at, block), (len(data), total))
        return total, blocks, kinds

    def test_store_holds_the_header_bitmap_and_the_pages_with_data(self):
        disk = self.root / 'disk.img'
        pages = {0: b'\x11' * 4096, 2: b'\x22' * 4096, 700: b'\x33' * 4096}
        with disk.open('wb') as stream:
            stream.truncate(3 << 20)
            for page, data in pages.items():
                stream.seek(page * 4096)
                stream.write(data)
            stream.write(bytes(4096))   # a written page of zeros: read as zeros, so not stored
        partition = 4 << 20
        count, present, digest = system_disk.store_image(disk, self.root / 'disk.sparse', partition)
        self.assertEqual((count, present), (768, 3))
        total, blocks, kinds = self.decode(self.root / 'disk.sparse')
        self.assertEqual(total, partition // 4096)
        # The header block is cleared; the second image writes the header once the rest is on the partition.
        self.assertEqual(blocks[0], bytes(4096))
        bitmap = blocks[1]
        self.assertEqual([i for i in range(768) if bitmap[i >> 3] >> (i & 7) & 1], sorted(pages))
        self.assertEqual(digest, hashlib.sha256(system_disk.store_header(768, 3) + bitmap).hexdigest())
        system_disk.store_header_image(self.root / 'disk-header.sparse', partition, count, present)
        total, header, kinds = self.decode(self.root / 'disk-header.sparse')
        self.assertEqual((total, header, kinds), (partition // 4096, {0: system_disk.store_header(768, 3)},
                                                  [system_disk.RAW, system_disk.DONT_CARE]))
        # Page i at block 1 + bitmap blocks + i; nothing else is written, and no chunk fills zeros over the partition.
        self.assertEqual({b - 2: data for b, data in blocks.items() if b >= 2}, pages)
        self.assertEqual(set(kinds), {system_disk.RAW, system_disk.DONT_CARE})
        with self.assertRaises(FileExistsError):
            system_disk.store_image(disk, self.root / 'disk.sparse', partition)

    def test_store_image_context_manager_and_close(self):
        disk = self.root / 'disk.img'
        with disk.open('wb') as stream:
            stream.truncate(1 << 20)
            stream.write(b'\x42' * 4096)
        sparse = self.root / 'disk.sparse'
        pages, _, _ = system_disk.store_image(disk, sparse, 2 << 20)
        with system_disk.StoreImage(sparse, pages) as img:
            self.assertFalse(img.handle.closed)
            self.assertEqual(img.pages(0, 1), b'\x42' * 4096)
        self.assertTrue(img.handle.closed)
        # Idempotent close()
        img.close()
        self.assertTrue(img.handle.closed)

    def test_store_image_closes_handle_on_invalid_header(self):
        bad = self.root / 'bad.sparse'
        bad.write_bytes(b'\x00' * 64)
        opened = []
        real_open = open

        def tracking_open(*args, **kwargs):
            handle = real_open(*args, **kwargs)
            opened.append(handle)
            return handle

        with patch('builtins.open', side_effect=tracking_open), \
             self.assertRaisesRegex(ValueError, 'not a store image'):
            system_disk.StoreImage(bad, 256)
        self.assertEqual(len(opened), 1)
        self.assertTrue(opened[0].closed)

    def test_update_images_streaming_sha256_matches_concat(self):
        pages = 32768 * 2
        bitmap_count = system_disk.bitmap_blocks(pages)
        raw_store = {0: system_disk.store_header(pages, 0)}
        for b in range(1, 1 + bitmap_count):
            raw_store[b] = bytes(system_disk.PAGE)

        def read_blocks(nums):
            return {n: raw_store[n] for n in nums}

        store = system_disk.Store(read_blocks, pages)
        first = 0
        # Write metadata pages spanning both bitmap blocks so changed has 2 blocks (disjoint from commit blocks).
        writes = {1: b'\xAA' * system_disk.PAGE, 32769: b'\xBB' * system_disk.PAGE}
        commit = {0: b'\xCC' * system_disk.PAGE, 2: b'\xDD' * system_disk.PAGE}
        dest = self.root / 'upd'
        dest.mkdir()
        updates = []
        real_sha256 = hashlib.sha256

        class RecordingHash:
            def __init__(self, data=b''):
                self._h = real_sha256(data)
                if data:
                    updates.append(data)

            def update(self, data):
                updates.append(data)
                self._h.update(data)

            def hexdigest(self):
                return self._h.hexdigest()

        with patch.object(system_disk.hashlib, 'sha256', side_effect=RecordingHash):
            changed_count, written_pages, (check_blocks, digest) = system_disk.update_images(
                store, first, writes, [], commit, (1 + bitmap_count + pages) * system_disk.PAGE, dest)

        expected_bitmap_0 = bytearray(system_disk.PAGE)
        expected_bitmap_0[0] |= (1 << 0) | (1 << 1) | (1 << 2)
        expected_bitmap_1 = bytearray(system_disk.PAGE)
        expected_bitmap_1[0] |= 1 << 1
        expected = {
            1: bytes(expected_bitmap_0),
            2: bytes(expected_bitmap_1),
            1 + bitmap_count + 0: bytes(system_disk.PAGE),
            1 + bitmap_count + 1: writes[1],
            1 + bitmap_count + 2: bytes(system_disk.PAGE),
            1 + bitmap_count + 32769: writes[32769],
        }
        self.assertEqual(changed_count, 2)
        self.assertEqual(written_pages, 4)
        self.assertEqual(check_blocks, sorted(expected))
        self.assertEqual(digest, real_sha256(b''.join(expected[b] for b in sorted(expected))).hexdigest())
        self.assertEqual(len(updates), len(expected))
        self.assertEqual(updates, [expected[b] for b in sorted(expected)])

    def test_system_update_closes_store_image(self):
        opened = []
        real_open = open

        class FakeStoreImage:
            def __init__(self, path, pages):
                self.handle = real_open(path, 'rb')
                opened.append(self.handle)

            def window(self, first):
                return object()

            def close(self):
                if not self.handle.closed:
                    self.handle.close()

        sparse = self.root / 'bundle.sparse'
        sparse.write_bytes(b'x' * 64)

        class FakeTools:
            APSB_ROLE = 0
            APSB_UUID = 0
            APSB_INCOMPAT = 0

            def Transaction(self, win):
                class FakeTxn:
                    sb = bytes(64)

                    def volumes(self):
                        return []
                return FakeTxn()

            def u64(self, buf, off):
                return 0

        class FakeStore:
            def __init__(self, read, pages):
                pass

            def window(self, first):
                return object()

        with patch.object(system_disk, 'StoreImage', FakeStoreImage), \
             patch.object(system_disk, 'Store', FakeStore), \
             patch.object(system_disk, 'volume_tools', return_value=FakeTools()), \
             patch.object(system_disk, 'volumes_of', return_value={0: (0x1, 'A', 0), 2: (0x10, 'B', 0)}):
            with system_disk.SystemUpdate(lambda nums: {}, 256, image=sparse) as upd:
                self.assertEqual(len(opened), 1)
                self.assertFalse(opened[0].closed)
                self.assertIsNotNone(upd.image)
            self.assertTrue(opened[0].closed)

        opened.clear()
        with patch.object(system_disk, 'StoreImage', FakeStoreImage), \
             patch.object(system_disk, 'Store', FakeStore), \
             patch.object(system_disk, 'volume_tools', return_value=FakeTools()), \
             patch.object(system_disk, 'volumes_of', side_effect=[
                 {0: (0x1, 'A', 0), 2: (0x10, 'B', 0), 1: (0x40, 'DATA-1', 0)},
                 {0: (0x1, 'A', 0), 2: (0x10, 'B', 0), 1: (0x40, 'DATA-2', 0)},
             ]), \
             self.assertRaisesRegex(ValueError, 'laid out otherwise'):
            system_disk.SystemUpdate(lambda nums: {}, 256, image=sparse)
        self.assertEqual(len(opened), 1)
        self.assertTrue(opened[0].closed)

    def test_store_refuses_a_disk_that_does_not_fit(self):
        disk = self.root / 'disk.img'
        with disk.open('wb') as stream:
            stream.truncate(3 << 20)
        # 768 pages need the header, a bitmap block and 768 blocks.
        system_disk.store_image(disk, self.root / 'fits.sparse', 770 * 4096)
        with self.assertRaisesRegex(ValueError, 'does not fit a store'):
            system_disk.store_image(disk, self.root / 'short.sparse', 769 * 4096)
        with disk.open('r+b') as stream:
            stream.truncate((3 << 20) + 4096)
        with self.assertRaisesRegex(ValueError, 'does not fit a store'):
            system_disk.store_image(disk, self.root / 'partial.sparse', 4 << 20)
        self.assertFalse((self.root / 'short.sparse').exists() or (self.root / 'partial.sparse').exists())

    def test_data_in_a_page_already_written_is_refused(self):
        disk = self.root / 'disk.img'
        with disk.open('wb') as stream:
            stream.write(b'\x11' * 8192)
            stream.truncate(1 << 20)
        # Two data ranges in one page (a filesystem with blocks under 4 KiB): the second would land on a page already written.
        with patch.object(system_disk, 'data_ranges', return_value=iter([(0, 100), (200, 8192)])), \
             self.assertRaisesRegex(ValueError, 'shares a page with the data before it'):
            system_disk.store_image(disk, self.root / 'shared.sparse', 2 << 20)
        with patch.object(system_disk, 'data_ranges', return_value=iter([(0, 4096), (4096, 8192)])):
            self.assertEqual(system_disk.store_image(disk, self.root / 'adjacent.sparse', 2 << 20)[:2], (256, 2))

    def test_data_ranges_end_only_when_no_data_follows(self):
        import errno
        import packed_ramdisk
        disk = self.root / 'disk.img'
        with disk.open('wb') as stream:
            stream.truncate(1 << 20)
            stream.seek(4096)
            stream.write(b'\x11' * 4096)
        with disk.open('rb') as stream:
            ranges = list(packed_ramdisk.data_ranges(stream, 1 << 20))   # holes as the filesystem reports them
            self.assertTrue(ranges and any(start <= 4096 and 8192 <= end for start, end in ranges))
            # Any other error (an I/O error, an unsupported seek) is the caller's, not the end of the data.
            with patch('os.lseek', side_effect=OSError(errno.EIO, 'I/O error')), self.assertRaises(OSError):
                list(packed_ramdisk.data_ranges(stream, 1 << 20))

    def test_store_holds_each_page_where_the_disk_has_it_whatever_the_read_buffer(self):
        # The probes for data and holes run on the descriptor under the reader's buffer. With a buffer larger than the hole before a
        # range (Python 3.14 opens files with 128 KiB), seeking to the range lands inside what the buffer read ahead and moves no
        # descriptor; the rest of the range must still come from the range, not from where the probe for its end left the descriptor.
        import builtins
        import functools
        import packed_ramdisk
        disk = self.root / 'disk.img'
        pages = {0: b'\x11' * 4096, **{i: bytes([i]) * 4096 for i in range(4, 68)}}
        with disk.open('wb') as stream:
            stream.truncate(2 << 20)
            for page, data in pages.items():
                stream.seek(page * 4096)
                stream.write(data)
        with disk.open('rb') as stream:
            if len(list(packed_ramdisk.data_ranges(stream, 2 << 20))) < 2:
                self.skipTest('the filesystem of the test directory reports no holes')
        with patch('builtins.open', functools.partial(builtins.open, buffering=128 << 10)):
            count, present, _ = system_disk.store_image(disk, self.root / 'disk.sparse', 4 << 20)
        _, blocks, _ = self.decode(self.root / 'disk.sparse')
        self.assertEqual((count, present), (512, len(pages)))
        self.assertEqual({b - 2: data for b, data in blocks.items() if b >= 2}, pages)

    def test_store_pages_is_the_largest_whole_mib_disk_that_fits(self):
        for partition in (237271756800, 106255253504, 70 << 30):
            with self.subTest(partition=partition):
                blocks, pages = partition // 4096, system_disk.store_pages(partition)
                self.assertEqual(pages % 256, 0)
                self.assertLessEqual(1 + -(-pages // 32768) + pages, blocks)
                self.assertGreater(1 + -(-(pages + 256) // 32768) + pages + 256, blocks)


class ScopedKeysAndInputVerificationTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_linux_maintenance_release(self):
        build = runpy.run_path(str(REPO / 'tools/build'))
        hook = runpy.run_path(str(REPO / 'tools/boot-hook.py'))
        inputs, out = self.root / 'inputs', self.root / 'out'
        inputs.mkdir()
        out.mkdir()
        archive = self.root / 'release.zip'
        pin = build['PIN']['linux_boot_piano']
        member = 'boot/boot-ram-maintenance.img'
        payload = hook['write_v2_boot'](b'kernel', b'ramdisk', b'dtb', b'', 0, (0, 0, 0, 0))
        with zipfile.ZipFile(archive, 'w') as package:
            package.writestr('boot/boot.img', b'wrong image')
            package.writestr(member, payload)

        def sha(data):
            return hashlib.sha256(data).hexdigest()

        outer = dict(filename=archive.name, url=archive.as_uri(), sha256=sha(archive.read_bytes()))
        with patch.dict(pin, archive=outer, member=member, url=archive.as_uri(), sha256=sha(payload),
                        image_sha256=sha(b'kernel'), dtb_sha256=sha(b'dtb')):
            read = build['linux_release']
            path, cache = out / pin['filename'], inputs / pin['filename']
            path.write_bytes(archive.read_bytes())  # A prior failed build left the ZIP under the IMG name.
            self.assertEqual(read(inputs, out)['kernel'], b'kernel')
            self.assertEqual(path.read_bytes(), payload)
            self.assertEqual(cache.read_bytes(), payload)
            self.assertEqual((inputs / archive.name).read_bytes(), archive.read_bytes())
            archive.unlink()
            path.unlink()
            cache.unlink()
            self.assertEqual(read(inputs, out)['dtb'], b'dtb')  # Offline, archive only.
            path.unlink()
            (inputs / archive.name).write_bytes(b'corrupt')
            self.assertEqual(read(inputs, out)['ramdisk'], b'ramdisk')  # Valid pre-extracted image.
            path.unlink()
            cache.write_bytes(b'bad local image')
            with self.assertRaisesRegex(SystemExit, 'Wrong .*img digest'):
                read(inputs, out)
            cache.unlink()
            with self.assertRaisesRegex(SystemExit, 'Wrong release.zip digest'):
                read(inputs, out)
            for name in (member, 'boot/other.img'):
                with self.subTest(name=name):
                    with zipfile.ZipFile(inputs / archive.name, 'w') as package:
                        package.writestr(name, b'unexpected')
                    outer['sha256'] = sha((inputs / archive.name).read_bytes())
                    with self.assertRaisesRegex(SystemExit, 'Wrong .*img digest|boot-ram-maintenance.img'):
                        read(inputs, out)
                    self.assertFalse(cache.exists())

    def test_linker_changes_invalidate_local_and_shared_graphics(self):
        repo = cloned_repo(self.root, ['tools'])
        build = runpy.run_path(str(repo / 'tools/build'))
        out = self.root / 'out'
        out.mkdir()
        artifact = out / 'linked'
        artifact.write_bytes(b'linked')
        items = [('linked', artifact)]
        image = 'sha256:' + '1' * 64
        initial = build['graphics_versions'](image=image)
        with patch.dict(build['PIN']['container'], image='piano-macos-build:' + 'a' * 16):
            upgraded = build['graphics_versions'](image=image)
        for name in ('metal-compiler', 'graphics'):
            self.assertNotEqual(initial[name], upgraded[name])
            stamp = out / f'{name}.inputs.sha256'
            inputs = self.root / f'inputs-{name}'
            stamp.write_text(f'{initial[name]}\n{image}')
            product_cache.store_tree(product_cache.resolve(inputs), name, initial[name], items)
            rebuilt = []
            with patch.dict(build['PIN']['container'], image='piano-macos-build:' + 'a' * 16):
                build['graphics_product'](out, inputs, name, items, image, rebuilt.append)
            self.assertEqual(rebuilt, [image])
            self.assertEqual(stamp.read_text(), f'{upgraded[name]}\n{image}')

    def test_desktop_recipe_changes_invalidate_utilities_and_rotate(self):
        repo = cloned_repo(self.root, ['tools'])
        versions = {
            name: runpy.run_path(str(repo / f'tools/build-support/{name}.py'))['version']
            for name in ('utilities', 'rotate')
        }
        before = {name: version() for name, version in versions.items()}
        for name in versions:
            recipe = repo / f'tools/build-support/{name}.py'
            recipe.write_bytes(recipe.read_bytes() + b'\n')
        after = {name: version() for name, version in versions.items()}
        for name in versions:
            self.assertNotEqual(after[name], before[name])

    def test_display_identity_follows_board_data_and_invalidates_cache(self):
        repo = cloned_repo(self.root, ['boards', 'tools'])
        board = repo / 'boards/piano/board.toml'
        generate = runpy.run_path(str(repo / 'drivers/soc/display/dpu/board-header.py'))['generate']
        version = runpy.run_path(str(repo / 'tools/build'))['backlight_version']
        original = board.read_text()
        header, key = generate(board), version()
        self.assertIn('kManufacturerId[] = "XMI"', header)
        self.assertIn('kLegacyManufacturerId = 0x61a9u', header)
        self.assertIn('kProductName[] = "Xiaomi Pad 8 Pro"', header)

        # Staging the same inputs in a temporary directory must preserve display identity.
        for name in ('board.toml', 'gop.toml'):
            shutil.copyfile(board.with_name(name), self.root / name)
        self.assertEqual(generate(self.root / 'board.toml'), header)

        board.write_text(original.replace('product-name = "Xiaomi Pad 8 Pro"', 'product-name = "Test Display"'))
        self.assertIn('kProductName[] = "Test Display"', generate(board))
        self.assertNotEqual(version(), key)

        board.write_text(original.replace('manufacturer_id = "XMI"', 'manufacturer_id = "ABC"\nproduct_name = "Panel"'))
        override = generate(board)
        self.assertIn('kManufacturerId[] = "ABC"', override)
        self.assertIn('kLegacyManufacturerId = 0x443u', override)
        self.assertIn('kProductName[] = "Panel"', override)
        self.assertNotEqual(version(), key)

    def test_piano_panel_rejects_incomplete_wiring(self):
        generate = runpy.run_path(str(REPO / 'drivers/soc/display/dpu/board-header.py'))['generate']
        board = REPO / 'boards/piano/board.toml'
        gop = tomllib.loads(board.with_name('gop.toml').read_text())
        for field, edit, problem in (
                ('variants', lambda p: p['variants'].pop(), ValueError),
                ('id_gpio', lambda p: p['power'].pop('id_gpio'), KeyError),
                ('reset', lambda p: (p['power']['reset_levels'].pop(), p['power']['reset_ms'].pop()), ValueError),
                ('b2', lambda p: p['modes'][0].pop('b2'), KeyError),
                ('boot_hz', lambda p: p.update(boot_hz=1), ValueError),
                ('send_pps', lambda p: p['dsc'].pop('send_pps'), KeyError)):
            with self.subTest(field=field):
                cfg = tomllib.loads(board.read_text())
                edit(cfg['display']['panel'])
                with patch.object(tomllib, 'loads', side_effect=[cfg, gop]), self.assertRaises(problem):
                    generate(board)

    def test_board_toml_scoping_for_graphics_torch_dp_camera_touch(self):
        repo = cloned_repo(self.root, ['boards', 'image', 'tools'])
        board_path = repo / 'boards/piano/board.toml'
        original = board_path.read_text()
        build_mod = runpy.run_path(str(repo / 'tools/build'))

        def snap():
            return {
                **build_mod['graphics_versions'](),
                'torch': build_mod['extra_version']('torch'),
                'dp': build_mod['extra_version']('dp'),
                'camera': build_mod['extra_version']('camera'),
                'thermal': build_mod['thermal_version'](),
                'backlight': build_mod['backlight_version'](),
                'touch': build_mod['touch_version'](),
            }

        base = snap()

        # 1. Changing [thermal] affects only thermal, not graphics/torch/dp/camera/touch.
        board_path.write_text(original.replace('settle_us = 200', 'settle_us = 250'))
        s = snap()
        self.assertNotEqual(s['thermal'], base['thermal'])
        for k in ('metal-backend', 'metal-compiler', 'graphics', 'torch', 'dp', 'camera', 'backlight', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [thermal] edit')

        # 2. Changing [display.backlight] affects backlight, not graphics or touch.
        board_path.write_text(original.replace('default_level = 1535', 'default_level = 900'))
        s = snap()
        self.assertNotEqual(s['backlight'], base['backlight'])
        for k in ('metal-backend', 'metal-compiler', 'graphics', 'torch', 'dp', 'camera', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [display.backlight] edit')

        # 3. Changing [display.panel] active affects touch and scanout. Metal takes dimensions from IOSurfaces.
        board_path.write_text(original.replace('active = [3200, 2136]', 'active = [3200, 2000]'))
        s = snap()
        self.assertNotEqual(s['backlight'], base['backlight'])
        self.assertEqual(s['graphics'], base['graphics'])
        self.assertNotEqual(s['touch'], base['touch'])
        for k in ('metal-backend', 'metal-compiler', 'torch', 'dp', 'camera'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [display.panel] active edit')

        # 4. Changing [camera] affects camera only, not graphics/torch/dp/touch.
        board_path.write_text(original.replace('rear_link_hz = 700000000', 'rear_link_hz = 500000000'))
        s = snap()
        self.assertNotEqual(s['camera'], base['camera'])
        for k in ('metal-backend', 'metal-compiler', 'graphics', 'torch', 'dp', 'thermal', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [camera] edit')

        # 5. Changing [desktop] keyboard types rebuilds the Data seed, which carries them.
        desktop_mod = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        profile = self.root / 'profile.toml'
        profile.write_text('[settings]\nuser = "admin"\n')
        board_path.write_text(original)
        base_data = desktop_mod['_recipe_volume_digests'](profile)['Data']
        board_path.write_text(original.replace('"20555-6900-0" = 40', '"20555-6900-0" = 41'))
        self.assertNotEqual(desktop_mod['_recipe_volume_digests'](profile)['Data'], base_data)

        # 6. Changing [display.hidpi] affects backlight and the project image's display override, not the Data seed.
        desktop_mod = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        profile = self.root / 'profile.toml'

        def recipe_digests():
            source, path = desktop_mod['display_override'](self.root)
            profile.write_text('[settings]\nuser = "admin"\n\n[[file]]\n'
                               f'source = {json.dumps(str(source))}\npath = {json.dumps(path)}\nvolume = "Project"\n')
            return desktop_mod['_recipe_volume_digests'](profile)

        board_path.write_text(original)
        base_digests = recipe_digests()
        modes = plistlib.loads((self.root / 'display-override.plist').read_bytes())['scale-resolutions']
        self.assertEqual([struct.unpack('>II', m) for m in modes],
                         [(4266, 2848), (3658, 2442), (3200, 2136), (2844, 1898), (2560, 1708)])
        board_path.write_text(original.replace('scales_percent = [150, 175, 200, 225, 250]',
                                               'scales_percent = [150, 200, 250]'))
        s = snap()
        digests = recipe_digests()
        self.assertNotEqual(s['backlight'], base['backlight'])
        self.assertNotEqual(digests['Project'], base_digests['Project'])
        self.assertEqual(digests['Data'], base_digests['Data'])
        for k in ('metal-backend', 'metal-compiler', 'graphics', 'torch', 'dp', 'camera', 'thermal', 'touch'):
            self.assertEqual(s[k], base[k], f'{k} unexpectedly changed on [display.hidpi] edit')

    def test_each_part_of_the_metal_driver_rebuilds_only_what_holds_it(self):
        repo = cloned_repo(self.root, ['drivers', 'pins', 'tools', 'userland'])
        versions = runpy.run_path(str(repo / 'tools/build'))['graphics_versions']
        backend, compiler, everything = {'metal-backend', 'graphics'}, {'metal-compiler', 'graphics'}, {'metal-backend', 'metal-compiler', 'graphics'}
        for name, rebuilt in (('userland/metal/driver/Device.mm', {'graphics'}),
                              ('userland/metal/driver/metal4/Queue4.mm', {'graphics'}),
                              ('userland/metal/driver/metal4/Queue4.h', {'graphics'}),
                              ('userland/metal/driver/metal4/EncoderCommon4.inc', {'graphics'}),
                              ('userland/metal-probe/main.m', {'graphics'}),
                              ('drivers/common/include/SurfacePixels.h', {'graphics'}),
                              ('tools/build-support/metal_driver.py', {'graphics'}),
                              ('tools/build-support/metal_compiler.py', compiler),
                              ('tools/build-support/metal_backend.py', everything),
                              ('userland/metal/compiler/air.cpp', compiler),
                              ('pins/metal-compiler.lock.toml', compiler),
                              ('userland/metal/backend/queue.cc', backend),
                              ('drivers/soc/gpu/Sm8750Gpu/gpu_abi.h', backend),
                              ('userland/metal/mesa/series', everything),
                              ('pins/mesa.lock.toml', everything),
                              ('userland/metal/shader_abi.h', everything)):
            with self.subTest(name):
                before = versions()
                file = repo / name
                file.write_bytes(file.read_bytes() + b'\n')
                after = versions()
                self.assertEqual({stage for stage in after if after[stage] != before[stage]}, rebuilt)

    def test_metal_and_benchmark_sources_are_in_their_product_keys(self):
        repo = cloned_repo(self.root, ['tools', 'userland'])
        graphics = runpy.run_path(str(repo / 'tools/build'))['graphics_versions']
        utilities = runpy.run_path(str(repo / 'tools/build-support/utilities.py'))['version']
        before = graphics()
        utility_key = utilities()
        for area, stages in (('driver', {'graphics'}), ('backend', {'graphics', 'metal-backend'}),
                             ('compiler', {'graphics', 'metal-compiler'}), ('mesa', set(before))):
            for source in product_cache.sources(REPO / 'userland/metal' / area):
                target = repo / source.relative_to(REPO)
                with self.subTest(source=source.name):
                    target.write_bytes(target.read_bytes() + b'\n')
                    after = graphics()
                    self.assertEqual({key for key in before if before[key] != after[key]}, stages)
                    before = after
        for source in product_cache.sources(REPO / 'userland/bench'):
            if 'tests' in source.relative_to(REPO).parts or source.suffix in ('.md', '.license'):
                continue
            with self.subTest(source=source.name):
                target = repo / source.relative_to(REPO)
                target.write_bytes(target.read_bytes() + b'\n')
                after = utilities()
                self.assertNotEqual(utility_key, after)
                utility_key = after

    def test_ninja_trees_of_the_metal_driver_start_over_with_another_toolchain_or_llvm(self):
        def ninja_tree(script, tree, make):
            """Whether MAKE, a build in TREE, kept what an earlier one left there."""
            def run(*command, **_):
                tree.mkdir(parents=True, exist_ok=True)
                (tree / 'compile_commands.json').write_text('[]')

            def kept(toolchain):
                with patch.dict(script['main'].__globals__, run=run, ROOT=self.root), patch.dict(os.environ, TOOLCHAIN=toolchain):
                    make(script)
                left = (tree / 'object.o').is_file()
                (tree / 'object.o').write_bytes(b'')
                return left
            return kept

        support = REPO / 'tools/build-support'
        archive = self.root / 'llvm/llvm.sha256'
        archive.parent.mkdir()
        archive.write_text('1' * 64)
        compiler = ninja_tree(runpy.run_path(str(support / 'metal_compiler.py')), self.root / 'llvm-build',
                              lambda script: script['build_llvm']('/macos-sdk', [], '1'))
        backend = ninja_tree(runpy.run_path(str(support / 'metal_backend.py')), self.root / 'driver',
                             lambda script: script['Build'](self.root / 'mesa', self.root / 'driver', []))
        for kept in (compiler, backend):
            self.assertEqual([kept('image-a sdk'), kept('image-a sdk'), kept('image-b sdk'), kept('image-b sdk')],
                             [False, True, False, True])
        archive.write_text('2' * 64)
        self.assertEqual([compiler('image-b sdk'), compiler('image-b sdk')], [False, True])

    def test_graphics_and_utilities_versions_ignore_tests_and_docs(self):
        repo = cloned_repo(self.root, ['pins', 'tools', 'userland', 'boards'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        util_mod = runpy.run_path(str(repo / 'tools/build-support/utilities.py'))
        base_gfx = build_mod['graphics_versions']()
        base_util = util_mod['version']()
        test_file = repo / 'userland/metal-v2/unixnu-nativemetal/schema/tests/schema_layout_test.cpp'
        if not test_file.is_file():
            test_file.parent.mkdir(parents=True, exist_ok=True)
            test_file.write_text('// test\n')
        else:
            test_file.write_text(test_file.read_text() + '\n// noise\n')
        doc_file = repo / 'userland/metal/README.md'
        doc_file.write_text((doc_file.read_text() if doc_file.is_file() else '') + '\n# note\n')
        util_test = repo / 'userland/menubar/tests/extra_test.py'
        util_test.parent.mkdir(parents=True, exist_ok=True)
        util_test.write_text('# ignored\n')
        util_doc = repo / 'userland/menubar/NOTE.md'
        util_doc.write_text('# ignored\n')
        self.assertEqual(build_mod['graphics_versions'](), base_gfx)
        self.assertEqual(util_mod['version'](), base_util)

    def test_preflight_allows_under_eight_cpus_and_checks_build_jobs(self):
        preflight = runpy.run_path(str(REPO / 'tools/build-support/preflight.py'))
        pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())
        out = self.root / 'out'
        inp = self.root / 'inputs'
        out.mkdir()
        inp.mkdir()
        with patch('os.cpu_count', return_value=4), patch.dict(os.environ, {}, clear=False):
            os.environ.pop('PIANO_BUILD_JOBS', None)
            probs = preflight['check'](out, inp, pin, '0' * 16)
            self.assertFalse(any('CPUs' in p or 'PIANO_BUILD_JOBS' in p for p in probs), probs)
        with patch('os.cpu_count', return_value=4), patch.dict(os.environ, {'PIANO_BUILD_JOBS': ''}):
            probs = preflight['check'](out, inp, pin, '0' * 16)
            self.assertFalse(any('PIANO_BUILD_JOBS' in p for p in probs), probs)
        with patch('os.cpu_count', return_value=4), patch.dict(os.environ, {'PIANO_BUILD_JOBS': '8'}):
            probs = preflight['check'](out, inp, pin, '0' * 16)
            self.assertTrue(any('PIANO_BUILD_JOBS=8' in p for p in probs), probs)

    def test_board_desktop_section_invalidates_both_data_and_disk_cache_keys(self):
        repo = cloned_repo(self.root, ['image', 'tools', 'pins', 'boards'])
        desktop = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        volumes = runpy.run_path(str(repo / 'tools/build-support/volumes.py'))
        tools = tomllib.loads((repo / 'pins/image-tools.lock.toml').read_text())
        profile = self.root / 'profile.toml'
        profile.write_text('')
        with patch.object(root_inputs, 'REPO', repo):
            id0 = root_inputs.identity(False)
            data0 = desktop['_recipe_volume_digests'](profile)['Data']
            disk0 = volumes['disk_cache_key'](id0, 'd' * 64, 102400, tools)
            board = repo / 'boards/piano/board.toml'
            board.write_text(board.read_text().replace(
                '[desktop]\n', '[desktop]\nextra_option = true\n', 1))
            data1 = desktop['_recipe_volume_digests'](profile)['Data']
            disk1 = volumes['disk_cache_key'](id0, 'd' * 64, 102400, tools)
        self.assertNotEqual(data0, data1)
        self.assertNotEqual(disk0, disk1)

    def test_extra_version_hashes_extensionless_manifest_and_makefile(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'boards', 'pins'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        for name, rel in (
            ('camera', 'drivers/soc/camera/piano/data/camera/MANIFEST'),
            ('camera', 'drivers/soc/camera/Makefile'),
            ('dp', 'drivers/soc/dp/MANIFEST'),
        ):
            with self.subTest(driver=name, rel=rel):
                before = build_mod['extra_version'](name)
                path = repo / rel
                orig = path.read_bytes()
                try:
                    path.write_bytes(orig + b'\n')
                    after = build_mod['extra_version'](name)
                finally:
                    path.write_bytes(orig)
                self.assertNotEqual(before, after, f'{rel} did not invalidate extra_version({name!r})')

    def test_disk_cache_key_hashes_whole_build_volumes_without_changing_root_identity(self):
        repo = cloned_repo(self.root, ['image', 'tools', 'pins', 'boards'])
        vol_mod = runpy.run_path(str(repo / 'tools/build-support/volumes.py'))
        tools = tomllib.loads((repo / 'pins/image-tools.lock.toml').read_text())
        with patch.object(root_inputs, 'REPO', repo):
            id0 = root_inputs.identity(False)
            key0 = vol_mod['disk_cache_key'](id0, 'd' * 64, 102400, tools)
            bv = repo / 'image/build_volumes.py'
            bv.write_text(bv.read_text().replace('return max(64, (content * 4 // 3 >> 20) + 32)',
                                                 'return max(64, (content * 4 // 3 >> 20) + 33)'))
            id1 = root_inputs.identity(False)
            key1 = vol_mod['disk_cache_key'](id1, 'd' * 64, 102400, tools)
        # root_identity stays untouched (upgrade compatibility), while the disk's cache key changes.
        self.assertEqual(id0, id1)
        self.assertNotEqual(key0, key1)
        self.assertNotEqual(key0, vol_mod['disk_cache_key'](id0, 'd' * 64, 204800, tools))

    def test_data_overlay_software_update_policy(self):
        with patch.object(sys, 'path', [str(REPO / 'image'), *sys.path]):
            import build_volumes
        managed = 'Library/Managed Preferences/'
        pages = managed + 'com.apple.SetupAssistant.managed.plist'
        archive = self.root / 'overlay.tar'
        build_volumes.overlay(archive, 'Data', {}, {}, {pages: b'keep'})
        keys = {'AutomaticDownload', 'AutomaticallyInstallMacOSUpdates', 'ConfigDataInstall',
                'CriticalUpdateInstall', 'SplatEnabled'}
        with tarfile.open(archive) as tar:
            self.assertNotIn(pages, tar.getnames())
            for directory, expected in [('Library/Preferences/', keys), (managed, keys | {'AutomaticCheckEnabled'})]:
                entry = tar.getmember(directory + 'com.apple.SoftwareUpdate.plist')
                self.assertEqual((entry.mode, entry.uid, entry.gid), (0o644, 0, 0))
                raw = tar.extractfile(entry).read()
                values = plistlib.loads(raw)
                if directory == managed:
                    # plistlib supplies the XML1 declaration and Apple DTD. Only our blank line differs.
                    canonical = plistlib.dumps(values, sort_keys=False)
                    self.assertNotEqual(raw, canonical)
                    self.assertNotIn(b'<!--', raw)
                    self.assertEqual(raw, canonical.replace(b'<dict>\n', b'<dict>\n\n'))
                self.assertEqual(set(values), expected)
                self.assertTrue(all(value is False for value in values.values()))

    def test_disabled_jobs_invalidates_data_and_disk_but_not_root_identity(self):
        repo = cloned_repo(self.root, ['image', 'tools'])
        desktop = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        volumes = runpy.run_path(str(repo / 'tools/build-support/volumes.py'))
        tools = tomllib.loads((repo / 'pins/image-tools.lock.toml').read_text())
        profile = self.root / 'profile.toml'
        profile.write_text('')

        def snapshot():
            seed = runpy.run_path(str(repo / 'image/seed_settings.py'))
            data = desktop['_recipe_volume_digests'](profile)['Data']
            identity = root_inputs.identity(False)
            disk = volumes['disk_cache_key'](identity, data, 102400, tools)
            return seed['launchd_overrides'](None), data, disk, identity

        with patch.object(root_inputs, 'REPO', repo):
            plist0, data0, disk0, identity0 = snapshot()
            jobs = repo / 'image/disabled-jobs'
            jobs.write_text(jobs.read_text() + '\norg.example.integration.fixture\n')
            plist1, data1, disk1, identity1 = snapshot()
        self.assertNotEqual(plist0, plist1)
        self.assertNotEqual(data0, data1)
        self.assertNotEqual(disk0, disk1)
        self.assertEqual(identity0, identity1)

    def test_recipe_file_owner_and_mode_invalidate_the_volume(self):
        desktop = runpy.run_path(str(REPO / 'tools/build-support/desktop.py'))
        source = self.root / 'file'
        source.write_text('x')
        source.chmod(0o644)
        profile = self.root / 'profile.toml'

        def data(extra=''):
            profile.write_text(f'[[file]]\nsource = {json.dumps(str(source))}\npath = "f"\nvolume = "Data"\n{extra}')
            return desktop['_recipe_volume_digests'](profile)['Data']

        base = data()
        self.assertNotEqual(data('uid = 501\n'), base)
        self.assertNotEqual(data('gid = 20\n'), base)
        source.chmod(0o755)
        self.assertNotEqual(data(), base)

    def test_volume_group_uuid_is_the_same_on_board_disk_and_kernel(self):
        # The System and Data volume group's UUID is written three times: the board's /chosen/boot-uuid (kern.bootuuid for
        # launchd's libignition), image/build_volumes.py UUID['Data'] (the Data volume, whose UUID the group takes) and the
        # kernel's XNU_OWNER_DATA_VOLUME_UUID (imported patch droidvm/0008, the Data volume the kernel mounts). The two
        # outside the board carry no cross-reference: build_volumes.py's bytes key the Data seed, so an edit there rebuilds
        # the system disk, and the imported patch is not edited.
        board = tomllib.loads((REPO / 'boards/piano/board.toml').read_text())['adt']['chosen']['string']['boot-uuid']
        uuid = next(node.value for node in ast.parse((REPO / 'image/build_volumes.py').read_text()).body
                    if isinstance(node, ast.Assign) and getattr(node.targets[0], 'id', None) == 'UUID')
        disk = next(v.value for k, v in zip(uuid.keys, uuid.values) if getattr(k, 'value', None) == 'Data')
        version = tomllib.loads((REPO / 'pins/kernel.lock.toml').read_text())['xnu']['version']
        kernel = [line.split('"')[1] for patch_file in sorted((REPO / 'kernel/patches' / version).rglob('*.patch'))
                  for line in patch_file.read_text(errors='replace').splitlines()
                  if line.startswith('+#define XNU_OWNER_DATA_VOLUME_UUID ')]
        self.assertEqual({board, disk, *kernel}, {board}, (board, disk, kernel))

    def test_kernel_toolchain_change_disallows_incremental_build(self):
        repo = cloned_repo(self.root, ['tools', 'pins', 'kernel'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        out = self.root / 'out'
        builder = out / 'builder'
        (builder / 'toolchains/linux').mkdir(parents=True)
        (builder / 'out/k27/xnu/.git').mkdir(parents=True)
        mach = builder / 'out/x12377/build/xnu/native-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf'
        mach.parent.mkdir(parents=True)
        mach.write_bytes(b'mach')
        # Without toolchain stamp -> not eligible for incremental build.
        self.assertFalse(build_mod['has_local_kernel_tree'](out))
        tc_stamp = builder / 'out/k27/kernel.toolchain.sha256'
        tc_stamp.write_text(build_mod['kernel_toolchain_version']())
        self.assertTrue(build_mod['has_local_kernel_tree'](out))
        # Bumping [kdk] changes kernel_toolchain_version() -> forces fresh build instead of incremental.
        build_mod['PIN']['kdk']['sha256'] = '0' * 64
        self.assertFalse(build_mod['has_local_kernel_tree'](out))

    def test_ensure_mac_sdk_verifies_pin_and_links_without_copying(self):
        build_mod = runpy.run_path(str(REPO / 'tools/build'))
        inputs = self.root / 'inputs'
        out = self.root / 'out'
        inputs.mkdir()
        out.mkdir()

        sdk_in = inputs / 'MacOSX26.1.sdk'
        sdk_in.mkdir()
        (sdk_in / 'SDKSettings.json').write_bytes(b'v1')
        (sdk_in / 'marker.txt').write_text('v1')
        build_mod['PIN']['mac_sdk'] = {
            'directory': 'MacOSX26.1.sdk',
            'settings_sha256': hashlib.sha256(b'v1').hexdigest(),
        }
        staged_sdk = build_mod['ensure_mac_sdk'](out, inputs)
        self.assertEqual(staged_sdk, sdk_in.resolve())
        self.assertTrue((out / 'driver-inputs/MacOSX26.1.sdk').is_symlink())
        self.assertEqual((staged_sdk / 'marker.txt').read_text(), 'v1')
        # Wrong settings_sha256 is rejected immediately.
        (sdk_in / 'SDKSettings.json').write_bytes(b'v2')
        with self.assertRaises(SystemExit):
            build_mod['ensure_mac_sdk'](out, inputs)
        build_mod['PIN']['mac_sdk']['settings_sha256'] = hashlib.sha256(b'v2').hexdigest()
        staged_sdk2 = build_mod['ensure_mac_sdk'](out, inputs)
        self.assertEqual(staged_sdk2, sdk_in.resolve())

    def test_checkout_failed_fetch_leaves_nothing_at_destination(self):
        build_mod = runpy.run_path(str(REPO / 'tools/build'))
        upstream = self.root / 'upstream'
        subprocess.run(['git', 'init', '-q', upstream], check=True)
        (upstream / 'a.txt').write_text('pinned')
        subprocess.run(['git', '-C', upstream, 'add', 'a.txt'], check=True)
        subprocess.run(['git', '-C', upstream, '-c', 'user.name=t', '-c', 'user.email=t@t',
                        'commit', '-q', '-m', 'pin'], check=True)
        commit = subprocess.check_output(['git', '-C', upstream, 'rev-parse', 'HEAD'], text=True).strip()
        inputs = self.root / 'inputs'
        destination = self.root / 'sources/drivers/Lib'
        # The remote is unreachable: the fetch fails and must not leave an empty repository behind.
        unreachable = {'url': str(self.root / 'missing'), 'commit': commit, 'path': 'drivers/Lib'}
        with self.assertRaises(subprocess.CalledProcessError):
            build_mod['checkout']('Lib', unreachable, inputs, destination)
        self.assertFalse(destination.exists())
        # The next run, with the remote back, checks out the pin.
        build_mod['checkout']('Lib', dict(unreachable, url=f'file://{upstream}'), inputs, destination)
        self.assertEqual((destination / 'a.txt').read_text(), 'pinned')
        self.assertFalse(destination.with_name('Lib.partial').exists())
        build_mod['checkout']('Lib', dict(unreachable, url=f'file://{upstream}'), inputs, destination)

    def test_boot_arg_replaces_a_default_or_appends(self):
        build_mod = runpy.run_path(str(REPO / 'tools/build'))
        merge, valid = build_mod['merge_boot_args'], build_mod['BOOT_ARG'].fullmatch
        with patch('sys.stdout', io.StringIO()):
            self.assertEqual(merge('-v piano-reset-after=900 a=1', ['piano-reset-after=600', 'piano-panic-test=1', '-v']),
                             '-v piano-reset-after=600 a=1 piano-panic-test=1')
        self.assertTrue(valid('piano-reset-cause-sdam=0x6e') and valid('-v') and valid('a=b,c/d:e'))
        self.assertFalse(valid('a b') or valid('a="b"') or valid("a='b'") or valid('') or valid('a='))

    def test_drivers_py_drops_removed_legacy_cli_and_groups(self):
        source = (REPO / 'tools/build-support/drivers.py').read_text()
        for removed in ('--gpu-only', '--storage-only', '--sdk-headers-only', '--persistent-data',
                        'def main(', "'sdk-headers'", "'display-abi'"):
            self.assertNotIn(removed, source, f'drivers.py still contains removed code {removed!r}')

    def test_usb_key_tracks_the_device_and_host_trees_and_ignores_tests(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        u0 = build_mod['usb_version']()
        for rel in (
            'drivers/soc/usb/Sm8750Dwc3/Sm8750Dwc3.cpp',
            'drivers/common/irq/Sm8750Irq.h',
            'drivers/soc/usb/host/Sm8750UsbHost/Sm8750UsbHost.cpp',
            'drivers/soc/usb/host/tooling/k27/xhci-abi.py',
            'drivers/soc/power/UsbcWake.h',
            'drivers/soc/bluetooth/BtRpmh.h',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(build_mod['usb_version'](), u0, f'{rel} did not invalidate usb_version()')
            p.write_text(orig)
        test_file = repo / 'drivers/soc/usb/Sm8750Dwc3/tests/usb_gadget_host.cpp'
        test_file.write_text(test_file.read_text() + '\n')
        self.assertEqual(build_mod['usb_version'](), u0)

    def test_usb_header_without_external(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'boards'])
        board = repo / 'boards/piano/board.toml'
        header = repo / 'PianoUsbHostBoard.h'
        build = runpy.run_path(str(repo / 'tools/build'))
        text = re.sub(r'(?ms)^\[display\.external\].*?(?=^\[)', '', board.read_text())
        board.write_text(text)
        before = build['usb_version']()
        board.write_text(text + '\n[display.external]\n')
        self.assertNotEqual(before, build['usb_version']())
        board.write_text(re.sub(r'(?m)^sbu_i2c_pins.*$', '', text))
        subprocess.run([sys.executable, repo / 'drivers/soc/usb/host/board-header.py', board, header], check=True)
        self.assertIn('externalDisplay = false', header.read_text())

    def test_power_and_thermal_keys_track_includes_and_ignore_tests_directories(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build = runpy.run_path(str(repo / 'tools/build'))
        groups = build['driver_versions']()
        collection = build['collection_link_version'](True, '0' * 64, groups)
        for rel, expected in (
            ('power/McaWorker.inc', {'power'}),
            ('thermal/SchedulerCallbacks.inc', {'thermal'}),
            ('thermal/ThermalServiceStart.inc', {'thermal'}),
            ('power/tests/mca_control.cpp', set()),
            ('thermal/tests/envelope_governor.cpp', set()),
            ('thermal/tests/registered_callbacks.inc', set()),
        ):
            with self.subTest(path=rel):
                path = repo / 'drivers/soc' / rel
                original = path.read_bytes()
                try:
                    path.write_bytes(original + b'\n')
                    updated = build['driver_versions']()
                    linked = build['collection_link_version'](True, '0' * 64, updated)
                    self.assertEqual({name for name in groups if groups[name] != updated[name]}, expected)
                    self.assertEqual(linked != collection, bool(expected))
                finally:
                    path.write_bytes(original)

    def test_touch_key_tracks_compile_script(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        t0 = build_mod['touch_version']()
        p = repo / 'drivers/board/piano/touch/compile.py'
        p.write_text(p.read_text() + '\n# touch test\n')
        self.assertNotEqual(build_mod['touch_version'](), t0)

    def test_sensors_key_tracks_sources(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        s0 = build_mod['sensors_version']()
        p = repo / 'drivers/soc/sensors/Sm8750Sensors/Sm8750Sensors.cpp'
        p.write_text(p.read_text() + '\n')
        self.assertNotEqual(build_mod['sensors_version'](), s0)

    def test_smmu_header_invalidates_driver_keys(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        u0 = build_mod['usb_version']()
        sc0 = build_mod['storage_common_version']()
        ufs0 = build_mod['ufs_version']()
        p = repo / 'drivers/common/smmu/DramStage1.h'
        p.write_text(p.read_text() + '\n// smmu test\n')
        self.assertNotEqual(build_mod['usb_version'](), u0)
        self.assertNotEqual(build_mod['storage_common_version'](), sc0)
        self.assertNotEqual(build_mod['ufs_version'](), ufs0)

    def test_bluetooth_key_tracks_sources_and_ignores_tests(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'pins'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        b0 = build_mod['bluetooth_version']()
        for rel in (
            'drivers/soc/bluetooth/PianoBtHciShim.h',
            'drivers/soc/bluetooth/Sm8750Bluetooth.cpp',
            'drivers/soc/power/Sm8750Power/SpmiObserver.h',
            'pins/kernel.lock.toml',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(build_mod['bluetooth_version'](), b0, f'{rel} did not invalidate bluetooth_version()')
            p.write_text(orig)
        test_file = repo / 'drivers/soc/bluetooth/tests/hci_shim.cpp'
        orig_test = test_file.read_text()
        test_file.write_text(orig_test + '\n')
        self.assertEqual(build_mod['bluetooth_version'](), b0)
        test_file.write_text(orig_test)
        self.assertEqual(build_mod['bluetooth_version'](), b0)

    def test_ir_key_tracks_only_the_linked_survey(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build = runpy.run_path(str(repo / 'tools/build'))
        version = build['ir_version']
        base = version()
        ir = repo / 'drivers/board/piano/ir'
        for name in ('PianoIR.cpp', 'PianoIR.json', 'upstream/PianoIR/IrBus.h',
                     'upstream/PianoIR/PianoIR.cpp', 'tests/survey.cpp'):
            path = ir / name
            old = path.read_bytes()
            path.write_bytes(old + b'\n')
            self.assertEqual(version() == base, name in ('upstream/PianoIR/PianoIR.cpp', 'tests/survey.cpp'), name)
            path.write_bytes(old)
            self.assertEqual(version(), base)

    def test_video_key_tracks_sources_and_ignores_tests(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        v0 = build_mod['video_version']()
        for rel in (
            'drivers/soc/video/Sm8750Video.cpp',
            'drivers/soc/video/VideoSession.h',
            'drivers/soc/video/vt/Sm8750VideoVTHost.cpp',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(build_mod['video_version'](), v0, f'{rel} did not invalidate video_version()')
            p.write_text(orig)
        test_file = repo / 'drivers/soc/video/tests/bringup_host.cpp'
        orig_test = test_file.read_text()
        test_file.write_text(orig_test + '\n')
        self.assertEqual(build_mod['video_version'](), v0)
        test_file.write_text(orig_test)

    def test_desktop_builders_sign_complete_apps(self):
        signed = []

        def run(args, check):
            if args[0] == 'ld':
                Path(args[args.index('-o') + 1]).touch()
            elif args[:2] == ['rcodesign', 'sign']:
                signed.append(Path(args[-1]))

        with patch.dict(os.environ, SDK='sdk', CC='clang', LD='ld', SIGNER='rcodesign'), \
                patch.object(subprocess, 'run', run), patch.object(sys, 'path', sys.path.copy()):
            for source in ('diag', 'menubar'):
                runpy.run_path(str(REPO / 'userland' / source / 'build.py'))['build'](self.root)
        self.assertCountEqual([p.relative_to(self.root / 'install').as_posix() for p in signed],
                              ['Applications/HardwareDiag.app', 'Applications/PianoStatus.app', 'usr/local/bin/hardware-diag'])

    def test_piano_torch_installs_as_an_executable(self):
        entries = runpy.run_path(str(REPO / 'tools/build-support/utilities.py'))['install_entries']
        command = self.root / 'usr/local/bin/piano-torch'
        command.parent.mkdir(parents=True)
        command.touch(mode=0o644)
        self.assertEqual(dict(entries(self.root))[command], 0o755)
        relocate = runpy.run_path(str(REPO / 'tools/build-support/desktop.py'))['relocate']
        helper = dict(source=str(command), path=str(command.relative_to(self.root)), volume='Project')
        relocate([helper], self.root)
        app = (REPO / 'userland/diag/DiagApp.m').read_text()
        self.assertIn(f'fileURLWithPath:@"/{helper["path"]}"', app)

    def test_userland_keys_track_their_inputs(self):
        repo = cloned_repo(self.root, ['boards', 'tools', 'userland', 'drivers', 'VERSION'])
        self.assertFalse((repo / 'tools/build-support/bluetooth.py').exists())
        for script in [repo / 'tools/build', *sorted((repo / 'tools/build-support').glob('*.py'))]:
            self.assertNotIn('bluetooth-user', script.read_text(), f'{script.name} still references bluetooth-user')
        util = runpy.run_path(str(repo / 'tools/build-support/utilities.py'))
        wifi = runpy.run_path(str(repo / 'tools/build-support/wifi.py'))
        rot = runpy.run_path(str(repo / 'tools/build-support/rotate.py'))

        u0 = util['version']()
        w0 = wifi['artifacts_version']()
        r0 = rot['version']()
        self.assertEqual(len(u0), 64)
        self.assertEqual(len(w0), 64)
        self.assertEqual(len(r0), 64)
        self.assertIn('usr/local/libexec/piano-osk', util['REQUIRED'])
        self.assertIn('Library/LaunchAgents/org.piano.osk.plist', util['REQUIRED'])
        self.assertIn('usr/local/libexec/piano-thermald', util['BINARIES'])
        self.assertIn('usr/local/libexec/piano-thermald', util['REQUIRED'])
        self.assertIn('Library/LaunchDaemons/org.piano.thermald.plist', util['REQUIRED'])
        self.assertIn('Applications/PianoStatus.app/Contents/MacOS/PianoStatus', util['BINARIES'])
        self.assertIn('Applications/PianoStatus.app/Contents/MacOS/PianoStatus', util['REQUIRED'])
        for binary in ('Applications/HardwareDiag.app/Contents/MacOS/HardwareDiag', 'usr/local/bin/hardware-diag'):
            self.assertIn(binary, util['BINARIES'])
            self.assertIn(binary, util['REQUIRED'])
        agent = plistlib.loads((repo / 'userland/menubar/org.piano.status.plist').read_bytes())
        self.assertEqual(agent['ProgramArguments'], ['/Applications/PianoStatus.app/Contents/MacOS/PianoStatus'])
        self.assertIn('usr/local/libexec/PianoCameraExtension.systemextension/Contents/MacOS/PianoCameraExtension', util['BINARIES'])
        self.assertIn('System/Library/Video/Plug-Ins/Sm8750VideoService.bundle/Contents/MacOS/Sm8750VideoService', util['BINARIES'])
        self.assertIn('System/Library/Video/Plug-Ins/Sm8750VideoService.bundle/Contents/Info.plist', util['REQUIRED'])
        self.assertIn('Library/LaunchDaemons/org.piano.camera.extension.plist', util['REQUIRED'])
        self.assertNotIn('usr/local/bin/piano-pen', util['REQUIRED'])
        self.assertIn('usr/local/bin/piano-torch', util['BINARIES'])
        self.assertIn('usr/local/bin/piano-torch', util['REQUIRED'])
        self.assertNotIn('usr/local/bin/sm8750-torch', util['BINARIES'])
        self.assertIn('Library/LaunchAgents/org.piano.status.plist', util['REQUIRED'])
        self.assertIn('usr/local/bin/piano-bt-probe', util['DEV_BINARIES'])
        self.assertIn('usr/local/bin/piano-bt-probe', util['REQUIRED'])
        self.assertNotIn('usr/local/bin/piano-bt-probe', util['BINARIES'])
        self.assertIn('usr/local/bin/piano-abi-probe', util['DEV_BINARIES'])
        self.assertIn('usr/local/bin/piano-abi-probe', util['REQUIRED'])
        self.assertNotIn('usr/local/bin/piano-abi-probe', util['BINARIES'])

        # Utilities track userland sources (including usb-shell patch, osk, bt-probe and abi-probe), diagnostics, and VERSION.
        for rel in (
            'userland/gop-shot/gop-shot.c',
            'userland/torch/main.c',
            'userland/torch/args.h',
            'userland/usb-shell/sm8750-usb-shell.c',
            'userland/osk/piano-osk.m',
            'userland/thermald/piano-thermald.m',
            'userland/thermald/build.py',
            'userland/menubar/main.m',
            'userland/menubar/build.py',
            'userland/bt-probe/piano-bt-probe.m',
            'userland/bt-probe/build.py',
            'userland/abi-probe/piano-abi-probe.c',
            'userland/video-service/build.py',
            'drivers/soc/video/vt/Sm8750VideoCaps.h',
            'drivers/soc/video/vt/Sm8750VideoVTContract.h',
            'userland/diag/DiagApp.m',
            'userland/diag/DiagCore.m',
            'userland/diag/Recording.h',
            'userland/diag/StorageBenchmark.h',
            'userland/menubar/org.piano.status.plist',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(util['version'](), u0, f'{rel} did not invalidate utilities.version()')
            p.write_text(orig)
        self.assertEqual(util['version'](), u0)

        # Wi-Fi userland tracks wifi-services and [wifi.firmware], ignores unrelated [thermal].
        board_path = repo / 'boards/piano/board.toml'
        orig_board = board_path.read_text()
        board_path.write_text(orig_board.replace('settle_us = 200', 'settle_us = 250'))
        self.assertEqual(wifi['artifacts_version'](), w0)
        board_path.write_text(orig_board)
        (repo / 'userland/wifi-services/firmware.c').write_text(
            (repo / 'userland/wifi-services/firmware.c').read_text() + '\n/* test */\n')
        self.assertNotEqual(wifi['artifacts_version'](), w0)

        # Rotate tracks its in-tree sources.
        source = repo / 'drivers/soc/sensors/Sm8750Rotate/daemon/sm8750-rotated.m'
        source.write_text(source.read_text() + '\n')
        self.assertNotEqual(rot['version'](), r0)

    def test_project_bundle_version(self):
        convert = runpy.run_path(str(REPO / 'tools/project_identity.py'))['bundle_version']
        for release, expected in (('1.4.0', '1.4.0'), ('0.0.0', '0.0.0'),
                                  ('2.0.0-rc1', '2.0.0fc1'), ('2.0.0-beta22', '2.0.0b22'),
                                  ('2.0.0-alpha1', '2.0.0a1'), ('2.0.0-dev3', '2.0.0d3'),
                                  ('9999.9999.9999-rc255', '9999.9999.9999fc255')):
            with self.subTest(release=release):
                self.assertEqual(convert(release), expected)
        for bad in ('2.0.0-rc0', '2.0.0-rc256', '2.0.0-dev1000', '10000.0.0', '0.10000.0', '0.0.10000',
                    '2.0.0-rc', '2.0.0-rc.1', '2.0.0-preview1', '2.0.0fc1', '2.0.0+build', 'v2.0.0',
                    '02.0.0', '2.0.0-alpha01', '2.0', '2.0.0\n', '2.0.０', '', 1):
            with self.subTest(bad=bad):
                self.assertRaises(ValueError, convert, bad)

    def test_candidate_bundle_and_kext_dependencies_keep_the_public_identity(self):
        identity = runpy.run_path(str(REPO / 'tools/project_identity.py'))
        descriptor = {'copyright': ''}
        driver = dict(CFBundleIdentifier='driver', OSBundleCompatibleVersion='1.0.0',
                      OSBundleLibraries={'helper': '1.0.0', 'apple': '9.0'})
        helper = dict(CFBundleIdentifier='helper')
        external = dict(CFBundleIdentifier='apple', CFBundleVersion='9.0', OSBundleLibraries={'driver': '1.0.0'})
        with patch.dict(identity['version'].__globals__, version=lambda: '2.0.0-rc1', revision=lambda: 'abc'):
            self.assertEqual(identity['bundle_version'](), '2.0.0fc1')
            app = identity['bundle']({}, descriptor)
            identity['kext_entries']([driver, helper, external], dict(driver=descriptor, helper=descriptor))
            self.assertEqual(identity['firmware']()['system-firmware-version'], identity['NAME'] + ' 2.0.0-rc1 (abc)')
            staged = identity['stage'](self.root / 'candidate') / 'VERSION'
            self.assertEqual(staged.read_text().splitlines()[0], '2.0.0-rc1')
        for info in (app, driver, helper):
            self.assertEqual(info['CFBundleVersion'], '2.0.0fc1')
            self.assertEqual(info['CFBundleShortVersionString'], '2.0.0-rc1')
        self.assertEqual(driver['OSBundleCompatibleVersion'], '2.0.0fc1')
        self.assertNotIn('OSBundleCompatibleVersion', helper)
        self.assertEqual(driver['OSBundleLibraries'], {'helper': '2.0.0fc1', 'apple': '9.0'})
        self.assertEqual(external, dict(CFBundleIdentifier='apple', CFBundleVersion='9.0',
                                        OSBundleLibraries={'driver': '2.0.0fc1'}))

    def test_project_identity_version_is_date_stable(self):
        identity = runpy.run_path(str(REPO / 'tools/project_identity.py'))
        d1 = self.root / 'id1'
        d2 = self.root / 'id2'
        v1 = (identity['stage'](d1) / 'VERSION').read_text()
        v2 = (identity['stage'](d2) / 'VERSION').read_text()
        self.assertEqual(v1, v2)
        self.assertRegex(v1, r'built=\d{4}-\d{2}-\d{2}\n$')

    def test_project_identity_drops_files_of_an_earlier_stage(self):
        identity = runpy.run_path(str(REPO / 'tools/project_identity.py'))
        root = self.root / 'identity'
        stale = identity['stage'](root) / 'components/drivers/removed/LICENSE'
        stale.parent.mkdir(parents=True)
        stale.write_text('a licence of a tree since removed\n')
        identity['stage'](root)
        self.assertFalse(stale.exists())

    def test_storage_key_tracks_platform_keystore(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'pins'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        sc0 = build_mod['storage_common_version']()
        ufs0 = build_mod['ufs_version']()
        for rel in (
            'drivers/common/platform/KeyStoreStandIn.cpp',
            'drivers/common/platform/ARMPlatformStandIn.json',
            'drivers/common/crypto/SoftwareAES.json',
            'drivers/common/crypto/NativeAES.cpp',
        ):
            p = repo / rel
            orig = p.read_text()
            p.write_text(orig + '\n')
            self.assertNotEqual(build_mod['storage_common_version'](), sc0, f'{rel} did not invalidate storage_common_version()')
            self.assertEqual(build_mod['ufs_version'](), ufs0, f'{rel} unexpectedly invalidated ufs_version()')
            p.write_text(orig)
        self.assertEqual(build_mod['storage_common_version'](), sc0)
        ufs_src = repo / 'drivers/soc/ufs/NativeUfs.cpp'
        orig_ufs = ufs_src.read_text()
        ufs_src.write_text(orig_ufs + '\n')
        self.assertNotEqual(build_mod['ufs_version'](), ufs0)
        self.assertEqual(build_mod['storage_common_version'](), sc0)
        ufs_src.write_text(orig_ufs)
        self.assertEqual(build_mod['ufs_version'](), ufs0)

    def test_piano_gpu_firmware_inputs(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        stock = runpy.run_path(str(repo / 'tools/stock-inputs.py'))
        desktop = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        gpu = repo / 'drivers/soc/gpu'
        spec = json.loads((gpu / 'Sm8750Gpu/board/sm8750-gpu-firmware.json').read_text())['firmware']['files']
        self.assertEqual(len(spec), 4)
        self.assertEqual(stock['firmware_hashes'](), {name: data['sha256'] for name, data in spec.items()})
        header = gpu / 'piano/StockFirmware.h'
        source = header.read_text()
        for mutation in (source.replace('0x1a,', '0x1a,,', 1), source.replace('0x1a,', '', 1),
                         source.replace('gen80000_gmu.bin', 'gen80000_zap.mbn')):
            header.write_text(mutation)
            with self.assertRaises(ValueError):
                stock['firmware_hashes']()
        blobs = {name: name.encode() for name in spec}
        header.write_text('\n'.join('{"%s", %d, {%s,}}' % (name, len(data),
                                     ','.join(map(str, hashlib.sha256(data).digest())))
                                    for name, data in blobs.items()))
        inputs = self.root / 'inputs'
        directory = inputs / 'piano-firmware/Adreno830'
        directory.mkdir(parents=True)
        for name, data in blobs.items():
            (directory / name).write_bytes(data)
        subprocess.run([sys.executable, repo / 'tools/stock-inputs.py', '--inputs', inputs],
                       check=True, capture_output=True)
        cache = runpy.run_path(str(repo / 'tools/build-support/firmware_cache.py'))
        fixtures = [dict(path='Adreno830/' + name, size=len(data), sha256=hashlib.sha256(data).hexdigest())
                    for name, data in blobs.items()]
        self.enterContext(patch.dict(cache['owner_entry'].__globals__, pins=lambda: fixtures))
        self.enterContext(patch.dict(cache, pins=lambda: fixtures))
        self.enterContext(patch.object(runpy, 'run_path', return_value=cache))
        self.assertEqual({src.name for src, _ in desktop['firmware_entries'](inputs / 'piano-firmware')}, set(blobs))
        name = next(iter(blobs))
        for data in (blobs[name][:-1], bytes(len(blobs[name]))):
            (directory / name).write_bytes(data)
            with self.assertRaises(ValueError):
                list(desktop['firmware_entries'](inputs / 'piano-firmware'))
            with self.assertRaises(ValueError):
                stock['collect'](inputs, None)

    def test_piano_audio_requires_the_wired_devices(self):
        profile = (REPO / 'boards/piano/board.toml').read_text()
        cfg = self.root / 'board.toml'
        for key, name in (('amp_backend', 'fs19xx'), ('backend', 'va_dmic')):
            field = f'{key} = "{name}"'
            self.assertIn(field, profile)
            for value in ('', f'{key} = "other"'):
                cfg.write_text(profile.replace(field, value))
                result = subprocess.run([sys.executable, REPO / 'drivers/soc/audio/board-header.py',
                                         cfg, self.root / 'audio.h'], capture_output=True)
                self.assertNotEqual(result.returncode, 0, (field, value))

    def test_piano_driver_groups_follow_the_required_module_list(self):
        repo = cloned_repo(self.root, ['tools', 'boards'])
        build = runpy.run_path(str(repo / 'tools/build'))
        desktop = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        manifest = repo / 'boards/piano/kc-modules.txt'
        groups = build['driver_versions']()
        self.assertIn('keyboard', groups)
        original = manifest.read_text()
        for name, module in [('virt', 'Sm8750Gunyah'), ('torch', 'Sm8750Torch'), ('camera', 'Sm8750Camera'),
                             ('dp', 'Sm8750Dp'), ('video', 'Sm8750Video'), ('ir', 'PianoIR')]:
            with self.subTest(module=module):
                self.assertIn(name, groups)
                manifest.write_text(original.replace(f'\n{module}\n', '\n'))
                self.assertEqual(set(groups) - {name}, set(build['driver_versions']()))
                if name == 'video':
                    self.assertIsNone(desktop['video_firmware']())
                manifest.write_text(manifest.read_text() + f'\n{module} # development only\n')
                self.assertEqual(groups, build['driver_versions']())
        manifest.unlink()
        with self.assertRaises(FileNotFoundError):
            build['driver_versions']()
        with self.assertRaises(FileNotFoundError):
            desktop['video_firmware']()
        with self.assertRaises(FileNotFoundError):
            build['collection_link_version'](False, '0' * 64, groups)

    def test_piano_video_requires_a_single_matching_pin_and_verified_bytes(self):
        repo = cloned_repo(self.root, ['tools', 'boards', 'pins', 'firmware'])
        build = runpy.run_path(str(repo / 'tools/build'))
        desktop = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        stage = desktop['video_firmware']
        inputs = self.root / 'inputs'
        member = build['load_board']()['video']['firmware_path']
        local = inputs / 'piano-firmware' / member
        vendor = repo / 'firmware/vendor/piano' / member
        pins = repo / 'pins/vendor-firmware.lock.toml'
        blob = b'video test fixture'
        record = (f'[[file]]\npath = "{member}"\nsize = {len(blob)}\n'
                  f'sha256 = "{hashlib.sha256(blob).hexdigest()}"\n')
        pins.write_text(record)
        with self.assertRaisesRegex(ValueError, 'Missing video firmware'):
            stage(inputs / 'piano-firmware')
        local.parent.mkdir(parents=True)
        for invalid in (blob[:-1], bytes(len(blob))):
            local.write_bytes(invalid)
            with self.assertRaisesRegex(ValueError, 'video firmware', msg=invalid):
                stage(inputs / 'piano-firmware')
        local.write_bytes(blob)
        self.assertEqual(stage(inputs / 'piano-firmware'), (local, 'Library/Firmware/' + member))
        vendor.parent.mkdir(parents=True, exist_ok=True)
        # A repository copy can neither override the owner's verified file nor replace a missing one.
        vendor.write_bytes(bytes(len(blob)))
        self.assertEqual(stage(inputs / 'piano-firmware'), (local, 'Library/Firmware/' + member))
        local.unlink()
        vendor.write_bytes(blob)
        with self.assertRaisesRegex(ValueError, 'Missing video firmware'):
            stage(inputs / 'piano-firmware')
        local.write_bytes(blob)
        manifest = repo / 'boards/piano/kc-modules.txt'
        original = manifest.read_text()
        manifest.write_text(original.replace('\nSm8750Video\n', '\n'))
        self.assertIsNone(stage(inputs / 'piano-firmware'))
        self.assertIsNone(stage())
        manifest.write_text(original)
        self.assertEqual(stage(inputs / 'piano-firmware'), (local, 'Library/Firmware/' + member))
        version = build['video_version']()
        pins.write_text(record.replace(f'size = {len(blob)}', 'size = 1'))
        self.assertNotEqual(build['video_version'](), version)
        for bad in (record.replace(member, 'other'), record * 2):
            pins.write_text(bad)
            with self.assertRaises(ValueError):
                stage(inputs / 'piano-firmware')
            with self.assertRaises(ValueError):
                build['video_version']()

    def test_piano_keyboard_reports_a_firmware_stub_at_compile_time(self):
        stage = runpy.run_path(str(REPO / 'drivers/board/piano/keyboard/compile.py'))['stage_firmware_unit']
        for env in ({'PIANO_KEYBOARD_NO_FIRMWARE': '1'}, {}):
            stream = io.StringIO()
            with patch.dict(os.environ, env, clear=True), patch.dict(stage.__globals__, find_firmware=lambda: None), \
                    patch.object(sys, 'stderr', stream):
                unit = stage(self.root)
            self.assertIn('MCU_Upgrade.bin', stream.getvalue())
            self.assertIn('step 5', stream.getvalue())
            self.assertIn('firmware stub', unit.read_text())
        with patch.dict(os.environ, {'PIANO_KEYBOARD_REQUIRE_FIRMWARE': '1'}, clear=True), \
                patch.dict(stage.__globals__, find_firmware=lambda: None), self.assertRaisesRegex(SystemExit, 'WN8030'):
            stage(self.root)

        source = self.root / 'fixture.bin'
        source.write_bytes(b'keyboard test input')
        stream = io.StringIO()
        with patch.dict(os.environ, {'PIANO_KEYBOARD_FW': str(source)}, clear=True), \
                patch.dict(stage.__globals__, FW_BYTES=source.stat().st_size,
                           FW_SHA256=hashlib.sha256(source.read_bytes()).hexdigest()), patch.object(sys, 'stderr', stream):
            unit = stage(self.root)
        self.assertNotIn('firmware stub', unit.read_text())
        self.assertEqual((self.root / 'MCU_Upgrade.bin').read_bytes(), source.read_bytes())
        self.assertEqual(stream.getvalue(), '')

    def test_piano_keyboard_key_and_staged_input_removal(self):
        repo = cloned_repo(self.root, ['tools', 'boards', 'drivers'])
        build = runpy.run_path(str(repo / 'tools/build'))
        inputs, out = self.root / 'inputs', self.root / 'out'
        src, dst = inputs / 'piano-firmware', out / 'driver-inputs/piano-firmware'
        src.mkdir(parents=True)
        original = build['keyboard_version'](inputs)
        wifi = repo / 'drivers/soc/wifi/Sm8750Wifi/WifiSmmuWindow.h'
        wifi.write_text(wifi.read_text() + '\n')
        self.assertEqual(build['keyboard_version'](inputs), original)
        header = repo / 'drivers/board/piano/keyboard/Wn8030Piano.h'
        header.write_text(header.read_text() + '\n')
        changed = build['keyboard_version'](inputs)
        self.assertNotEqual(changed, original)
        names = ('MCU_Upgrade.bin', 'fs19xx.fsm', 'novatek_nt36532_piano_fw_boe.bin',
                 'novatek_nt36532_piano_fw_csot.bin')
        for name in names:
            (src / name).write_bytes(name.encode())
        self.assertNotEqual(build['keyboard_version'](inputs), changed)
        with self.assertRaises(ValueError):
            build['stage_piano_firmware'](out, inputs)
        cache = runpy.run_path(str(repo / 'tools/build-support/firmware_cache.py'))
        pins = [dict(path=n, size=len(n), sha256=hashlib.sha256(n.encode()).hexdigest()) for n in names]
        with patch.dict(cache['owner_entry'].__globals__, pins=lambda: pins), patch.object(runpy, 'run_path', return_value=cache):
            build['stage_piano_firmware'](out, inputs)
        for name in names:
            self.assertEqual((dst / name).read_bytes(), (src / name).read_bytes())
        (dst / 'unrelated').touch()
        src.rename(inputs / 'previous')
        build['stage_piano_firmware'](out, inputs)
        self.assertEqual(build['keyboard_version'](inputs), changed)
        self.assertEqual(list(dst.iterdir()), [dst / 'unrelated'])

    def test_boot_manager_firmware_and_mailbox_keys_track_inputs(self):
        repo = cloned_repo(self.root, ['boards', 'boot', 'drivers', 'firmware', 'image', 'pins', 'tools'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        util_mod = runpy.run_path(str(repo / 'tools/build-support/utilities.py'))
        col_mod = runpy.run_path(str(repo / 'tools/build-support/collection.py'))
        desk_mod = runpy.run_path(str(repo / 'tools/build-support/desktop.py'))
        vol_mod = runpy.run_path(str(repo / 'tools/build-support/volumes.py'))
        kc_mod = runpy.run_path(str(repo / 'tools/boot-build-kc.py'))

        fw0_ram = build_mod['firmware_version'](False)
        fw0_esp = build_mod['firmware_version'](True)
        sc0 = build_mod['storage_common_version']()
        u0 = util_mod['version']()
        self.assertNotEqual(fw0_ram, fw0_esp)
        self.assertIn('PianoBootMailbox', col_mod['MODULES'])
        self.assertIn('usr/local/bin/boot-switch', util_mod['BINARIES'])
        self.assertIn('usr/local/bin/boot-switch', util_mod['REQUIRED'])
        common_arts = [rel for rel, _ in build_mod['_driver_artifacts'](self.root / 'out', 'storage-common', False)]
        self.assertIn('PianoBootMailbox', common_arts)
        self.assertIn('PianoBootMailbox.json', common_arts)
        for persistent, prefix in ((False, 'native-kexts'), (True, 'persistent-kexts')):
            ufs_arts = [rel for rel, _ in build_mod['_driver_artifacts'](self.root / 'out', 'ufs', persistent)]
            self.assertEqual(ufs_arts, [f'{prefix}/NativeUfs', f'{prefix}/NativeUfs.json'])

        shared_fw_files = [
            'pins/firmware.lock.toml',
            'boot/stage0/handoff.h',
            'boot/darwin/Handoff.h',
            'boot/darwin/DarwinLoader.c',
            'boot/darwin/DarwinLoader.inf',
            'boot/darwin/DarwinBundle.c',
            'boot/darwin/DarwinBundle.h',
            'boot/darwin/PianoMemoryFdt.h',
            'boot/darwin/PianoMemoryFdt.c',
            'firmware/piano/RtPropertiesLib.c',
            'firmware/piano/RtPropertiesLib.inf',
            'tools/fw-prepare-diagnostic.py',
            'tools/boot-stage-darwin.py',
            'tools/fw-compile-diagnostic.sh',
            'tools/piano-memory.py',
            *(p.relative_to(repo).as_posix() for p in sorted((repo / 'firmware/boot-manager').iterdir())
              if p.is_file() and p.suffix in ('.c', '.h', '.inf', '.patch')),
            'firmware/boot-manager/generated/PickerAssets.h',
        ]
        for rel in shared_fw_files:
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertNotEqual(build_mod['firmware_version'](False), fw0_ram, f'{rel} missed in RAM firmware key')
            self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp, f'{rel} missed in ESP firmware key')
            p.write_bytes(orig)

        esp_only_files = [
            'tools/uefi-ufs-stage.py',
            *(p.relative_to(repo).as_posix() for p in sorted((repo / 'firmware/ufs-loader').iterdir())
              if p.is_file() and p.suffix in ('.c', '.cpp', '.h', '.inf')),
        ]
        for rel in esp_only_files:
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertEqual(build_mod['firmware_version'](False), fw0_ram, f'{rel} unexpectedly changed RAM key')
            self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp, f'{rel} missed in ESP firmware key')
            p.write_bytes(orig)

        # Partition label changes in boot/menu/layouts.py invalidate the corresponding firmware and utilities keys.
        layout_file = repo / 'boot/menu/layouts.py'
        orig_layout = layout_file.read_text()
        self.assertIn('LINUX_ROOTFS_NAME = "linux_rootfs"', orig_layout)
        layout_file.write_text(orig_layout.replace('LINUX_ROOTFS_NAME = "linux_rootfs"', 'LINUX_ROOTFS_NAME = "linux_alt"'))
        self.assertEqual(build_mod['firmware_version'](False), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp)
        layout_file.write_text(orig_layout.replace('ESP_NAME = "macos_esp"', 'ESP_NAME = "alt_esp"'))
        self.assertNotEqual(build_mod['firmware_version'](False), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp)
        self.assertNotEqual(util_mod['version'](), u0)
        layout_file.write_text(orig_layout)

        # Scoped board.toml: [boot.stage0] sdam_offset and [adsp]/[video] carve-outs invalidate firmware;
        # unrelated [thermal] invalidates neither.
        board_file = repo / 'boards/piano/board.toml'
        orig_board = board_file.read_text()
        self.assertNotIn('piano-boot', orig_board)
        id_out = self.root / 'board-identity.toml'
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            kc_mod['write_identity_with_tail'](board_file, id_out, None, persistent=True)
        id_cfg = tomllib.loads(id_out.read_text())
        self.assertEqual(id_cfg['adt']['chosen']['piano-boot']['u32'], {'installed-os': 0})
        self.assertEqual(id_cfg['adt']['chosen']['piano-boot']['u64'],
                         {'sdam-ppid': 0x71, 'sdam-offset': 0x50, 'sdam-stage-offset': 0x4b, 'sdam-trial-offset': 0x45})

        board_file.write_text(orig_board.replace('settle_us = 200', 'settle_us = 250'))
        self.assertEqual(build_mod['firmware_version'](True), fw0_esp)
        self.assertEqual(util_mod['version'](), u0)
        board_file.write_text(orig_board.replace('image_size = 0x5780000', 'image_size = 0x5880000'))
        self.assertNotEqual(build_mod['firmware_version'](False), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp)
        board_file.write_text(orig_board.replace('carveout_size = 0x800000', 'carveout_size = 0x900000'))
        self.assertNotEqual(build_mod['firmware_version'](False), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp)
        board_file.write_text(orig_board.replace('sdam_offset = 0x50', 'sdam_offset = 0x68'))
        self.assertNotEqual(build_mod['firmware_version'](False), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp)
        self.assertNotEqual(util_mod['version'](), u0)
        board_file.write_text(orig_board.replace('sdam_stage_offset = 0x4b', 'sdam_stage_offset = 0x71'))
        self.assertNotEqual(build_mod['firmware_version'](False), fw0_ram)
        self.assertNotEqual(build_mod['firmware_version'](True), fw0_esp)
        self.assertNotEqual(util_mod['version'](), u0)
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            kc_mod['write_identity_with_tail'](board_file, id_out, None, persistent=False)
        self.assertEqual(tomllib.loads(id_out.read_text())['adt']['chosen']['piano-boot']['u64']['sdam-stage-offset'], 0x71)
        board_file.write_text(orig_board.replace('sdam_of_suffix = "pmic@0/nvram@7100"', 'sdam_of_suffix = "pmic@0/nvram@7000"'))
        self.assertNotEqual(util_mod['version'](), u0)
        board_file.write_text(orig_board.replace('sdam_offset = 0x50', 'sdam_offset = 0x68'))
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            kc_mod['write_identity_with_tail'](board_file, id_out, None, persistent=False)
        self.assertEqual(tomllib.loads(id_out.read_text())['adt']['chosen']['piano-boot']['u64']['sdam-offset'], 0x68)
        board_file.write_text(orig_board + '\n[adt.chosen.piano-boot.u64]\nsdam-offset = 0x50\n')
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}), \
                self.assertRaisesRegex(ValueError, 'derived from \\[boot.stage0\\]'):
            kc_mod['write_identity_with_tail'](board_file, id_out, None, persistent=False)
        board_file.write_text(orig_board)

        # Boot-mailbox kext and boot-switch utility inputs invalidate storage_common_version() / utilities.version().
        col0 = build_mod['collection_link_version'](False, '0' * 64, build_mod['driver_versions']())
        for rel in (
            'boot/stage0/handoff.h',
            'drivers/common/boot-mailbox/PianoBootMailbox.cpp',
            'drivers/common/boot-mailbox/PianoBootMailbox.json',
            'drivers/common/boot-mailbox/compile.py',
        ):
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertNotEqual(build_mod['storage_common_version'](), sc0, f'{rel} did not invalidate storage_common_version()')
            if rel.endswith('.json'):
                p.write_text(orig.decode().replace('"1.0.0"', '"1.0.1"'))
                self.assertNotEqual(
                    build_mod['collection_link_version'](False, '0' * 64, build_mod['driver_versions']()), col0)
            p.write_bytes(orig)

        for rel in ('boot/stage0/handoff.h', 'tools/boot-switch/boot-switch.c', 'tools/boot-switch/build.py'):
            p = repo / rel
            orig = p.read_bytes()
            p.write_bytes(orig + b'\n')
            self.assertNotEqual(util_mod['version'](), u0, f'{rel} did not invalidate utilities.version()')
            p.write_bytes(orig)

        # LaunchAgent plist is staged into the Project volume and invalidates project_cache_key.
        fake_out = self.root / 'desk-out'
        for sub in ('wifi/install', 'rotate/install', 'utilities/install', 'graphics/TurnipMetal.bundle'):
            (fake_out / sub).mkdir(parents=True)
        for mod_name, sub in (('wifi.py', 'wifi/install'), ('rotate.py', 'rotate/install')):
            for entry_path, _ in runpy.run_path(str(repo / 'tools/build-support' / mod_name))['install_entries'](fake_out / sub):
                entry_path.parent.mkdir(parents=True, exist_ok=True)
                entry_path.write_bytes(b'stub')
        contents = fake_out / 'graphics/TurnipMetal.bundle/Contents'
        for rel in ('MacOS/TurnipMetal', 'Resources/libAdrenoCompiler.dylib', '_CodeSignature/CodeResources'):
            (contents / rel).parent.mkdir(parents=True, exist_ok=True)
            (contents / rel).write_bytes(b'bin')
        (contents / 'Resources/compiler.identity').write_bytes(bytes(32))
        shutil.copyfile(repo / 'userland/metal/driver/Info.plist', contents / 'Info.plist')
        for helper in ('adreno-firmware', 'piano-metal-probe'):
            (fake_out / 'graphics' / helper).write_bytes(b'bin')
        tools_lock = tomllib.loads((repo / 'pins/image-tools.lock.toml').read_text())
        plist = repo / 'image/org.piano.boot-healthy.plist'
        orig_plist = plist.read_text()
        # The cache test needs no proprietary firmware.
        private = self.root / 'private'
        (private / 'WCN7860').mkdir(parents=True)
        board = repo / 'boards/piano/board.toml'
        text = board.read_text()
        for pin in tomllib.loads(text)['wifi']['firmware']:
            blob = bytes(pin['size'])
            (private / 'WCN7860' / pin['name']).write_bytes(blob)
            text = text.replace(pin['sha256'], hashlib.sha256(blob).hexdigest())
        board.write_text(text)
        self.enterContext(patch.dict(desk_mod["desktop_recipe"].__globals__, firmware_entries=lambda *inputs: (), video_firmware=lambda *inputs: None))
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            prof0 = desk_mod['desktop_recipe'](fake_out, None, self.root / 'desk-w0',
                                               firmware_root=Path(os.path.relpath(private)))
        self.assertIn('System/Library/LaunchAgents/org.piano.boot-healthy.plist', prof0.read_text())
        staged = {f['path']: f for f in tomllib.loads(prof0.read_text())['file']}
        job = staged['System/Library/LaunchDaemons/org.piano.project-links.plist']
        self.assertEqual((job['volume'], job['mode']), ('Project', 0o644))
        daemon = plistlib.loads(Path(job['source']).read_bytes())
        self.assertEqual(daemon['Label'], 'org.piano.project-links')
        self.assertIs(daemon['RunAtLoad'], True)
        self.assertFalse(daemon.get('KeepAlive'))
        path = 'opt/piano/libexec/piano-project-links'
        self.assertEqual(daemon['ProgramArguments'], ['/bin/sh', '/' + path])
        self.assertEqual((staged[path]['volume'], staged[path]['mode']), ('Project', 0o755))
        script = Path(staged[path]['source']).read_text()
        self.assertTrue(script.startswith('#!/bin/sh\n'))
        self.assertIn('\ndisable_macos_updates\n', script)
        for pin in tomllib.loads(text)['wifi']['firmware']:
            entry = staged['Library/Firmware/WCN7860/' + pin['name']]
            self.assertEqual(Path(entry['source']), private.resolve() / 'WCN7860' / pin['name'])
        self.assertNotIn('System/Library/LaunchDaemons/org.piano.offline-services.plist', staged)
        self.assertNotIn('opt/piano/libexec/piano-offline-services', staged)
        self.assertNotIn('piano-offline-services', prof0.read_text())
        self.assertNotIn('com.apple.security.cryptexd', prof0.read_text())
        pk0 = vol_mod['project_cache_key'](desk_mod['_recipe_volume_digests'](prof0)['Project'], tools_lock)
        plist.write_text(orig_plist + '<!-- changed -->\n')
        with patch.dict(os.environ, {'PROJECT_REVISION': '000000000000'}):
            prof1 = desk_mod['desktop_recipe'](fake_out, None, self.root / 'desk-w1', firmware_root=private)
        pk1 = vol_mod['project_cache_key'](desk_mod['_recipe_volume_digests'](prof1)['Project'], tools_lock)
        self.assertNotEqual(pk0, pk1)
        plist.write_text(orig_plist)

        # ESP firmware cache hit restores piano-esp.fd, UniXNU.efi and Ext4Dxe.efi together.
        inputs = self.root / 'inputs'
        seed = self.root / 'seed'
        seed.mkdir()
        items = []
        for name in ('piano-esp.fd', 'UniXNU.efi', 'Ext4Dxe.efi'):
            src = seed / name
            src.write_bytes(name.encode())
            items.append((name, src))
        self.assertTrue(product_cache.store_tree(product_cache.resolve(inputs), 'firmware', fw0_esp, items))
        fresh_out = self.root / 'fresh-fw'
        with patch('sys.stdout', new=io.StringIO()):
            build_mod['firmware'](fresh_out, inputs, esp=True)
        for name in ('piano-esp.fd', 'UniXNU.efi', 'Ext4Dxe.efi'):
            self.assertEqual((fresh_out / name).read_bytes(), name.encode())
        self.assertEqual((fresh_out / 'piano-esp.inputs.sha256').read_text(), fw0_esp)

    def test_kernel_kdk_key(self):
        repo = cloned_repo(self.root, ['tools', 'pins', 'kernel'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        k0 = build_mod['kernel_kdk_version']()

        # Editing an XNU patch or kernel.py must NOT invalidate kernel-kdk key.
        patch_file = sorted((repo / 'kernel/patches/xnu-12377.121.6').rglob('*.patch'))[0]
        orig_patch = patch_file.read_bytes()
        patch_file.write_bytes(orig_patch + b'\n')
        self.assertEqual(build_mod['kernel_kdk_version'](), k0)
        patch_file.write_bytes(orig_patch)

        kp = repo / 'tools/build-support/kernel.py'
        kp.write_bytes(kp.read_bytes() + b'\n')
        self.assertEqual(build_mod['kernel_kdk_version'](), k0)
        kh = repo / 'tools/build-support/kdk-headers.py'
        kh.write_bytes(kh.read_bytes() + b'\n')
        self.assertNotEqual(build_mod['kernel_kdk_version'](), k0)

    def test_mesa_object_store_fetches_a_new_pin_without_touching_its_worktree(self):
        build_mod = runpy.run_path(str(REPO / 'tools/build'))
        origin = self.root / 'origin'
        origin.mkdir()
        subprocess.run(['git', 'init', '-q', origin], check=True)
        (origin / 'a.txt').write_text('clean\n')
        subprocess.run(['git', '-C', origin, 'add', 'a.txt'], check=True)
        subprocess.run(['git', '-C', origin, '-c', 'user.name=t', '-c', 'user.email=t@t',
                        'commit', '-q', '-m', 'init'], check=True)
        commit = subprocess.check_output(['git', '-C', origin, 'rev-parse', 'HEAD'], text=True).strip()
        dest = self.root / 'work'
        pin = {'url': str(origin), 'commit': commit}
        inputs = self.root / 'inputs'
        source = inputs / 'git/sample'
        source.parent.mkdir(parents=True)
        subprocess.run(['git', 'clone', '-q', origin, source], check=True)
        build_mod['checkout']('sample', pin, inputs, dest, objects_only=True)
        self.assertEqual((dest / 'a.txt').read_text(), 'clean\n')
        (dest / 'a.txt').write_text('dirty\n')
        (dest / 'keep').write_text('stay')
        (origin / 'a.txt').write_text('new\n')
        subprocess.run(['git', '-C', origin, '-c', 'user.name=t', '-c', 'user.email=t@t', 'commit', '-qam', 'new'], check=True)
        new = subprocess.check_output(['git', '-C', origin, 'rev-parse', 'HEAD'], text=True).strip()
        pin['commit'] = new
        build_mod['checkout']('sample', pin, inputs, dest, objects_only=True)
        self.assertNotEqual(commit, new)
        self.assertEqual(subprocess.check_output(['git', '-C', dest, 'show', f'{new}:a.txt']), b'new\n')
        self.assertEqual(subprocess.check_output(['git', '-C', dest, 'rev-parse', 'HEAD'], text=True).strip(), commit)
        self.assertEqual((dest / 'a.txt').read_text(), 'dirty\n')
        self.assertEqual((dest / 'keep').read_text(), 'stay')
        self.assertEqual((source / 'a.txt').read_text(), 'clean\n')

    def test_backlight_nested_patch_and_decoupled_driver_and_kernel_abi_keys(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'kernel'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))

        base_versions = build_mod['driver_versions']()
        base_display_abi = build_mod['display_abi_version']()
        base_kernel = build_mod['kernel_version']()

        # (a) Changes in the nested in-tree display sources (drivers/soc/display/Sm8750Dpu) MUST invalidate backlight_version() only.
        nested_source = repo / 'drivers/soc/display/Sm8750Dpu/DpuSlices.cpp'
        orig_nested = nested_source.read_text()
        nested_source.write_text(orig_nested + '\n')
        after_nested = build_mod['driver_versions']()
        self.assertNotEqual(after_nested['backlight'], base_versions['backlight'])
        for grp, ver in base_versions.items():
            if grp != 'backlight':
                self.assertEqual(after_nested[grp], ver, f'{grp} changed on nested dpu source edit')
        nested_source.write_text(orig_nested)
        self.assertEqual(build_mod['backlight_version'](), base_versions['backlight'])

        # (b) Editing one driver's recipe in drivers.py ONLY changes that driver group's version.
        drivers_py = repo / 'tools/build-support/drivers.py'
        orig_drivers_py = drivers_py.read_text()
        self.assertIn("'common/policy/Sm8750Policy'", orig_drivers_py)
        drivers_py.write_text(orig_drivers_py.replace("'common/policy/Sm8750Policy'", "'common/policy/Sm8750PolicyTest'"))
        after_policy_spec = build_mod['driver_versions']()
        self.assertNotEqual(after_policy_spec['policy'], base_versions['policy'])
        self.assertEqual(build_mod['display_abi_version'](), base_display_abi)
        for grp, ver in base_versions.items():
            if grp != 'policy':
                self.assertEqual(after_policy_spec[grp], ver, f'{grp} changed when only policy spec in drivers.py changed')

        # Changing shared compile_driver() in drivers.py still invalidates all driver groups deterministically.
        drivers_py.write_text(orig_drivers_py.replace('SM8750_KEXT_NAME=', 'SM8750_KEXT_TAG='))
        after_shared = build_mod['driver_versions']()
        for grp, ver in base_versions.items():
            self.assertNotEqual(after_shared[grp], ver, f'{grp} missed shared drivers.py change')
        drivers_py.write_text(orig_drivers_py)
        self.assertEqual(build_mod['driver_versions'](), base_versions)

        # (c) Changing a .c-only bsd/ kernel patch updates kernel_version(), NOT display_abi_version() or driver keys.
        bsd_c_patch = repo / 'kernel/patches/xnu-12377.121.6/droidvm/0024-union-mounts-a-name-missing-from-a-read-only-union-l.patch'
        orig_bsd_c = bsd_c_patch.read_text()
        bsd_c_patch.write_text(orig_bsd_c + '\n')
        self.assertNotEqual(build_mod['kernel_version'](), base_kernel)
        self.assertEqual(build_mod['display_abi_version'](), base_display_abi)
        self.assertEqual(build_mod['driver_versions'](), base_versions)
        bsd_c_patch.write_text(orig_bsd_c)

        # Conversely, changing a kernel patch that touches a .h / osfmk / iokit header invalidates display_abi_version() and drivers.
        hdr_patch = repo / 'kernel/patches/xnu-12377.121.6/local/arm64-align-LLCC-ISLAND1-views-with-llcc-qcom.patch'
        orig_hdr = hdr_patch.read_text()
        hdr_patch.write_text(orig_hdr + '\n')
        self.assertNotEqual(build_mod['display_abi_version'](), base_display_abi)
        self.assertNotEqual(build_mod['gpu_version'](), base_versions['gpu'])
        hdr_patch.write_text(orig_hdr)

        # (d) Incremental kernel-update classification allows bsd/ and iokit/ .h edits while gating KDK headers and build configs.
        classify = build_mod['classify_kernel_update']
        self.assertEqual(classify(['bsd/kern/kern_descrip.c']), 'incremental')
        self.assertEqual(classify(['bsd/kern/kern_descrip.c', 'osfmk/arm64/sm8750_rpmh.h']), 'refresh-headers')
        self.assertEqual(classify(['bsd/kern/kern_descrip.c', 'bsd/sys/k27_fd_clofork.h']), 'refresh-headers')
        self.assertEqual(classify(['iokit/IOKit/IOService.h']), 'refresh-headers')
        self.assertEqual(classify(['EXTERNAL_HEADERS/CoreEntitlements/CoreEntitlements.h']), 'full')
        self.assertEqual(classify(['EXTERNAL_HEADERS/TrustCache/API.h']), 'full')
        self.assertEqual(classify(['bsd/kern/syscalls.master']), 'full')

    def test_bt_extended_adv_boot_args_in_command_line_head(self):
        kc_mod = runpy.run_path(str(REPO / 'tools/boot-build-kc.py'))
        filler = ' '.join(f'k{i}=1' for i in range(180))
        raw = f'sheng-smp=1 {filler} sm8750-bt=1 bt_pcie_srs=2 bt-transport-override=3'
        head, tail = kc_mod['split_boot_args'](raw)
        self.assertIsNotNone(tail)
        tokens = head.decode('ascii').split()
        self.assertIn('bt_pcie_srs=2', tokens)
        self.assertIn('bt-transport-override=3', tokens)
        self.assertLess(tokens.index('bt_pcie_srs=2'), tokens.index('bt-transport-override=3'))

    def test_desktop_touch_rotation_in_command_line_head(self):
        kc = runpy.run_path(str(REPO / 'tools/boot-build-kc.py'))
        build = (REPO / 'tools/build').read_text()
        defaults = ['sm8750-sensors=4', 'piano-backlight=2', 'piano-touch-flip=2',
                    'sm8750-rotate=3', 'piano-touch-rotate=1']
        for arg in defaults:
            self.assertIn(' ' + arg, build)
        head, tail = kc['split_boot_args']('kernel=1 ' * 150 + ' '.join(defaults))
        self.assertLess(len(head), 896)
        self.assertEqual(head.decode().split()[:2], defaults[-2:])
        self.assertIsNotNone(tail)

    def test_gpu_kernel_args_can_follow_userland_args_in_the_adt(self):
        kc_mod = runpy.run_path(str(REPO / 'tools/boot-build-kc.py'))
        filler = ' '.join(f'k{i}=1' for i in range(180))
        raw = f'sheng-smp=1 {filler} sm8750-gpu=2 sm8750-gpu-mem-ws-reserve-mib=1536 sm8750-rotate=3'
        head, tail = kc_mod['split_boot_args'](raw)
        self.assertIsNotNone(tail)
        tokens = head.decode('ascii').split()
        self.assertIn('sm8750-rotate=3', tokens)
        self.assertIn('sm8750-gpu=2', tail.split())
        self.assertIn('sm8750-gpu-mem-ws-reserve-mib=1536', tail.split())
        self.assertCountEqual(tokens + tail.split(), raw.split())


class KernelEntryCacheTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.output = self.root / 'out'
        self.inputs = self.root / 'inputs'
        self.output.mkdir()
        self.inputs.mkdir()
        self.kernel = self.output / 'builder/out/k27/kernel.macho'
        self.stamp = self.kernel.parent / 'kernel.inputs.sha256'
        self.kernel.parent.mkdir(parents=True)
        self.build_ns = runpy.run_path(str(REPO / 'tools/build'))
        self.dispatch = self.build_ns['_dispatch']
        self.globals = self.dispatch.__globals__

    def _args(self, target, persistent=False):
        import types
        return types.SimpleNamespace(
            target=target, persistent_data=persistent, esp=False, reset_after=300,
            development=False, data_seed=None, trust_cache=None, root_image=None,
            project_image=None, boot_arg=[], recipe=None, esp_files=None, firmware_root=None,
            dry_run=False, layout=None, disk_gib=512, disk_sectors=None,
            android_gib=None, linux_gib=None, cryptex_in_system=False,
        )

    def test_kernel_target_rejects_stale_stamp(self):
        self.kernel.write_bytes(b'sentinel')
        self.stamp.write_text('stale-version')
        events = []
        kver = self.globals['kernel_version']()

        def fake_update(out, inp):
            events.append(('update', out, inp))
            self.kernel.write_bytes(b'rebuilt')
            self.stamp.write_text(kver)

        def fake_fresh(out, inp, *, replace=False):
            events.append(('fresh', out, inp, replace))

        orig = {k: self.globals[k] for k in ('update_kernel', 'build_kernel_fresh')}
        try:
            self.globals['update_kernel'] = fake_update
            self.globals['build_kernel_fresh'] = fake_fresh
            buf = io.StringIO()
            with redirect_stdout(buf):
                self.dispatch(self._args('kernel'), self.output, self.inputs, [], 102400)
        finally:
            self.globals.update(orig)

        self.assertEqual(events, [('update', self.output, self.inputs)])
        self.assertEqual(self.kernel.read_bytes(), b'rebuilt')
        self.assertEqual(self.stamp.read_text(), kver)

    def test_collection_rebuilds_stale_kernel(self):
        self.kernel.write_bytes(b'sentinel')
        self.stamp.write_text('stale-version')
        events = []
        kver = self.globals['kernel_version']()

        def fake_update(out, inp):
            events.append('update')
            self.kernel.write_bytes(b'rebuilt')
            self.stamp.write_text(kver)

        def fake_fresh(out, inp, *, replace=False):
            events.append('fresh')

        def fake_collection(out, inp, persistent):
            events.append(('collection', self.kernel.read_bytes(), persistent))

        orig = {k: self.globals[k] for k in ('update_kernel', 'build_kernel_fresh', 'collection')}
        try:
            self.globals['update_kernel'] = fake_update
            self.globals['build_kernel_fresh'] = fake_fresh
            self.globals['collection'] = fake_collection
            self.dispatch(self._args('collection', persistent=True), self.output, self.inputs, ['--persistent-data'], 102400)
        finally:
            self.globals.update(orig)

        self.assertEqual(events, ['update', ('collection', b'rebuilt', True)])

    def test_mipps_aborted_collection_forces_keyless_boot_to_relink(self):
        header = self.inputs / 'mipps_keys_local.h'
        header.write_text('// synthetic')
        stamp = self.output / 'kernelcollection.link-version'
        stamp.write_text('keyless keyless')
        kc = self.output / 'kernelcollection.bin'
        self.kernel.write_bytes(b'kernel')
        cache = dict(resolve=product_cache.resolve, store_tree=Mock())

        def restore(*args, **kwargs):
            self.assertTrue(kwargs['private'])
            self.assertFalse(stamp.exists())

        def link(*args):
            self.assertFalse(stamp.exists())
            kc.write_bytes(b'keyed' if header.exists() else b'keyless')
            kc.chmod(0o644)
            header.unlink(missing_ok=True)

        cache['restore_tree'] = restore
        pack = Mock()
        with patch.dict(self.globals, ensure_kernel=lambda *a: self.kernel, product_cache_tools=lambda: cache,
                        driver_versions=lambda inputs, *, power_ver: {'power': 'keyed' if header.exists() else 'keyless'},
                        collection_link_version=lambda persistent, kernel, versions: versions['power'],
                        ensure_driver_groups=Mock(), ensure_collection_env=Mock(), in_container=link,
                        firmware=Mock(), pack_boot=pack, check_source_hooks=Mock()):
            with self.assertRaisesRegex(SystemExit, 'Driver inputs changed'):
                self.globals['collection'](self.output, self.inputs, False)
            self.assertEqual(kc.read_bytes(), b'keyed')
            self.assertEqual(kc.stat().st_mode & 0o777, 0o600)
            self.assertFalse(stamp.exists())
            cache['store_tree'].assert_not_called()
            args = self._args('boot')
            args.esp = True
            self.dispatch(args, self.output, self.inputs, [], 102400)
            pack.assert_called_once()
            self.assertFalse(pack.call_args.kwargs['private'])
            self.assertEqual(kc.read_bytes(), b'keyless')
            self.assertEqual(stamp.read_text(), 'keyless keyless')

    def test_mipps_boot_uses_the_selected_collection_even_after_header_removal(self):
        self.kernel.write_bytes(b'kernel')
        header = self.inputs / 'mipps_keys_local.h'
        kc = self.output / 'kernelcollection.bin'
        stamp = kc.with_suffix('.link-version')
        args = self._args('boot')
        args.esp = True
        header.write_text('// synthetic')

        def restore(root, category, version, items, **kwargs):
            self.assertEqual(version, 'inner')
            self.assertTrue(kwargs['private'])
            kc.write_bytes(b'keyed collection')
            header.unlink()
            return {'keyed': True}

        def package(image, command, *, mounts, env, **kwargs):
            self.assertFalse(header.exists())
            self.assertIn('PIANO_PRIVATE_BOOT=1', env)
            stage = Path(next(m.split(':')[0] for m in mounts if m.endswith(':/boot-output')))
            (stage / 'BOOT.BIN').write_bytes(kc.read_bytes())
            (stage / 'boot-esp.img').write_bytes(b'image')

        cache = dict(resolve=product_cache.resolve, restore_tree=Mock(side_effect=restore),
                     _clone_file=product_cache._clone_file)
        with patch.dict(self.globals, ensure_kernel=lambda *a: self.kernel, product_cache_tools=lambda: cache,
                        driver_versions=lambda inputs, *, power_ver: {'power': 'inner' if header.exists() else 'outer'},
                        collection_link_version=lambda persistent, kernel, versions: versions['power'],
                        firmware=Mock(), container_image=Mock(),
                        linux_release=Mock(return_value={'dtb': b''})), redirect_stdout(io.StringIO()), \
                patch.dict(self.globals['_HOST_ENV'], docker_run=Mock(side_effect=package)):
            self.dispatch(args, self.output, self.inputs, [], 102400)
            self.assertEqual(stamp.read_text(), 'inner keyed')
            for parent in (self.output, self.output / 'boot-products/current'):
                for name in ('BOOT.BIN', 'boot-esp.img'):
                    self.assertEqual((parent / name).stat().st_mode & 0o777, 0o400)
            # A warm hit must carry the same privacy state through firmware preparation.
            header.write_text('// synthetic')
            self.globals['firmware'].side_effect = lambda *a: header.unlink()
            self.dispatch(args, self.output, self.inputs, [], 102400)
            cache['restore_tree'].assert_called_once()
            self.assertEqual(self.globals['_HOST_ENV']['docker_run'].call_count, 2)
            header.write_text('// synthetic')
            self.globals['firmware'].side_effect = lambda *a: stamp.write_text('different keyless')
            with self.assertRaisesRegex(RuntimeError, 'Kernel collection changed'):
                self.dispatch(args, self.output, self.inputs, [], 102400)
            self.assertEqual(self.globals['_HOST_ENV']['docker_run'].call_count, 2)

    def test_mipps_preseeded_collection_uses_one_header_read_for_version_and_privacy(self):
        self.kernel.write_bytes(b'kernel')
        header = self.inputs / 'mipps_keys_local.h'
        header.write_text('// synthetic')
        power = self.globals['power_version'](self.inputs)
        version = self.globals['collection_link_version'](False, self.globals['digest'](self.kernel), {'power': power})
        header.unlink()
        seed = self.root / 'seed'
        seed.mkdir()
        for name in ('kernelcollection.bin', 'kernelcollection.natives.json', 'collection.log'):
            (seed / name).write_bytes(b'cached keyed artifact')
        self.assertTrue(product_cache.store_tree(
            product_cache.resolve(self.inputs), 'collection', version, [(p.name, p) for p in seed.iterdir()],
            metadata={'keyed': True}, private=True))

        select = self.globals['_power_version_and_mipps']

        def transient_selection(inputs):
            self.assertFalse(header.exists())
            header.write_text('// synthetic')
            try:
                return select(inputs)
            finally:
                header.unlink()

        def package(image, command, *, mounts, env, **kwargs):
            self.assertFalse(header.exists())
            self.assertIn('PIANO_PRIVATE_BOOT=1', env)
            stage = Path(next(m.split(':')[0] for m in mounts if m.endswith(':/boot-output')))
            (stage / 'BOOT.BIN').write_bytes(kc.read_bytes())
            (stage / 'boot-esp.img').write_bytes(b'image')

        args = self._args('boot')
        args.esp = True
        kc = self.output / 'kernelcollection.bin'
        stamp = kc.with_suffix('.link-version')
        read = Mock(wraps=self.globals['_read_mipps_header'])
        with patch.dict(self.globals, DRIVER_GROUPS=(self.globals['DRIVER_GROUP_BY_NAME']['power'],),
                        _power_version_and_mipps=transient_selection, _read_mipps_header=read,
                        ensure_kernel=lambda *a: self.kernel, firmware=Mock(), container_image=Mock(),
                        ensure_driver_groups=Mock(side_effect=AssertionError('expected a collection cache hit')),
                        linux_release=Mock(return_value={'dtb': b''})), redirect_stdout(io.StringIO()), \
                patch.dict(self.globals['_HOST_ENV'], docker_run=package):
            for stale in (False, True):
                with self.subTest(stale=stale):
                    if stale:
                        kc.write_bytes(b'stale')
                        stamp.write_text(f'{version} keyless')
                    read.reset_mock()
                    self.dispatch(args, self.output, self.inputs, [], 102400)
                    read.assert_called_once_with(header)
                    self.assertEqual(stamp.read_text(), f'{version} keyed')
                    for parent in (self.output, self.output / 'boot-products/current'):
                        payload = parent / 'BOOT.BIN'
                        self.assertEqual(payload.read_bytes(), b'cached keyed artifact')
                        self.assertEqual(payload.stat().st_mode & 0o777, 0o400)

    def test_mipps_collection_rejects_mismatched_cache_privacy(self):
        self.kernel.write_bytes(b'kernel')
        stamp = self.output / 'kernelcollection.link-version'
        header = self.inputs / 'mipps_keys_local.h'
        for keyed, metadata in ((False, {'keyed': True}), (True, {'keyed': False}), (True, {})):
            if keyed:
                header.write_text('// synthetic')
            stamp.write_text('obsolete')
            cache = dict(resolve=product_cache.resolve, restore_tree=Mock(return_value=metadata))
            with self.subTest(keyed=keyed, metadata=metadata), patch.dict(
                    self.globals, ensure_kernel=lambda *a: self.kernel, product_cache_tools=lambda: cache,
                    driver_versions=lambda inputs, *, power_ver: {'power': power_ver}, pack_boot=Mock()):
                with self.assertRaisesRegex(RuntimeError, 'inconsistent MiPPS metadata'):
                    self.dispatch(self._args('boot'), self.output, self.inputs, [], 102400)
                self.assertFalse(stamp.exists())
                self.globals['pack_boot'].assert_not_called()

    def test_mipps_collection_checks_identity_on_link_and_store(self):
        header = self.inputs / 'mipps_keys_local.h'
        header.write_text('// synthetic')
        stamp = self.output / 'kernelcollection-persistent.link-version'
        self.kernel.write_bytes(b'kernel')
        old_mask = os.umask(0o022)
        self.addCleanup(os.umask, old_mask)
        for phase in ('link', 'store', 'stable'):
            stamp.write_text('obsolete')

            def replace_header():
                other = self.inputs / 'replacement'
                other.write_text('// synthetic')
                other.replace(header)

            def restore(root, category, key, items, **kwargs):
                self.assertTrue(kwargs['private'])
                self.assertFalse(stamp.exists())

            def link(*args):
                for name in ('kernelcollection-persistent.bin', 'kernelcollection-persistent.natives.json',
                             'collection-persistent.log'):
                    path = self.output / name
                    path.write_bytes(b'fresh')
                    path.chmod(0o644)
                if phase == 'link':
                    replace_header()

            def store(root, category, key, items, **kwargs):
                self.assertTrue(kwargs['private'])
                self.assertEqual(kwargs['metadata'], {'keyed': True})
                self.assertFalse(stamp.exists())
                for _, path in items:
                    self.assertEqual(path.stat().st_mode & 0o777, 0o600)
                if phase == 'store':
                    replace_header()

            cache = dict(resolve=product_cache.resolve, restore_tree=restore, store_tree=Mock(side_effect=store))
            with self.subTest(phase=phase), patch.dict(
                    self.globals, ensure_kernel=lambda *a: self.kernel, product_cache_tools=lambda: cache,
                    driver_versions=lambda inputs, *, power_ver: {'power': power_ver}, collection_link_version=lambda *a: 'new',
                    ensure_driver_groups=Mock(), ensure_collection_env=Mock(), in_container=link,
                    check_source_hooks=Mock()):
                if phase == 'stable':
                    self.globals['collection'](self.output, self.inputs, True)
                    self.assertEqual(stamp.read_text(), 'new keyed')
                else:
                    with self.assertRaisesRegex(RuntimeError, 'MiPPS header changed'):
                        self.globals['collection'](self.output, self.inputs, True)
                    self.assertFalse(stamp.exists())
                self.assertEqual(cache['store_tree'].called, phase in ('stable', 'store'))

    def test_source_collection_requires_policy_before_caching(self):
        self.kernel.write_bytes(b'kernel')
        cache = dict(resolve=product_cache.resolve, restore_tree=Mock(return_value=None), store_tree=Mock())
        header = self.kernel.parent / 'xnu/security/mac_policy.h'
        kc = self.output / 'kernelcollection.bin'
        with patch.dict(self.globals, ensure_kernel=lambda *a: self.kernel, product_cache_tools=lambda: cache,
                        driver_versions=Mock(return_value={}), collection_link_version=Mock(return_value='new'),
                        ensure_driver_groups=Mock(), ensure_collection_env=Mock(), in_container=Mock(),
                        run=Mock(side_effect=SystemExit('type mismatch'))):
            link = self.globals['collection']
            with self.assertRaisesRegex(SystemExit, 'mac_policy.h'):
                link(self.output, self.inputs, False)
            cache['store_tree'].assert_not_called()
            header.parent.mkdir(parents=True)
            header.touch()
            with self.assertRaisesRegex(SystemExit, 'type mismatch'):
                link(self.output, self.inputs, False)
            self.globals['run'].assert_called_once_with(sys.executable, REPO / 'tools/build-support/kc/check_hook_types.py',
                                                        kc, header)
            cache['store_tree'].assert_not_called()
            self.assertFalse(kc.with_suffix('.link-version').exists())
            self.globals['run'].side_effect = None
            link(self.output, self.inputs, False)
            cache['store_tree'].assert_called_once()

    def test_cached_kernel_syncs_matching_xnu_before_hook_check(self):
        (self.kernel.parent / 'kernel.from-cache').write_text('current')
        (self.kernel.parent / 'kernel.local-sdk.sha256').write_text('stale')
        header = self.kernel.parent / 'xnu/security/mac_policy.h'

        def sync(output, inputs):
            header.parent.mkdir(parents=True)
            header.touch()

        with patch.dict(self.globals, _sync_xnu_headers=sync, run=Mock()):
            self.globals['check_source_hooks'](self.output, self.inputs, self.output / 'kernelcollection.bin')
            self.globals['run'].assert_called_once()

    def test_header_only_sync_invalidates_sdk_on_cached_kernel_round_trip(self):
        cached = self.kernel.parent / 'kernel.from-cache'
        sdk = self.kernel.parent / 'kernel.local-sdk.sha256'
        header = self.kernel.parent / 'xnu/security/mac_policy.h'
        header.parent.mkdir(parents=True)
        header.write_text('A')
        sdk.write_text('A')
        stamps, checked = [], []

        def sync(output, inputs):
            stamps.append(sdk.exists())
            header.write_text(cached.read_text())

        with patch.dict(self.globals, _sync_xnu_headers=sync, run=lambda *args: checked.append(args[-1].read_text())):
            for version in ('A', 'B', 'A'):
                cached.write_text(version)
                self.globals['check_source_hooks'](self.output, self.inputs, self.output / 'kernelcollection.bin')
        self.assertEqual(checked, ['A', 'B', 'A'])
        self.assertEqual(stamps, [False, False])
        self.assertFalse(sdk.exists())

    def test_ensure_kernel_reuses_current_and_builds_missing(self):
        self.assertIn('ensure_kernel', self.globals)
        ensure = self.globals['ensure_kernel']
        kver = self.globals['kernel_version']()
        events = []

        def fake_fresh(out, inp, *, replace=False):
            events.append('fresh')
            self.kernel.write_bytes(b'fresh')
            self.stamp.write_text(kver)

        def fake_update(out, inp):
            events.append('update')

        orig = {k: self.globals[k] for k in ('update_kernel', 'build_kernel_fresh')}
        try:
            self.globals['update_kernel'] = fake_update
            self.globals['build_kernel_fresh'] = fake_fresh
            # Missing kernel -> fresh build
            self.assertEqual(ensure(self.output, self.inputs), self.kernel)
            self.assertEqual(events, ['fresh'])
            # Matching stamp -> reuse without rebuilding
            buf = io.StringIO()
            with redirect_stdout(buf):
                self.assertEqual(ensure(self.output, self.inputs, announce=True), self.kernel)
            self.assertEqual(events, ['fresh'])
            self.assertEqual(buf.getvalue().strip(), str(self.kernel))
        finally:
            self.globals.update(orig)


class DriverGroupRegistryTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.build_ns = runpy.run_path(str(REPO / 'tools/build'))
        self.globals = self.build_ns['ensure_driver_groups'].__globals__

    def mipps_inputs(self):
        for kind in ('absent', 'regular', 'symlink', 'directory'):
            inputs = self.root / kind
            inputs.mkdir()
            header = inputs / 'mipps_keys_local.h'
            if kind == 'regular':
                header.write_text('// synthetic header')
            elif kind == 'symlink':
                target = inputs / 'target.h'
                target.write_text('// synthetic target')
                header.symlink_to(target)
            elif kind == 'directory':
                header.mkdir()
            yield inputs, kind == 'regular'

    def test_mipps_header_invalidates_only_power(self):
        power_version = self.globals['power_version']
        driver_versions = self.globals['driver_versions']
        base = power_version()
        for inputs, present in self.mipps_inputs():
            with self.subTest(kind=inputs.name):
                if not present:
                    self.assertEqual(power_version(inputs), base)
                    continue
                versions = driver_versions(inputs)
                self.assertNotEqual(versions['power'], base)
                self.assertEqual(versions['power'], power_version(inputs))
                (inputs / 'mipps_keys_local.h').write_text('// different header')
                updated = driver_versions(inputs)
                self.assertEqual(updated['power'], power_version(inputs))
                self.assertEqual({name for name in versions if updated[name] != versions[name]}, {'power'})

    def test_mipps_mount_is_read_only_and_scoped_to_piano_power(self):
        out = self.root / 'output'
        out.mkdir()
        for inputs, present in self.mipps_inputs():
            docker_run = Mock()
            with self.subTest(kind=inputs.name), patch.dict(self.globals['_HOST_ENV'], docker_run=docker_run):
                self.globals['_build_power'](out, inputs, 'image')
                calls = docker_run.call_args_list
                self.assertEqual([c.args[1][1] for c in calls], [
                    '/project/drivers/soc/power/compile.py',
                    '/project/drivers/soc/power/pump/compile.py',
                    '/project/drivers/board/piano/pen-charger/compile.py',
                ])
                header = inputs / 'mipps_keys_local.h'
                expected = ('-v', f'{header.resolve()}:/build/mipps-keys/mipps_keys_local.h:ro')
                for i, call in enumerate(calls):
                    enabled = present and i == 0
                    mounts = call.kwargs['mounts']
                    bindings = [(flag, m) for flag, m in zip(mounts, mounts[1:]) if 'mipps_keys_local.h' in m]
                    self.assertEqual(bindings, [expected] if enabled else [])
                    env = [v for v in call.kwargs['env'] if v.startswith('PIANO_MIPPS_KEYS_')]
                    expected_env = ['PIANO_MIPPS_KEYS_MODE=none'] if i == 0 else []
                    if enabled:
                        expected_env = ['PIANO_MIPPS_KEYS_MODE=external', 'PIANO_MIPPS_KEYS_DIR=/build/mipps-keys']
                    self.assertEqual(env, expected_env)
                self.assertFalse(list(out.rglob('mipps_keys_local.h')))

    def test_mipps_include_requires_a_regular_header(self):
        main = runpy.run_path(str(REPO / 'drivers/soc/power/compile.py'))['main']
        compile_driver = Mock()
        cases = list(self.mipps_inputs())
        with patch.object(Path, 'mkdir'), patch.dict(main.__globals__, __file__=str(self.root / 'compile.py'),
                                                      write_board_header=Mock(return_value=True)), \
                patch.object(runpy, 'run_path', return_value={'compile_driver': compile_driver}), \
                patch.object(sys, 'argv', ['compile.py']), patch.dict(os.environ, clear=True):
            main()
            compile_driver.assert_called_once()
            self.assertEqual(compile_driver.call_args.kwargs['extra_flags'], ())
            default = compile_driver.call_args.args[2]
            self.assertFalse(any('mipps-keys' in str(path) for path in default))
            self.assertEqual(compile_driver.call_args.kwargs['defines'], ['PIANO_DISABLE_LOCAL_MIPPS_KEYS=1'])
            for inputs, present in cases:
                with self.subTest(kind=inputs.name):
                    os.environ.update(PIANO_MIPPS_KEYS_MODE='external', PIANO_MIPPS_KEYS_DIR=str(inputs))
                    compile_driver.reset_mock()
                    if not present:
                        with self.assertRaisesRegex(SystemExit, 'regular file'):
                            main()
                        compile_driver.assert_not_called()
                        continue
                    main()
                    compile_driver.assert_called_once()
                    name, _, includes = compile_driver.call_args.args
                    self.assertEqual(name, 'PianoPower')
                    expected = default.copy()
                    expected.insert(expected.index(Path('/build/power')), inputs)
                    self.assertEqual(includes, expected)
                    options = compile_driver.call_args.kwargs
                    self.assertTrue(options['private'])
                    self.assertTrue(options['redact_diagnostics'])
                    self.assertEqual(options['extra_flags'], ('-fno-caret-diagnostics',))
                    self.assertEqual(options['defines'], [f'PIANO_MIPPS_KEYS_HEADER="{inputs}/mipps_keys_local.h"'])
            local = self.root / 'mipps_keys_local.h'
            os.environ['PIANO_MIPPS_KEYS_MODE'] = 'repo'
            with self.assertRaisesRegex(SystemExit, 'regular file'):
                main()
            local.symlink_to(self.root / 'regular/mipps_keys_local.h')
            with self.assertRaisesRegex(SystemExit, 'regular file'):
                main()
            local.unlink()
            local.write_text('// synthetic local')
            os.environ['PIANO_MIPPS_KEYS_DIR'] = str(self.root / 'regular')
            main()
            self.assertEqual(compile_driver.call_args.args[2], default)
            self.assertTrue(compile_driver.call_args.kwargs['private'])
            self.assertTrue(compile_driver.call_args.kwargs['redact_diagnostics'])
            self.assertEqual(compile_driver.call_args.kwargs['defines'], [f'PIANO_MIPPS_KEYS_HEADER="{local}"'])
            self.assertEqual(compile_driver.call_args.kwargs['extra_flags'], ('-fno-caret-diagnostics',))
            del os.environ['PIANO_MIPPS_KEYS_DIR']
            for mode in ('unknown', 'external'):
                os.environ['PIANO_MIPPS_KEYS_MODE'] = mode
                with self.assertRaisesRegex(SystemExit, 'Invalid MiPPS'):
                    main()

    def test_mipps_clang_ignores_a_transient_repo_header(self):
        power = REPO / 'drivers/soc/power'
        main = runpy.run_path(str(power / 'compile.py'))['main']
        here = self.root / 'repo'
        here.mkdir()
        shutil.copyfile(power / 'McaPump.h', here / 'McaPump.h')
        (here / 'IOKit').mkdir()
        (here / 'IOKit/IOLib.h').touch()
        (here / 'Sm8750TlmmPins.h').touch()
        main.__globals__['write_board_header'](REPO / 'boards/piano/board.toml', here / 'PianoPowerBoard.h')
        external = self.root / 'mipps-keys'
        external.mkdir()
        (external / 'mipps_keys_local.h').write_text('#define SYNTHETIC_EXTERNAL 1\n')
        transient = here / 'mipps_keys_local.h'
        compile_driver = Mock()
        with patch.dict(main.__globals__, __file__=str(here / 'compile.py'), write_board_header=Mock(),
                        Path=lambda value: self.root / 'work' if value == '/build/power' else Path(value)), \
                patch.object(runpy, 'run_path', return_value={'compile_driver': compile_driver}), \
                patch.object(sys, 'argv', ['compile.py']), patch.dict(os.environ, PIANO_MIPPS_KEYS_DIR=str(external)):
            for mode in ('none', 'external'):
                with self.subTest(mode=mode):
                    os.environ['PIANO_MIPPS_KEYS_MODE'] = mode
                    main()
                    defines = compile_driver.call_args.kwargs['defines']
                    transient.write_text('#error Transient repo header was included\n')
                    result = subprocess.run(
                        ['clang++', '-std=c++20', '-E', '-dM', '-x', 'c++', '-I', here, '-I', power,
                         '-I', power / 'protocol', '-I', power / 'Sm8750Power',
                         *[f'-D{value}' for value in defines], '-'],
                        input='#include "McaPump.h"\n', capture_output=True, text=True)
                    transient.unlink()
                    self.assertEqual(result.returncode, 0, result.stderr)
                    enabled = mode == 'external'
                    self.assertIn(f'#define PIANO_HAS_LOCAL_MIPPS_KEYS {int(enabled)}', result.stdout)
                    self.assertEqual('#define SYNTHETIC_EXTERNAL 1' in result.stdout, enabled)

    def test_mipps_stray_work_header_blocks_compilation(self):
        main = runpy.run_path(str(REPO / 'drivers/soc/power/compile.py'))['main']
        work = self.root / 'power'
        work.mkdir()
        stray = work / 'mipps_keys_local.h'
        stray.write_text('// stray')
        (self.root / stray.name).write_text('// external')

        def container_path(value):
            return work if value == '/build/power' else Path(value)

        with patch.dict(main.__globals__, Path=container_path), patch.object(sys, 'argv', ['compile.py']), \
                patch.dict(os.environ, PIANO_MIPPS_KEYS_DIR=str(self.root)):
            with self.assertRaisesRegex(SystemExit, 'Unexpected MiPPS'):
                main()
            stray.unlink()
            stray.symlink_to('missing')
            with self.assertRaisesRegex(SystemExit, 'Unexpected MiPPS'):
                main()

    def test_mipps_fresh_objects_are_private_under_normal_umask(self):
        main = runpy.run_path(str(REPO / 'drivers/soc/power/compile.py'))['main']
        with patch.object(Path, 'read_text', return_value=''):
            compile_driver = runpy.run_path(str(REPO / 'tools/build-support/drivers.py'))['compile_driver']
        inputs = self.root / 'inputs'
        inputs.mkdir()
        (inputs / 'mipps_keys_local.h').write_text('// synthetic')
        old_mask = os.umask(0o022)
        self.addCleanup(os.umask, old_mask)
        out = self.root / 'objects'
        out.mkdir()
        (out / 'PianoPower.json').write_text('{}')
        recipe = json.dumps(dict(file='input.cpp', directory=str(self.root),
                                 arguments=['clang++', 'input.cpp', '-o', 'output.o']))

        def compiler(command, **kwargs):
            obj = Path(command[command.index('-o') + 1])
            obj.write_bytes(b'synthetic')
            self.assertEqual(obj.stat().st_mode & 0o777, 0o600)
            obj.chmod(0o644)
            return subprocess.CompletedProcess(command, 0)

        def compile_power(*args, **kwargs):
            self.assertTrue(kwargs['private'])
            compile_driver(*args, **kwargs, destination=out)

        with patch.dict(main.__globals__, __file__=str(self.root / 'compile.py'), write_board_header=Mock(),
                        Path=lambda value: self.root / 'power' if value == '/build/power' else Path(value)), \
                patch.dict(compile_driver.__globals__, stage_common_headers=Mock(), MACOS_SDK=self.root / 'none'), \
                patch.object(runpy, 'run_path', return_value={'compile_driver': compile_power}), \
                patch.object(Path, 'read_text', return_value=recipe), patch.object(subprocess, 'run', compiler), \
                patch.dict(os.environ, JOBS='1', PIANO_MIPPS_KEYS_DIR=str(inputs)), \
                patch.object(sys, 'argv', ['compile.py']), redirect_stdout(io.StringIO()):
            main()
        self.assertEqual(os.umask(0o022), 0o022)
        target = out / 'PianoPower'
        self.assertEqual(target.stat().st_mode & 0o777, 0o700)
        objects = list(target.glob('*.o'))
        self.assertTrue(objects)
        for path in [*objects, target / 'objects.json', out / 'PianoPower.json']:
            self.assertEqual(path.stat().st_mode & 0o777, 0o600, path)

    def test_mipps_private_cache_is_scoped_to_power(self):
        for inputs, present in self.mipps_inputs():
            cache = dict(resolve=product_cache.resolve, restore_tree=Mock(return_value=None), store_tree=Mock())
            out = self.root / 'output' / inputs.name
            with self.subTest(kind=inputs.name), patch.dict(
                    self.globals, product_cache_tools=lambda: cache, ensure_driver_compile_env=Mock(),
                    in_container=Mock()):
                versions = {'power': self.globals['power_version'](inputs), 'thermal': 'b'}
                self.globals['ensure_driver_groups'](out, inputs, versions)
                for operation in ('restore_tree', 'store_tree'):
                    self.assertEqual([(c.args[1], c.kwargs['private']) for c in cache[operation].call_args_list],
                                     [('drivers/power', present), ('drivers/thermal', False)])
                self.assertFalse(list((out / 'driver-inputs').rglob('mipps_keys_local.h')))

    def test_mipps_clang_diagnostics_omit_header_source(self):
        header = self.root / 'mipps_keys_local.h'
        token = 'SYNTHETIC_MIPPS_MARKER'
        header.write_text(f'int broken = ; // {token}\n')
        source = self.root / 'probe.cpp'
        source.write_text('#include "mipps_keys_local.h"\n')
        control = subprocess.run(['clang++', '-fsyntax-only', source], capture_output=True, text=True)
        self.assertNotEqual(control.returncode, 0)
        self.assertIn(token, control.stderr)

        # Run the real driver command builder with a minimal recipe and no container or ccache.
        with patch.object(Path, 'read_text', return_value=''):
            compile_driver = runpy.run_path(str(REPO / 'tools/build-support/drivers.py'))['compile_driver']
        recipe = json.dumps(dict(file='input.cpp', directory=str(self.root),
                                 arguments=['clang++', '-fsyntax-only', 'input.cpp']))
        run = subprocess.run

        def clang(command, **kwargs):
            self.assertEqual(command[-1], '-fno-caret-diagnostics')
            return run(command[1:], **kwargs)

        with patch.dict(compile_driver.__globals__, stage_common_headers=Mock(), MACOS_SDK=self.root / 'none'), \
                patch.object(Path, 'read_text', return_value=recipe), patch.object(subprocess, 'run', clang), \
                patch.dict(os.environ, JOBS='1'):
            with self.assertRaises(SystemExit) as error:
                compile_driver('PianoPower', [source], destination=self.root, extra_flags=('-fno-caret-diagnostics',))
            self.assertIn('mipps_keys_local.h', str(error.exception))
            self.assertIn('error:', str(error.exception))
            self.assertNotIn(token, str(error.exception))
            header.write_text(f'#error {token}\n')
            with self.assertRaisesRegex(SystemExit, 'Private diagnostics suppressed') as failure:
                compile_driver('PianoPower', [source], destination=self.root, extra_flags=('-fno-caret-diagnostics',),
                               private=True, redact_diagnostics=True)
            self.assertNotIn(token, str(failure.exception))

    def test_mipps_local_header_takes_precedence_and_keeps_cache_private(self):
        repo = cloned_repo(self.root, ['tools', 'drivers'])
        build = runpy.run_path(str(repo / 'tools/build'))['ensure_driver_groups'].__globals__
        inputs = self.root / 'inputs'
        inputs.mkdir()
        base = build['power_version']()
        local = repo / 'drivers/soc/power/mipps_keys_local.h'
        local.write_text('// synthetic local')
        version = build['power_version']()
        self.assertNotEqual(version, base)
        self.assertTrue(build['_power_mipps_identity'](inputs).keyed)
        cache = dict(resolve=product_cache.resolve, restore_tree=Mock(return_value=None), store_tree=Mock())
        with patch.dict(build, product_cache_tools=lambda: cache, ensure_driver_compile_env=Mock(), in_container=Mock()):
            for external in (False, True):
                if external:
                    (inputs / local.name).write_text('// synthetic shadowed')
                self.assertEqual(build['power_version'](inputs), version)
                build['ensure_driver_groups'](self.root / str(external), inputs, {'power': version})
                for op in ('restore_tree', 'store_tree'):
                    self.assertTrue(cache[op].call_args.kwargs['private'])
                for call in build['in_container'].call_args_list:
                    self.assertNotIn('extra_mounts', call.kwargs)
                    if call.args[3] == '/project/drivers/soc/power/compile.py':
                        self.assertEqual(call.kwargs['extra_env'], ('PIANO_MIPPS_KEYS_MODE=repo',))
                    else:
                        self.assertNotIn('extra_env', call.kwargs)
        local.write_text('// changed local')
        self.assertNotEqual(build['power_version'](inputs), version)
        local.unlink()
        local.symlink_to(inputs / local.name)
        with self.assertRaisesRegex(ValueError, 'symlink'):
            build['power_version'](inputs)

    def test_mipps_late_arrival_cannot_change_verified_mount(self):
        snapshot = self.globals['_power_mipps_identity'](self.root)
        (self.root / 'mipps_keys_local.h').write_text('// late arrival')
        with patch.dict(self.globals, in_container=Mock()):
            with self.assertRaisesRegex(RuntimeError, 'selection changed'):
                self.globals['_build_power'](self.root / 'output', self.root, 'image', mipps_snapshot=snapshot)
            self.globals['in_container'].assert_not_called()

    def test_mipps_changes_abort_before_publishing_power(self):
        out = self.root / 'out'
        header = self.root / 'mipps_keys_local.h'
        stamp = self.globals['_driver_stamp'](out, 'power')
        cache = dict(resolve=product_cache.resolve, restore_tree=Mock(return_value=None), store_tree=Mock())
        for when in ('before', 'preparing', 'during'):
            with self.subTest(when=when):
                header.unlink(missing_ok=True)
                if when == 'during':
                    header.write_text('// original')
                versions = {'power': self.globals['power_version'](self.root)}

                def change(*args, **kwargs):
                    header.write_text('// changed')

                if when == 'before':
                    change()
                prepare = change if when == 'preparing' else Mock()
                build = Mock(side_effect=change)
                with patch.dict(self.globals, product_cache_tools=lambda: cache, ensure_driver_compile_env=prepare,
                                in_container=build), self.assertRaisesRegex(RuntimeError, 'Power inputs changed'):
                    self.globals['ensure_driver_groups'](out, self.root, versions)
                self.assertEqual(build.called, when == 'during')
                cache['store_tree'].assert_not_called()
                self.assertFalse(stamp.exists())

    def test_mipps_header_replaced_with_symlink_before_open_is_rejected(self):
        header = self.root / 'mipps_keys_local.h'
        header.write_bytes(b'A')
        target = self.root / 'target.h'
        target.write_bytes(b'B')
        open_file = os.open

        def swap(path, flags):
            self.assertEqual(path, header)
            header.unlink()
            header.symlink_to(target)
            return open_file(path, flags)

        with patch.object(os, 'open', swap), self.assertRaises(OSError) as failure:
            self.globals['_power_mipps_identity'](self.root)
        self.assertEqual(failure.exception.errno, errno.ELOOP)

    def test_mipps_reverting_a_header_during_compilation_does_not_publish(self):
        header = self.root / 'mipps_keys_local.h'
        header.write_bytes(b'A')
        out = self.root / 'out'
        versions = {'power': self.globals['power_version'](self.root)}
        cache = dict(resolve=product_cache.resolve, restore_tree=Mock(return_value=None), store_tree=Mock())
        for replace in (False, True):
            def change(_out, _inputs, _image, script, **kwargs):
                if script != '/project/drivers/soc/power/compile.py':
                    return
                before = header.stat()
                header.write_bytes(b'B')
                if replace:
                    other = self.root / 'replacement'
                    other.write_bytes(b'A')
                    other.replace(header)
                else:
                    header.write_bytes(b'A')
                    os.utime(header, ns=(before.st_atime_ns, before.st_mtime_ns + 1000000000))

            with self.subTest(replace=replace), patch.dict(
                    self.globals, product_cache_tools=lambda: cache, ensure_driver_compile_env=Mock(), in_container=change):
                with self.assertRaisesRegex(RuntimeError, 'Power inputs changed during compilation'):
                    self.globals['ensure_driver_groups'](out, self.root, versions)
                self.assertEqual(self.globals['power_version'](self.root), versions['power'])
                self.assertFalse(self.globals['_driver_stamp'](out, 'power').exists())
                cache['store_tree'].assert_not_called()

    def test_mipps_interrupted_build_invalidates_old_stamps(self):
        out = self.root / 'out'
        old = self.globals['power_version']()
        stamps = [self.globals['_driver_stamp'](out, group) for group in ('power', 'thermal')]
        stamps[0].parent.mkdir(parents=True)
        for stamp in stamps:
            stamp.write_text(old)
        header = self.root / 'mipps_keys_local.h'
        header.write_text('// synthetic')
        versions = {'power': self.globals['power_version'](self.root), 'thermal': 'new'}
        cache = dict(resolve=product_cache.resolve, restore_tree=Mock(return_value=None), store_tree=Mock())

        def interrupt(_out, _inputs, _image, script, *args, **kwargs):
            self.assertFalse(any(stamp.exists() for stamp in stamps))
            if script == '/project/drivers/soc/power/compile.py':
                raise InterruptedError

        with patch.dict(self.globals, product_cache_tools=lambda: cache, ensure_driver_compile_env=Mock(),
                        in_container=interrupt, _artifacts_present=lambda items: True):
            with self.assertRaises(InterruptedError):
                self.globals['ensure_driver_groups'](out, self.root, versions)
            cache['store_tree'].assert_not_called()
            header.unlink()
            cache['restore_tree'].reset_mock()
            cache['restore_tree'].return_value = {}
            self.globals['ensure_driver_groups'](out, self.root, {'power': old})
            cache['restore_tree'].assert_called_once()
            self.assertEqual(stamps[0].read_text(), old)

    def test_external_power_header_outside_shared_compile_cache(self):
        cache = self.root / 'cache'
        inputs = cache / 'compile-cache' / 'inputs'
        inputs.mkdir(parents=True)
        (inputs / 'mipps_keys_local.h').write_text('// synthetic')
        with patch.dict(os.environ, PIANO_BUILD_CACHE=str(cache)), patch.dict(self.globals, in_container=Mock()):
            with self.assertRaisesRegex(ValueError, 'MiPPS'):
                self.globals['_build_power'](self.root / 'output', inputs, 'image')
            self.globals['in_container'].assert_not_called()

    def test_mipps_rejects_external_header_under_linked_sdk(self):
        for pin in ('mac_sdk', 'sdk'):
            with self.subTest(pin=pin), patch.dict(self.globals, in_container=Mock()):
                sdk = self.root / pin
                inputs = sdk / 'inputs'
                inputs.mkdir(parents=True)
                (sdk / 'SDKSettings.json').write_text('{}')
                (inputs / self.globals['PIN'][pin]['directory']).symlink_to(sdk)
                (inputs / 'mipps_keys_local.h').write_text('// synthetic')
                with self.assertRaisesRegex(ValueError, 'MiPPS'):
                    self.globals['_build_power'](self.root / 'output', inputs, 'image')
                self.globals['in_container'].assert_not_called()
                argv = ['tools/build', 'graphics', '--inputs', str(inputs), '--output', str(self.root / 'output')]
                with patch.object(sys, 'argv', argv), patch.object(sys, 'stderr', io.StringIO()) as err, \
                        patch.dict(self.globals, _dispatch=Mock()), patch.dict(os.environ), self.assertRaises(SystemExit):
                    self.globals['main']()
                self.assertIn('MiPPS', err.getvalue())

    def test_mipps_rejects_inputs_under_any_shared_mount(self):
        out = self.root / 'output'
        repo = self.root / 'repo'
        with patch.dict(self.globals, REPO=repo, in_container=Mock(), product_cache_tools=Mock()):
            for shared in (out, repo):
                inputs = shared / 'inputs'
                inputs.mkdir(parents=True)
                (inputs / 'mipps_keys_local.h').write_text('// synthetic')
                alias = self.root / (shared.name + '-alias')
                alias.symlink_to(inputs)
                with self.assertRaisesRegex(ValueError, 'MiPPS'):
                    self.globals['_build_power'](out, alias, 'image')
                with self.assertRaisesRegex(ValueError, 'MiPPS'):
                    self.globals['ensure_driver_groups'](out, alias, {'thermal': 'v'})
            self.globals['in_container'].assert_not_called()
            self.globals['product_cache_tools'].assert_not_called()
        argv = ['tools/build', 'stage0', '--inputs', str(out / 'inputs'), '--output', str(out)]
        with patch.object(sys, 'argv', argv), patch.object(sys, 'stderr', io.StringIO()) as err, \
                patch.dict(self.globals, _dispatch=Mock()), patch.dict(os.environ), self.assertRaises(SystemExit):
            self.globals['main']()
        self.assertIn('MiPPS', err.getvalue())

    def test_driver_groups_table_drives_versions_artifacts_stamps_and_dispatch(self):
        self.assertIn('DriverGroup', self.globals)
        self.assertIn('DRIVER_GROUPS', self.globals)
        DriverGroup = self.globals['DriverGroup']
        groups = self.globals['DRIVER_GROUPS']
        names = [g.name for g in groups]
        self.assertEqual(len(names), len(set(names)))
        self.assertTrue(all(g.modules for g in groups))
        self.assertEqual(
            self.globals['DRIVER_MODULES'],
            {g.name: list(g.modules) for g in groups if not g.always_enabled},
        )
        # Register a synthetic custom group and verify the whole pipeline honors it with zero dispatch edits.
        out = self.root / 'out'
        inputs = self.root / 'inputs'
        out.mkdir()
        inputs.mkdir()
        built = []
        stored = []
        synth = DriverGroup(
            name='synth',
            modules=('SynthMod',),
            version_fn=lambda _inp: 'a' * 64,
            builder='custom',
            extra_artifacts=('SynthExtra.json',),
            always_enabled=True,
            custom_build=lambda o, i, img: (
                built.append((o, i, img)),
                (o / 'native-kexts/SynthMod').mkdir(parents=True, exist_ok=True),
                (o / 'native-kexts/SynthMod/SynthMod.o').write_bytes(b'obj'),
                (o / 'native-kexts/SynthMod.json').write_text('{}'),
                (o / 'native-kexts/SynthExtra.json').write_text('{}'),
            ),
        )
        orig_groups = self.globals['DRIVER_GROUPS']
        orig_by_name = self.globals['DRIVER_GROUP_BY_NAME']
        orig_env = self.globals['ensure_driver_compile_env']
        orig_stage = self.globals['stage_piano_firmware']
        orig_pc = self.globals['product_cache_tools']
        fake_pc = {
            'hash_paths': orig_pc()['hash_paths'],
            'resolve': lambda _inp: self.root / 'cache',
            'restore_tree': lambda *a, **kw: None,
            'store_tree': lambda _root, cat, key, items, **kw: stored.append((cat, key, [r for r, _ in items])),
        }
        try:
            self.globals['DRIVER_GROUPS'] = (*orig_groups, synth)
            self.globals['DRIVER_GROUP_BY_NAME'] = {**orig_by_name, 'synth': synth}
            self.globals['ensure_driver_compile_env'] = lambda *a, **kw: None
            self.globals['stage_piano_firmware'] = lambda *a, **kw: None
            self.globals['product_cache_tools'] = lambda: fake_pc

            versions = self.globals['driver_versions'](inputs)
            self.assertEqual(versions['synth'], 'a' * 64)
            self.assertEqual(self.globals['_driver_cache_category']('synth', False), 'drivers/synth')
            self.assertEqual(self.globals['_driver_stamp'](out, 'synth', False),
                             out / 'native-kexts/synth-inputs.sha256')
            self.assertEqual([r for r, _ in self.globals['_driver_artifacts'](out, 'synth', False)],
                             ['SynthMod', 'SynthMod.json', 'SynthExtra.json'])

            # Missing artifacts -> builds, writes stamp, stores cache.
            self.globals['ensure_driver_groups'](out, inputs, {'synth': 'a' * 64})
            self.assertEqual(len(built), 1)
            self.assertEqual((out / 'native-kexts/synth-inputs.sha256').read_text(), 'a' * 64)
            self.assertEqual(stored, [('drivers/synth', 'a' * 64, ['SynthMod', 'SynthMod.json', 'SynthExtra.json'])])

            # Current stamp + artifacts present -> reuses without rebuilding.
            self.globals['ensure_driver_groups'](out, inputs, {'synth': 'a' * 64})
            self.assertEqual(len(built), 1)

            # Missing object file even with matching stamp -> triggers rebuild.
            (out / 'native-kexts/SynthMod/SynthMod.o').unlink()
            self.globals['ensure_driver_groups'](out, inputs, {'synth': 'a' * 64})
            self.assertEqual(len(built), 2)

            # Failed build -> invalidates the old stamp and publishes no cache entry.
            def fail_build(*_a):
                raise RuntimeError('compile failed')
            failing = DriverGroup(
                name='synth', modules=('SynthMod',), version_fn=lambda _inp: 'b' * 64,
                builder='custom', extra_artifacts=('SynthExtra.json',),
                always_enabled=True, custom_build=fail_build,
            )
            self.globals['DRIVER_GROUP_BY_NAME'] = {**orig_by_name, 'synth': failing}
            with self.assertRaisesRegex(RuntimeError, 'compile failed'):
                self.globals['ensure_driver_groups'](out, inputs, {'synth': 'b' * 64})
            self.assertFalse((out / 'native-kexts/synth-inputs.sha256').exists())
            self.assertEqual(len(stored), 2)
        finally:
            self.globals['DRIVER_GROUPS'] = orig_groups
            self.globals['DRIVER_GROUP_BY_NAME'] = orig_by_name
            self.globals['ensure_driver_compile_env'] = orig_env
            self.globals['stage_piano_firmware'] = orig_stage
            self.globals['product_cache_tools'] = orig_pc

    def test_storage_common_and_ufs_prevent_cross_version_ro_rw_mixing(self):
        out = self.root / 'out'
        inputs = self.root / 'inputs'
        out.mkdir()
        inputs.mkdir()
        common_mods = ('ARMPlatformStandIn', 'NativeRamBlock', 'SoftwareAES', 'PianoBootMailbox')
        # Strict single ownership: no output path belongs to both storage-common and ufs.
        common_paths = {p.resolve() for _, p in self.globals['_driver_artifacts'](out, 'storage-common', False)}
        ufs_ro_paths = {p.resolve() for _, p in self.globals['_driver_artifacts'](out, 'ufs', False)}
        ufs_rw_paths = {p.resolve() for _, p in self.globals['_driver_artifacts'](out, 'ufs', True)}
        self.assertEqual(common_paths & ufs_ro_paths, set())
        self.assertEqual(common_paths & ufs_rw_paths, set())
        self.assertEqual(ufs_ro_paths & ufs_rw_paths, set())
        self.assertEqual(self.globals['_driver_cache_category']('storage-common', False), 'drivers/storage-common')
        self.assertEqual(self.globals['_driver_cache_category']('storage-common', True), 'drivers/storage-common')
        self.assertEqual(self.globals['_driver_cache_category']('ufs', False), 'drivers/ufs-ro')
        self.assertEqual(self.globals['_driver_cache_category']('ufs', True), 'drivers/ufs-rw')
        self.assertEqual(self.globals['_driver_stamp'](out, 'storage-common', True),
                         out / 'native-kexts/storage-common-inputs.sha256')
        self.assertEqual(self.globals['_driver_stamp'](out, 'ufs', False),
                         out / 'native-kexts/ufs-inputs.sha256')
        self.assertEqual(self.globals['_driver_stamp'](out, 'ufs', True),
                         out / 'persistent-kexts/ufs-inputs.sha256')

        ver_a, ver_b = 'a' * 64, 'b' * 64
        invocations = []

        def fake_in_container(_out, _inp, _img, script, *args):
            self.assertEqual(script, 'drivers.py')
            self.assertEqual(args[0], '--groups')
            groups = args[1].split(',')
            invocations.append(groups)
            for grp in groups:
                if grp == 'storage-common':
                    tag = current_tag['storage-common']
                    for mod in common_mods:
                        d = out / 'native-kexts' / mod
                        d.mkdir(parents=True, exist_ok=True)
                        (d / f'{mod}.o').write_text(f'{mod}:{tag}')
                        (out / 'native-kexts' / f'{mod}.json').write_text(json.dumps({'tag': tag}))
                elif grp == 'ufs-ro':
                    tag = current_tag['ufs']
                    d = out / 'native-kexts/NativeUfs'
                    d.mkdir(parents=True, exist_ok=True)
                    (d / 'NativeUfs.o').write_text(f'NativeUfs:ro:{tag}')
                    (out / 'native-kexts/NativeUfs.json').write_text(json.dumps({'mode': 'ro', 'tag': tag}))
                elif grp == 'ufs-rw':
                    tag = current_tag['ufs']
                    d = out / 'persistent-kexts/NativeUfs'
                    d.mkdir(parents=True, exist_ok=True)
                    (d / 'NativeUfs.o').write_text(f'NativeUfs:rw:{tag}')
                    (out / 'persistent-kexts/NativeUfs.json').write_text(json.dumps({'mode': 'rw', 'tag': tag}))
                else:
                    raise AssertionError(f'unexpected drivers.py group: {grp}')

        orig_env = self.globals['ensure_driver_compile_env']
        orig_stage = self.globals['stage_piano_firmware']
        orig_ic = self.globals['in_container']
        current_tag = {}
        try:
            self.globals['ensure_driver_compile_env'] = lambda *a, **kw: None
            self.globals['stage_piano_firmware'] = lambda *a, **kw: None
            self.globals['in_container'] = fake_in_container

            # 1. Build RO(A)
            current_tag.update({'storage-common': 'A', 'ufs': 'A'})
            self.globals['ensure_driver_groups'](out, inputs, {'storage-common': ver_a, 'ufs': ver_a}, persistent=False)
            self.assertEqual(invocations[-1], ['storage-common', 'ufs-ro'])

            # 2. Build RW(B): overwrites shared objects in native-kexts/ with B, writes persistent-kexts/NativeUfs with B,
            # and must leave native-kexts/NativeUfs at A.
            current_tag.update({'storage-common': 'B', 'ufs': 'B'})
            self.globals['ensure_driver_groups'](out, inputs, {'storage-common': ver_b, 'ufs': ver_b}, persistent=True)
            self.assertEqual(invocations[-1], ['storage-common', 'ufs-rw'])
            for mod in common_mods:
                self.assertEqual((out / 'native-kexts' / mod / f'{mod}.o').read_text(), f'{mod}:B')
            self.assertEqual((out / 'native-kexts/NativeUfs/NativeUfs.o').read_text(), 'NativeUfs:ro:A')
            self.assertEqual((out / 'persistent-kexts/NativeUfs/NativeUfs.o').read_text(), 'NativeUfs:rw:B')

            # 3. Return to RO(A): storage-common must be restored/rebuilt to A (never left at B).
            current_tag.update({'storage-common': 'A', 'ufs': 'A'})
            self.globals['ensure_driver_groups'](out, inputs, {'storage-common': ver_a, 'ufs': ver_a}, persistent=False)
            for mod in common_mods:
                self.assertEqual((out / 'native-kexts' / mod / f'{mod}.o').read_text(), f'{mod}:A')
                self.assertEqual(json.loads((out / 'native-kexts' / f'{mod}.json').read_text()), {'tag': 'A'})
            self.assertEqual((out / 'native-kexts/NativeUfs/NativeUfs.o').read_text(), 'NativeUfs:ro:A')
            self.assertEqual((out / 'persistent-kexts/NativeUfs/NativeUfs.o').read_text(), 'NativeUfs:rw:B')
            self.assertEqual((out / 'native-kexts/storage-common-inputs.sha256').read_text(), ver_a)
            self.assertEqual((out / 'native-kexts/ufs-inputs.sha256').read_text(), ver_a)
            self.assertEqual((out / 'persistent-kexts/ufs-inputs.sha256').read_text(), ver_b)
        finally:
            self.globals['ensure_driver_compile_env'] = orig_env
            self.globals['stage_piano_firmware'] = orig_stage
            self.globals['in_container'] = orig_ic

    def test_cross_directory_driver_includes_invalidate_cache_keys(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'userland', 'boot'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        by_name = build_mod['DRIVER_GROUP_BY_NAME']
        active_groups = set(build_mod['driver_versions']())

        inc_re = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.M)
        comment_re = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)

        common_inc = [
            'drivers/common/include',
            'drivers/common/irq',
            'drivers/common/smmu',
            'drivers/common/scm',
            'drivers/common/mdt',
            'drivers/common/fat',
            'drivers/common/rpmh',
            'drivers/common/hid',
            'drivers/common/log',
        ]
        staged_headers = {
            'Sm8750SmmuLock.h': 'drivers/common/smmu/Sm8750SmmuLock.h',
            'DramStage1.h': 'drivers/common/smmu/DramStage1.h',
            'LogLine.h': 'drivers/common/log/LogLine.h',
            'FrameTrace.h': 'drivers/soc/frametrace/FrameTrace.h',
            'GpuFrame.h': 'drivers/soc/gpu/GpuFrame.h',
        }
        group_inc = {
            'storage-common': ['drivers/common/crypto', 'drivers/common/boot-mailbox', *common_inc],
            'ufs': common_inc,
            'gpu': ['drivers/soc/gpu/Sm8750Gpu', 'drivers/soc/gpu/Sm8750Gpu/core',
                    'drivers/soc/gpu/Sm8750Gpu/adreno830', 'drivers/soc/gpu/Sm8750Gpu/adreno830/platform/sm8750',
                    'drivers/soc/gpu/Sm8750Gpu/kits/ArmSmmu4K', 'drivers/soc/gpu/Sm8750Gpu/kits/AdrenoPM4',
                    'drivers/soc/gpu/Sm8750Gpu/board', 'drivers/soc/gpu', *common_inc],
            'usb': ['drivers/soc/usb/Sm8750Dwc3', 'drivers/soc/usb/host/Sm8750UsbHost', 'drivers/soc/bluetooth',
                    'drivers/soc/power/Sm8750Power', *common_inc],
            'backlight': ['drivers/soc/display/dpu', 'drivers/soc/display', 'userland/gop-shot', *common_inc],
            'touch': ['drivers/board/piano/touch', *common_inc],
            'ir': ['drivers/board/piano/ir', *common_inc],
            'input': ['drivers/board/piano/input/PianoButtons', *common_inc],
            'thermal': ['drivers/soc/thermal', *common_inc],
            'policy': ['drivers/common/policy/Sm8750Policy', *common_inc],
            'video': ['drivers/soc/video', 'drivers/soc/video/vt', *common_inc],
            'sensors': ['drivers/soc/sensors/Sm8750Sensors', 'drivers/soc/sensors/Sm8750Rotate', *common_inc],
            'bluetooth': ['drivers/soc/bluetooth', 'drivers/soc/power/Sm8750Power', *common_inc],
            'wifi': ['drivers/soc/wifi/Sm8750Wifi', 'drivers/soc/wifi/Sm8750AirLink', 'drivers/soc/wifi/include', *common_inc],
            'audio': ['drivers/soc/audio', 'drivers/soc/audio/Sm8750Audio', 'drivers/soc/audio-output', 'drivers/soc/audio-input',
                      'drivers/soc/adsp', 'drivers/board/piano/audio', 'drivers/soc/power/Sm8750Power', *common_inc],
            'power': ['drivers/soc/power', 'drivers/soc/power/protocol', 'drivers/soc/power/Sm8750Power',
                      'drivers/soc/power/pump', 'drivers/board/piano/pen-charger', 'drivers/common/tlmm', *common_inc],
            'keyboard': ['drivers/board/piano/keyboard', *common_inc],
            'torch': ['drivers/soc/torch', *common_inc],
            'virt': ['drivers/soc/virt', *common_inc],
            'dp': ['drivers/soc/dp', *common_inc],
            'camera': ['drivers/soc/camera/piano/PianoCamera', 'drivers/common/include',
                       'drivers/soc/camera/piano', 'drivers/common/rpmh',
                       'drivers/soc/camera/piano/include',
                       'drivers/soc/power/Sm8750Power', 'drivers/common/smmu', 'drivers/common/log'],
        }
        group_prefixes = (
            ('drivers/soc/ufs/', 'ufs'),
            ('drivers/common/ramblock/', 'storage-common'),
            ('drivers/common/platform/', 'storage-common'),
            ('drivers/common/crypto/', 'storage-common'),
            ('drivers/common/boot-mailbox/', 'storage-common'),
            ('drivers/soc/gpu/', 'gpu'),
            ('drivers/soc/usb/', 'usb'),
            ('drivers/board/piano/backlight/', 'backlight'),
            ('drivers/soc/display/', 'backlight'),
            ('drivers/board/piano/touch/', 'touch'),
            ('drivers/board/piano/ir/', 'ir'),
            ('drivers/board/piano/input/', 'input'),
            ('drivers/soc/thermal/', 'thermal'),
            ('drivers/common/policy/', 'policy'),
            ('drivers/soc/video/', 'video'),
            ('drivers/soc/sensors/', 'sensors'),
            ('drivers/soc/bluetooth/', 'bluetooth'),
            ('drivers/soc/wifi/', 'wifi'),
            ('drivers/soc/audio/', 'audio'),
            ('drivers/soc/audio-output/', 'audio'),
            ('drivers/soc/audio-input/', 'audio'),
            ('drivers/soc/adsp/', 'audio'),
            ('drivers/board/piano/audio/', 'audio'),
            ('drivers/soc/power/', 'power'),
            ('drivers/board/piano/pen-charger/', 'power'),
            ('drivers/board/piano/keyboard/', 'keyboard'),
            ('drivers/soc/torch/', 'torch'),
            ('drivers/soc/virt/', 'virt'),
            ('drivers/soc/dp/', 'dp'),
            ('drivers/soc/camera/', 'camera'),
        )

        def group_of(rel_str):
            for prefix, grp in group_prefixes:
                if rel_str.startswith(prefix):
                    return grp
            return None

        def resolve_include(src_path, inc, grp):
            cand = (src_path.parent / inc).resolve()
            if cand.is_file() and cand.is_relative_to(repo):
                return cand.relative_to(repo).as_posix()
            for inc_dir in group_inc.get(grp, ()):
                cand = (repo / inc_dir / inc).resolve()
                if cand.is_file() and cand.is_relative_to(repo):
                    return cand.relative_to(repo).as_posix()
            return staged_headers.get(inc)

        target_groups = {}
        for path in sorted((repo / 'drivers').rglob('*')):
            if not path.is_file() or path.suffix not in ('.c', '.cc', '.cpp', '.h', '.hpp', '.inc'):
                continue
            rel = path.relative_to(repo).as_posix()
            if any(part in ('tests', 'Test', 'test') for part in path.relative_to(repo).parts):
                continue
            if 'PianoCharging/' in rel or rel == 'drivers/board/piano/ir/upstream/PianoIR/PianoIR.cpp':
                continue
            grp = group_of(rel)
            if grp not in active_groups:
                continue
            seen = {rel}
            queue = [path]
            while queue:
                cur = queue.pop()
                stripped = comment_re.sub('', cur.read_text(encoding='utf-8', errors='replace'))
                for _, inc in inc_re.findall(stripped):
                    tgt = resolve_include(cur, inc, grp)
                    if not tgt or tgt in seen:
                        continue
                    seen.add(tgt)
                    if group_of(tgt) != grp:
                        target_groups.setdefault(tgt, {}).setdefault(grp, []).append(rel)
                    queue.append(repo / tgt)

        for required in (
            'drivers/common/geni/GeniSerial.h',
            'drivers/common/rpmh/CmdDb.h',
            'drivers/common/tlmm/Sm8750TlmmPins.h',
            'drivers/common/tlmm/Sm8750TimedI2c.h',
            'drivers/soc/gpu/GpuFrame.h',
            'drivers/common/include/SurfacePixels.h',
            'drivers/common/include/Sm8750SpmiObserverCore.h',
        ):
            self.assertIn(required, target_groups, f'Expected cross-directory header {required} to be discovered')

        base = {grp: by_name[grp].version_fn(None) for grp in active_groups}
        missing = []
        for tgt, grp_map in sorted(target_groups.items()):
            hdr = repo / tgt
            orig = hdr.read_bytes()
            try:
                hdr.write_bytes(orig + b'\n')
                for grp, srcs in sorted(grp_map.items()):
                    if by_name[grp].version_fn(None) == base[grp]:
                        missing.append((grp, tgt, sorted(set(srcs))))
            finally:
                hdr.write_bytes(orig)

        self.assertEqual(
            missing, [],
            'Cross-directory headers did not invalidate dependent build cache keys: '
            + ', '.join(f'{grp} <- {tgt} (via {srcs[0]})' for grp, tgt, srcs in missing),
        )

    def test_wave1_inputs_invalidate_cache_keys(self):
        repo = cloned_repo(self.root, ['tools', 'drivers', 'userland', 'kernel', 'boards'])
        build_mod = runpy.run_path(str(repo / 'tools/build'))
        audio_mod = runpy.run_path(str(repo / 'tools/build-support/audio.py'))
        wifi_mod = runpy.run_path(str(repo / 'tools/build-support/wifi.py'))
        util_mod = runpy.run_path(str(repo / 'tools/build-support/utilities.py'))
        by_name = build_mod['DRIVER_GROUP_BY_NAME']

        checks = [
            ('wifi', 'drivers/soc/wifi/Sm8750Wifi/WifiIrq.h', lambda: wifi_mod['kext_version']()),
            ('audio', 'drivers/board/piano/audio/AudioVa.h', lambda: audio_mod['version']()),
            ('audio', 'drivers/board/piano/audio/AudioVa.c', lambda: audio_mod['version']()),
            ('audio', 'drivers/soc/audio-input/CaptureHardware.h', lambda: audio_mod['version']()),
            ('compiler-inputs-irq', 'drivers/common/irq/Sm8750Irq.h', lambda: by_name['backlight'].version_fn(None)),
            ('backlight', 'drivers/soc/display/Sm8750Dpu/DpuSmmu.h', lambda: by_name['backlight'].version_fn(None)),
            ('gpu', 'drivers/soc/frametrace/FrameTrace.h', lambda: by_name['gpu'].version_fn(None)),
            ('gpu', 'drivers/soc/gpu/Sm8750Gpu/adreno830/A830Rings.cpp', lambda: by_name['gpu'].version_fn(None)),
            ('gpu', 'drivers/soc/gpu/Sm8750Gpu/adreno830/A830Rings.h', lambda: by_name['gpu'].version_fn(None)),
            ('gpu', 'drivers/soc/gpu/Sm8750Gpu/core/GpuWindows.cpp', lambda: by_name['gpu'].version_fn(None)),
            ('gpu', 'drivers/common/include/AppleARMIODevice.h', lambda: by_name['gpu'].version_fn(None)),
            ('backlight', 'drivers/soc/frametrace/FrameTrace.h', lambda: by_name['backlight'].version_fn(None)),
            ('utilities', 'drivers/soc/frametrace/FrameTrace.h', lambda: util_mod['version']()),
            ('keyboard', 'drivers/board/piano/keyboard/Wn8030Piano.h', lambda: by_name['keyboard'].version_fn(None)),
            ('keyboard', 'drivers/board/piano/keyboard/CoverPower.h', lambda: by_name['keyboard'].version_fn(None)),
            ('video', 'drivers/soc/video/VideoZeroCopy.h', lambda: by_name['video'].version_fn(None)),
            ('video', 'drivers/soc/video/vt/Sm8750VideoVTContract.h', lambda: by_name['video'].version_fn(None)),
            ('utilities', 'drivers/soc/video/vt/Sm8750VideoVTContract.h', lambda: util_mod['version']()),
            ('storage-common', 'drivers/common/platform/KeyStoreStandIn.cpp', lambda: by_name['storage-common'].version_fn(None)),
            ('torch', 'drivers/soc/torch/Sm8750Torch.cpp', lambda: by_name['torch'].version_fn(None)),
            ('virt', 'drivers/soc/virt/GunyahRm.cpp', lambda: by_name['virt'].version_fn(None)),
            ('usb', 'drivers/soc/usb/host/data/usb-xhci/abi-26C62-mac17j.json', lambda: by_name['usb'].version_fn(None)),
            ('usb', 'drivers/soc/usb/host/tooling/k27/xhci-abi.py', lambda: by_name['usb'].version_fn(None)),
            ('collection-link', 'kernel/config/desktop-kc-keep.txt', lambda: build_mod['collection_link_version'](False, '0' * 64, {})),
            ('utilities', 'userland/bench/FrameTraceAnalyze.h', lambda: util_mod['version']()),
            ('utilities', 'userland/camera-extension/PianoCameraExtension.m', lambda: util_mod['version']()),
            ('utilities', 'userland/torch/main.c', lambda: util_mod['version']()),
            ('utilities', 'userland/virt/piano-virt.c', lambda: util_mod['version']()),
            ('utilities', 'drivers/soc/virt/Sm8750GunyahClient.h', lambda: util_mod['version']()),
        ]
        for label, rel, key_fn in checks:
            with self.subTest(label=label, path=rel):
                target = repo / rel
                orig = target.read_bytes()
                before = key_fn()
                try:
                    target.write_bytes(orig + b'\n')
                    self.assertNotEqual(key_fn(), before, f'{label} key ignored edits to {rel}')
                finally:
                    target.write_bytes(orig)

        # audio.py also tracks newly added audio-input headers and .inc files, and binds relative paths.
        base_audio = audio_mod['version']()
        for new_rel in ('drivers/soc/audio-input/ExtraCapture.h', 'drivers/board/piano/audio/ExtraTable.inc'):
            extra = repo / new_rel
            with self.subTest(audio_new=new_rel):
                try:
                    extra.write_text('// test\n')
                    # Clear git ls-files cache inside cloned repo's product_cache module.
                    audio_fresh = runpy.run_path(str(repo / 'tools/build-support/audio.py'))
                    self.assertNotEqual(audio_fresh['version'](), base_audio, f'audio key ignored new file {new_rel}')
                finally:
                    extra.unlink(missing_ok=True)


class BootPublicationTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.build_ns = runpy.run_path(str(REPO / 'tools/build'))
        self.pack_ns = runpy.run_path(str(REPO / 'tools/installer-pack'))

    def test_mipps_boot_publication_protects_stages_batches_and_copies(self):
        out = self.root / 'out'
        out.mkdir()
        inputs = self.root / 'inputs'
        inputs.mkdir()
        header = inputs / 'mipps_keys_local.h'
        header.write_text('// synthetic')
        pack = self.build_ns['pack_boot']
        filename = 'boot-esp.img'

        def fake_pack(_image, _command, *, mounts, **kwargs):
            self.assertIn('PIANO_PRIVATE_BOOT=1', kwargs['env'])
            stage = Path(next(m.split(':')[0] for m in mounts if m.endswith(':/boot-output')))
            for name in ('BOOT.BIN', filename):
                (stage / name).write_bytes(b'synthetic')
                (stage / name).chmod(0o644)
            header.unlink()

        with patch.dict(pack.__globals__, linux_release=Mock(return_value={'dtb': b''}), container_image=Mock()), \
                patch.dict(pack.__globals__['_HOST_ENV'], docker_run=fake_pack), redirect_stdout(io.StringIO()):
            (out / 'kernelcollection.link-version').write_text('version keyed')
            pack(out, inputs, None, None, esp=True, collection_ver='version', private=True)
        batch = out / 'boot-products/current'
        stage = self.root / 'stage'
        stage.mkdir()
        for name in ('BOOT.BIN', filename):
            for parent in (out, batch):
                self.assertEqual((parent / name).stat().st_mode & 0o777, 0o400)
            (batch / name).chmod(0o444)
            (stage / name).write_bytes(b'synthetic')
        manifest = batch / 'manifest.json'
        revision = json.loads(manifest.read_text()).get('revision')
        publish = self.build_ns['publish_boot']
        publish(stage, out, filename, True, revision=revision, private=True)
        for name in ('BOOT.BIN', filename):
            for parent in (stage, out, batch):
                self.assertEqual((parent / name).stat().st_mode & 0o777, 0o400)
        self.assertEqual(manifest.stat().st_mode & 0o777, 0o444)
        (stage / 'boot.img').write_bytes(b'embedded')
        publish(stage, out, 'boot.img', False, private=True)
        self.assertEqual((out / 'boot.img').stat().st_mode & 0o777, 0o400)

    def test_publish_boot_creates_immutable_batch_and_rejects_mixed_pair(self):
        publish_boot = self.build_ns['publish_boot']
        find_boot_manifest = self.pack_ns['find_boot_manifest']
        verify_boot_batch = self.pack_ns['verify_boot_batch']

        out = self.root / 'out'
        out.mkdir()
        filename = 'boot-esp-persistent.img'

        stage1 = self.root / 'stage1'
        stage1.mkdir()
        (stage1 / 'BOOT.BIN').write_bytes(b'payload-v1')
        (stage1 / filename).write_bytes(b'image-v1')
        published1 = publish_boot(stage1, out, filename, esp=True, revision='rev111')
        self.assertEqual(published1, out / filename)
        self.assertEqual((out / 'BOOT.BIN').read_bytes(), b'payload-v1')
        self.assertEqual((out / filename).read_bytes(), b'image-v1')

        current = out / 'boot-products/current'
        self.assertTrue(current.is_symlink())
        target1 = os.readlink(current)
        self.assertFalse(os.path.isabs(target1))
        batch1 = out / 'boot-products' / target1
        self.assertTrue(batch1.is_dir())
        m1_path = batch1 / 'manifest.json'
        m1 = json.loads(m1_path.read_text(encoding='utf-8'))
        self.assertEqual(m1['format'], 1)
        self.assertEqual(m1['build_id'], target1)
        self.assertEqual(m1['revision'], 'rev111')
        self.assertEqual(m1['payload_filename'], 'BOOT.BIN')
        self.assertEqual(m1['image_filename'], filename)
        self.assertEqual(m1['files']['BOOT.BIN'], {
            'sha256': hashlib.sha256(b'payload-v1').hexdigest(),
            'size': len(b'payload-v1'),
        })
        self.assertEqual(m1['files'][filename], {
            'sha256': hashlib.sha256(b'image-v1').hexdigest(),
            'size': len(b'image-v1'),
        })
        for name in ('BOOT.BIN', filename, 'manifest.json'):
            self.assertEqual((batch1 / name).stat().st_mode & 0o777, 0o444)

        found1 = find_boot_manifest(out / 'BOOT.BIN', out / filename)
        self.assertEqual(found1, current / 'manifest.json')
        verify_boot_batch(found1, out / 'BOOT.BIN', out / filename)

        # Publish batch 2; batch 1 remains immutable and intact.
        stage2 = self.root / 'stage2'
        stage2.mkdir()
        (stage2 / 'BOOT.BIN').write_bytes(b'payload-v2')
        (stage2 / filename).write_bytes(b'image-v2')
        publish_boot(stage2, out, filename, esp=True, revision='rev222')
        target2 = os.readlink(current)
        self.assertNotEqual(target2, target1)
        batch2 = out / 'boot-products' / target2
        self.assertEqual((batch1 / 'BOOT.BIN').read_bytes(), b'payload-v1')
        self.assertEqual((batch1 / filename).read_bytes(), b'image-v1')
        self.assertEqual((batch2 / 'BOOT.BIN').read_bytes(), b'payload-v2')
        self.assertEqual((batch2 / filename).read_bytes(), b'image-v2')
        verify_boot_batch(find_boot_manifest(out / 'BOOT.BIN', out / filename), out / 'BOOT.BIN', out / filename)

        # Direct batch directory invocation also locates and validates sibling manifest.json.
        self.assertEqual(find_boot_manifest(batch1 / 'BOOT.BIN', batch1 / filename), batch1 / 'manifest.json')
        verify_boot_batch(batch1 / 'manifest.json', batch1 / 'BOOT.BIN', batch1 / filename)

        # Simulated crash leaving top-level BOOT.BIN from batch 2 and image from batch 1:
        # boot-products/current still points atomically to complete consistent batch 2,
        # and batch consistency validation rejects the mixed top-level pair.
        (out / filename).unlink()
        shutil.copyfile(batch1 / filename, out / filename)
        self.assertEqual((out / 'BOOT.BIN').read_bytes(), b'payload-v2')
        self.assertEqual((out / filename).read_bytes(), b'image-v1')
        self.assertEqual((current / 'BOOT.BIN').read_bytes(), b'payload-v2')
        self.assertEqual((current / filename).read_bytes(), b'image-v2')
        with self.assertRaisesRegex(ValueError, 'Boot batch mismatch'):
            verify_boot_batch(find_boot_manifest(out / 'BOOT.BIN', out / filename), out / 'BOOT.BIN', out / filename)
        with self.assertRaisesRegex(ValueError, 'Boot batch mismatch'):
            verify_boot_batch(batch1 / 'manifest.json', batch2 / 'BOOT.BIN', batch1 / filename)

        # Standalone directory with no manifest returns None cleanly.
        standalone = self.root / 'standalone'
        standalone.mkdir()
        (standalone / 'BOOT.BIN').write_bytes(b'solo-payload')
        (standalone / 'uefi-esp.img').write_bytes(b'solo-image')
        self.assertIsNone(find_boot_manifest(standalone / 'BOOT.BIN', standalone / 'uefi-esp.img'))

        # Dangling boot-products/current symlink fails closed instead of skipping validation.
        (out / 'boot-products/current').unlink()
        (out / 'boot-products/current').symlink_to('missing-batch')
        with self.assertRaisesRegex(ValueError, 'manifest is missing or unreadable'):
            find_boot_manifest(out / 'BOOT.BIN', out / filename)

        # Immutable batch files and top-level compatibility files use distinct inodes (never shared hardlinks).
        self.assertNotEqual((batch2 / 'BOOT.BIN').stat().st_ino, (out / 'BOOT.BIN').stat().st_ino)
        # Sanitized revision prefix collisions still produce distinct build_ids.
        sr1, sr2 = self.root / 'sr1', self.root / 'sr2'
        sr1.mkdir()
        sr2.mkdir()
        (sr1 / 'BOOT.BIN').write_bytes(b'same-p')
        (sr1 / filename).write_bytes(b'same-i')
        (sr2 / 'BOOT.BIN').write_bytes(b'same-p')
        (sr2 / filename).write_bytes(b'same-i')
        publish_boot(sr1, out, filename, esp=True, revision='a/b')
        id_ab = os.readlink(current)
        self.assertNotEqual((out / 'boot-products' / id_ab / filename).stat().st_ino, (out / filename).stat().st_ino)
        publish_boot(sr2, out, filename, esp=True, revision='a:b')
        id_colon = os.readlink(current)
        self.assertNotEqual(id_ab, id_colon)

        # Publishing more batches prunes older non-current batches while keeping current + 2 recent.
        for idx in range(4):
            sb = self.root / f'prune-{idx}'
            sb.mkdir()
            (sb / 'BOOT.BIN').write_bytes(f'p-{idx}'.encode())
            (sb / filename).write_bytes(f'i-{idx}'.encode())
            publish_boot(sb, out, filename, esp=True, revision=f'r{idx}')
        remaining = [p.name for p in (out / 'boot-products').iterdir() if p.is_dir() and not p.is_symlink()]
        self.assertLessEqual(len(remaining), 3)
        self.assertIn(os.readlink(current), remaining)

        # Unrelated sibling manifest.json is ignored rather than causing false failures.
        unrelated = self.root / 'unrelated'
        unrelated.mkdir()
        (unrelated / 'BOOT.BIN').write_bytes(b'solo-p')
        (unrelated / 'uefi-esp.img').write_bytes(b'solo-i')
        (unrelated / 'manifest.json').write_text(json.dumps({'format': 2, 'layout': 'macos'}))
        self.assertIsNone(find_boot_manifest(unrelated / 'BOOT.BIN', unrelated / 'uefi-esp.img'))

        # Missing manifest inside boot-products/<id>/ fails closed.
        missing_dir = out / 'boot-products/incomplete-batch'
        missing_dir.mkdir(parents=True)
        (missing_dir / 'BOOT.BIN').write_bytes(b'x')
        (missing_dir / filename).write_bytes(b'y')
        with self.assertRaisesRegex(ValueError, 'manifest is missing or unreadable'):
            find_boot_manifest(missing_dir / 'BOOT.BIN', missing_dir / filename)

        # verify_boot_batch rejects bool format/size, negative size, traversal names, duplicate names, and bad sha256.
        p_ok = self.root / 'p.bin'
        i_ok = self.root / 'i.img'
        p_ok.write_bytes(b'pp')
        i_ok.write_bytes(b'ii')
        p_sha = hashlib.sha256(b'pp').hexdigest()
        i_sha = hashlib.sha256(b'ii').hexdigest()
        bad_m = self.root / 'bad-manifest.json'
        for bad_obj in (
            {'format': True, 'payload_filename': 'BOOT.BIN', 'image_filename': filename,
             'files': {'BOOT.BIN': {'size': 2, 'sha256': p_sha}, filename: {'size': 2, 'sha256': i_sha}}},
            {'format': 1, 'payload_filename': 'BOOT.BIN', 'image_filename': filename,
             'files': {'BOOT.BIN': {'size': True, 'sha256': p_sha}, filename: {'size': 2, 'sha256': i_sha}}},
            {'format': 1, 'payload_filename': 'BOOT.BIN', 'image_filename': filename,
             'files': {'BOOT.BIN': {'size': -1, 'sha256': p_sha}, filename: {'size': 2, 'sha256': i_sha}}},
            {'format': 1, 'payload_filename': '../BOOT.BIN', 'image_filename': filename,
             'files': {'../BOOT.BIN': {'size': 2, 'sha256': p_sha}, filename: {'size': 2, 'sha256': i_sha}}},
            {'format': 1, 'payload_filename': 'SAME', 'image_filename': 'SAME',
             'files': {'SAME': {'size': 2, 'sha256': p_sha}}},
            {'format': 1, 'payload_filename': 'BOOT.BIN', 'image_filename': filename,
             'files': {'BOOT.BIN': {'size': 2, 'sha256': p_sha.upper()}, filename: {'size': 2, 'sha256': i_sha}}},
        ):
            bad_m.write_text(json.dumps(bad_obj))
            with self.assertRaises(ValueError):
                verify_boot_batch(bad_m, p_ok, i_ok)

    def test_installer_pack_cli_rejects_mixed_boot_batch(self):
        layout_mod = runpy.run_path(str(REPO / 'tools/installer/layout.py'))
        out = self.root / 'out'
        out.mkdir()
        esp_files = self.root / 'esp-files'
        (esp_files / 'EFI/UniXNU').mkdir(parents=True)
        (esp_files / 'EFI/UniXNU/UniXNU.efi').write_bytes(b'efi')
        disk = self.root / 'disk.img'
        size_bytes = layout_mod['disk_capacity_mib']('macos') * 1024 * 1024
        with disk.open('wb') as stream:
            stream.truncate(size_bytes)
        seed = struct.pack('<8sIIQQ', b'DBRDISK1', 1, 4096, size_bytes, 0)
        payload1 = struct.pack('<4I1024s', 0, 0, len(seed), 0, b'') + seed
        payload2 = struct.pack('<4I1024s', 0, 0, len(seed), 1, b'') + seed
        filename = 'boot-esp-persistent.img'
        publish_boot = self.build_ns['publish_boot']

        s1 = self.root / 's1'
        s1.mkdir()
        (s1 / 'BOOT.BIN').write_bytes(payload1)
        (s1 / filename).write_bytes(b'img-v1')
        publish_boot(s1, out, filename, esp=True)
        b1_image = out / 'boot-products' / os.readlink(out / 'boot-products/current') / filename

        s2 = self.root / 's2'
        s2.mkdir()
        (s2 / 'BOOT.BIN').write_bytes(payload2)
        (s2 / filename).write_bytes(b'img-v2')
        publish_boot(s2, out, filename, esp=True)

        # Simulate mixed top-level pair: batch-2 BOOT.BIN + batch-1 boot image.
        (out / filename).unlink()
        shutil.copyfile(b1_image, out / filename)
        stage0 = self.root / 'stage0.bin'
        stage0.write_bytes(b's0')
        installer_img = self.root / 'installer.img'
        installer_img.write_bytes(b'inst')
        pack_out = self.root / 'pack-out'
        res = subprocess.run([
            sys.executable, str(REPO / 'tools/installer-pack'),
            '--native', '--inputs', str(self.root), '--output', str(pack_out),
            '--layout', 'macos', '--version', '0.0.0-test', '--disk', str(disk),
            '--root-code-sha256', 'c' * 64,
            '--payload', str(out / 'BOOT.BIN'), '--uefi-esp', str(out / filename),
            '--esp-files', str(esp_files), '--stage0', str(stage0),
            '--installer-image', str(installer_img),
        ], capture_output=True, text=True)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn('Boot batch mismatch', res.stderr)

    def test_publish_boot_rolls_back_current_and_payload_on_second_replace_failure(self):
        publish_boot = self.build_ns['publish_boot']
        out = self.root / 'rollback-out'
        out.mkdir()
        filename = 'boot-esp-persistent.img'
        current = out / 'boot-products/current'

        # Publish initial batch A.
        stage_a = self.root / 'stage-a'
        stage_a.mkdir()
        (stage_a / 'BOOT.BIN').write_bytes(b'payload-a')
        (stage_a / filename).write_bytes(b'image-a')
        publish_boot(stage_a, out, filename, esp=True, revision='revA')
        batch_a = os.readlink(current)

        # Fail replacing the second top-level file (output/<filename>) while publishing batch B.
        stage_b = self.root / 'stage-b'
        stage_b.mkdir()
        (stage_b / 'BOOT.BIN').write_bytes(b'payload-b')
        (stage_b / filename).write_bytes(b'image-b')
        real_replace = Path.replace
        target_image = out / filename

        def fail_second_replace(src, dst):
            if Path(dst) == target_image:
                raise OSError(28, 'No space left on device')
            return real_replace(src, dst)

        with patch.object(Path, 'replace', fail_second_replace), \
             self.assertRaisesRegex(OSError, 'No space left on device'):
            publish_boot(stage_b, out, filename, esp=True, revision='revB')

        # Both top-level files and boot-products/current must remain atomically on batch A.
        self.assertEqual(os.readlink(current), batch_a)
        self.assertEqual((out / 'BOOT.BIN').read_bytes(), b'payload-a')
        self.assertEqual((out / filename).read_bytes(), b'image-a')
        self.assertEqual((current / 'BOOT.BIN').read_bytes(), b'payload-a')
        self.assertEqual((current / filename).read_bytes(), b'image-a')

        # When there was no previous current symlink, rollback must unlink current and top-level files.
        fresh = self.root / 'rollback-fresh'
        fresh.mkdir()
        fresh_current = fresh / 'boot-products/current'
        fresh_image = fresh / filename

        def fail_fresh_replace(src, dst):
            if Path(dst) == fresh_image:
                raise OSError(5, 'Input/output error')
            return real_replace(src, dst)

        with patch.object(Path, 'replace', fail_fresh_replace), \
             self.assertRaisesRegex(OSError, 'Input/output error'):
            publish_boot(stage_b, fresh, filename, esp=True, revision='revB')

        self.assertFalse(fresh_current.exists() or fresh_current.is_symlink())
        self.assertFalse((fresh / 'BOOT.BIN').exists())
        self.assertFalse(fresh_image.exists())

    def test_pin_boot_batch_uses_immutable_paths_across_top_level_mutation(self):
        publish_boot = self.build_ns['publish_boot']
        pin_boot_batch = self.build_ns['_pin_boot_batch']
        find_boot_manifest = self.pack_ns['find_boot_manifest']
        verify_boot_batch = self.pack_ns['verify_boot_batch']
        pin_boot_batch_paths = self.pack_ns['pin_boot_batch_paths']

        out = self.root / 'pin-out'
        out.mkdir()
        filename = 'boot-esp-persistent.img'
        stage_a = self.root / 'pin-stage-a'
        stage_a.mkdir()
        (stage_a / 'BOOT.BIN').write_bytes(b'payload-immutable-a')
        (stage_a / filename).write_bytes(b'image-immutable-a')
        publish_boot(stage_a, out, filename, esp=True, revision='revA')

        batch_id = os.readlink(out / 'boot-products/current')
        batch_dir = (out / 'boot-products' / batch_id).resolve()

        # Resolving from mutable top-level paths pins to the immutable batch directory.
        manifest = find_boot_manifest(out / 'BOOT.BIN', out / filename).resolve()
        data = verify_boot_batch(manifest, out / 'BOOT.BIN', out / filename)
        pinned_payload, pinned_image = pin_boot_batch_paths(
            manifest, data,
            verified_payload=out / 'BOOT.BIN', verified_uefi_esp=out / filename,
        )
        self.assertEqual(pinned_payload, batch_dir / 'BOOT.BIN')
        self.assertEqual(pinned_image, batch_dir / filename)

        # tools/build _pin_boot_batch resolves the exact same immutable batch files.
        bp, bi = pin_boot_batch(out / 'BOOT.BIN', out / filename)
        self.assertEqual((bp, bi), (batch_dir / 'BOOT.BIN', batch_dir / filename))

        # Mutating top-level files after resolution must not alter the pinned immutable batch.
        (out / 'BOOT.BIN').chmod(0o644)
        (out / filename).chmod(0o644)
        (out / 'BOOT.BIN').write_bytes(b'mutated-payload')
        (out / filename).write_bytes(b'mutated-image')
        self.assertEqual(pinned_payload.read_bytes(), b'payload-immutable-a')
        self.assertEqual(pinned_image.read_bytes(), b'image-immutable-a')

        # Standalone inputs without boot-products return unchanged.
        solo = self.root / 'pin-solo'
        solo.mkdir()
        (solo / 'BOOT.BIN').write_bytes(b'solo-p')
        (solo / 'uefi-esp.img').write_bytes(b'solo-i')
        self.assertEqual(
            pin_boot_batch(solo / 'BOOT.BIN', solo / 'uefi-esp.img'),
            (solo / 'BOOT.BIN', solo / 'uefi-esp.img'),
        )

    def test_compiler_inputs_extracted_from_audio(self):
        build_text = (REPO / 'tools/build').read_text(encoding='utf-8')
        self.assertNotIn("audio_tools()['compiler_inputs']", build_text)
        wifi_text = (REPO / 'tools/build-support/wifi.py').read_text(encoding='utf-8')
        self.assertNotIn('audio.py', wifi_text)

        repo = cloned_repo(self.root, ['tools', 'drivers', 'kernel'])
        ci_path = repo / 'tools/build-support/compiler_inputs.py'
        audio_path = repo / 'tools/build-support/audio.py'
        ci_mod = runpy.run_path(str(ci_path))
        audio_mod = runpy.run_path(str(audio_path))
        build_mod = runpy.run_path(str(repo / 'tools/build'))

        for sym in ('KERNEL_BUILD_KEYS', 'DRIVER_GROUP_FUNCTIONS', 'ALL_SCOPED_FUNCTIONS'):
            self.assertEqual(audio_mod[sym], ci_mod[sym], f'audio.py mismatch for {sym}')
        for fn in ('drivers_py_digest', 'is_kernel_abi_patch', 'hash_kernel_abi_patches', 'compiler_inputs'):
            self.assertTrue(callable(audio_mod[fn]), f'audio.py missing callable re-export {fn}')

        # Group-scoped digests are deterministic and consistent between compiler_inputs.py and audio.py.
        for grp in ('gpu', 'usb', 'storage-common', 'ufs', 'wifi', 'audio'):
            d1 = ci_mod['compiler_inputs'](grp)
            d2 = audio_mod['compiler_inputs'](grp)
            self.assertEqual(d1, d2, f'{grp} digest differs between compiler_inputs.py and audio.py')

        # Modifying compiler_inputs.py itself invalidates compiler_inputs(group) and driver versions.
        base_ci = {grp: ci_mod['compiler_inputs'](grp) for grp in ('gpu', 'usb', 'storage-common', 'ufs', 'audio')}
        base_drivers = build_mod['driver_versions']()
        orig_ci = ci_path.read_text(encoding='utf-8')
        ci_path.write_text(orig_ci + '\n# cache key probe\n', encoding='utf-8')
        after_ci = build_mod['driver_versions']()
        for grp, digest_val in base_ci.items():
            self.assertNotEqual(ci_mod['compiler_inputs'](grp), digest_val, f'{grp} missed compiler_inputs.py edit')
        for grp, ver in base_drivers.items():
            self.assertNotEqual(after_ci[grp], ver, f'{grp} driver version missed compiler_inputs.py edit')
        ci_path.write_text(orig_ci, encoding='utf-8')
        self.assertEqual(build_mod['driver_versions'](), base_drivers)

        # Modifying audio.py invalidates audio only, not unrelated driver groups.
        orig_audio = audio_path.read_text(encoding='utf-8')
        audio_path.write_text(orig_audio + '\n# audio probe\n', encoding='utf-8')
        after_audio = build_mod['driver_versions']()
        self.assertNotEqual(after_audio['audio'], base_drivers['audio'])
        for grp in ('gpu', 'usb', 'storage-common', 'ufs', 'wifi'):
            self.assertEqual(after_audio[grp], base_drivers[grp], f'{grp} changed on audio.py edit')
        audio_path.write_text(orig_audio, encoding='utf-8')
        self.assertEqual(build_mod['driver_versions'](), base_drivers)

    def test_build_passes_explicit_artifact_helpers_not_globals(self):
        build_text = (REPO / 'tools/build').read_text(encoding='utf-8')
        self.assertNotIn('globals()', build_text)
        build_mod = runpy.run_path(str(REPO / 'tools/build'))
        helpers = build_mod['_artifact_helpers']()
        expected_keys = {
            'PIN',
            'build_jobs',
            'compile_cache_args',
            'container_image',
            'digest',
            'graphics_compile',
        }
        self.assertEqual(set(helpers.keys()), expected_keys)
        self.assertIs(helpers['PIN'], build_mod['PIN'])
        for fn_name in ('build_jobs', 'compile_cache_args', 'container_image', 'digest', 'graphics_compile'):
            self.assertIs(helpers[fn_name], build_mod[fn_name])

        # Verify every build[...] key accessed by utilities.py, wifi.py, and rotate.py artifacts()
        # matches the exact set returned by _artifact_helpers(), with no missing or extra keys.
        accessed = set()
        for rel in ('utilities.py', 'wifi.py', 'rotate.py'):
            tree = ast.parse((REPO / 'tools/build-support' / rel).read_text(encoding='utf-8'))
            artifacts_fn = next(
                node for node in tree.body
                if isinstance(node, ast.FunctionDef) and node.name == 'artifacts'
            )
            for node in ast.walk(artifacts_fn):
                if (isinstance(node, ast.Subscript)
                        and isinstance(node.value, ast.Name)
                        and node.value.id == 'build'
                        and isinstance(node.slice, ast.Constant)
                        and isinstance(node.slice.value, str)):
                    accessed.add(node.slice.value)
        self.assertEqual(accessed, set(helpers.keys()))

        # Verify _dispatch passes the explicit helper dict (not the module namespace) to all three builders.
        seen = {}
        out = self.root / 'out'
        inputs = self.root / 'inputs'
        inputs.mkdir()
        orig_run_path = runpy.run_path
        dispatch_globals = build_mod['_dispatch'].__globals__
        for target in ('utilities', 'wifi', 'rotate'):
            args = type('Args', (), {
                'target': target,
                'trust_cache': None,
                'firmware_root': None,
            })()
            fake_mod = {'artifacts': lambda o, i, ctx, t=target: seen.__setitem__(t, ctx),
                        'private_overlay': lambda o, root: self.assertEqual(root, inputs / 'piano-firmware')}
            with patch.dict(dispatch_globals, {
                'wifi_tools': lambda: fake_mod,
                'rotate_tools': lambda: fake_mod,
                'run': lambda *a, **kw: None,
            }), patch.object(
                runpy, 'run_path',
                side_effect=lambda p, *a, **kw: fake_mod if Path(p).name == 'utilities.py' else orig_run_path(p, *a, **kw),
            ), redirect_stdout(io.StringIO()):
                build_mod['_dispatch'](args, out, inputs, [], 0)
        self.assertEqual(set(seen.keys()), {'utilities', 'wifi', 'rotate'})
        for target, ctx in seen.items():
            self.assertEqual(set(ctx.keys()), expected_keys, f'{target} received unexpected helper keys')
            self.assertNotIn('__name__', ctx)

    def test_drivers_py_digest_includes_run_group_for_every_group(self):
        ci_mod = runpy.run_path(str(REPO / 'tools/build-support/compiler_inputs.py'))
        self.assertNotIn('run_group', ci_mod['ALL_SCOPED_FUNCTIONS'])
        orig_drivers = (REPO / 'tools/build-support/drivers.py').read_text(encoding='utf-8')
        self.assertIn('def run_group(name):', orig_drivers)
        mod_drivers = orig_drivers.replace(
            'def run_group(name):\n',
            'def run_group(name):\n    _probe = 1\n',
            1,
        )
        copy_path = self.root / 'drivers.py'
        orig_path = self.root / 'drivers_orig.py'
        orig_path.write_text(orig_drivers, encoding='utf-8')
        copy_path.write_text(mod_drivers, encoding='utf-8')
        for grp in ci_mod['DRIVER_GROUP_FUNCTIONS']:
            with self.subTest(group=grp):
                self.assertNotEqual(
                    ci_mod['drivers_py_digest'](grp, orig_path),
                    ci_mod['drivers_py_digest'](grp, copy_path),
                )

    def test_final_trustcache_local_fast_path_checks_tools_key(self):
        import types
        desktop = runpy.run_path(str(REPO / 'tools/build-support/desktop.py'))
        work = self.root / 'trust-work'
        inputs = self.root / 'trust-inputs'
        work.mkdir()
        inputs.mkdir()
        (work / 'disk.img').write_bytes(b'root')
        (work / 'scratch-disk.img').write_bytes(b'seed')
        (work / 'scratch-project.img').write_bytes(b'proj')
        (work / 'apple.trustcache').write_bytes(b'base')
        (work / 'disk.json').write_text('{}', encoding='utf-8')

        fake_tg = types.ModuleType('trust_gate')
        fake_tg.root_binding = lambda p: {'root_stat': [1, 2, 3, 4], 'root_platform': 'linux', 'root_sha256': None}
        fake_tg.file_sha256 = lambda p: hashlib.sha256(Path(p).read_bytes()).hexdigest()
        fake_tg.root_matches = lambda inv, p, binding=None: inv.get('root_stat') == binding['root_stat']
        fake_tg.write_inventory = lambda p, rec: Path(p).write_text(json.dumps(rec), encoding='utf-8')
        fake_tg.prepare_scanner = lambda w: w / 'scanner'
        fake_tg.make_trust = lambda records, base: b'trust'
        scan_calls = []

        def fake_scan(root, data, w, scanner, root_inventory=None, project_image=None):
            scan_calls.append(root_inventory)
            rec = {
                **fake_tg.root_binding(root),
                'seed_sha256': fake_tg.file_sha256(data),
                'project_sha256': fake_tg.file_sha256(project_image),
                'records': [],
            }
            fake_tg.write_inventory(w / 'inventory.json', rec)
            fake_tg.write_inventory(w / 'non-user-executable.json', [])
            fake_tg.write_inventory(w / 'root-inventory.json', {**fake_tg.root_binding(root), 'records': []})
            return rec

        fake_tg.scan = fake_scan
        stale_inv = {
            'root_stat': [1, 2, 3, 4],
            'root_platform': 'linux',
            'root_sha256': None,
            'seed_sha256': fake_tg.file_sha256(work / 'scratch-disk.img'),
            'project_sha256': fake_tg.file_sha256(work / 'scratch-project.img'),
            'tools_key': 'stale',
            'records': [],
        }
        (work / 'inventory.json').write_text(json.dumps(stale_inv), encoding='utf-8')
        (work / 'root-inventory.json').write_text(json.dumps(stale_inv), encoding='utf-8')

        fn = desktop['_final_trustcache']
        with patch.dict(sys.modules, {'trust_gate': fake_tg}), \
             patch.dict(fn.__globals__, {'sys': types.SimpleNamespace(platform='darwin')}):
            fn(work, inputs, work)
            self.assertEqual(len(scan_calls), 1)
            self.assertIsNone(scan_calls[0])
            saved = json.loads((work / 'inventory.json').read_text(encoding='utf-8'))
            self.assertEqual(saved['tools_key'], desktop['_inventory_tools_key']())
            saved_root = json.loads((work / 'root-inventory.json').read_text(encoding='utf-8'))
            self.assertEqual(saved_root['tools_key'], desktop['_inventory_tools_key']())
            # Second call with matching tools_key hits the local fast path without re-scanning.
            fn(work, inputs, work)
            self.assertEqual(len(scan_calls), 1)


if __name__ == '__main__':
    unittest.main()
