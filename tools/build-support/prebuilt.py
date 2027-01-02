# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Piano public release builder and offline verifier.

Archive roles and APFS staging follow yzddmr6/onepluspad-2pro-macos at
4c19514fc7847b5dd0d81e6828c0347e28923fb3. Only the explicit, verified
products below cross the boundary into the private assembler.
"""
from contextlib import contextmanager
import ctypes
import hashlib
import io
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tarfile
import tempfile
from urllib.parse import urlsplit
import urllib.request

SUPPORT = Path(__file__).resolve().parent
REPO = SUPPORT.parents[1]
AUDIT = runpy.run_path(str(SUPPORT / 'prebuilt_audit.py'))
HOST = runpy.run_path(str(SUPPORT / 'prebuilt_host.py'))
check = AUDIT['check']
ARCHIVE_NAMES = {role: f'piano-prebuilt-{role}.tar.zst' for role in ('boot', 'host-tools', 'kernel', 'userland')}
MANIFEST_NAME = 'prebuilt-manifest.json'
SUMS_NAME = 'PREBUILT-SHA256SUMS'
LIMITS = {MANIFEST_NAME: 4 << 20, SUMS_NAME: 4096, **{name: 512 << 20 for name in ARCHIVE_NAMES.values()}}
PUBLIC_ENV = {
    'BOARD': 'piano', 'PIANO_PUBLIC_PREBUILT': '1', 'PIANO_MIPPS_KEYS_MODE': 'none',
    'PIANO_DISABLE_LOCAL_MIPPS_KEYS': '1', 'PIANO_TOUCH_NO_FIRMWARE': '1',
    'PIANO_KEYBOARD_NO_FIRMWARE': '1', 'PIANO_FS19XX_EMBEDDED_PRESET': '0',
    'CCACHE_DISABLE': '1', 'PYTHONDONTWRITEBYTECODE': '1',
}
KERNEL = 'builder/out/k27/kernel.macho'
ABL = 'boot-inputs/piano-abl.dtb'
BOOT = ('stage0.bin', 'piano-esp.fd', 'UniXNU.efi', 'Ext4Dxe.efi', ABL, 'boot-inputs/board.dtb',
        'boot-inputs/esp-shim.bin')


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def _json(obj):
    return (json.dumps(obj, sort_keys=True, indent=2, allow_nan=False) + '\n').encode()


def _parse(data):
    def unique(pairs):
        check(len(dict(pairs)) == len(pairs), 'duplicate JSON key')
        return dict(pairs)
    return json.loads(data, object_pairs_hook=unique)


def _guard(repo, inputs=None):
    # Never resolve, read, hash or copy an ambient header, including dangling links.
    paths = [repo / 'mipps_keys_local.h', repo / 'inputs/mipps_keys_local.h',
             repo / 'drivers/soc/power/mipps_keys_local.h']
    if inputs is not None:
        paths += [inputs / item for item in ('mipps_keys_local.h', 'piano-firmware', 'products',
                                             'native-kexts', 'compile-cache', 'driver-inputs')]
        check(not any(os.environ.get(k) for k in ('PIANO_MIPPS_KEYS_DIR', 'PIANO_MIPPS_KEYS_HEADER',
                                                   'PIANO_BUILD_CACHE', 'PIANO_KEYBOARD_FW', 'FS19XX_PRESET_PATH',
                                                   'PIANO_TOUCH_CALIBRATION', 'PIANO_TOUCH_FW_DIR', 'PIANO_TOUCH_FW')),
              'use a sanitized release environment without external keys, firmware or caches')
    check(not any(os.path.lexists(p) for p in paths), 'public builds require isolated inputs without keys, caches or firmware')


@contextmanager
def _public(build, inputs=None, cache=None):
    _guard(build['REPO'], inputs)
    env = os.environ.copy()
    try:
        os.environ.clear()
        os.environ.update({k: env[k] for k in ('HOME', 'PATH', 'USER', 'LANG', 'TMPDIR', 'DOCKER_HOST',
                                                'XDG_RUNTIME_DIR', 'PROJECT_REVISION') if k in env})
        os.environ.update(PUBLIC_ENV)
        if cache is not None:
            os.environ['PIANO_BUILD_CACHE'] = str(cache)
        with build['public_mode']():
            yield
    finally:
        os.environ.clear()
        os.environ.update(env)


def expected_components(build):
    with _public(build):
        support = build['REPO'] / 'tools/build-support'
        return {
            'kernel': build['kernel_version'](), 'drivers': build['driver_versions'](),
            'firmware': build['firmware_version'](True), 'stage0': build['stage0_version'](),
            'boot_parts': build['boot_parts_version'](), 'abl': build['PIN']['linux_boot_piano']['dtb_sha256'],
            'graphics': build['graphics_versions'](), 'host': HOST['identity'](),
            'exclusions': _sha((build['REPO'] / 'pins/prebuilt-exclusions.lock.toml').read_bytes()),
            **{name: runpy.run_path(str(support / (name + '.py')))[fn]()
               for name, fn in (('utilities', 'version'), ('rotate', 'version'), ('wifi', 'artifacts_version'))},
        }


def _revision(build):
    return subprocess.check_output(['git', '-C', build['REPO'], 'rev-parse', 'HEAD'], text=True).strip()


def _identity(build):
    return dict(schema=1, board='piano', profile='esp-persistent', keyless=True, vendor_firmware=False,
                project='counhopig/xiaomipad-8pro-macos-linux', version=(build['REPO'] / 'VERSION').read_text().strip(),
                commit=_revision(build), components=expected_components(build))


def _safe(name):
    check(isinstance(name, str) and len(name) <= 240 and
          all(part not in ('.', '..') and
              all(re.fullmatch(r'[a-zA-Z0-9_+@.-]+', word) for word in part.split(' '))
              for part in name.split('/')),
          'unsafe archive path')
    AUDIT['scan']('member name', name.encode())
    return name


def _read(root, name, limit=512 << 20):
    path = root
    for part in _safe(name).split('/'):
        path = path / part
        check(not path.is_symlink(), f'{name}: symbolic link')
    check(path.is_file() and 0 < path.stat().st_size <= limit, f'{name}: missing or oversized')
    with path.open('rb') as stream:
        data = stream.read(limit + 1)
    check(0 < len(data) <= limit, f'{name}: invalid size')
    return data


def _kernel_layout(build, components, read):
    """Follow only active persistent descriptors, never a recursive output glob."""
    paths = {KERNEL: 0o644}
    for group in components['drivers']:
        for _, path in build['_driver_artifacts'](Path('.'), group, persistent=True):
            if path.suffix:
                paths[path.as_posix()] = 0o644
                if path.name == 'Sm8750UsbHostStackA2.json':
                    check('objects' not in _parse(read(path.as_posix())), 'unexpected codeless objects')
                continue
            owner = path.as_posix()
            spec = _parse(read(owner + '.json'))
            directory = owner + ('/coalesced' if path.name == 'Sm8750Gpu' else '')
            index = directory + '/objects.json'
            check(spec.get('name') == path.name and spec.get('objects') == '/build/' + index,
                  f'{owner}: wrong descriptor')
            objects = _parse(read(index))
            check(isinstance(objects, list) and 0 < len(objects) <= 2048, f'{owner}: invalid list')
            paths[index] = 0o644
            for item in objects:
                check(isinstance(item, str) and item.startswith('/build/'), f'{owner}: invalid object')
                obj = _safe(item[7:])
                check(Path(obj).parent.as_posix() == directory and obj.endswith('.o') and obj not in paths,
                      f'{owner}: duplicate or foreign object')
                paths[obj] = 0o644
    return paths


def _layout(role, build, components, read):
    if role == 'boot':
        return dict.fromkeys(BOOT, 0o644)
    if role == 'host-tools':
        host = components['host']
        paths = {name: 0o755 for name in ('mkapfs', 'apfsck', 'macho-inventory')}
        paths['apfs-' + host['guest_release'] + '.ko'] = 0o644
        check(_parse(read('host-tools.json')) == dict(host, files={name: _sha(read(name)) for name in paths}),
              'wrong APFS tools or guest identity')
        paths['host-tools.json'] = 0o644
        return paths
    if role == 'kernel':
        return _kernel_layout(build, components, read)
    paths = {'graphics/adreno-firmware': 0o755, 'graphics/piano-metal-probe': 0o755}
    for item in ('Info.plist', 'MacOS/TurnipMetal', 'Resources/libAdrenoCompiler.dylib',
                 'Resources/compiler.identity', '_CodeSignature/CodeResources'):
        paths['graphics/TurnipMetal.bundle/Contents/' + item] = 0o755 if item.startswith('MacOS/') else 0o644
    utility = runpy.run_path(str(SUPPORT / 'utilities.py'))
    for rel in utility['REQUIRED']:
        if rel not in utility['DEV_BINARIES']:
            paths['utilities/install/' + rel] = 0o755 if rel in utility['BINARIES'] else 0o644
    for group in ('wifi', 'rotate'):
        entries = runpy.run_path(str(SUPPORT / (group + '.py')))['install_entries'](Path(group) / 'install')
        paths.update((str(path), mode) for path, mode in entries)
    return paths


def _tar(files):
    stream = io.BytesIO()
    with tarfile.open(mode='w:', fileobj=stream, format=tarfile.USTAR_FORMAT) as tar:
        for name, (mode, data) in sorted(files.items()):
            info = tarfile.TarInfo(_safe(name))
            info.mode = mode
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
    return stream.getvalue()


def _compress(raw):
    return subprocess.run(['zstd', '-q', '-T1', '-10', '-c'], input=raw, check=True, stdout=subprocess.PIPE).stdout


def _unpack(blob, limit):
    # Decompress the already checksummed bytes once. Limit both decoder memory
    # and the aggregate expanded size. Reject trailing data and alternate headers.
    # The CLI also accepts skippable and concatenated frames. Disallow any
    # data outside the sole standard frame before starting the decoder.
    size_of_frame = ctypes.CDLL('libzstd.so.1').ZSTD_findFrameCompressedSize
    size_of_frame.argtypes = (ctypes.c_char_p, ctypes.c_size_t)
    size_of_frame.restype = ctypes.c_size_t
    check(blob.startswith(b'\x28\xb5\x2f\xfd') and size_of_frame(blob, len(blob)) == len(blob),
          'invalid zstd framing or extra frames')
    with tempfile.TemporaryFile() as src:
        src.write(blob)
        src.seek(0)
        with subprocess.Popen(['zstd', '-q', '-d', '-M256MB', '-c'], stdin=src, stdout=subprocess.PIPE) as proc:
            raw = proc.stdout.read(limit + 1)
            if len(raw) > limit:
                proc.kill()
                raise ValueError('expanded archive exceeds limit')
            check(proc.wait() == 0, 'invalid zstd stream')
    files = {}
    with tarfile.open(mode='r:', fileobj=io.BytesIO(raw)) as tar:
        for item in tar:
            name = _safe(item.name)
            check(item.type == tarfile.REGTYPE and item.mode in (0o644, 0o755) and not item.pax_headers
                  and not item.linkname and not item.sparse and 0 < item.size <= 512 << 20
                  and len(files) < 8192 and name not in files, f'{name}: unsafe tar member')
            files[name] = item.mode, tar.extractfile(item).read()
    check(files and _tar(files) == raw, 'noncanonical archive or unexpected trailing data')
    return files, len(raw)


def _sums(files):
    return ''.join(f'{_sha(data)}  {name}\n' for name, data in sorted(files.items())).encode()


def _root(output, role):
    return output / 'prebuilt-host-tools' if role == 'host-tools' else output


def _write_dist(output, dist, build, identity):
    archives = {}
    payloads = {}
    for role, filename in ARCHIVE_NAMES.items():
        def read(name):
            return _read(_root(output, role), name)
        files = {}
        originals = {}
        for name, mode in sorted(_layout(role, build, identity['components'], read).items()):
            original = read(name)
            data, fields = AUDIT['separate'](name, original)
            AUDIT['validate'](name, data, mode)
            files[name] = mode, data
            originals[name] = [_sha(original), fields]
        payloads[filename] = blob = _compress(_tar(files))
        archives[role] = dict(filename=filename, size=len(blob), sha256=_sha(blob), originals=originals)
    payloads[MANIFEST_NAME] = _json(dict(identity, archives=archives))
    payloads[SUMS_NAME] = _sums(payloads)
    for name, data in payloads.items():
        with (dist / name).open('xb') as stream:
            stream.write(data)


def verify_index(files, identity, sums_sha256):
    """Check all six blobs against the trusted release before decoding any archive."""
    check(files.keys() == LIMITS.keys() and all(0 < len(files[n]) <= limit for n, limit in LIMITS.items()),
          'missing or oversized prebuilt files')
    files = files.copy()
    sums = files.pop(SUMS_NAME)
    check(sums_sha256 is None or _sha(sums) == sums_sha256, 'untrusted release checksums')
    check(sums == _sums(files), 'invalid release checksums')
    manifest = files.pop(MANIFEST_NAME)
    AUDIT['scan'](MANIFEST_NAME, manifest)
    obj = _parse(manifest)
    check(isinstance(obj, dict) and manifest == _json(obj), 'noncanonical manifest')
    archives = obj.pop('archives', None)
    check(_json(obj) == _json(identity), 'incompatible piano release')
    check(isinstance(archives, dict) and archives.keys() == ARCHIVE_NAMES.keys(), 'unexpected archive roles')
    for role, filename in ARCHIVE_NAMES.items():
        record = archives[role]
        blob = files[filename]
        check(isinstance(record, dict) and set(record) == {'filename', 'size', 'sha256', 'originals'}
              and record['filename'] == filename and record['size'] == len(blob)
              and record['sha256'] == _sha(blob) and isinstance(record['originals'], dict),
              f'{filename}: inconsistent archive record')
    return obj, archives


def verify_prebuilt_dist(dist, build=None, *, sums_sha256=None, expected_identity=None):
    """Return only verified in-memory products. No archive pathname is ever extracted."""
    return verify_files(read_dist(dist), build, sums_sha256=sums_sha256, expected_identity=expected_identity)


def read_dist(dist):
    dist = Path(dist)
    check(dist.is_dir() and not dist.is_symlink() and {p.name for p in dist.iterdir()} == LIMITS.keys(),
          'expected exactly the four archives, manifest and checksums')
    return {name: _read(dist, name, limit) for name, limit in LIMITS.items()}


def verify_files(files, build=None, *, sums_sha256=None, expected_identity=None):
    build = build or runpy.run_path(str(REPO / 'tools/build'))
    identity = expected_identity if expected_identity is not None else _identity(build)
    obj, archives = verify_index(files, identity, sums_sha256)

    result = {}
    remaining = 1 << 30
    for role, filename in ARCHIVE_NAMES.items():
        entries, size = _unpack(files[filename], min(remaining, 512 << 20))
        remaining -= size
        originals = archives[role]['originals']

        def read(name):
            check(name in entries, f'{name}: missing member')
            return entries[name][1]
        layout = _layout(role, build, obj['components'], read)
        check(layout == {n: mode for n, (mode, _) in entries.items()} and originals.keys() == entries.keys(),
              f'{role}: unexpected file list or modes')
        for name, (mode, data) in entries.items():
            AUDIT['validate'](name, data, mode)
            record = originals[name]
            check(isinstance(record, list) and len(record) == 2, f'{name}: invalid file record')
            restored = AUDIT['assemble'](name, data, record[1])
            check(_sha(restored) == record[0], f'{name}: original digest mismatch')
            if name == ABL:
                check(record[0] == obj['components']['abl'], 'wrong ABL device tree')
            target = _root(Path('.'), role) / name
            check(target not in result, 'repeated output path')
            result[target] = mode, restored
    return result


def _empty(path):
    check(not path.is_symlink() and (not path.exists() or path.is_dir() and not any(path.iterdir())),
          f'expected an empty directory: {path}')


def _separate_directories(*roots):
    for index, path in enumerate(roots):
        for other in roots[:index]:
            check(not path.resolve().is_relative_to(other.resolve()) and
                  not other.resolve().is_relative_to(path.resolve()), 'release paths must be disjoint')


def _export(build, target, revision):
    git = ['git', '-C', build['REPO']]
    names = subprocess.check_output([*git, 'ls-tree', '-r', '--name-only', '-z', revision]).split(b'\0')
    excluded = {name.encode() for name in AUDIT['NAMES']}
    check(not any(b'mipps_keys_local' in path.lower() or b'/piano-firmware/' in b'/' + path
                  or path.lower().split(b'/')[-1] in excluded
                  for path in names), 'forbidden tracked release input')
    check(subprocess.run([*git, 'diff', '--quiet', revision, '--']).returncode == 0,
          'release builds require a clean tracked checkout')
    # Export a fixed git tree. Keep untracked/ignored headers, caches and git
    # metadata out of every container and omit the donor display filter table.
    with tempfile.TemporaryFile() as src:
        subprocess.run([*git, 'archive', '--format=tar', revision, '--', '.',
                        ':(exclude)drivers/soc/display/Sm8750Dpu/DpuScaleLut.h'], stdout=src, check=True)
        src.seek(0)
        with tarfile.open(fileobj=src, mode='r:') as archive:
            archive.extractall(target, filter='data')
    _guard(target)


def _power_rebuild(build, output, inputs, key):
    """No cache replay. Recompile into empty destinations and compare every power object."""
    items = [p for _, p in build['_driver_artifacts'](output, 'power', persistent=True)]

    def identity():
        return {p.relative_to(output): _sha(p.read_bytes()) for item in items
                for p in ([item] if item.is_file() else item.rglob('*')) if p.is_file()}

    original = identity()
    check(original and build['_artifacts_present']([('', p) for p in items]), 'missing public power objects')
    for path in items:
        if path.is_dir():
            shutil.rmtree(path)
        else:
            path.unlink()
    build['_driver_stamp'](output, 'power', True).unlink()
    build['ensure_driver_groups'](output, inputs, {'power': key}, persistent=True)
    check(original == identity(), 'independent keyless power objects differ')


def _compile(output, inputs, build, components):
    build['build_kernel_fresh'](output, inputs)
    # The link map is evidence for this build only and never a release member.
    AUDIT['link_map']((output / 'builder/out/k27/public-kernel.map').read_bytes())
    build['ensure_driver_groups'](output, inputs, components['drivers'], persistent=True)
    _power_rebuild(build, output, inputs, components['drivers']['power'])
    for group, key in components['drivers'].items():
        check(build['_driver_stamp'](output, group, True).read_text() == key, 'incorrect driver provenance')
    build['firmware'](output, inputs, True)
    for step in ('stage0', 'boot_device_tree', 'boot_parts', 'graphics'):
        build[step](output, inputs)
    for module in ('utilities', 'wifi', 'rotate'):
        source = build['REPO'] / 'tools/build-support' / (module + '.py')
        runpy.run_path(str(source))['artifacts'](output, inputs, build['_artifact_helpers']())
    host = runpy.run_path(str(build['REPO'] / 'tools/build-support/prebuilt_host.py'))
    host['build_host_tools'](output, inputs, build)
    for rel in ('driver-inputs/piano-firmware', 'mipps-keys', 'wifi/install/Library/Firmware'):
        check(not os.path.lexists(output / rel), 'private input staged in public build')


def pack(output, inputs, dist, build):
    output, inputs, dist = map(Path, (output, inputs, dist))
    _guard(build['REPO'], inputs)
    _empty(output)
    _empty(dist)
    _separate_directories(output, inputs, dist, build['REPO'])
    output, inputs, dist = (p.resolve() for p in (output, inputs, dist))
    output.mkdir(parents=True, exist_ok=True)
    dist.parent.mkdir(parents=True, exist_ok=True)
    with _public(build, inputs, output / 'public-cache'), tempfile.TemporaryDirectory(dir=output.parent) as tree:
        revision = _revision(build)
        _export(build, Path(tree), revision)
        os.environ['PROJECT_REVISION'] = revision[:12]
        staged = runpy.run_path(str(Path(tree) / 'tools/build'))
        with _public(staged, cache=output / 'public-cache'):
            identity = _identity(build)
            check(identity['components'] == expected_components(staged), 'source export does not match release inputs')
            _compile(output, inputs, staged, identity['components'])
            with tempfile.TemporaryDirectory(dir=dist.parent) as tmp:
                release = Path(tmp) / 'dist'
                release.mkdir()
                _write_dist(output, release, staged, identity)
                verify_prebuilt_dist(release, build)
                _empty(dist)
                release.replace(dist)
    return dist


def _download(url, directory, build):
    parsed = urlsplit(url)
    check(parsed.scheme == 'https' and parsed.hostname and not parsed.username and not parsed.password
          and not parsed.query, 'expected a release directory or HTTPS release URL')
    pin = parsed.fragment.removeprefix('sha256=')
    version = (build['REPO'] / 'VERSION').read_text().strip()
    base = parsed._replace(fragment='').geturl().rstrip('/')
    project = runpy.run_path(str(REPO / 'tools/project_identity.py'))['URL']
    official = f'{project}/releases/download/v{version}'
    check((not parsed.fragment and base == official) or re.fullmatch('[0-9a-f]{64}', pin),
          'pin the checksum file with #sha256=<digest> for a release mirror')
    for name in (SUMS_NAME, MANIFEST_NAME, *ARCHIVE_NAMES.values()):
        # Match the network timeout used by host_env.py stage_file().
        with urllib.request.urlopen(base + '/' + name, timeout=60) as response:
            check(urlsplit(response.geturl()).scheme == 'https', 'insecure redirect')
            data = response.read(LIMITS[name] + 1)
        check(0 < len(data) <= LIMITS[name], f'{name}: invalid download length')
        if name == SUMS_NAME and pin:
            check(_sha(data) == pin, 'untrusted release checksums')
        (directory / name).write_bytes(data)
    return pin or None


def hydrate(source, inputs, output, build, *, expected_identity=None):
    output = Path(output)
    _empty(output)
    remote = '://' in str(source)
    _separate_directories(output, Path(inputs), build['REPO'], *([] if remote else [Path(source)]))
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        root = Path(directory)
        pin = _download(str(source), root, build) if remote else None
        verified = verify_prebuilt_dist(root if remote else source, build, sums_sha256=pin, expected_identity=expected_identity)
        stage = root / 'assembled'
        for relative, (mode, data) in verified.items():
            dest = stage / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            with dest.open('xb') as stream:
                stream.write(data)
            dest.chmod(mode)
        _empty(output)
        stage.replace(output)
    return output / 'prebuilt-host-tools'
