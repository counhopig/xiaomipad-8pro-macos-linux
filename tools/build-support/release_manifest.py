#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Write and verify release metadata (VERSION, REVISION, BUILD-MANIFEST.json)."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import runpy
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
RELEASE_MANIFEST_FORMAT = 1
MANIFEST_FILENAME = 'BUILD-MANIFEST.json'
REVISION_FILENAME = 'REVISION'
VERSION_FILENAME = 'VERSION'
SHA256SUMS_FILENAME = 'SHA256SUMS'
_HEX = frozenset('0123456789abcdef')


def _is_sha256_hex(value):
    return isinstance(value, str) and len(value) == 64 and all(ch in _HEX for ch in value)


def _has_control_chars(value):
    return any(ord(ch) < 0x20 or ord(ch) == 0x7f for ch in value)


def _is_nonempty_str(value):
    return (isinstance(value, str) and bool(value) and value == value.strip()
            and not _has_control_chars(value))


def _safe_rel_parts(rel):
    """Split a manifest-relative POSIX path, rejecting absolute paths, backslashes, control chars, or traversal."""
    if (not isinstance(rel, str) or not rel or rel.startswith('/') or '\\' in rel
            or _has_control_chars(rel)):
        return None
    parts = rel.split('/')
    if any(part in ('', '.', '..') for part in parts):
        return None
    return parts


def _has_parent_symlink(base, parts):
    cur = base
    for part in parts[:-1]:
        cur = cur / part
        if cur.is_symlink():
            return True
    return False


def _sha256_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _current_umask():
    mask = os.umask(0o077)
    os.umask(mask)
    return mask


def _atomic_write_text(path, text):
    path = Path(path)
    mode = 0o666 & ~_current_umask()
    fd, tmp_name = tempfile.mkstemp(dir=path.parent, prefix=f'.{path.name}.', suffix='.tmp')
    try:
        os.fchmod(fd, mode)
        with os.fdopen(fd, 'w', encoding='utf-8') as stream:
            stream.write(text)
        os.replace(tmp_name, path)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def _default_built_utc():
    if 'SOURCE_DATE_EPOCH' in os.environ:
        stamp = datetime.fromtimestamp(int(os.environ['SOURCE_DATE_EPOCH']), timezone.utc)
    else:
        stamp = datetime.now(timezone.utc)
    return stamp.strftime('%Y-%m-%dT%H:%M:%SZ')


def _identity():
    return runpy.run_path(str(ROOT / 'tools/project_identity.py'))


def _resolve_rel_path(base, base_resolved, item):
    raw_str = item.as_posix() if isinstance(item, Path) else str(item)
    if _has_control_chars(raw_str) or '\\' in raw_str:
        raise ValueError(f'Invalid artifact path: {item!r}')
    raw = Path(raw_str)
    if raw.is_absolute():
        rel = None
        for root in (base, base_resolved):
            try:
                rel = raw.relative_to(root).as_posix()
                break
            except ValueError:
                continue
        if rel is None:
            raise ValueError(f'Artifact path {item!r} is outside release directory {base_resolved}')
    else:
        rel = raw_str
    parts = _safe_rel_parts(rel)
    if parts is None:
        raise ValueError(f'Invalid relative artifact path: {rel!r}')
    cur = base_resolved
    for part in parts:
        cur = cur / part
        if cur.is_symlink():
            raise ValueError(f'Artifact path traverses a symlink: {rel!r}')
    if not cur.is_file():
        raise ValueError(f'Artifact is not a regular file: {cur}')
    return rel, cur


