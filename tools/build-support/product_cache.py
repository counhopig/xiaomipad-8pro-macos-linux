#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Content-addressed shared product cache for build artifacts across output directories."""
import errno
import fcntl
import fnmatch
import functools
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
_PATH_SAFETY = runpy.run_path(str(Path(__file__).resolve().parent / 'path_safety.py'))
_safe_rel_parts = _PATH_SAFETY['safe_rel_parts']
_has_parent_symlink = _PATH_SAFETY['has_parent_symlink']
CACHE_FORMAT = 2
DEFAULT_KEEP = 2
STALE_TMP_GRACE_SEC = 60
FICLONE = 0x40049409
_SPARSE_BLOCK = 4 * 1024 * 1024
_HEX = frozenset('0123456789abcdef')


def resolve(inputs):
    """Return the product cache under the writable cache root, defaulting to INPUTS."""
    return Path(os.environ.get('PIANO_BUILD_CACHE') or inputs).resolve() / 'products'


def _is_hex_key(name):
    return len(name) == 64 and all(ch in _HEX for ch in name)


def _remove_path(path):
    try:
        if path.is_symlink() or path.is_file():
            path.unlink()
        elif path.is_dir():
            shutil.rmtree(path)
    except OSError:
        pass


def _touch(path):
    try:
        os.utime(path, None)
    except OSError:
        pass


def _copy_sparse(src, dst):
    """Copy a file while preserving large zero holes."""
    size = src.stat().st_size
    zero = bytes(_SPARSE_BLOCK)
    with src.open('rb') as reader, dst.open('wb') as writer:
        while chunk := reader.read(_SPARSE_BLOCK):
            if len(chunk) == _SPARSE_BLOCK and chunk == zero:
                writer.seek(len(chunk), os.SEEK_CUR)
            elif chunk == bytes(len(chunk)):
                writer.seek(len(chunk), os.SEEK_CUR)
            else:
                writer.write(chunk)
        writer.truncate(size)


def _sha256_file(path):
    """Stream the SHA-256 hex digest of a regular file without loading it into memory."""
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _clone_file(src, dst):
    """Try a Linux CoW reflink (FICLONE); return False when unsupported on this filesystem."""
    try:
        with src.open('rb') as reader, dst.open('wb') as writer:
            fcntl.ioctl(writer.fileno(), FICLONE, reader.fileno())
        return True
    except OSError as error:
        dst.unlink(missing_ok=True)
        if error.errno in (errno.EXDEV, errno.EOPNOTSUPP, errno.EINVAL, errno.ENOTTY,
                           errno.EBADF, errno.EPERM, errno.EACCES, errno.ENOSYS, errno.ETXTBSY):
            return False
        raise


def _place_file(src, dst, *, hardlink=False, sparse=False, mode=None):
    """Atomically place src at dst, using a CoW reflink when requested instead of a shared hardlink."""
    src, dst = Path(src), Path(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dst.parent, prefix='.stage-') as temp:
        staged = Path(temp) / dst.name
        cloned = _clone_file(src, staged) if hardlink else False
        if not cloned:
            if sparse:
                _copy_sparse(src, staged)
            else:
                shutil.copyfile(src, staged)
        if mode is not None:
            staged.chmod(mode)
        else:
            staged.chmod(src.stat().st_mode & 0o777)
        os.replace(staged, dst)


def _restore_dir(src_dir, dst_dir, *, hardlink=False, sparse=False, private=False):
    dst_dir = Path(dst_dir)
    dst_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dst_dir.parent, prefix='.restore-') as temp:
        staged = Path(temp) / dst_dir.name
        staged.mkdir()
        for root, dirs, files in os.walk(src_dir):
            rel = Path(root).relative_to(src_dir)
            target_dir = staged if rel == Path('.') else staged / rel
            target_dir.mkdir(parents=True, exist_ok=True)
            for name in dirs:
                src_sub = Path(root) / name
                if src_sub.is_symlink():
                    (target_dir / name).symlink_to(os.readlink(src_sub))
                else:
                    (target_dir / name).mkdir(exist_ok=True)
            for name in files:
                src_file = Path(root) / name
                dst_file = target_dir / name
                if src_file.is_symlink():
                    dst_file.symlink_to(os.readlink(src_file))
                else:
                    raw_mode = src_file.stat().st_mode & 0o777
                    exec_bit = 0o100 if (raw_mode & 0o111) else 0
                    mode = (0o600 | exec_bit) if private else (0o644 | (0o111 if exec_bit else 0))
                    _place_file(src_file, dst_file, hardlink=hardlink, sparse=sparse, mode=mode)
        if dst_dir.is_symlink() or dst_dir.is_file():
            dst_dir.unlink()
        elif dst_dir.is_dir():
            shutil.rmtree(dst_dir)
        staged.rename(dst_dir)


