#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build, sign and stage native desktop utilities."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tarfile
import tomllib

PROJECT = Path(__file__).resolve().parents[2]
STATUS_APP = 'PianoStatus'
KEYBOARD = 'Library/Input Methods/PianoTouchKeyboard.app/Contents'
BINARIES = (
    f'{KEYBOARD}/MacOS/PianoTouchKeyboard',
    'usr/local/bin/gop-shot',
    'usr/local/bin/hardware-diag', 'usr/local/bin/piano-torch',
    'usr/local/bin/piano-virt',
    f'Applications/{STATUS_APP}.app/Contents/MacOS/{STATUS_APP}',
    'Applications/HardwareDiag.app/Contents/MacOS/HardwareDiag',
    'usr/local/bin/piano-bench', 'usr/local/bin/boot-switch', 'usr/local/libexec/sm8750-usb-shell',
    'usr/local/libexec/piano-osk', 'usr/local/libexec/piano-thermald',
    'usr/local/libexec/PianoCameraExtension.systemextension/Contents/MacOS/PianoCameraExtension',
    'System/Library/Video/Plug-Ins/Sm8750VideoService.bundle/Contents/MacOS/Sm8750VideoService',
)
DEV_BINARIES = ('usr/local/bin/piano-bt-probe', 'usr/local/bin/piano-abi-probe')
REQUIRED = (
    *BINARIES, *DEV_BINARIES,
    f'Applications/{STATUS_APP}.app/Contents/Info.plist',
    f'Applications/{STATUS_APP}.app/Contents/_CodeSignature/CodeResources',
    f'Applications/{STATUS_APP}.app/Contents/Resources/AppIcon.icns',
    f'Applications/{STATUS_APP}.app/Contents/Resources/en.lproj/Localizable.strings',
    f'Applications/{STATUS_APP}.app/Contents/Resources/zh-Hans.lproj/Localizable.strings',
    f'Applications/{STATUS_APP}.app/Contents/Resources/zh-Hant.lproj/Localizable.strings',
    'Applications/HardwareDiag.app/Contents/Info.plist',
    'Applications/HardwareDiag.app/Contents/_CodeSignature/CodeResources',
    'Applications/HardwareDiag.app/Contents/Resources/AppIcon.icns',
    'usr/local/libexec/PianoCameraExtension.systemextension/Contents/Info.plist',
    'usr/local/libexec/PianoCameraExtension.systemextension/Contents/_CodeSignature/CodeResources',
    'System/Library/Video/Plug-Ins/Sm8750VideoService.bundle/Contents/Info.plist',
    'System/Library/Video/Plug-Ins/Sm8750VideoService.bundle/Contents/_CodeSignature/CodeResources',
    'Library/LaunchDaemons/org.piano.sm8750-usb-shell.plist',
    'Library/LaunchDaemons/org.piano.thermald.plist',
    'Library/LaunchDaemons/org.piano.camera.extension.plist',
    f'{KEYBOARD}/Info.plist',
    f'{KEYBOARD}/_CodeSignature/CodeResources',
    *(f'{KEYBOARD}/Resources/{lang}.lproj/InfoPlist.strings' for lang in ('en', 'zh-Hans', 'zh-Hant')),
    'Library/LaunchAgents/org.piano.touchkeyboard.plist',
    'Library/LaunchAgents/org.piano.touchkeyboard.aqua.plist',
    'Library/LaunchAgents/org.piano.osk.plist',
    'Library/LaunchAgents/org.piano.status.plist',
)


def install_entries(directory, development=False):
    executables = set(BINARIES + (DEV_BINARIES if development else ()))
    entries = []
    for p in sorted(directory.rglob('*')):
        if not p.is_file():
            continue
        rel = p.relative_to(directory).as_posix()
        if not development and rel in DEV_BINARIES:
            continue
        entries.append((p, 0o755 if rel in executables else 0o644))
    return entries