def build_release_manifest(directory, files, *, version=None, revision=None, board=None,
                           built_utc=None, boot_batch_id=None, build_params=None,
                           skip_names=(), precomputed=None):
    """Build a deterministic BUILD-MANIFEST.json dict for regular files under directory."""
    base = Path(directory)
    if not base.is_dir() or base.is_symlink():
        raise ValueError(f'Release directory is not a directory: {base}')
    base_resolved = base.resolve()
    identity = _identity()
    proj = identity['NAME']
    ver = identity['version']() if version is None else version
    rev = identity['revision']() if revision is None else revision
    brd = (os.environ.get('BOARD') or 'piano') if board is None else board
    utc = _default_built_utc() if built_utc is None else built_utc
    for label, val in (('project', proj), ('version', ver), ('revision', rev),
                       ('board', brd), ('built_utc', utc)):
        if not _is_nonempty_str(val):
            raise ValueError(f'Invalid release manifest {label}: {val!r}')
    if boot_batch_id is not None and not _is_nonempty_str(boot_batch_id):
        raise ValueError(f'Invalid boot_batch_id: {boot_batch_id!r}')
    if build_params is not None and not isinstance(build_params, dict):
        raise ValueError('build_params must be a dict')

    skipped = set(skip_names)
    entries = {}
    for item in files:
        rel, full = _resolve_rel_path(base, base_resolved, item)
        if rel in skipped:
            continue
        st = full.stat()
        size = st.st_size
        cached = precomputed.get(rel) if precomputed else None
        if (isinstance(cached, dict)
                and type(cached.get('size')) is int
                and cached['size'] >= 0
                and cached['size'] == size
                and type(cached.get('mtime_ns')) is int
                and cached['mtime_ns'] == st.st_mtime_ns
                and type(cached.get('dev')) is int
                and cached['dev'] == st.st_dev
                and type(cached.get('ino')) is int
                and cached['ino'] == st.st_ino
                and _is_sha256_hex(cached.get('sha256'))):
            sha = cached['sha256']
        else:
            sha = _sha256_file(full)
        entries[rel] = {'sha256': sha, 'size': size}

    manifest = {
        'format': RELEASE_MANIFEST_FORMAT,
        'project': proj,
        'version': ver,
        'revision': rev,
        'board': brd,
        'built_utc': utc,
        'files': {k: entries[k] for k in sorted(entries)},
    }
    if boot_batch_id is not None:
        manifest['boot_batch_id'] = boot_batch_id
    if build_params is not None:
        manifest['build_params'] = build_params
    return manifest


def write_release_manifest(directory, files, *, version=None, revision=None, board=None,
                           built_utc=None, boot_batch_id=None, build_params=None,
                           write_version=True, write_sha256sums=False, precomputed=None):
    """Write REVISION, optional VERSION/SHA256SUMS, and BUILD-MANIFEST.json into directory."""
    base = Path(directory)
    if not base.is_dir() or base.is_symlink():
        raise ValueError(f'Release directory is not a directory: {base}')
    skip = {MANIFEST_FILENAME, REVISION_FILENAME}
    if write_version:
        skip.add(VERSION_FILENAME)
    if write_sha256sums:
        skip.add(SHA256SUMS_FILENAME)
    manifest = build_release_manifest(
        base, files,
        version=version, revision=revision, board=board,
        built_utc=built_utc, boot_batch_id=boot_batch_id,
        build_params=build_params, skip_names=skip, precomputed=precomputed,
    )
    if write_version:
        _atomic_write_text(base / VERSION_FILENAME, manifest['version'] + '\n')
    _atomic_write_text(base / REVISION_FILENAME, manifest['revision'] + '\n')
    if write_sha256sums:
        lines = [f'{info["sha256"]}  {rel}\n' for rel, info in sorted(manifest['files'].items())]
        _atomic_write_text(base / SHA256SUMS_FILENAME, ''.join(lines))
    _atomic_write_text(base / MANIFEST_FILENAME, json.dumps(manifest, sort_keys=True, indent=2) + '\n')
    return manifest


def _verify_version_file(base, expected_version):
    path = base / VERSION_FILENAME
    if path.is_symlink() or not path.is_file():
        raise ValueError(f'Missing or invalid {VERSION_FILENAME} in {base}')
    text = path.read_text(encoding='utf-8').strip()
    if text == expected_version:
        return
    try:
        parsed = json.loads(text)
    except ValueError:
        parsed = None
    if isinstance(parsed, dict) and parsed.get('version') == expected_version:
        return
    raise ValueError(f'{VERSION_FILENAME} mismatch in {base}: expected {expected_version!r}')


