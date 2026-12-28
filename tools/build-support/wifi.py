#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage the pinned WCN7860 userland sources, build the macOS services and installable Data overlay."""
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import runpy
import shutil
import subprocess
import sys
import tarfile
import tomllib

PROJECT = Path(__file__).resolve().parents[2]
SERVICES = PROJECT / 'userland/wifi-services'
BIN = ('wcn7860-firmware', 'sm8750-wifi-controls', 'sm8750-wifi-supplicant', 'sm8750-wifi-join')
KEXT = PROJECT / 'drivers/soc/wifi'


def board_name():
    return os.environ.get('BOARD') or 'piano'


def board():
    return tomllib.loads((PROJECT / 'boards' / board_name() / 'board.toml').read_text())['wifi']


def kext_version():
    digest = hashlib.sha256()
    digest.update(runpy.run_path(str(PROJECT / 'tools/build-support/compiler_inputs.py'))['compiler_inputs']('wifi'))
    sources = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))['sources']
    shared = PROJECT / 'drivers/common/include'
    for path in [PROJECT / 'tools/build-support/wifi-kexts.py', PROJECT / 'pins/stock-piano.toml',
                 *(p for p in sources(KEXT) if 'tests' not in p.relative_to(KEXT).parts),
                 *(p for p in sources(shared) if 'tests' not in p.relative_to(shared).parts)]:
        digest.update(path.relative_to(PROJECT).as_posix().encode() + b'\0' + path.read_bytes() + b'\0')
    digest.update(json.dumps(board(), sort_keys=True).encode())
    return digest.hexdigest()


def artifacts_version():
    """Content key covering every input to the WCN7860 userland services and public firmware metadata."""
    pin = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
    fw_spec = board()['firmware']
    meta = {'container': pin['container'], 'mac_sdk': pin['mac_sdk'], 'firmware': fw_spec}
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    paths = [
        PROJECT / 'tools/build-support/wifi.py', PROJECT / 'pins/stock-piano.toml',
        KEXT / 'Sm8750Wifi/Sm8750WifiNet.h',
        KEXT / 'Sm8750Wifi/WifiProfile.h',
        *(p for p in pc['sources'](SERVICES) if p.suffix != '.license'),
    ]
    pc['hash_paths'](state, PROJECT, paths)
    return state.hexdigest()


def compile_services():
    work = Path('/build/wifi')
    root = work / 'install'
    output = root / 'usr/local/libexec'
    plists = root / 'Library/LaunchDaemons'
    plists.mkdir(parents=True, exist_ok=True)
    output.mkdir(parents=True, exist_ok=True)
    stock = tomllib.loads((PROJECT / 'pins/stock-piano.toml').read_text())
    limits = {Path(r['output']).name: (r['min_bytes'], r['max_bytes']) for r in stock['firmware'] if 'ath12k' in r}
    (work / 'WifiFiles.inc').write_text(''.join(
        f'{{"{name}", {low}, {high}, 0}},\n' for name, (low, high) in limits.items()))
    sdk = Path('/sdk')
    cc = '/usr/lib/llvm-21/bin/clang'
    frameworks = {'wcn7860-firmware': ['CoreFoundation', 'IOKit'],
                  'sm8750-wifi-supplicant': [], 'sm8750-wifi-controls': ['CoreFoundation', 'SystemConfiguration', 'IOKit'],
                  'sm8750-wifi-join': ['Foundation', 'CoreWLAN', 'Security', 'CoreLocation', 'IOKit', 'CoreFoundation']}
    for name in BIN:
        folder = SERVICES / name
        objc = name == 'sm8750-wifi-join'
        code = SERVICES / 'firmware.c' if name == BIN[0] else folder / (name + ('.m' if objc else '.c'))
        flags = ['-fobjc-arc'] if objc else []
        obj = work / (name + '.o')
        subprocess.run(['/usr/bin/ccache', cc, '-target', 'arm64-apple-macos14.0', '-isysroot', sdk, '-O2',
                        '-Wall', '-Wextra', '-I', SERVICES, '-I', work, *flags, '-c', code, '-o', obj], check=True)
        subprocess.run([cc, '-target', 'arm64-apple-macos14.0', '-isysroot', sdk, '-fuse-ld=lld',
                        '-Wl,-adhoc_codesign', obj, *(v for f in frameworks[name] for v in ('-framework', f)),
                        '-o', output / name], check=True)
        if name == BIN[0]:
            job = dict(Label='org.piano.wcn7860-firmware', ProgramArguments=['/usr/local/libexec/' + name],
                       RunAtLoad=True, KeepAlive=dict(SuccessfulExit=False))
            (plists / (job['Label'] + '.plist')).write_bytes(plistlib.dumps(job))
        else:
            job, = folder.glob('*.plist')
            shutil.copyfile(job, plists / job.name)
    kick = SERVICES / 'sm8750-airportd-kick'
    script = output / 'sm8750-airportd-kick'
    shutil.copyfile(kick / (script.name + '.sh'), script)
    script.chmod(0o755)
    job, = kick.glob('*.plist')
    shutil.copyfile(job, plists / job.name)


