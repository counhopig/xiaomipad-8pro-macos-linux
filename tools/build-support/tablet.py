#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Install and update on the tablet: the steps tools/build takes for a bundle from the release's prebuilt archives, run in the
installation environment as root, with the system disk assembled on the macos partition: in place.

The partition holds the disk as its store (image/system_disk.py): block 0 the header, then the bitmap, then page i of the disk
at block 1 + bitmap blocks + i. Its page area is a loop device here, and the build writes the disk there the way it writes
disk.img on a host (apfs_vm.Local runs the jobs on this kernel), with two differences that keep the store's pages the host's:

- pages [0, WORKSPACE) of the disk are zeroed first and the main container grows only to them while it is filled; the downloads
  live in a scratch ext4 on the rest of the partition, which the container does not reach. A later attempt on the same
  geometry for the same macOS build mounts it again (MARKER), so a failed installation does not download again;
- when the scratch filesystem is gone, system_disk.finish grows the container to the whole partition and writes the end of the
  partition table, and the bitmap marks [0, WORKSPACE) and the pages finish wrote. A clear bit reads as zero, as a hole of
  disk.img does. The bitmap is written before the header, which comes last, as store_image and store_header_image write them.

Cross-build upgrades require the host transaction and a verified disjoint workspace.
"""
from contextlib import contextmanager
import ctypes
import errno
import fcntl
from functools import wraps
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import urllib.error
import urllib.request
import zlib

REPO = Path(__file__).resolve().parents[2]
SUPPORT = REPO / 'tools/build-support'
Scratch = runpy.run_path(str(REPO / 'tools/installer/ram_scratch.py'))['Scratch']
sys.path.insert(0, str(REPO / 'image'))
import apfs_vm  # noqa: E402
import build_volumes  # noqa: E402
import macos_release  # noqa: E402
import system_disk  # noqa: E402
import trust_gate  # noqa: E402

PAGE, MIB, GIB = 4096, 1 << 20, 1 << 30
# The pages the system disk fills before finish(): reserve up to 40 GiB after budgeting the scratch tail.
WORKSPACE = 40 * GIB
# The scratch filesystem: Apple's encrypted OS image (10.5 GiB), the OS cryptex encrypted and plain (5.0 GiB), the rest of the
# Apple files and the prebuilt archives unpacked (under 1 GiB), the scan's outputs and the filesystem's own.
SCRATCH = 24 * GIB
STAGES = 8
CHUNK = 128 * MIB   # an APFS chunk of 4 KiB blocks: the container grows by whole chunks
MODULE = Path('/lib/modules/apfs.ko')
PROGRAMS = Path('/opt/installer/bin')         # mkapfs, apfsck and macho-inventory built for the tablet
SUMS = Path('/opt/installer/prebuilt.sha256')  # the release's prebuilt archives: SHA-256, two spaces, file name
APPLE = ('OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS', 'StaticTrustCache', 'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache')
SCAN = 'EFI/DARWIN/scan'   # on the ESP: what an update needs of the installed system's trust (root-inventory.json, ...)
MARKER = 'scratch.json'   # in the scratch filesystem: the geometry and macOS build it was made for
READ = 256 << 10
FIRMWARE = Path('/run/owner/piano-firmware')
RELEASE = 'https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases/download'
PREBUILT_BYTES = 64 * MIB   # Initial estimate until the first progress report.
BLKZEROOUT = 0x127f
PUNCH_HOLE = 0x01 | 0x02   # FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE


def _build():
    return runpy.run_path(str(REPO / 'tools/build'))


def _fetch_inputs():
    return runpy.run_path(str(REPO / 'tools/fetch-inputs.py'))


def preflight():
    """Load every module the assembly runs, its cryptography among them: a broken environment stops at the check, before
    the first write."""
    _build()
    _fetch_inputs()
    for name in ('collection.py', 'desktop.py', 'prebuilt.py', 'firmware_cache.py'):
        runpy.run_path(str(SUPPORT / name))
    runpy.run_path(str(REPO / 'tools/boot-build-kc.py'))
    apple_members(macos_build())


class Progress:
    """Bytes done of a step's total, reported through CALLBACK(step, done, total). Where that returns False, a download ends."""

    def __init__(self, callback, step, total):
        self.callback, self.step, self.total, self.done = callback or (lambda *a: None), step, total, 0
        self.callback(step, 0, total)

    def add(self, count):
        self.done += count
        return self.callback(self.step, min(self.done, self.total), self.total)


def zero(path, start, length):
    """Make [START, START + LENGTH) of the block device read as zeros: unmapped where the kernel can guarantee the zeros
    (write-zeroes with unmap), written with zeros otherwise (UFS: no WRITE SAME, so the kernel writes zero pages)."""
    fd = os.open(path, os.O_RDWR | os.O_CLOEXEC)
    try:
        libc = ctypes.CDLL(None, use_errno=True)
        libc.fallocate.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_longlong, ctypes.c_longlong]
        if libc.fallocate(fd, PUNCH_HOLE, start, length) == 0:
            return 'unmap'
        if ctypes.get_errno() not in (errno.EOPNOTSUPP, errno.EINVAL):
            raise OSError(ctypes.get_errno(), f'{path}: fallocate')
        fcntl.ioctl(fd, BLKZEROOUT, struct.pack('<QQ', start, length))
        return 'write'
    finally:
        os.close(fd)


def loop(path, offset, size, read_only=False):
    return subprocess.check_output(['losetup', '--find', '--show', *(['--read-only'] if read_only else []), '--offset',
                                    str(offset), '--sizelimit', str(size), str(path)], text=True).strip()


