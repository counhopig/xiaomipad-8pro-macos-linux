#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-compile, sign and stage HardwareDiag.app and the hardware-diag CLI."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from project_identity import bundle

APP_CONFIG = {'copyright': ''}


def build(work):
    source = Path(__file__).resolve().parent
    work = Path(work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    sdk, cc, ld, signer = (os.environ[k] for k in ('SDK', 'CC', 'LD', 'SIGNER'))
    flags = ['-target', 'arm64e-apple-macos14.0', '-isysroot', sdk,
             '-Wall', '-Wextra', '-Werror',
             '-O2', '-fobjc-arc', '-fblocks',
             '-I', str(source)]

    core_o = work / 'diag-DiagCore.o'
    app_o = work / 'diag-DiagApp.o'
    keys_o = work / 'diag-KeyboardTest.o'
    cli_o = work / 'diag-cli.o'
    for src_name, obj in (('DiagCore.m', core_o), ('DiagApp.m', app_o),
                          ('KeyboardTest.m', keys_o), ('cli.m', cli_o)):
        subprocess.run([cc, *flags, '-c', str(source / src_name), '-o', str(obj)], check=True)

    root = work / 'install'
    contents = root / 'Applications/HardwareDiag.app/Contents'
    macos = contents / 'MacOS'
    resources = contents / 'Resources'
    macos.mkdir(parents=True, exist_ok=True)
    resources.mkdir(parents=True, exist_ok=True)

    app_bin = macos / 'HardwareDiag'
    cli_bin = root / 'usr/local/bin/hardware-diag'
    cli_bin.parent.mkdir(parents=True, exist_ok=True)

    info = {
        'CFBundleIdentifier': 'org.erhai.hardware-diag',
        'CFBundleExecutable': 'HardwareDiag',
        'CFBundleName': 'HardwareDiag',
        'CFBundleDisplayName': 'Hardware Diagnostics',
        'CFBundlePackageType': 'APPL',
        'CFBundleIconFile': 'AppIcon',
        'CFBundleDevelopmentRegion': 'zh_CN',
        'LSMinimumSystemVersion': '14.0',
        'NSHighResolutionCapable': True,
        'NSMicrophoneUsageDescription': 'Test built-in microphones and record/playback loopback.',
        'NSBluetoothAlwaysUsageDescription': 'Scan nearby BLE devices for Bluetooth hardware verification.',
        'NSCameraUsageDescription': 'Inspect built-in camera availability.',
        'NSLocationUsageDescription': 'Show nearby networks during a Wi-Fi scan.',
    }
    bundle(info, APP_CONFIG)
    (contents / 'Info.plist').write_bytes(plistlib.dumps(info))

    icon_src = source.parent / 'menubar/AppIcon.icns'
    if icon_src.is_file():
        shutil.copyfile(icon_src, resources / 'AppIcon.icns')
        (resources / 'AppIcon.icns').chmod(0o644)

    common_frameworks = [
        '-framework', 'Foundation', '-framework', 'CoreFoundation',
        '-framework', 'CoreGraphics', '-framework', 'IOKit',
        '-framework', 'Metal', '-framework', 'AudioToolbox',
        '-framework', 'CoreAudio', '-framework', 'CoreWLAN',
        '-framework', 'IOBluetooth', '-framework', 'AVFoundation',
        '-lobjc', '-lSystem',
    ]

    subprocess.run([
        ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
        '-syslibroot', sdk, '-o', str(app_bin), str(core_o), str(app_o), str(keys_o),
        '-framework', 'AppKit', '-framework', 'QuartzCore', '-framework', 'CoreBluetooth',
        *common_frameworks,
    ], check=True)
    subprocess.run([
        signer, 'sign', '--config-file', '/dev/null', '--binary-identifier', 'org.erhai.hardware-diag',
        str(app_bin),
    ], check=True)
    app_bin.chmod(0o755)

    subprocess.run([
        ld, '-arch', 'arm64e', '-platform_version', 'macos', '14.0', '26.1',
        '-syslibroot', sdk, '-o', str(cli_bin), str(core_o), str(cli_o),
        *common_frameworks,
    ], check=True)
    subprocess.run([
        signer, 'sign', '--config-file', '/dev/null', '--binary-identifier', 'org.erhai.hardware-diag-cli',
        str(cli_bin),
    ], check=True)
    cli_bin.chmod(0o755)


if __name__ == '__main__':
    build(Path(sys.argv[1]))
