#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026, Leo Zhang. All rights reserved.
"""Run the Xiaomi rotation and stream checks with synthetic inputs only.

Use --only c for the sanitized host suite. The kernel compile tests need Clang.
The daemon syntax check requires a Mac with the Xcode command line tools.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PKG = HERE.parent
SENSORS = PKG.parent / 'Sm8750Sensors'
POLICY = [SENSORS / n for n in ('SensorsPolicy.c', 'SensorsOrient.c', 'SensorsFixed.c')]
C_FILES = ('AutoRotate.c', 'AutoStream.c')
ROOT = PKG.parents[3]
INCLUDE = ROOT / 'drivers/common/include'
TOUCH = ROOT / 'drivers/board/piano/touch'
INCLUDES = ['-I', str(PKG), '-I', str(SENSORS), '-I', str(SENSORS / 'tests'), '-I', str(INCLUDE)]
SANITIZE = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
WARN = ['-Wall', '-Wextra', '-Werror']
KERNEL = ['-target', 'arm64-apple-macos13', '-ffreestanding', '-fno-builtin', '-mgeneral-regs-only', *WARN]


def cc():
    return os.environ.get('CC', 'cc')


def run(exe):
    result = subprocess.run([str(exe)], capture_output=True, text=True)
    text = (result.stdout + result.stderr).strip()
    print(text)
    if result.returncode or not text.splitlines()[-1].startswith('PASS'):
        sys.exit(f'FAIL: {exe.name}')


def c_tests(out):
    exe = out / 'auto_host'
    subprocess.run([cc(), '-std=c11', *WARN, *SANITIZE, *INCLUDES, '-I', str(TOUCH),
                    str(HERE / 'auto_host.c'), *(str(PKG / n) for n in C_FILES), *map(str, POLICY), '-o', str(exe)], check=True)
    run(exe)
    # Compile the portable sections of the real daemon with IOKit and CG test doubles.
    daemon = (PKG / 'daemon/sm8750-rotated.m').read_text()

    def section(start, end):
        first = daemon.index(start)
        return daemon[first:daemon.index(end, first)]

    (out / 'daemon_policy.h').write_text(
        section('typedef struct {\n    const char *cls;', 'static int readNumber(')
        + section('static int pushTouch(', 'static void updateInputs(void)\n{')
        + 'static void startRegistry(void) {\n'
        + section('gPort = IONotificationPortCreate(', 'watch(&gSensors);') + '}\n'
        + 'static void startPower(void) {\n'
        + section('gRootPower = IORegisterForSystemPower(', 'CFNotificationCenterAddObserver(') + '}\n')
    exe = out / 'fallback_host'
    subprocess.run([cc(), '-std=c11', *WARN, *SANITIZE, *INCLUDES, str(HERE / 'fallback_host.c'),
                    str(PKG / 'AutoRotate.c'), *map(str, POLICY), '-o', str(exe)], check=True)
    results = [subprocess.run([exe, case]) for case in ('registry', 'ports', 'poll')]
    for result in results:
        result.check_returncode()


def daemon_check():
    if not shutil.which('xcrun') or subprocess.run(['xcrun', '--show-sdk-path'], capture_output=True).returncode:
        print('SKIP daemon: no xcrun (not a Mac)')
        return
    subprocess.run(['xcrun', 'clang', '-arch', 'arm64e', '-mmacosx-version-min=14.0', '-fobjc-arc', '-fsyntax-only', *WARN, *INCLUDES,
                    str(PKG / 'daemon/sm8750-rotated.m')], check=True)
    print('PASS daemon: sm8750-rotated.m compiles for arm64e macOS')


def kernel_checks(out, c_files=(), headers=()):
    clang = os.environ.get('CLANG', 'clang')
    for source in c_files:
        subprocess.run([clang, '-std=c11', *KERNEL, *INCLUDES, '-c', str(source), '-o', str(out / 'k.o')], check=True)
    for header in headers:
        for language, std in (('c', 'c11'), ('c++', 'c++17')):
            probe = out / f'probe.{"c" if language == "c" else "cpp"}'
            probe.write_text(f'#include "{header}"\n')
            compiler = clang if language == 'c' else os.environ.get('CLANGXX', 'clang++')
            flags = ['-fno-exceptions', '-fno-rtti'] if language == 'c++' else []
            subprocess.run([compiler, f'-std={std}', *KERNEL, *flags, *INCLUDES, '-c', str(probe), '-o', str(out / 'k.o')], check=True)
    print(f'PASS kernel constraints: {len(c_files)} C files, {len(headers)} shared header, general registers only')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--only', action='append', default=[], choices=['c', 'daemon', 'kernel'])
    args = parser.parse_args()
    want = set(args.only) or {'c', 'daemon', 'kernel'}
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        subprocess.run([sys.executable, PKG.parent / 'board-header.py', ROOT / 'boards/piano/board.toml',
                        out / 'PianoSensorsBoard.h'], check=True)
        INCLUDES.extend(['-I', str(out)])
        if 'c' in want:
            c_tests(out)
        if 'daemon' in want:
            daemon_check()
        if 'kernel' in want:
            kernel_checks(out, c_files=[PKG / n for n in C_FILES], headers=[TOUCH / 'TouchRotation.h'])
    print('PASS Sm8750Rotate host tests')


if __name__ == '__main__':
    main()