def detach(device):
    subprocess.run(['losetup', '--detach', device], check=False)


def _have(path, size, sha256):
    """PATH holds SIZE bytes (None: any) of SHA256; a file that does not is removed."""
    path = Path(path)
    if not path.is_file():
        return False
    if (size is None or path.stat().st_size == size) and _sha256(path) == sha256:
        return True
    path.unlink()
    return False


def _sha256(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _fresh(*directories):
    for directory in directories:
        shutil.rmtree(directory, ignore_errors=True)
        directory.mkdir(parents=True)


def mount_scratch(device, directory, key):
    """Mount the scratch filesystem DEVICE on DIRECTORY: the one a previous attempt made for KEY when it checks clean,
    a new one otherwise. Returns 'reused' or 'new'."""
    marker = Path(directory) / MARKER
    if subprocess.run(['e2fsck', '-p', device], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode in (0, 1) \
            and subprocess.run(['mount', '-t', 'ext4', '-o', 'nodev,nosuid,noexec', device, directory], stderr=subprocess.DEVNULL).returncode == 0:
        try:
            if (not any(p.is_symlink() for p in directory.rglob('*'))
                    and json.loads(marker.read_text()) == key):
                return 'reused'
        except (OSError, ValueError):
            pass
        subprocess.run(['umount', directory], check=True)
    subprocess.run(['mkfs.ext4', '-q', '-F', '-O', '^has_journal', '-E', 'nodiscard,lazy_itable_init=1', '-m', '0', device],
                   check=True)
    subprocess.run(['mount', '-t', 'ext4', '-o', 'nodev,nosuid,noexec', device, directory], check=True)
    marker.write_text(json.dumps(key) + '\n')
    return 'new'


def _get(url, destination, progress, sha256=None):
    """URL (or a local path) into DESTINATION, checked against SHA256."""
    if re.match(r'https?://', str(url)):
        return download(url, destination, progress, lambda part: _check(url, part, sha256))
    with open(url, 'rb') as stream, open(destination, 'wb') as out:
        while block := stream.read(READ):
            out.write(block)
            progress.add(len(block))
    _check(url, destination, sha256)
    return destination


def _check(url, path, sha256):
    if sha256 and (digest := _sha256(path)) != sha256:
        Path(path).unlink()
        raise ValueError(f'{url}: SHA-256 {digest}, expected {sha256}')


def download(url, destination, progress, check, limit=512 << 20, *, opener=None):
    """Resume only an exact HTTPS range. Always rehash the whole file before publication."""
    if not url.startswith('https://'):
        raise ValueError('release requires TLS')
    part = destination.with_name(destination.name + '.part')
    offset = part.stat().st_size if part.is_file() else 0
    request = urllib.request.Request(url, headers={'Range': f'bytes={offset}-', 'Accept-Encoding': 'identity'})
    try:
        # Commit 3500c371 sets a 30-second timeout for release downloads.
        response = (opener or urllib.request.urlopen)(request, timeout=30)
    except urllib.error.HTTPError as exc:
        if offset and exc.code == 416:
            part.unlink()
            return download(url, destination, progress, check, limit, opener=opener)
        raise
    with response:
        if response.status == 200:
            offset = 0
        elif response.status != 206 or not re.fullmatch(fr'bytes {offset}-\d+/\d+', response.headers.get('Content-Range', '')):
            raise ValueError('incorrect release range')
        if not response.url.startswith('https://'):
            raise ValueError('insecure redirect')
        with open(part, 'ab' if offset else 'wb', opener=lambda p, flags: os.open(p, flags | os.O_NOFOLLOW)) as out:
            progress.add(offset)
            while data := response.read(READ):
                offset += len(data)
                if offset > limit:
                    raise ValueError('oversized release file')
                out.write(data)
                if progress.add(len(data)) is False:
                    raise InterruptedError('download interrupted')
    try:
        check(part)
    except ValueError:
        part.unlink(missing_ok=True)
        raise
    part.replace(destination)
    return destination


def parse_sha256sums(text):
    """Parse a SHA256SUMS file (64 hex digits, two spaces or space+*, filename) into {name: sha256}."""
    want = {}
    for line in text.splitlines():
        match = re.fullmatch(r'([0-9a-f]{64}) [ *](\S+)', line.strip())
        if match:
            want[match[2]] = match[1]
    return want


def release_identity():
    identity = json.loads(SUMS.with_name('release-identity.json').read_text())
    if identity['board'] != 'piano' or identity['version'] != (REPO / 'VERSION').read_text().strip():
        raise ValueError('Wrong release identity')
    return identity


def embedded(module):
    directory = SUMS.with_name('prebuilt')
    try:
        directory.lstat()
    except FileNotFoundError:
        return None
    files = module['read_dist'](directory)
    pin = module['_read'](SUMS.parent, SUMS.name, module['LIMITS'][module['SUMS_NAME']])
    module['verify_index'](files, release_identity(), hashlib.sha256(pin).hexdigest())
    return pin


def embedded_sums(sums):
    return sums.parent == SUMS.with_name('prebuilt')


def release_sums(work):
    """Use the public build's pinned index, or resolve only this exact commit through its HTTPS release metadata."""
    module = runpy.run_path(str(SUPPORT / 'prebuilt.py'))
    if embedded(module):
        return SUMS.with_name('prebuilt') / module['SUMS_NAME']
    names = sorted([*module['ARCHIVE_NAMES'].values(), module['MANIFEST_NAME']])
    path = SUMS
    if not path.is_file():
        version = (REPO / 'VERSION').read_text().strip()
        url = f'https://api.github.com/repos/counhopig/xiaomipad-8pro-macos-linux/releases/tags/v{version}'
        with urllib.request.urlopen(url, timeout=30) as response:
            release = json.loads(response.read(4 << 20))
        record, = (asset for asset in release['assets'] if asset['name'] == module['SUMS_NAME'])
        digest = record.get('digest', '')
        if not re.fullmatch('sha256:[0-9a-f]{64}', digest):
            raise ValueError('Missing release checksum digest')
        path = work / module['SUMS_NAME']
        url = f'{RELEASE}/v{version}/{path.name}'
        download(url, path, Progress(None, 'check', 4096), lambda part: _check(url, part, digest[7:]), 4096)
    text = path.read_text()
    want = parse_sha256sums(text)
    if sorted(want) != names or text != ''.join(f'{want[n]}  {n}\n' for n in names):
        raise ValueError('Invalid release checksum list')
    # Resolve the commit and complete archive set before invalidating a disk or changing a GPT.
    name = module['MANIFEST_NAME']
    manifest = work / name
    release_version = (REPO / 'VERSION').read_text().strip()
    url = f'{RELEASE}/v{release_version}/{name}'
    download(url, manifest, Progress(None, 'check', 4 << 20),
             lambda part: _check(url, part, want[name]), module['LIMITS'][name])
    identity = release_identity()
    metadata = module['_parse'](manifest.read_bytes())
    archives = metadata.pop('archives')
    if metadata != identity or archives.keys() != module['ARCHIVE_NAMES'].keys():
        raise ValueError('Wrong release for this installer')
    for role, name in module['ARCHIVE_NAMES'].items():
        if (archives[role]['filename'] != name or archives[role]['sha256'] != want[name]
                or not 0 < archives[role]['size'] <= module['LIMITS'][name]):
            raise ValueError('Invalid release archive record')
    return path


def prebuilt(source, sums, cache, output, progress=None):
    """The release's prebuilt archives from SOURCE (a release download URL or a directory), checked against SUMS (the
    installation environment's list), unpacked into OUTPUT as tools/build's hydrate leaves them."""
    module = runpy.run_path(str(SUPPORT / 'prebuilt.py'))
    pin = embedded(module)
    if pin is not None:
        source = SUMS.with_name('prebuilt')
    else:
        pin = Path(sums).read_bytes()
    want = parse_sha256sums(pin.decode())
    names = [*module['ARCHIVE_NAMES'].values(), module['MANIFEST_NAME']]
    if missing := [n for n in names if n not in want]:
        raise ValueError(f'{sums} lists no {", ".join(missing)}')
    sizes = {}
    for name in names:
        local = Path(source) / name
        sizes[name] = local.stat().st_size if local.is_file() else None
    progress = progress or Progress(None, 'download', sum(s or 0 for s in sizes.values()))
    cache.mkdir(parents=True, exist_ok=True)
    for name in names:
        if _have(cache / name, None, want[name]):
            progress.add((cache / name).stat().st_size)
            continue
        url = f'{str(source).rstrip("/")}/{name}' if re.match(r'https?://', str(source)) else Path(source) / name
        _get(url, cache / name, progress, want[name])
    (cache / module['SUMS_NAME']).write_bytes(pin)
    identity = release_identity()
    os.environ['PROJECT_REVISION'] = identity['commit'][:12]
    module['hydrate'](cache, cache.parent / 'inputs', output, _build()['_prebuilt_helpers'](), expected_identity=identity)
    return output


def boot_assets(work, sums, progress):
    """Resolve the exact ESP-route Stage 0 and UEFI in RAM before changing storage.

    The ESP route embeds neither the kernel collection nor Project in the
    Android v2 image. Use the same shim, FD, ABL transformation and writer
    as boot-build-kc, then reuse the verified downloads for assembly.
    """
    version = (REPO / 'VERSION').read_text().strip()
    output = prebuilt(f'{RELEASE}/v{version}', sums, work / 'prebuilt', work / 'build',
                      Progress(progress, 'check', PREBUILT_BYTES))
    abl = output / 'boot-inputs/piano-abl.dtb'
    if _sha256(abl) != _build()['PIN']['linux_boot_piano']['dtb_sha256']:
        raise ValueError('Wrong ABL DTB in release')
    dtb = runpy.run_path(str(REPO / 'tools/boot-build-kc.py'))['abl_dtb'](abl, work, True)
    image = work / 'uefi-esp.img'
    write = runpy.run_path(str(REPO / 'tools/boot-build-diagnostics.py'))['write_v2']
    write(image, (output / 'boot-inputs/esp-shim.bin').read_bytes(), (output / 'piano-esp.fd').read_bytes(), dtb)
    return {'stage0': output / 'stage0.bin', 'uefi_esp': image}


def apple_members(build):
    lock = tomllib.loads((REPO / 'pins/apple.lock.toml').read_text())
    pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())['desktop_collection']
    members = {m['component']: m for m in lock['member'] if m['source'] == build and m['component'] in APPLE}
    members['KernelCache'] = next(m for m in lock['member'] if m['source'] == build and m['file'] == pin['member'])
    return lock['source'][build], members


def download_member(source, member, directory, progress, mirror=None):
    """One IPSW member into DIRECTORY (its stored bytes, then the inflated or checked content), from Apple's server or, for a
    test, from MIRROR (a directory holding the members by their file names). A member already there is kept when it
    hashes to its pin; a partial download resumes."""
    final = directory / member['file']
    if _have(final, member['bytes'], member['sha256']):
        progress.add(member['compressed'])
        return final
    if mirror:
        _get(Path(mirror) / member['file'], final, progress, member['sha256'])
        return final
    fetch = _fetch_inputs()
    part = directory / (member['file'] + '.part.json')
    done, stop = threading.Event(), threading.Event()
    result = {}
    received = 0

    def arrived(count):
        nonlocal received
        received = count

    def run():
        try:
            result['part'] = fetch['download'](source, member, directory, 4, arrived, stop)
        except BaseException as error:   # noqa: BLE001 - carried to the caller
            result['error'] = error
        done.set()
    threading.Thread(target=run, daemon=True).start()
    reported = 0
    while True:
        try:
            if done.wait(1):
                break
            got = received
            if progress.add(got - reported) is False:
                raise InterruptedError('download interrupted')
        except BaseException:
            # The scratch filesystem is unmounted next: no thread may still hold the part.
            stop.set()
            done.wait()
            raise
        reported = got
    if 'error' in result:
        raise result['error']
    progress.add(member['compressed'] - reported)
    with Scratch('inflate-', directory) as stage:
        try:
            content, digest = fetch['finish'](member, result['part'], stage / final.name)
            if digest != member['sha256']:
                raise ValueError(f'{member["file"]}: SHA-256 {digest}, pinned {member["sha256"]}')
        except (zlib.error, ValueError):
            result['part'].unlink(missing_ok=True)
            part.unlink(missing_ok=True)
            raise
        os.replace(content, final)
    result['part'].unlink(missing_ok=True)
    part.unlink(missing_ok=True)
    return final


def decryption_key(member, archive, mirror=None):
    """The key of an Apple Encrypted Archive member, through the FCS key Apple's server (or MIRROR) holds for it."""
    aea = runpy.run_path(str(REPO / 'tools/apple_aea.py'))
    _, _, values = aea['metadata'](archive)
    key_file = Path(mirror or '/nonexistent') / 'keys' / (member['file'] + '.fcs.pem')
    pem = key_file.read_bytes() if key_file.is_file() else aea['fcs_key_pem'](values)
    if hashlib.sha256(pem).hexdigest() != member['fcs_key_sha256']:
        raise ValueError(f'{member["file"]}: the FCS key is not the pinned one')
    return aea['archive_key'](values, pem)


def decrypt(member, archive, key, target, offset, progress):
    """An Apple Encrypted Archive member into TARGET at OFFSET (a file, or the system disk itself), checked against its pin."""
    aea = runpy.run_path(str(REPO / 'tools/apple_aea.py'))
    reported = 0

    def report(done, total):
        nonlocal reported
        progress.add(done - reported)
        reported = done

    size, digest = aea['decrypt'](archive, target, key, offset=offset, progress=report, workers=min(4, os.cpu_count() or 1))
    if (size, digest) != (member['plain_bytes'], member['plain_sha256']):
        raise ValueError(f'{member["plain"]}: {size} bytes, SHA-256 {digest}; pinned {member["plain_bytes"]}, '
                         f'{member["plain_sha256"]}')


def project_image(tools, recipe, work):
    """The packed project image (build_volumes.py Project), in WORK."""
    from packed_ramdisk import pack
    profile = tomllib.loads(recipe.read_text())
    profile['base'] = recipe.parent
    with tempfile.TemporaryDirectory(dir=work) as folder:
        tmp = Path(folder)
        disk = tmp / 'project.img'
        build_volumes.empty(disk, build_volumes.project_size_mib(profile) << 20)
        apfs_vm.run([tools.mkapfs(), '-L', 'Project', '-u', build_volumes.UUID['Project'], disk])
        build_volumes.project(tools, disk, tmp, profile)
        packed = work / 'scratch-project.img'
        packed.unlink(missing_ok=True)
        pack(disk, packed)
    return packed


def collection(output):
    """The kernel collection of the prebuilt kernel and drivers with Apple's (KernelCache, decompressed into driver-inputs)."""
    # The audited native descriptors use absolute /build paths. Only publish
    # that alias during the link, under the exclusive installer lock.
    alias = Path('/build')
    alias.symlink_to(output.resolve())
    try:
        subprocess.run([sys.executable, SUPPORT / 'collection.py', '--persistent-data'], check=True, cwd=output / 'builder',
                       env=dict(os.environ, PYTHONDONTWRITEBYTECODE='1'), stdout=subprocess.DEVNULL)
    finally:
        alias.unlink()
    return output / 'kernelcollection-persistent.bin'


def base_collection(kernelcache, output):
    pin = tomllib.loads((REPO / 'pins/kernel-build.lock.toml').read_text())['desktop_collection']
    target = output / 'driver-inputs/desktop_collection.bin'
    target.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, SUPPORT / 'decompress-kernelcache.py', kernelcache, target, '--sha256', pin['sha256']],
                   check=True, stdout=subprocess.DEVNULL)