def version():
    """Content key covering every source, header, pin and tool that builds the native utilities."""
    pin = tomllib.loads((PROJECT / 'pins/kernel-build.lock.toml').read_text())
    board = tomllib.loads(((PROJECT / 'boards' / os.environ.get('BOARD', 'piano') / 'board.toml')).read_text())
    layout = runpy.run_path(str(PROJECT / 'tools/installer/layout.py'))
    meta = {
        'board': os.environ.get('BOARD', 'piano'),
        'container': pin['container'],
        'mac_sdk': pin['mac_sdk'],
        'boot_switch': {
            'sdam_offset': board['boot']['stage0']['sdam_offset'],
            'sdam_stage_offset': board['boot']['stage0']['sdam_stage_offset'],
            'sdam_of_suffix': board['boot']['stage0']['sdam_of_suffix'],
            'sdam_header_offset': board['boot']['stage0']['sdam_header_offset'],
            'sdam_header_value': board['boot']['stage0']['sdam_header_value'],
            'esp_label': board.get('boot', {}).get('menu', {}).get('esp_label') or layout['ESP_NAME'],
        },
    }
    state = hashlib.sha256(json.dumps(meta, sort_keys=True).encode())
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    paths = [
        PROJECT / 'VERSION',
        PROJECT / 'tools/project_identity.py',
        PROJECT / 'tools/build-support/utilities.py',
        PROJECT / 'boot/stage0/handoff.h',
        PROJECT / 'tools/boot-switch/boot-switch.c',
        PROJECT / 'drivers/common/boot-mailbox/BootEvidence.h',
        PROJECT / 'tools/boot-switch/build.py',
        *(p for name in ('gop-shot', 'bench', 'torch', 'virt', 'camera-extension', 'usb-shell', 'osk', 'thermald', 'bt-probe', 'abi-probe', 'menubar', 'diag', 'video-service')
          for p in pc['sources'](PROJECT / 'userland' / name)
          if 'tests' not in p.relative_to(PROJECT).parts and p.suffix.lower() not in ('.md', '.license')),
        PROJECT / 'drivers/soc/frametrace/FrameTrace.h',
        PROJECT / 'drivers/soc/virt/Sm8750GunyahClient.h',
        PROJECT / 'drivers/soc/camera/piano/PianoCamera/PianoCameraABI.h',
        PROJECT / 'drivers/soc/camera/piano/PianoCamera/CameraIsp.h',
        # The video service's Info.plist is the video driver's decoder list, built from its sources.
        *(p for p in pc['sources'](PROJECT / 'drivers/soc/video')
          if 'tests' not in p.relative_to(PROJECT).parts),
    ]
    pc['hash_paths'](state, PROJECT, paths)
    return state.hexdigest()