def _stage_dir(src_dir, dst_dir, manifest_files, rel_prefix, *, hardlink=False, sparse=False, private=False):
    dst_dir.mkdir(parents=True, exist_ok=True)
    for root, dirs, files in os.walk(src_dir):
        rel = Path(root).relative_to(src_dir)
        target_dir = dst_dir if rel == Path('.') else dst_dir / rel
        target_dir.mkdir(parents=True, exist_ok=True)
        for name in sorted(dirs):
            src_sub = Path(root) / name
            if src_sub.is_symlink():
                link_target = os.readlink(src_sub)
                (target_dir / name).symlink_to(link_target)
                key = (rel_prefix / rel / name).as_posix() if rel != Path('.') else (rel_prefix / name).as_posix()
                manifest_files[key] = {'type': 'symlink', 'target': link_target}
            else:
                (target_dir / name).mkdir(exist_ok=True)
        for name in sorted(files):
            src_file = Path(root) / name
            dst_file = target_dir / name
            key = (rel_prefix / rel / name).as_posix() if rel != Path('.') else (rel_prefix / name).as_posix()
            if src_file.is_symlink():
                link_target = os.readlink(src_file)
                dst_file.symlink_to(link_target)
                manifest_files[key] = {'type': 'symlink', 'target': link_target}
            else:
                st = src_file.stat()
                exec_bit = 0o100 if (st.st_mode & 0o111) else 0
                cache_mode = (0o400 | exec_bit) if private else (0o444 | (0o111 if exec_bit else 0))
                _place_file(src_file, dst_file, hardlink=hardlink, sparse=sparse, mode=cache_mode)
                manifest_files[key] = {
                    'type': 'file',
                    'size': dst_file.stat().st_size,
                    'mode': st.st_mode & 0o777,
                    'sha256': _sha256_file(dst_file),
                }


def _verify_entry(entry, expected_roots=()):
    marker = entry / '.complete'
    if not marker.is_file():
        return None
    try:
        manifest = json.loads(marker.read_text())
    except (OSError, ValueError):
        return None
    if not isinstance(manifest, dict):
        return None
    fmt = manifest.get('format')
    if type(fmt) is not int or fmt != CACHE_FORMAT:
        return None
    manifest_files = manifest.get('files')
    if not isinstance(manifest_files, dict):
        return None
    try:
        for rel, info in manifest_files.items():
            parts = _safe_rel_parts(rel)
            if parts is None or not isinstance(info, dict) or _has_parent_symlink(entry, parts):
                return None
            path = entry.joinpath(*parts)
            kind = info.get('type')
            if kind == 'symlink':
                target = info.get('target')
                if not isinstance(target, str) or not path.is_symlink() or os.readlink(path) != target:
                    return None
            elif kind == 'file':
                size = info.get('size')
                expected_sha = info.get('sha256')
                if (type(size) is not int or size < 0
                        or ('mode' in info and (type(info['mode']) is not int or not (0 <= info['mode'] <= 0o777)))
                        or path.is_symlink() or not path.is_file()
                        or path.stat().st_size != size
                        or not isinstance(expected_sha, str) or not _is_hex_key(expected_sha)
                        or _sha256_file(path) != expected_sha):
                    return None
            else:
                return None
        for rel in expected_roots:
            parts = _safe_rel_parts(rel)
            if parts is None or _has_parent_symlink(entry, parts):
                return None
            root_path = entry.joinpath(*parts)
            if not root_path.exists() and not root_path.is_symlink():
                return None
            if root_path.is_symlink() or root_path.is_file():
                if rel not in manifest_files:
                    return None
            elif root_path.is_dir():
                if rel in manifest_files:
                    return None
                root_prefix = Path(*parts)
                for walk_root, dirs, files in os.walk(root_path, followlinks=False):
                    sub_rel = Path(walk_root).relative_to(root_path)
                    for name in dirs:
                        cand = Path(walk_root) / name
                        if cand.is_symlink():
                            key = (root_prefix / sub_rel / name).as_posix() if sub_rel != Path('.') else (root_prefix / name).as_posix()
                            if key not in manifest_files:
                                return None
                    for name in files:
                        key = (root_prefix / sub_rel / name).as_posix() if sub_rel != Path('.') else (root_prefix / name).as_posix()
                        if key not in manifest_files:
                            return None
            else:
                return None
    except OSError:
        return None
    return manifest