def _verify_sha256sums(base, manifest_files):
    sums_path = base / SHA256SUMS_FILENAME
    if not sums_path.exists() and not sums_path.is_symlink():
        return
    if sums_path.is_symlink() or not sums_path.is_file():
        raise ValueError(f'Invalid {SHA256SUMS_FILENAME} in {base}')
    seen = set()
    for lineno, line in enumerate(sums_path.read_text(encoding='utf-8').splitlines(), 1):
        if not line:
            continue
        sep = line.find('  ')
        if sep < 0:
            raise ValueError(f'Malformed {SHA256SUMS_FILENAME} line {lineno} in {base}')
        expected_sha, rel = line[:sep], line[sep + 2:]
        parts = _safe_rel_parts(rel)
        if not _is_sha256_hex(expected_sha) or parts is None or _has_parent_symlink(base, parts):
            raise ValueError(f'Invalid {SHA256SUMS_FILENAME} entry on line {lineno} in {base}: {rel!r}')
        if rel in seen:
            raise ValueError(f'Duplicate {SHA256SUMS_FILENAME} entry in {base}: {rel!r}')
        seen.add(rel)
        target = base.joinpath(*parts)
        if target.is_symlink() or not target.is_file():
            raise ValueError(f'{SHA256SUMS_FILENAME} entry missing or not a file: {rel!r}')
        actual_sha = _sha256_file(target)
        if actual_sha != expected_sha:
            raise ValueError(f'{SHA256SUMS_FILENAME} digest mismatch for {rel!r}: '
                             f'expected {expected_sha}, got {actual_sha}')
        if rel in manifest_files and manifest_files[rel]['sha256'] != expected_sha:
            raise ValueError(f'{SHA256SUMS_FILENAME} disagrees with {MANIFEST_FILENAME} for {rel!r}')
    expected_set = set(manifest_files)
    if seen != expected_set:
        missing = sorted(expected_set - seen)
        extra = sorted(seen - expected_set)
        raise ValueError(f'{SHA256SUMS_FILENAME} file set mismatch in {base}: '
                         f'missing={missing}, extra={extra}')