def boot_files(build, output, anchor, inventory, seed, trust, project, layout, destination):
    """BOOT.BIN and the boot_a image of the ESP route (tools/build pack_boot --esp, the parts from the prebuilt archives)."""
    abl = output / 'boot-inputs/piano-abl.dtb'
    if build['digest'](abl) != build['PIN']['linux_boot_piano']['dtb_sha256']:
        raise ValueError(f'{abl}: not the pinned bootloader DTB')
    system = next(v for v in layout['main']['volumes'] if v['role'] == 1)
    destination.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, REPO / 'tools/boot-build-kc.py', '--kc', output / 'kernelcollection-persistent.bin',
                    '--fd', output / 'piano-esp.fd', '--dtb', abl, '--abl-splash-region',
                    '--shim', output / 'boot-inputs' / 'esp-shim.bin', '--board-dtb', output / 'boot-inputs' / 'board.dtb',
                    '--root-image', anchor, '--trust-inventory', inventory, '--root-volume-uuid', system['uuid'],
                    '--data-seed', seed, '--trust-cache', trust, '--project-image', project,
                    '--boot-args', build['boot_arguments'](output, True, reset_after=0),
                    '--output', destination / 'boot.img', '--esp-bundle', destination / 'BOOT.BIN'],
                   check=True, env=dict(os.environ, PYTHONDONTWRITEBYTECODE='1'), stdout=subprocess.DEVNULL)
    return destination / 'BOOT.BIN', destination / 'boot.img'


