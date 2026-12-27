# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Transfer private firmware in format-2 bundles without rewriting a live ESP."""
import hashlib
import json
import mmap
from pathlib import Path
import runpy
import shlex

from layout import need

CACHE = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'build-support/firmware_cache.py'))
BASE = 'EFI/DARWIN/firmware'
INDEX = 'esp_firmware'
REQUIRED = 'esp_firmware_sha256'


def members():
    # Never use paths supplied by the bundle or by a device as commands.
    pins = CACHE['pins']()
    need(len(pins) == 17 and len({p['path'] for p in pins}) == len(pins), 'Incomplete piano firmware pins')
    for i, pin in enumerate(pins):
        yield f'{INDEX}_{i:02}', f'esp-firmware-{i:02}.bin', pin['path'], pin['size'], pin['sha256']
    data = json.dumps(CACHE['inventory'](pins), sort_keys=True).encode()
    yield INDEX, 'esp-firmware.json', 'COMPLETE', len(data), hashlib.sha256(data).hexdigest()


def add_to_bundle(esp_files, version, add, *, required):
    """Also bind the inventory to VERSION, a file covered by UPDATE.TXN."""
    base = esp_files / BASE
    if not required and not base.exists():
        return
    for role, name, rel, size, sha in members():
        source = CACHE['verified'](base / 'current', rel, size, sha)
        entry = add(role, source, name)
        need(entry['bytes'] == size and entry['sha256'] == sha, f'Firmware changed while packing {rel}')
        if role == INDEX:
            version[REQUIRED] = sha


def read_bundle(installer):
    manifest = installer.manifest
    roles = {role for role in manifest['files'] if role.startswith(INDEX)}
    installer.verify_files(['version'])
    try:
        version = json.loads(installer.file('version').read_bytes())
    except ValueError:
        version = None
    marker = version.get(REQUIRED) if isinstance(version, dict) else None
    if not roles and REQUIRED not in manifest and marker is None:
        # The first Option A packer put COMPLETE only in esp.fat. Its sorted
        # JSON starts at a FAT cluster boundary. Never silently treat that
        # image as a legacy embedded build. Only use this hint to refuse.
        if isinstance(version, dict):
            with installer.file('esp').open('rb') as image, mmap.mmap(image.fileno(), 0, access=mmap.ACCESS_READ) as fat:
                need(fat.find(b'{"board": "piano", "files": {') < 0,
                     'Image-only ESP firmware bundle. Rebuild with a firmware-aware installer-pack.')
        return []  # Older source bundles have embedded driver images.
    expected = list(members())
    need(roles == {role for role, *_ in expected}, 'Incomplete ESP firmware bundle')
    need(marker == manifest.get(REQUIRED) == expected[-1][-1], 'Incompatible ESP firmware inventory')
    files = []
    for role, name, rel, size, sha in expected:
        need(manifest['files'][role] == dict(name=name, bytes=size, sha256=sha),
             f'Invalid firmware record for {rel}')
        path = CACHE['verified'](installer.bundle, name, size, sha)
        files.append((rel, path, sha))
    return files


def matches(esp, files):
    for rel, _, sha in files:
        name = f'{BASE}/current/{rel}'
        if not esp.exists(name):
            return False
        actual = esp.channel.run('sha256sum ' + shlex.quote(f'{esp.mountpoint}/{name}')).split()
        if not actual or actual[0] != sha:
            return False
    return True


def publish(esp, files):
    """Called on the RW mount, before any BOOT.BIN rotation. Only the last
    rename exposes the staged directory. Recover an interrupted move on retry."""
    run = esp.channel.run
    base = f'{esp.mountpoint}/{BASE}'
    current, pending, saved = (shlex.quote(base + '/' + s) for s in ('current', 'update.new', 'update.old'))

    def exists(directory):
        return run(f'if [ -d {directory} ]; then echo present; fi') == 'present'

    def move(src, dst):
        run(f'mv {src} {dst} && sync')

    if exists(saved) and not exists(current):
        move(saved, current)
    run(f'rm -rf {pending}')
    # write_bytes verifies both the USB upload and the on-disk readback.
    # The inventory is the last member, after all its pinned files.
    for rel, path, sha in files:
        data = path.read_bytes()
        need(hashlib.sha256(data).hexdigest() == sha, f'Firmware changed during update: {rel}')
        esp.write_bytes(f'{BASE}/update.new/{rel}', data, mount=False)
    had_current = exists(current)
    if had_current:
        run(f'rm -rf {saved}')
    try:
        if had_current:
            move(current, saved)
        move(pending, current)
        need(matches(esp, files), 'Published ESP firmware readback mismatch')
    except Exception:
        if not exists(pending) and exists(current):
            move(current, pending)
        if had_current and exists(saved) and not exists(current):
            move(saved, current)
        raise
