#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the programs that test and time the device's Metal driver: metal-conformance, metal-bench and metal-rays.
Runs in the build container.

  metal_programs.py OUTPUT

Their shaders are compiled on the device; what clang can say about them is asked first."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys

PROJECT = Path(__file__).resolve().parents[2]
CONFORMANCE, BENCH = PROJECT / 'tests/metal/conformance', PROJECT / 'userland/bench/metal'
SDK = Path(os.environ.get('MACOS_SDK', '/macos-sdk'))
CLANG = '/usr/lib/llvm-21/bin/clang++'
LD = '/opt/apple-toolchain/bin/aarch64-apple-darwin-ld'
FRAMEWORKS = ('CoreGraphics', 'CoreVideo', 'Foundation', 'ImageIO', 'IOKit', 'IOSurface', 'Metal', 'QuartzCore')
PROGRAMS = {
    'metal-conformance': sorted(f for d in (CONFORMANCE, CONFORMANCE / 'cases') for f in d.iterdir() if f.suffix in ('.mm', '.cpp')),
    'metal-bench': [BENCH / 'Benchmark.mm'],
    'metal-rays': [BENCH / 'Rays.mm'],
}


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def main():
    output = Path(sys.argv[1])
    output.mkdir(parents=True, exist_ok=True)
    run(sys.executable, CONFORMANCE / 'host/check_shaders.py', CLANG)

    def compile_unit(source):
        made = output / (source.stem + '.o')
        run(CLANG, '-target', 'arm64e-apple-macos26.0', '-isysroot', SDK, '-std=c++20', '-O2', '-Wall', '-Wextra', '-Werror',
            *(['-fobjc-arc'] if source.suffix == '.mm' else []), '-c', source, '-o', made)
        return made

    device = BENCH / 'MetalDevice.mm'
    sources = [device, *(source for used in PROGRAMS.values() for source in used)]
    with ThreadPoolExecutor(int(os.environ.get('JOBS', '4'))) as pool:
        objects = dict(zip(sources, pool.map(compile_unit, sources)))
    for name, used in PROGRAMS.items():
        run(LD, '-arch', 'arm64e', '-platform_version', 'macos', '26.0', '26.1', '-syslibroot', SDK, '-o', output / name,
            objects[device], *(objects[source] for source in used), *(a for f in FRAMEWORKS for a in ('-framework', f)), '-lobjc', '-lc++', '-lSystem')
        run('rcodesign', 'sign', '--config-file', '/dev/null', output / name)


if __name__ == '__main__':
    main()
