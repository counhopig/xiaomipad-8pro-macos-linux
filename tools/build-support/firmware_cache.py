# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Private assembly. Only the board manifest supplies paths and bounds."""
import hashlib
import json
import os
import re
from pathlib import Path
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import stock_schema as stock
from stock_schema import inventory, need, read_file


def pins():
    rows = stock.load(ROOT / 'pins/stock-piano.toml')['firmware']
    return sorted((dict(path=r['output'], size=r['bytes'], **r) for r in rows), key=lambda e: e['path'])


def checked(root, name, size, digest):
    try:
        data = read_file(root, name, size)
    except OSError as exc:
        raise ValueError(f'Missing or unsafe owner firmware: {name}') from exc
    need(len(data) == size and hashlib.sha256(data).hexdigest() == digest, f'Firmware changed: {name}')
    return data


def verified(root, name, size, digest):
    need(root is not None, 'Supply a private piano-firmware directory')
    checked(root, name, size, digest)
    return Path(root) / name


def parse_inventory(data, files):
    def unique(pairs):
        result = dict(pairs)
        need(len(result) == len(pairs), 'Duplicate firmware inventory key')
        return result

    need(0 < len(data) <= 65536, 'Invalid firmware inventory length')
    try:
        record = json.loads(data.decode(), object_pairs_hook=unique)
    except RecursionError as error:
        raise ValueError('Invalid firmware inventory depth') from error
    expected = {e['path'] for e in files}
    need(isinstance(record, dict) and set(record) in ({'schema', 'board', 'files'}, {'schema', 'board', 'files', 'sizes'})
         and type(record['schema']) is int and record['schema'] == 1 and record['board'] == 'piano'
         and isinstance(record['files'], dict) and set(record['files']) == expected
         and all(isinstance(d, str) and re.fullmatch('[0-9a-f]{64}', d) for d in record['files'].values()),
         'Invalid firmware inventory')
    if 'sizes' in record:
        need(isinstance(record['sizes'], dict) and set(record['sizes']) == expected and
             all(type(n) is int and n > 0 for n in record['sizes'].values()), 'Invalid firmware lengths')
    return record


def inspect_file(root, pin, record=None, *, source=None):
    name = pin['path']
    limit = pin.get('max_bytes', pin['size'])
    data = read_file(root, source or name, limit)
    if 'format' in pin:
        info = stock.identify(pin, data)
    else:
        info = dict(size=len(data), sha256=hashlib.sha256(data).hexdigest())
        need(record or info == dict(size=pin['size'], sha256=pin['sha256']), 'Invalid pinned firmware')
    if record is not None:
        need(record['files'][name] == info['sha256'] and
             ('sizes' not in record or record['sizes'][name] == info['size']), f'Owner firmware mismatch: {name}')
    return dict(path=name, **info), data


def owner_entry(root, name, reference=None, *, source=None):
    # A downstream board can supply a stricter, explicit replacement pin.
    files = pins()
    policy = next((e for e in files if e['path'] == name), None)
    if reference and (not policy or reference['sha256'] != policy['sha256']):
        return dict(path=name, size=reference['size'], sha256=reference['sha256']), checked(
            root, source or name, reference['size'], reference['sha256'])
    need(policy is not None, 'Unknown owner firmware path')
    try:
        marker = read_file(root, 'COMPLETE', 65536)
    except FileNotFoundError:
        record = None
    else:
        record = parse_inventory(marker, files)
    try:
        return inspect_file(root, policy, record, source=source)
    except OSError as error:
        raise ValueError(f'Missing or unsafe owner firmware: {name}') from error


def resolve(root, files=None, *, require_index=False):
    """Capture raw local inputs once. Never re-baseline an existing generation."""
    files = pins() if files is None else files
    try:
        marker = read_file(root, 'COMPLETE', 65536)
    except FileNotFoundError:
        if require_index:
            raise
        record = None
    else:
        record = parse_inventory(marker, files)
    return [inspect_file(root, pin, record)[0] for pin in files]


def bundle_inventory(root, *, required):
    """Only the original WCN7860 set can boot without a complete ESP generation."""
    files = pins()
    missing = [p['path'] for p in files if not (root / p['path']).is_file()]
    if not missing:
        return resolve(root, files)
    detail = 'A complete ESP firmware set is required. Missing ' + ', '.join(missing)
    need(not required, detail)
    for pin in files:
        if pin['path'].startswith('WCN7860/'):
            try:
                checked(root, pin['path'], pin['size'], pin['sha256'])
            except ValueError as error:
                raise ValueError(f"Missing or changed {pin['path']}. {detail}") from error
    return None


def valid_generation(directory, files):
    try:
        resolve(directory, files, require_index=True)
        return True
    except (ValueError, OSError, RecursionError):
        return False


def write_checked(directory, name, data, entry):
    target = directory / name
    target.parent.mkdir(parents=True, exist_ok=True)
    with target.open('xb') as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())
    verified(directory, name, entry['size'], entry['sha256'])


def stage_esp(root, esp):
    """Build a complete generation on the host before installer-pack makes the private FAT image."""
    files = pins()
    actual = resolve(root, files)
    parent = Path(esp) / 'EFI/DARWIN/firmware'
    parent.mkdir(parents=True, exist_ok=True)
    current = parent / 'current'
    with tempfile.TemporaryDirectory(dir=parent) as stage:
        directory = Path(stage) / 'generation'
        for e in actual:
            name = e['path']
            write_checked(directory, name, checked(root, name, e['size'], e['sha256']), e)
        marker = json.dumps(inventory(actual), sort_keys=True).encode()
        write_checked(directory, 'COMPLETE', marker, dict(size=len(marker), sha256=hashlib.sha256(marker).hexdigest()))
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
            need(resolve(current, files, require_index=True) == actual, 'Published firmware readback mismatch')
            if rotate:
                if previous.exists():
                    previous.rename(retired)
                saved.rename(previous)
        except (ValueError, OSError):
            if retired.exists():
                retired.replace(previous)
            if current.exists():
                current.replace(directory)
            if saved.exists():
                saved.replace(current)
            raise
