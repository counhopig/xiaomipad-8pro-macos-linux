#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link and sign the native Metal bundle and compile its firmware loader and probe."""
import os
from pathlib import Path
import plistlib
import subprocess
import sys

PROJECT = Path('/project')
USERLAND = PROJECT / 'userland'
BASE = Path('/build')
METAL = BASE / 'metal'
GFX = BASE / 'graphics'
SDK = Path(os.environ['MACOS_SDK'])
CC = Path('/usr/lib/llvm-21/bin/clang')
LD = Path('/opt/apple-toolchain/bin/aarch64-apple-darwin-ld')
SIGNER = Path('/usr/local/bin/rcodesign')

IOGPU_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64e-macos ]
install-name:    '/System/Library/PrivateFrameworks/IOGPU.framework/Versions/A/IOGPU'
current-version: 162.11
exports:
  - targets:         [ arm64e-macos ]
    objc-classes:    [ IOGPUMetalDevice ]
...
"""


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def link(target, objects, flags):
    run(LD, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
        '-syslibroot', SDK, *flags, '-o', target, *objects)


def main():
    GFX.mkdir(exist_ok=True)
    frameworks_dir = GFX / 'frameworks'
    iogpu_dir = frameworks_dir / 'IOGPU.framework'
    iogpu_dir.mkdir(parents=True, exist_ok=True)
    (iogpu_dir / 'IOGPU.tbd').write_text(IOGPU_TBD)
    template = GFX / 'template/NativeAdrenoMetal.bundle/Contents'
    (template / 'MacOS').mkdir(parents=True, exist_ok=True)
    info = dict(CFBundleIdentifier='org.piano.NativeAdrenoMetal', CFBundleExecutable='NativeAdrenoMetal',
                CFBundlePackageType='BNDL', CFBundleVersion='1', CFBundleShortVersionString='1',
                NSPrincipalClass='NativeAdrenoMetalDevice', CFBundleSupportedPlatforms=['MacOSX'],
                LSMinimumSystemVersion='14.0')
    (template / 'Info.plist').write_bytes(plistlib.dumps(info))
    plugin = GFX / 'NativeAdrenoMetal'
    objects = [METAL / n for n in ('plugin.o', 'frontend.o', 'reporter.o')]
    objects += [METAL / 'bridge/libnative_metal_bridge.a']
    flags = ['-F' + str(frameworks_dir), '-F' + str(SDK / 'System/Library/PrivateFrameworks'), '-bundle', '-dead_strip', '-S']
    frameworks = ['Foundation', 'Metal', 'IOSurface', 'IOKit', 'CoreFoundation', 'IOGPU']
    # Libraries follow the static archive, as in the native bundle recipe.
    link(plugin, [*objects, *(v for f in frameworks for v in ('-framework', f)),
                  '-weak_framework', 'FramePacing', '-lobjc', '-lc++', '-lSystem', '-liconv'], flags)
    run(sys.executable, USERLAND / 'metal/prepare-bundle.py', template.parent, plugin,
        BASE / 'turnip/libvulkan_freedreno.dylib', GFX / 'NativeAdrenoMetal.bundle',
        '--signer', SIGNER)

    flags = ['-target', 'arm64e-apple-macos14.0', '-isysroot', SDK, '-O2', '-Wall', '-Wextra', '-Werror']
    run('/usr/bin/ccache', CC, *flags, '-c', USERLAND / 'firmware-loader/main.c', '-o', GFX / 'firmware.o')
    run('/usr/bin/ccache', CC, *flags, '-fobjc-arc', '-fblocks', '-c', USERLAND / 'metal-probe/main.m', '-o', GFX / 'probe.o')
    run('/usr/bin/ccache', CC, *flags, '-fobjc-arc', '-c', USERLAND / 'metal-probe/registry.m', '-o', GFX / 'registry.o')
    link(GFX / 'adreno-firmware', [GFX / 'firmware.o', '-framework', 'CoreFoundation', '-framework', 'IOKit', '-lSystem'],
         ['-e', '_main'])
    run(SIGNER, 'sign', '--config-file', '/dev/null', '--binary-identifier', 'org.unixnu.adreno-firmware',
        GFX / 'adreno-firmware')
    link(GFX / 'piano-metal-probe', [GFX / 'probe.o', GFX / 'registry.o', '-lz', '-framework', 'Foundation',
         '-framework', 'Metal', '-framework', 'IOKit', '-framework', 'IOSurface', '-framework', 'Security',
         '-framework', 'CoreFoundation', '-lobjc', '-lSystem'], ['-e', '_main'])
    run(SIGNER, 'sign', '--config-file', '/dev/null', '--binary-identifier', 'org.piano.metal-probe',
        GFX / 'piano-metal-probe')


if __name__ == '__main__':
    main()