def verify_release_manifest(directory):
    """Validate VERSION, REVISION, BUILD-MANIFEST.json, optional SHA256SUMS, and every listed file."""
    base = Path(directory)
    if base.is_symlink() or not base.is_dir():
        raise ValueError(f'Release directory is not a directory: {base}')
    manifest_path = base / MANIFEST_FILENAME
    if manifest_path.is_symlink() or not manifest_path.is_file():
        raise ValueError(f'Missing or invalid {MANIFEST_FILENAME} in {base}')
    try:
        manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    except (OSError, ValueError) as error:
        raise ValueError(f'Invalid JSON in {manifest_path}: {error}') from error
    if not isinstance(manifest, dict):
        raise ValueError(f'{MANIFEST_FILENAME} must contain a JSON object')
    fmt = manifest.get('format')
    if type(fmt) is not int or fmt != RELEASE_MANIFEST_FORMAT:
        raise ValueError(f'Unsupported {MANIFEST_FILENAME} format: {fmt!r}')
    for key in ('project', 'version', 'revision', 'board', 'built_utc'):
        if not _is_nonempty_str(manifest.get(key)):
            raise ValueError(f'Invalid {MANIFEST_FILENAME} field {key!r}: {manifest.get(key)!r}')
    if 'boot_batch_id' in manifest and manifest['boot_batch_id'] is not None:
        if not _is_nonempty_str(manifest['boot_batch_id']):
            raise ValueError(f'Invalid boot_batch_id: {manifest["boot_batch_id"]!r}')
    if 'build_params' in manifest and manifest['build_params'] is not None:
        if not isinstance(manifest['build_params'], dict):
            raise ValueError('build_params must be a JSON object')
    files = manifest.get('files')
    if not isinstance(files, dict):
        raise ValueError(f'{MANIFEST_FILENAME} files must be a JSON object')

    rev_path = base / REVISION_FILENAME
    if rev_path.is_symlink() or not rev_path.is_file():
        raise ValueError(f'Missing or invalid {REVISION_FILENAME} in {base}')
    actual_rev = rev_path.read_text(encoding='utf-8').strip()
    if actual_rev != manifest['revision']:
        raise ValueError(f'{REVISION_FILENAME} mismatch in {base}: '
                         f'expected {manifest["revision"]!r}, got {actual_rev!r}')
    _verify_version_file(base, manifest['version'])

    for rel, info in files.items():
        parts = _safe_rel_parts(rel)
        if parts is None:
            raise ValueError(f'Invalid file path in {MANIFEST_FILENAME}: {rel!r}')
        if _has_parent_symlink(base, parts):
            raise ValueError(f'File path traverses a symlink in {MANIFEST_FILENAME}: {rel!r}')
        if not isinstance(info, dict):
            raise ValueError(f'Invalid file entry for {rel!r} in {MANIFEST_FILENAME}')
        size = info.get('size')
        expected_sha = info.get('sha256')
        if type(size) is not int or size < 0:
            raise ValueError(f'Invalid size for {rel!r} in {MANIFEST_FILENAME}: {size!r}')
        if not _is_sha256_hex(expected_sha):
            raise ValueError(f'Invalid sha256 for {rel!r} in {MANIFEST_FILENAME}: {expected_sha!r}')
        target = base.joinpath(*parts)
        if target.is_symlink() or not target.is_file():
            raise ValueError(f'Listed artifact missing or not a file: {rel!r}')
        actual_size = target.stat().st_size
        if actual_size != size:
            raise ValueError(f'Size mismatch for {rel!r}: expected {size}, got {actual_size}')
        actual_sha = _sha256_file(target)
        if actual_sha != expected_sha:
            raise ValueError(f'SHA-256 mismatch for {rel!r}: expected {expected_sha}, got {actual_sha}')

    _verify_sha256sums(base, files)
    return manifest


def _parse_params(items):
    if not items:
        return None
    params = {}
    for raw in items:
        if '=' not in raw:
            raise ValueError(f'Expected KEY=VALUE for --build-param, got {raw!r}')
        key, value = raw.split('=', 1)
        if not key:
            raise ValueError(f'Empty key in --build-param {raw!r}')
        params[key] = value
    return params


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)

    p_write = sub.add_parser('write', help='Write VERSION, REVISION, BUILD-MANIFEST.json (and optional SHA256SUMS)')
    p_write.add_argument('directory', type=Path)
    p_write.add_argument('files', nargs='+')
    p_write.add_argument('--version')
    p_write.add_argument('--revision')
    p_write.add_argument('--board')
    p_write.add_argument('--built-utc')
    p_write.add_argument('--boot-batch-id')
    p_write.add_argument('--build-param', action='append', default=[], metavar='KEY=VALUE')
    p_write.add_argument('--sha256sums', action='store_true')
    p_write.add_argument('--no-write-version', action='store_true')

    p_verify = sub.add_parser('verify', help='Verify VERSION, REVISION, BUILD-MANIFEST.json, and listed files')
    p_verify.add_argument('directory', type=Path)

    args = parser.parse_args(argv)
    try:
        if args.command == 'write':
            manifest = write_release_manifest(
                args.directory,
                args.files,
                version=args.version,
                revision=args.revision,
                board=args.board,
                built_utc=args.built_utc,
                boot_batch_id=args.boot_batch_id,
                build_params=_parse_params(args.build_param),
                write_version=not args.no_write_version,
                write_sha256sums=args.sha256sums,
            )
            print(f'Wrote {args.directory / MANIFEST_FILENAME} ({len(manifest["files"])} files, '
                  f'version={manifest["version"]}, revision={manifest["revision"]})')
        elif args.command == 'verify':
            manifest = verify_release_manifest(args.directory)
            print(f'Verified {args.directory / MANIFEST_FILENAME} ({len(manifest["files"])} files, '
                  f'version={manifest["version"]}, revision={manifest["revision"]})')
    except (OSError, ValueError) as error:
        print(f'error: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