def evict(cache_root, category, key):
    """Best-effort removal of a single cache entry."""
    _remove_path(Path(cache_root) / category / key)


def restore_tree(cache_root, category, key, mapping, *, hardlink_items=(), sparse_items=(), private=False):
    """Restore cached artifacts into destination paths.

    mapping: iterable of (cache_relative_name, destination_path).
    Returns the entry's metadata dict on hit, or None on miss.
    """
    entry = Path(cache_root) / category / key
    try:
        if not entry.exists() and not entry.is_symlink():
            return None
    except OSError:
        return None
    mapping = [(str(rel), Path(dst)) for rel, dst in mapping]
    manifest = _verify_entry(entry, expected_roots=[rel for rel, _ in mapping])
    if manifest is None:
        _remove_path(entry)
        return None
    _touch(entry / '.complete')
    hardlink_set = set(hardlink_items)
    sparse_set = set(sparse_items)
    try:
        for rel, dst in mapping:
            src = entry / rel
            use_link = rel in hardlink_set
            use_sparse = rel in sparse_set
            if src.is_dir() and not src.is_symlink():
                _restore_dir(src, dst, hardlink=use_link, sparse=use_sparse, private=private)
            elif src.is_symlink():
                dst.parent.mkdir(parents=True, exist_ok=True)
                if dst.exists() or dst.is_symlink():
                    dst.unlink()
                dst.symlink_to(os.readlink(src))
            else:
                info = manifest['files'].get(rel, {})
                orig_mode = info.get('mode', src.stat().st_mode & 0o777)
                exec_bit = 0o100 if (orig_mode & 0o111) else 0
                mode = (0o600 | exec_bit) if private else (0o644 | (0o111 if exec_bit else 0))
                _place_file(src, dst, hardlink=use_link, sparse=use_sparse, mode=mode)
    except FileNotFoundError:
        # Leave entry untouched so a concurrent store_tree() publish is not deleted.
        return None
    return manifest.get('metadata', {})


def store_tree(cache_root, category, key, mapping, *, metadata=None, hardlink_items=(), sparse_items=(), private=False):
    """Best-effort atomic publish of built artifacts into the shared content-addressed cache."""
    cache_root = Path(cache_root)
    cat_dir = cache_root / category
    entry = cat_dir / key
    mapping = [(str(rel), Path(src)) for rel, src in mapping]
    expected_roots = [rel for rel, _ in mapping]
    staging = None
    lock_fd = None
    try:
        if entry.exists() or entry.is_symlink():
            if _verify_entry(entry, expected_roots=expected_roots) is not None:
                _touch(entry / '.complete')
                return True
            _remove_path(entry)
        if not cache_root.exists():
            cache_root.mkdir(parents=True, mode=0o700, exist_ok=True)
        cat_dir.mkdir(parents=True, exist_ok=True)
        staging = Path(tempfile.mkdtemp(dir=cat_dir, prefix=f'.tmp-{key[:12]}-'))
        lock_fd = os.open(staging, os.O_RDONLY)
        fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        hardlink_set = set(hardlink_items)
        sparse_set = set(sparse_items)
        manifest_files = {}
        for rel, src in mapping:
            dst = staging / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            use_link = rel in hardlink_set
            use_sparse = rel in sparse_set
            if src.is_dir() and not src.is_symlink():
                _stage_dir(src, dst, manifest_files, Path(rel), hardlink=use_link, sparse=use_sparse, private=private)
            elif src.is_symlink():
                link_target = os.readlink(src)
                dst.symlink_to(link_target)
                manifest_files[rel] = {'type': 'symlink', 'target': link_target}
            else:
                st = src.stat()
                exec_bit = 0o100 if (st.st_mode & 0o111) else 0
                cache_mode = (0o400 | exec_bit) if private else (0o444 | (0o111 if exec_bit else 0))
                _place_file(src, dst, hardlink=use_link, sparse=use_sparse, mode=cache_mode)
                manifest_files[rel] = {
                    'type': 'file',
                    'size': dst.stat().st_size,
                    'mode': st.st_mode & 0o777,
                    'sha256': _sha256_file(dst),
                }
        manifest = {
            'format': CACHE_FORMAT,
            'category': category,
            'key': key,
            'files': manifest_files,
            'metadata': metadata or {},
        }
        (staging / '.complete').write_text(json.dumps(manifest, sort_keys=True, indent=2) + '\n')
        try:
            staging.rename(entry)
        except OSError as error:
            if error.errno in (errno.EEXIST, errno.ENOTEMPTY):
                if _verify_entry(entry, expected_roots=expected_roots) is not None:
                    _touch(entry / '.complete')
                    _remove_path(staging)
                    return True
                _remove_path(entry)
                staging.rename(entry)
            else:
                raise
        return True
    except OSError:
        if staging is not None:
            _remove_path(staging)
        return False
    except BaseException:
        if staging is not None:
            _remove_path(staging)
        raise
    finally:
        if lock_fd is not None:
            try:
                os.close(lock_fd)
            except OSError:
                pass