def bind(path, anchor):
    """Bind an inventory to ANCHOR, the file that stands for the system disk once it is a partition (trust_gate binds by stat)."""
    record = json.loads(Path(path).read_text())
    record.update(trust_gate.root_binding(anchor))
    trust_gate.write_inventory(Path(path), record)
    return record


def _layouts():
    return runpy.run_path(str(REPO / 'boot/menu/config.py'))['LAYOUTS']


def desktop_dir(output):
    """Where tools/build desktop keeps the desktop's recipe, which the boot arguments read (the Wi-Fi country)."""
    (output / 'desktop').mkdir(exist_ok=True)
    return output / 'desktop'


def boot_a(output, boot, out):
    """The parts of boot_a, named as an install bundle names them."""
    shutil.copyfile(boot, out / 'uefi-esp.img')
    shutil.copyfile(output / 'stage0.bin', out / 'stage0.bin')
    return {'uefi_esp': out / 'uefi-esp.img', 'stage0': out / 'stage0.bin'}


def esp_tree(esp, layout_name, output, payload, version, scan):
    """The files the ESP holds (tools/installer-pack esp.fat), and SCAN {name: path} under EFI/DARWIN/scan."""
    menu = runpy.run_path(str(REPO / 'boot/menu/config.py'))
    systems = menu['LAYOUTS'][layout_name]
    for directory in ('EFI/DARWIN', 'EFI/UniXNU', SCAN):
        (esp / directory).mkdir(parents=True, exist_ok=True)
    shutil.copyfile(payload, esp / 'EFI/DARWIN/BOOT.BIN')
    (esp / 'EFI/DARWIN/VERSION').write_text(json.dumps(version, sort_keys=True) + '\n')
    (esp / 'EFI/UniXNU/unixnu.toml').write_text(menu['generate_unixnu_toml'](systems), encoding='utf-8')
    for name in ('UniXNU.efi', *(('Ext4Dxe.efi',) if 'linux' in systems else ())):
        shutil.copyfile(output / name, esp / 'EFI/UniXNU' / name)
    for name, path in scan.items():
        shutil.copyfile(path, esp / SCAN / name)