def install_entries(root):
    entries = [(root / 'usr/local/libexec' / name, 0o755) for name in (*BIN, 'sm8750-airportd-kick')]
    labels = ['org.piano.wcn7860-firmware', *('org.piano.' + name for name in (*BIN[1:], 'sm8750-airportd-kick'))]
    entries.extend((root / 'Library/LaunchDaemons' / (label + '.plist'), 0o644) for label in labels)
    return sorted(entries)


def firmware_entries(firmware_root, inventory=None):
    owner = runpy.run_path(str(PROJECT / 'tools/build-support/firmware_cache.py'))['owner_entry']
    for pin in board()['firmware']:
        member = 'WCN7860/' + pin['name']
        entry, _ = owner(firmware_root, member, pin)
        if inventory is not None:
            inventory[member] = entry
        yield Path(firmware_root) / member, 'Library/Firmware/' + member


def private_overlay(output, firmware_root):
    # The standalone Wi-Fi target retains its private install archive. Do not
    # write vendor files back into the shared code-only cache or install tree.
    work = output / 'wifi'
    root = work / 'install'
    entries = [(src, str(src.relative_to(root)), mode) for src, mode in install_entries(root)]
    inventory = {}
    entries.extend((src, name, 0o644) for src, name in firmware_entries(firmware_root, inventory))
    checked = runpy.run_path(str(PROJECT / 'tools/build-support/firmware_cache.py'))['checked']
    with tarfile.open(work / 'private.tar.tmp', 'w') as tar:
        for src, name, mode in entries:
            info = tar.gettarinfo(str(src), arcname=name)
            info.uid = info.gid = info.mtime = 0
            info.uname, info.gname, info.mode = 'root', 'wheel', mode
            member = name.removeprefix('Library/Firmware/')
            if member in inventory:
                entry = inventory[member]
                blob = checked(firmware_root, member, entry['size'], entry['sha256'])
                info.size = len(blob)
                tar.addfile(info, io.BytesIO(blob))
            else:
                with src.open('rb') as data:
                    tar.addfile(info, data)
    (work / 'private.tar.tmp').replace(work / 'install.tar')


def trust(output, original):
    tc = runpy.run_path(str(PROJECT / 'tools/build-support/trustcache.py'))
    root = output / 'wifi/install/usr/local/libexec'
    hashes = sorted({tc['cdhash'](root / name) for name in BIN})
    if len(hashes) != len(BIN) or any(len(h) != 20 for h in hashes):
        raise ValueError('Missing or duplicate Wi-Fi executable CDHash')
    return tc['trust_bundle'](hashes, original, namespace='org.piano.wifi')


def artifacts(output, inputs, build):
    work = output / 'wifi'
    work.mkdir(exist_ok=True)
    root = work / 'install'
    stamp = work / '.artifacts-version'
    key = artifacts_version()
    if (stamp.is_file() and stamp.read_text() == key and (work / 'install.tar').is_file()
            and all(p.is_file() for p, _ in install_entries(root))):
        return root
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    cache_root = pc['resolve'](inputs)
    if pc['restore_tree'](cache_root, 'wifi-user', key,
                          [('install', root), ('install.tar', work / 'install.tar')]) is not None:
        if all(p.is_file() for p, _ in install_entries(root)):
            stamp.write_text(key)
            return root
        pc['evict'](cache_root, 'wifi-user', key)
    shutil.rmtree(root, ignore_errors=True)
    sdk_pin = build['PIN']['mac_sdk']
    sdk = (inputs / sdk_pin['directory']).resolve()
    if not sdk.is_dir() or build['digest'](sdk / 'SDKSettings.json') != sdk_pin['settings_sha256']:
        raise ValueError(f'Supply the pinned macOS SDK at {sdk}')
    host_env = runpy.run_path(str(PROJECT / 'tools/build-support/host_env.py'))
    image = build['container_image'](inputs, work)
    jobs = build['build_jobs']()
    host_env['docker_run'](
        image,
        ['python3', '/project/tools/build-support/wifi.py'],
        jobs=jobs,
        mounts=['-v', f'{output}:/build', '-v', f'{PROJECT}:/project:ro', '-v', f'{sdk}:/sdk:ro',
                *build['compile_cache_args'](inputs)],
        env=[f'BOARD={board_name()}', 'PYTHONDONTWRITEBYTECODE=1', f'JOBS={jobs}'],
    )
    with tarfile.open(work / 'install.tar.tmp', 'w') as tar:
        for path, mode in install_entries(root):
            info = tar.gettarinfo(str(path), arcname=str(path.relative_to(root)))
            info.uid = info.gid = info.mtime = 0
            info.uname, info.gname = 'root', 'wheel'
            info.mode = mode
            with path.open('rb') as data:
                tar.addfile(info, data)
    (work / 'install.tar.tmp').replace(work / 'install.tar')
    stamp.write_text(key)
    pc['store_tree'](cache_root, 'wifi-user', key, [('install', root), ('install.tar', work / 'install.tar')])
    return root


if __name__ == '__main__':
    compile_services()