def _remove_stale_tmp(path, grace_sec=STALE_TMP_GRACE_SEC):
    if path.is_symlink() or not path.is_dir():
        _remove_path(path)
        return
    fd = None
    try:
        st_before = os.lstat(path)
        if grace_sec > 0 and (time.time() - st_before.st_mtime) < grace_sec:
            return
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        st_after = os.lstat(path)
        st_fd = os.fstat(fd)
        if ((st_after.st_dev, st_after.st_ino) != (st_before.st_dev, st_before.st_ino)
                or (st_after.st_dev, st_after.st_ino) != (st_fd.st_dev, st_fd.st_ino)):
            return
        if grace_sec > 0 and (time.time() - st_after.st_mtime) < grace_sec:
            return
        _remove_path(path)
    except OSError:
        return
    finally:
        if fd is not None:
            try:
                os.close(fd)
            except OSError:
                pass


def _prune_dir(directory, keep):
    try:
        children = list(directory.iterdir())
    except OSError:
        return
    complete = []
    subcats = []
    for child in children:
        if child.name.startswith('.tmp-'):
            _remove_stale_tmp(child)
        elif child.is_symlink() or not child.is_dir():
            continue
        elif _is_hex_key(child.name) or (child / '.complete').is_file():
            marker = child / '.complete'
            if marker.is_file():
                try:
                    complete.append((marker.stat().st_mtime_ns, child.name, child))
                except OSError:
                    pass
            else:
                _remove_path(child)
        else:
            subcats.append(child)
    complete.sort(reverse=True)
    for _, _, stale in complete[keep:]:
        _remove_path(stale)
    for sub in subcats:
        _prune_dir(sub, keep)


def prune(cache_root, keep=DEFAULT_KEEP):
    """Best-effort retention: keep the newest `keep` entries per category and remove stale .tmp-* directories."""
    root = Path(cache_root)
    if not root.is_dir():
        return
    _prune_dir(root, max(1, int(keep)))


@functools.cache
def _sources():
    if os.environ.get('PIANO_PUBLIC_PREBUILT') == '1' and not (ROOT / '.git').exists():
        # git archive has no index. Only the tracked export is mounted.
        return sorted((p.relative_to(ROOT).as_posix() for p in ROOT.rglob('*') if p.is_file()),
                      key=lambda name: name.split('/'))
    listing = subprocess.run(['git', '-C', ROOT, 'ls-files', '-z', '--cached', '--others', '--exclude-standard'],
                             check=True, stdout=subprocess.PIPE).stdout
    # Ordered by path components, as Path objects sort.
    return sorted({os.fsdecode(name) for name in listing.split(b'\0') if name}, key=lambda name: name.split('/'))


def sources(directory, pattern='*', recursive=True):
    """The files under directory that git tracks or would track, ordered as sorted(directory.rglob(pattern)).
    A file git ignores, such as a host-test output, is not a source: counted in a key, it would make a clone that
    ran the host tests refuse the prebuilt release of its own commit."""
    prefix = Path(directory).relative_to(ROOT).as_posix() + '/'
    found = []
    for name in _sources():
        rest = name[len(prefix):]
        if (name.startswith(prefix) and (recursive or '/' not in rest)
                and fnmatch.fnmatchcase(rest.rpartition('/')[2], pattern) and (ROOT / name).is_file()):
            found.append(ROOT / name)
    return found


def hash_paths(state, repo, paths):
    """Deterministically hash source files, and the sources under directories, relative to repo."""
    for path in paths:
        path = Path(path)
        items = [path] if path.is_file() else sources(path)
        for item in items:
            relative = item.relative_to(repo).as_posix()
            state.update(relative.encode() + b'\0' + item.read_bytes() + b'\0')
    return state