def store_commit(partition, pages, present_pages):
    """The bitmap marking PRESENT_PAGES (a set and a [0, n) prefix), then the header: the store opens only once both are in."""
    prefix, extra = present_pages
    if pages != system_disk.store_pages(system_disk.size_of(partition)) or not 0 < prefix <= pages or any(
            p < prefix or p >= pages for p in extra):
        raise ValueError('invalid store extent')
    bitmap = bytearray(system_disk.bitmap_blocks(pages) * PAGE)
    bitmap[:prefix // 8] = b'\xff' * (prefix // 8)
    for page in [*range(prefix // 8 * 8, prefix), *extra]:
        bitmap[page >> 3] |= 1 << (page & 7)
    present = sum(bin(b).count('1') for b in bitmap)   # int.bit_count needs 3.10; this is fine for a ~3 MiB bitmap
    fd = os.open(partition, os.O_RDWR | os.O_CLOEXEC)
    try:
        system_disk.write_metadata(fd, {1: bitmap})
        system_disk.write_metadata(fd, {0: system_disk.store_header(pages, present)})
    finally:
        os.close(fd)
    return present


@contextmanager
def scratch_filesystem(partition, offset, size, directory, key):
    """The scratch filesystem on SIZE bytes of the partition from OFFSET, mounted on DIRECTORY: 'reused' or 'new' (mount_scratch,
    KEY and the place). What follows may write over it, so its marker goes with it; a failure keeps both."""
    directory.mkdir(parents=True, exist_ok=True)
    device = loop(partition, offset, size)
    try:
        state = mount_scratch(device, directory, dict(key, offset=offset, bytes=size))
        try:
            yield state
            (directory / MARKER).unlink()
            subprocess.run(['umount', directory], check=True)
        except BaseException:
            subprocess.run(['umount', '-l', directory], check=False)
            raise
    finally:
        detach(device)


def region_recipe(profile, target):
    """Never put an account name, password or arbitrary file specification on the ESP."""
    settings = tomllib.loads(profile.read_text())['settings']
    target.write_text('[settings]\n' + ''.join(f'{key} = {json.dumps(settings[key])}\n'
                                               for key in ('language', 'locale', 'time_zone') if key in settings))
    return target


def bind_scan(esp, record):
    record['scan'] = {name: _sha256(esp / SCAN / name)
                      for name in ('root-inventory.json', 'apple.trustcache', 'disk.json', 'recipe.toml')}
    (esp / 'EFI/DARWIN/VERSION').write_text(json.dumps(record, sort_keys=True) + '\n')


def check_scan(esp, logical):
    """Reject legacy, incomplete or stale inventory before even fetching KernelCache."""
    installed = json.loads((esp / 'EFI/DARWIN/VERSION').read_text())
    limits = {'root-inventory.json': 64 << 20, 'apple.trustcache': 32 << 20, 'disk.json': MIB, 'recipe.toml': 4096}
    if installed.get('disk_bytes') != logical or set(installed.get('scan', {})) != set(limits):
        raise ValueError('Missing scan or incompatible disk. Use host recovery.')
    for name, limit in limits.items():
        path = esp / SCAN / name
        if not 0 < path.stat().st_size <= limit or installed['scan'][name] != _sha256(path):
            raise ValueError('Damaged scan. Use host recovery.')
    layout = json.loads((esp / SCAN / 'disk.json').read_text())
    for name, (offset, size) in zip(('isc', 'main'), system_disk.geometry(logical)):
        if layout[name]['offset'] != offset or layout[name]['size'] != size:
            raise ValueError('Wrong system disk geometry')
    records = json.loads((esp / SCAN / 'root-inventory.json').read_text())['records']
    expected = macos_release.version_record(installed['version'], records, logical)
    if any(installed.get(k) != v for k, v in expected.items()):
        raise ValueError('Wrong macOS inventory')
    profile = tomllib.loads((esp / SCAN / 'recipe.toml').read_text())
    if set(profile) != {'settings'} or set(profile['settings']) - {'language', 'locale', 'time_zone'}:
        raise ValueError('Invalid region recipe')
    return installed


def make_system(disk, size, grown, logical, layout, recipe, downloads, progress, out, stats, *, model=None, fingerprint=None,
                prebuilt_source=None, sums=SUMS, apple_mirror=None, module=MODULE, programs=PROGRAMS):
    """Download into DOWNLOADS (the scratch filesystem) and make the system disk of SIZE bytes on the block device DISK (GROWN:
    build_volumes.system's), then the files that go with it on the ESP and in boot_a for a tablet whose system disk has LOGICAL
    bytes. Returns (the disk's layout, the ESP files' directory, the boot_a parts, VERSION's record, the Progress)."""
    build = _build()
    _, main = system_disk.geometry(size)
    began = time.monotonic()
    work, output, cache = downloads / 'work', downloads / 'build', downloads / 'apple'
    _fresh(work, output)
    cache.mkdir(exist_ok=True)
    tools = apfs_vm.Local(work, module, programs)
    # Downloads: the prebuilt archives, Apple's OS image (decrypted straight into the main container's place), the rest.
    # What a previous attempt finished is kept: the OS image (decrypted again, the zeroing cleared its place) and the
    # other members as their plain images.
    version = (REPO / 'VERSION').read_text().strip()
    source = prebuilt_source or f'{RELEASE}/v{version}'
    ipsw, members = apple_members(build['PIN']['desktop_collection']['build'])
    prebuilt_bytes = sum((Path(source) / n).stat().st_size for n in runpy.run_path(str(SUPPORT / 'prebuilt.py'))
                         ['ARCHIVE_NAMES'].values()) if Path(str(source)).is_dir() else PREBUILT_BYTES
    fetched = Progress(progress, 'download', prebuilt_bytes + sum(m['compressed'] for m in members.values()))
    prebuilt(source, sums, downloads / 'prebuilt', output, fetched)
    images, encrypted = {}, []
    for component in ('OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS', 'StaticTrustCache', 'Cryptex1,SystemTrustCache',
                      'Cryptex1,AppTrustCache', 'KernelCache'):
        member = members[component]
        plain = cache / member['plain'] if member.get('plain') and component != 'OS' else None
        if plain and _have(plain, member['plain_bytes'], member['plain_sha256']):
            fetched.add(member['compressed'])
            images[component] = plain
            continue
        archive = download_member(ipsw, member, cache, fetched, apple_mirror)
        if component == 'OS' or plain:
            encrypted.append((member, archive, decryption_key(member, archive, apple_mirror), plain))
            images[component] = plain
        else:
            images[component] = archive
    stats['downloaded'] = fetched.done
    stats['download_s'] = round(time.monotonic() - began)
    # The first stage is the decryption, counted in its bytes, which weigh the others.
    assembling = time.monotonic()
    stage = sum(member['plain_bytes'] for member, *_ in encrypted)
    steps = Progress(progress, 'assemble', STAGES * stage)
    for member, archive, key, plain in encrypted:
        if plain:
            decrypt(member, archive, key, plain, 0, steps)
            archive.unlink()
        else:
            decrypt(member, archive, key, disk, main[0], steps)
    # The system disk: the desktop's recipe, the volumes (tools/build desktop), Apple's trust cache.
    desktop = runpy.run_path(str(SUPPORT / 'desktop.py'))
    # Keep the full account recipe under the RAM output. Only region settings
    # are needed by boot_arguments in the resumable on-disk build directory.
    profile = desktop['desktop_recipe'](output, recipe, desktop_dir(out), firmware_root=FIRMWARE)
    region_recipe(profile, desktop_dir(output) / 'desktop.toml')
    recipe_data = tomllib.loads(profile.read_text())
    recipe_data['base'] = profile.parent
    layout_record = build_volumes.system(tools, Path(disk), size, images.get, recipe_data, False, tmp=work, grown=grown)
    # Only fresh installs and reinstalls own Data. Updates preserve it, including legacy assets.
    if fingerprint:
        container = (Path(disk), layout_record['main']['offset'], grown)
        desktop['install_fingerprint'](tools, container, fingerprint, work)
    steps.add(stage)
    anchor = work / 'disk.json'
    anchor.write_text(json.dumps(layout_record, indent=2) + '\n')
    seed = work / 'scratch-disk.img'
    system_disk.empty_seed(seed, logical)
    apple = runpy.run_path(str(REPO / 'image/apple_trust.py'))['apple_bundle'](
        cache, [m for m in members.values() if m['component'] in APPLE])
    (work / 'apple.trustcache').write_bytes(apple)
    project = project_image(tools, profile, work)
    steps.add(stage)
    # The trust scan of the final volumes, bound to disk.json (it stands for the disk), the trust cache.
    scanner = Path(programs) / 'macho-inventory'
    inventory = trust_gate.scan(disk, seed, work, scanner, project_image=project, tools=tools, layout=layout_record)
    bind(work / 'root-inventory.json', anchor)
    inventory = bind(work / 'inventory.json', anchor)
    trust = work / 'graphics.trustcache'
    trust.write_bytes(trust_gate.make_trust(inventory['records'], apple))
    stats['scan_s'] = round(time.monotonic() - assembling)
    steps.add(stage)
    # The kernel collection and BOOT.BIN.
    base_collection(images['KernelCache'], output)
    collection(output)
    payload, boot = boot_files(build, output, anchor, work / 'inventory.json', seed, trust, project, layout_record, work)
    steps.add(stage)
    roots = json.loads((work / 'root-inventory.json').read_text())['records']
    record = macos_release.version_record(version, roots, logical, project.read_bytes())
    scan = {'root-inventory.json': work / 'root-inventory.json', 'apple.trustcache': work / 'apple.trustcache',
            'disk.json': anchor, 'recipe.toml': region_recipe(profile, work / 'region.toml')}
    esp_tree(out / 'esp', layout, output, payload, record, scan)
    files = boot_a(output, boot, out)
    stats['assemble_s'] = round(time.monotonic() - assembling)
    return layout_record, out / 'esp', files, record, steps


def _assembly_output(assemble):
    """Hand off a new result tree only on success. Never clean up caller output."""
    @wraps(assemble)
    def run(*args, out=None, **kwargs):
        if out is not None:
            out = Path(out)
            if out.is_symlink() or out.exists() and any(out.iterdir()):
                raise ValueError('Expected an empty output directory')
            out.mkdir(parents=True, exist_ok=True)
        scratch = Scratch('piano-assembly-', out)
        try:
            return assemble(*args, out=scratch.path, **kwargs)
        except BaseException:
            scratch.cleanup()
            raise
    return run


def macos_build():
    return _build()['PIN']['desktop_collection']['build']


def workspace_of(partition_bytes, pages):
    """The store's first page on the partition and the pages from it to assemble in, which leave SCRATCH after them."""
    first = 1 + system_disk.bitmap_blocks(pages)
    workspace = min(WORKSPACE, partition_bytes - first * PAGE - SCRATCH) // PAGE
    if (partition_bytes % PAGE or pages != system_disk.store_pages(partition_bytes)
            or workspace * PAGE < 32 * GIB or workspace > pages):
        raise ValueError('Not enough space for system and scratch')
    return first, workspace


@_assembly_output
def assemble(device, layout, recipe, downloads, progress=None, *, out=None, module=MODULE, programs=PROGRAMS, **sources):
    """Download the Apple files and the prebuilt archives and assemble the system disk on the macos partition DEVICE (a
    block device) for install layout LAYOUT; RECIPE: a recipe file as tools/build --recipe takes, None for the default
    account. DOWNLOADS: an empty directory where the scratch filesystem is mounted. PROGRESS(step, done, total): 'download' in
    bytes, then 'assemble' in its steps. MODULE: apfs.ko for this kernel; PROGRAMS: the directory of mkapfs, apfsck and
    macho-inventory. A private child of OUT (RAM by default) receives esp/ and the boot_a parts.
    SOURCES: MODEL, the tablet's (its Wi-Fi firmware; None: the board's); PREBUILT_SOURCE, the release's download URL by
    default, and SUMS its digests; APPLE_MIRROR, a directory of the IPSW members, for a test. Returns {'esp': that tree,
    'files': {'stage0', 'uefi_esp'}, 'version': EFI/DARWIN/VERSION's record, 'stats': what it measured}."""
    began = time.monotonic()
    partition, downloads = device, Path(downloads)
    partition_bytes = system_disk.size_of(partition)
    pages = system_disk.store_pages(partition_bytes)
    logical = pages * PAGE
    first, workspace = workspace_of(partition_bytes, pages)
    _, main = system_disk.geometry(logical)
    grown = (workspace * PAGE - main[0]) // CHUNK * CHUNK
    tail = partition_bytes - (first + workspace) * PAGE
    stats = dict(partition_bytes=partition_bytes, logical=logical, workspace=workspace * PAGE, grown=grown)
    # No header (a store stopped from here on does not open), [0, WORKSPACE) zeros, the scratch filesystem on the rest.
    subprocess.run(['blockdev', '--setrw', partition], check=True)   # the installation environment starts disks read-only
    fd = os.open(partition, os.O_RDWR | os.O_CLOEXEC)
    try:
        system_disk.write_metadata(fd, {0: bytes(PAGE)})
    finally:
        os.close(fd)
    stats['zeroed'] = zero(partition, first * PAGE, workspace * PAGE)
    disk = loop(partition, first * PAGE, logical)
    try:
        with scratch_filesystem(partition, (first + workspace) * PAGE, tail, downloads, dict(macos=macos_build())) as state:
            stats['scratch'] = state
            _, esp, files, record, steps = make_system(disk, logical, grown, logical, layout, recipe, downloads, progress, out,
                                                       stats, module=module, programs=programs, **sources)
        stage = steps.total // STAGES
        steps.add(stage)
        # The container grows to its partition; apfsck over the final disk; the bitmap, then the header.
        mkapfs = Path(programs) / 'mkapfs'
        written = system_disk.finish(disk, mkapfs)
        final = system_disk.volumes(disk, mkapfs)
        (esp / SCAN / 'disk.json').write_text(json.dumps(final, indent=2) + '\n')
        bind_scan(esp, record)
        stats['finish_pages'] = len(written)
        with tempfile.TemporaryDirectory() as folder:   # the jobs' directory went with the scratch filesystem
            build_volumes.check(apfs_vm.Local(folder, module, programs), disk, final, Path(folder))
        steps.add(stage)
    finally:
        detach(disk)
    stats['present'] = store_commit(partition, pages, (workspace, {p for p in written if p >= workspace}))
    steps.add(stage)
    stats['total_s'] = round(time.monotonic() - began)
    return dict(esp=esp, files=files, version=record, stats=stats)


def update_bytes():
    """What update() downloads."""
    _, members = apple_members(_build()['PIN']['desktop_collection']['build'])
    return PREBUILT_BYTES + members['KernelCache']['compressed']


@_assembly_output
def update(esp, layout, downloads, progress=None, *, out=None, model=None, prebuilt_source=None, sums=SUMS,
           apple_mirror=None, module=MODULE, programs=PROGRAMS, cache=None):
    """An update that keeps macOS: only the kernel collection member and the prebuilt archives are downloaded, into a private
    folder in DOWNLOADS or a server-owned CACHE across attempts. The trust cache combines the installed system's
    scan (ESP's EFI/DARWIN/scan, with the installation's recipe) with the
    new project image's. The system disk is neither mounted nor read. ESP: the mounted ESP, read only. Returns {'files':
    {'payload', 'version', 'uni_xnu_efi', 'stage0', 'uefi_esp', and 'ext4_dxe' for a LAYOUT with Linux}, 'version': the
    record}, the files in a private child of OUT (RAM by default). Arguments otherwise as assemble()."""
    downloads = Path(downloads)
    downloads.mkdir(parents=True, exist_ok=True)
    with Scratch('update-', downloads) as scratch:
        return _update(esp, layout, scratch, progress, out, prebuilt_source, sums, apple_mirror, module, programs, cache)


def _update(esp, layout, scratch, progress, out, prebuilt_source, sums, apple_mirror, module, programs, cache):
    build = _build()
    esp, downloads = Path(esp), scratch
    work, output = downloads / 'work', downloads / 'build'
    work.mkdir()
    output.mkdir()
    tools = apfs_vm.Local(work, module, programs)
    installed = check_scan(esp, json.loads((esp / 'EFI/DARWIN/VERSION').read_text())['disk_bytes'])
    version = (REPO / 'VERSION').read_text().strip()
    source = prebuilt_source or f'{RELEASE}/v{version}'
    ipsw, members = apple_members(build['PIN']['desktop_collection']['build'])
    kernelcache = members['KernelCache']
    key = (version, _sha256(sums), installed['macos'], kernelcache['sha256'])
    downloads = cache.directory(key) if cache is not None else work.parent / 'downloads'
    fetched = Progress(progress, 'download', update_bytes())
    prebuilt(source, sums, downloads / 'prebuilt', output, fetched)
    archive = download_member(ipsw, kernelcache, downloads, fetched, apple_mirror)
    anchor = work / 'disk.json'
    shutil.copyfile(esp / SCAN / 'disk.json', anchor)
    layout_record = json.loads(anchor.read_text())
    for name in ('root-inventory.json', 'apple.trustcache'):
        shutil.copyfile(esp / SCAN / name, work / name)
    bind(work / 'root-inventory.json', anchor)
    seed = work / 'scratch-disk.img'
    system_disk.empty_seed(seed, installed['disk_bytes'])
    recipe = esp / SCAN / 'recipe.toml'
    profile = runpy.run_path(str(SUPPORT / 'desktop.py'))['desktop_recipe'](output, recipe if recipe.is_file() else None,
                                                                            desktop_dir(output), firmware_root=FIRMWARE)
    project = project_image(tools, profile, work)
    scanner = Path(programs) / 'macho-inventory'
    inventory = trust_gate.scan(anchor, seed, work, scanner, root_inventory=work / 'root-inventory.json', project_image=project,
                                tools=tools)
    trust = work / 'graphics.trustcache'
    trust.write_bytes(trust_gate.make_trust(inventory['records'], (work / 'apple.trustcache').read_bytes()))
    base_collection(archive, output)
    collection(output)
    payload, boot = boot_files(build, output, anchor, work / 'inventory.json', seed, trust, project, layout_record, work)
    roots = json.loads((work / 'root-inventory.json').read_text())['records']
    record = macos_release.version_record(version, roots, installed['disk_bytes'], project.read_bytes())
    record['scan'] = installed['scan']
    files = boot_a(output, boot, out)
    shutil.copyfile(payload, out / 'BOOT.BIN')
    (out / 'VERSION').write_text(json.dumps(record, sort_keys=True) + '\n')
    files.update(payload=out / 'BOOT.BIN', version=out / 'VERSION')
    names = dict(uni_xnu_efi='UniXNU.efi', **({'ext4_dxe': 'Ext4Dxe.efi'} if 'linux' in _layouts()[layout] else {}))
    for role, name in names.items():
        shutil.copyfile(output / name, out / name)
        files[role] = out / name
    return dict(files=files, version=record)
