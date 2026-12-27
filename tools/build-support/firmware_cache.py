# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Private assembly only. The ESP index is never a source of trust."""
import hashlib
import json
import os
from pathlib import Path
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parents[2]


def verified(root, name, size, digest):
    if root is None:
        raise ValueError('Supply a private piano-firmware directory')
    src = Path(root)
    if src.is_symlink() or Path(name).is_absolute() or '..' in Path(name).parts:
        raise ValueError('Expected a real private directory and a relative firmware pin')
    for part in Path(name).parts:
        src = src / part
        if src.is_symlink():
            raise ValueError(f'Unexpected firmware link: {src}')
    if not src.is_file() or src.stat().st_size != size or hashlib.sha256(src.read_bytes()).hexdigest() != digest:
        raise ValueError(f'Missing or invalid pinned firmware: {src}')
    return src


def pins():
    entries = tomllib.loads((ROOT / 'pins/prebuilt-exclusions.lock.toml').read_text())['file']
    return sorted((e for e in entries if e['path'] != 'SecParti.cfg'), key=lambda e: e['path'])


def inventory(files):
    return dict(schema=1, board='piano', files={e['path']: e['sha256'] for e in files})


def valid_generation(directory, files):
    """A previous release may have different digests. Check it against its own
    completed inventory, using only paths in the board pin list for reads."""
    try:
        marker = directory / 'COMPLETE'
        if marker.is_symlink() or not marker.is_file() or marker.stat().st_size > 65536:
            return False
        record = json.loads(marker.read_bytes())
        if not isinstance(record, dict) or not isinstance(record.get('files'), dict):
            return False
        hashes = record['files']
        if record != dict(schema=1, board='piano', files=hashes) or set(hashes) != {e['path'] for e in files}:
            return False
        for e in files:
            name = e['path']
            size = (directory / name).stat().st_size
            if not 0 < size <= 64 * 1024**2:
                return False
            verified(directory, name, size, hashes[name])
        return True
    except (ValueError, OSError):
        return False


def stage_esp(root, esp):
    """Build a complete generation on the host before installer-pack makes the private FAT image."""
    files = pins()
    paths = [(e, verified(root, e['path'], e['size'], e['sha256'])) for e in files]
    parent = Path(esp) / 'EFI/DARWIN/firmware'
    parent.mkdir(parents=True, exist_ok=True)
    current = parent / 'current'
    with tempfile.TemporaryDirectory(dir=parent) as stage:
        directory = Path(stage) / 'generation'
        for e, source in paths:
            dst = directory / e['path']
            dst.parent.mkdir(parents=True, exist_ok=True)
            with dst.open('xb') as stream:
                stream.write(source.read_bytes())
                stream.flush()
                os.fsync(stream.fileno())
            verified(directory, e['path'], e['size'], e['sha256'])
        with (directory / 'COMPLETE').open('x') as stream:
            json.dump(inventory(files), stream, sort_keys=True)
            stream.flush()
            os.fsync(stream.fileno())
        previous = parent / 'previous'
        if current.is_symlink() or previous.is_symlink():
            raise ValueError('Unexpected ESP cache link')
        saved = Path(stage) / 'saved'
        retired = Path(stage) / 'retired'
        # Keep both names recoverable until the new generation is published.
        # Never rotate an incomplete or damaged current over a good previous.
        rotate = valid_generation(current, files)
        if current.exists():
            current.rename(saved)
        try:
            directory.rename(current)
            if rotate:
                if previous.exists():
                    previous.rename(retired)
                saved.rename(previous)
        except OSError:
            if retired.exists():
                retired.replace(previous)
            if current.exists():
                current.replace(directory)
            if saved.exists():
                saved.replace(current)
            raise