def _container_compile():
    work = Path('/build/utilities')
    root = work / 'install'
    (root / 'usr/local/bin').mkdir(parents=True, exist_ok=True)
    sdk = os.environ['MACOS_SDK']
    cc_cmd = ['/usr/bin/ccache', '/usr/lib/llvm-21/bin/clang']
    cc_wrap = work / 'ccache-clang-21'
    cc_wrap.write_text('#!/bin/sh\nexec /usr/bin/ccache /usr/lib/llvm-21/bin/clang "$@"\n')
    cc_wrap.chmod(0o755)
    cc = str(cc_wrap)
    ld = '/opt/apple-toolchain/bin/aarch64-apple-darwin-ld'
    signer = '/usr/local/bin/rcodesign'
    for name, identifier, folder, src_files, frameworks in [
        ('gop-shot', 'org.piano.gop-shot', 'gop-shot', ('gop-shot.c', 'Decompress.m'),
         ('CoreFoundation', 'CoreGraphics', 'ImageIO', 'Foundation', 'Metal')),
        ('piano-torch', 'org.unixnu.piano-torch', 'torch', ('main.c',), ('CoreFoundation', 'IOKit')),
        ('piano-virt', 'org.piano.piano-virt', 'virt', ('piano-virt.c',), ('CoreFoundation', 'IOKit', 'vmnet')),
        ('piano-bench', 'org.unixnu.piano-bench', 'bench', ('piano-bench.c',), ('CoreFoundation', 'CoreGraphics', 'IOKit')),
    ]:
        source = PROJECT / 'userland' / folder
        objects = [work / (name + Path(src).suffix + '.o') for src in src_files]
        for src, obj in zip(src_files, objects):
            subprocess.run([*cc_cmd, '-target', 'arm64e-apple-macos14.0', '-isysroot', sdk, '-std=c11',
                            *(['-fobjc-arc'] if src.endswith('.m') else []),
                            *(['-I', PROJECT / 'drivers/soc/virt', '-Wall', '-Wextra', '-Werror'] if folder == 'virt' else []),
                            '-D_DARWIN_C_SOURCE', '-O2', '-I', source, '-c', source / src, '-o', obj], check=True)
        binary = root / 'usr/local/bin' / name
        subprocess.run([ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
                        '-syslibroot', sdk, '-o', binary, *objects,
                        *(v for f in frameworks for v in ('-framework', f)), '-lSystem',
                        *(['-lobjc'] if any(src.endswith('.m') for src in src_files) else [])], check=True)
        subprocess.run([signer, 'sign', '--config-file', '/dev/null', '--binary-identifier',
                        identifier, binary], check=True)
    subprocess.run([sys.executable, PROJECT / 'userland/camera-extension/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    subprocess.run([sys.executable, PROJECT / 'userland/usb-shell/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    subprocess.run([sys.executable, PROJECT / 'userland/osk/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    subprocess.run([sys.executable, PROJECT / 'userland/thermald/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    subprocess.run([sys.executable, PROJECT / 'userland/menubar/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    subprocess.run([sys.executable, PROJECT / 'userland/diag/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    subprocess.run([sys.executable, PROJECT / 'userland/bt-probe/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    subprocess.run([sys.executable, PROJECT / 'userland/video-service/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))
    abi_src = PROJECT / 'userland/abi-probe/piano-abi-probe.c'
    abi_obj = work / 'piano-abi-probe.o'
    abi_bin = root / 'usr/local/bin/piano-abi-probe'
    subprocess.run([*cc_cmd, '-target', 'arm64e-apple-macos14.0', '-isysroot', sdk, '-std=c11',
                    '-D_DARWIN_C_SOURCE', '-Wall', '-Wextra', '-Werror', '-O2',
                    '-c', abi_src, '-o', abi_obj], check=True)
    subprocess.run([ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
                    '-syslibroot', sdk, '-o', abi_bin, abi_obj, '-lSystem'], check=True)
    subprocess.run([signer, 'sign', '--config-file', '/dev/null', '--binary-identifier',
                    'org.piano.abi-probe', abi_bin], check=True)
    abi_bin.chmod(0o755)
    subprocess.run([sys.executable, PROJECT / 'tools/boot-switch/build.py', work], check=True,
                   env=dict(os.environ, SDK=sdk, CC=cc, LD=ld, SIGNER=signer))


def artifacts(output, inputs, build):
    work = output / 'utilities'
    work.mkdir(exist_ok=True)
    root = work / 'install'
    stamp = work / '.utilities-version'
    key = version()
    if (stamp.is_file() and stamp.read_text() == key and (work / 'install.tar').is_file()
            and all((root / rel).is_file() for rel in REQUIRED)):
        return root
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    cache_root = pc['resolve'](inputs)
    if pc['restore_tree'](cache_root, 'utilities', key,
                          [('install', root), ('install.tar', work / 'install.tar')]) is not None:
        if all((root / rel).is_file() for rel in REQUIRED):
            stamp.write_text(key)
            return root
        pc['evict'](cache_root, 'utilities', key)
    shutil.rmtree(root, ignore_errors=True)
    build['graphics_compile'](output, inputs, 'utilities.py', build['container_image'](inputs, output))
    tar_tmp = work / 'install.tar.tmp'
    with tarfile.open(tar_tmp, 'w') as tar:
        for path, mode in install_entries(root):
            path.chmod(mode)
            info = tar.gettarinfo(path, arcname=path.relative_to(root).as_posix())
            info.uid = info.gid = info.mtime = 0
            info.uname, info.gname = 'root', 'wheel'
            with path.open('rb') as stream:
                tar.addfile(info, stream)
    tar_tmp.replace(work / 'install.tar')
    stamp.write_text(key)
    pc['store_tree'](cache_root, 'utilities', key, [('install', root), ('install.tar', work / 'install.tar')])
    return root


def trust(output, base_trustcache, development=False):
    tc = runpy.run_path(str(PROJECT / 'tools/build-support/trustcache.py'))
    names = BINARIES + (DEV_BINARIES if development else ())
    hashes = [tc['cdhash'](output / 'utilities/install' / name) for name in names]
    if any(not h or len(h) != 20 for h in hashes):
        raise ValueError('Missing utility CDHash')
    return tc['trust_bundle'](hashes, base_trustcache, namespace='org.piano.utilities')


if __name__ == '__main__':
    _container_compile()
