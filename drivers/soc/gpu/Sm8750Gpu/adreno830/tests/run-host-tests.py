#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the Adreno830 C and C++ host tests under ASan and UBSan.

Use --macos to exercise the native conditional paths. Supply --firmware or
PIANO_GPU_FW_DIR to validate the four board images against a qualified profile.
Set METAL_MESA_SOURCE to the build's metal-backend/store for test_a830regs.
A host-test directive names sources relative to adreno830, the kits tree or
the repository for drivers/ sources. The container collection build performs
the corresponding XNU object and link checks.
"""
import argparse
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tomllib
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REPO = ROOT.parents[4]
COMMON = ROOT.parents[3] / 'common'
TESTS = ROOT / 'tests'
FLAGS = ['-O2', '-ffunction-sections', '-fdata-sections', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
SMMU_HOST = ['ArmSmmu4KContext', 'ArmSmmu4KProgram', 'ArmSmmu4KPaged']
# Keep the exact PASS lines for the modules that have them.
EXPECTED_FIRMWARE = {'gen80000_gmu.bin', 'gen80000_sqe.fw', 'gen80000_aqe.fw', 'gen80000_zap.mbn'}
EXPECTED_TABLES = {'': 'a8xx_regs.txt', '_gmu': 'a8xx_gmu_regs.txt'}
KNOWN = {
    'test_sha256': (['NativeAdrenoSha256.cpp', 'NativeAdrenoFirmware.cpp'], [], None, 'run per gen80000 image'),
    'test_pwrup': (['NativeAdrenoPwrup.cpp'], [],
        'PASS: 1 exact cpu_gpu_lock image, 1 Gen8 list (77 IFPC + 49 pwrup pairs, 60 pipe triplets) with zero tail, 1 empty '
        'list, 6 capacity/argument refusals and 3 aperture refusals', 'M4'),
    'test_sm8750_power': (['platform/sm8750/Sm8750GpuPower.c'], [],
        'PASS: SM8750 GPU power-up follows the Linux clock semantics observed on PKX110', ''),
}


def cc():
    return shlex.split(os.environ.get('CC') or 'cc')


def cxx():
    return shlex.split(os.environ.get('CXX') or 'c++')


def run(command, **kw):
    return subprocess.run([str(c) for c in command], capture_output=True, text=True, **kw)


class Runner:
    def __init__(self, args):
        self.out = args.out
        self.out.mkdir(parents=True, exist_ok=True)
        self.kits = args.unixnu / 'kits'
        self.failures, self.passed, self.skipped = [], 0, []
        includes = self.out / 'host-include'
        for name in ('IOKit/IOTypes.h', 'IOKit/IOReturn.h', 'IOKit/IOBufferMemoryDescriptor.h', 'IOKit/IOLib.h', 'kern/task.h'):
            path = includes / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#ifdef GPU_HOST_MEMORY\n#include "GpuHost.h"\n#else\n#include "XnuMemoryFixture.h"\n#endif\n')
        (includes / 'kern/clock.h').write_text('#include "Adreno830HostClock.h"\n')
        self.includes = ['-I', includes, '-I', TESTS, '-I', ROOT, '-I', ROOT.parent / 'core', '-I', ROOT.parent.parent / 'tests', '-I', COMMON / 'include', '-I', COMMON / 'scm'] + (
            ['-DADRENO830_MACOS'] if args.macos else [])
        self.objects = {}

    def host_objects(self, kinds, flags):
        result = []
        suffix = '-host.o'
        for kind in kinds:
            key = (kind, tuple(flags))
            if key not in self.objects:
                stems = {'smmu': SMMU_HOST, 'mmio': ['ArmSmmu4KMmio'], 'pm4': ['AdrenoPM4']}[kind]
                kit = self.kits / ('AdrenoPM4' if kind == 'pm4' else 'ArmSmmu4K')
                built = []
                for stem in stems:
                    obj = self.out / f'{stem}{suffix}'
                    result_ = run([*cc(), '-std=c11', *flags, '-c', kit / f'{stem}.c', '-o', obj])
                    if result_.returncode:
                        raise SystemExit(f'host kit {stem}: {result_.stderr[-2000:]}')
                    built.append(obj)
                self.objects[key] = built
            result += self.objects[key]
        return result

    def build(self, name, test, sources, kinds):
        binary = self.out / name
        flags = FLAGS
        c_sources = [s for s in sources if s.suffix == '.c']
        cpp_sources = [s for s in sources if s.suffix == '.cpp']
        objects = self.host_objects(kinds, flags)
        includes = self.includes + ['-I', self.kits / 'ArmSmmu4K', '-I', self.kits / 'AdrenoPM4',
                                    '-I', self.kits / 'AdrenoFirmware', '-I', ROOT / 'platform/sm8750']
        if any(source.name == 'GpuMemory.cpp' for source in cpp_sources):
            includes.append('-DGPU_HOST_MEMORY')
        if test.suffix == '.c' and not cpp_sources:
            command = [*cc(), '-std=c11', *flags, '-I', ROOT / 'platform/sm8750', '-I', COMMON / 'include',
                       '-I', COMMON / 'scm', '-I', TESTS, test, *c_sources, '-o', binary]
        else:
            for source in c_sources:
                obj = self.out / f'{name}-{source.stem}.o'
                result = run([*cc(), '-std=c11', *flags, *includes, '-c', source, '-o', obj])
                if result.returncode:
                    return None, result.stdout + result.stderr
                objects.append(obj)
            std = '-std=c++23'
            command = [*cxx(), std, *flags, '-pthread', '-DGPU_HOST_TEST', *includes, *cpp_sources, test, *objects,
                       '-Wl,--gc-sections', '-o', binary]
        result = run(command)
        if result.returncode:
            return None, result.stdout + result.stderr
        return binary, ''

    def check(self, name, binary, expected, arguments=(), label=None):
        label = label or name
        result = run([binary, *arguments], timeout=600)
        lines = [line for line in result.stdout.splitlines() if line.startswith('PASS')]
        if result.returncode or not lines:
            self.failures.append(f'{label}: exit {result.returncode}\n{result.stdout + result.stderr}')
            print(f'FAIL {label}')
            return
        if expected and lines[-1] != expected:
            self.failures.append(f'{label}: printed\n  {lines[-1]}\nexpected\n  {expected}')
            print(f'FAIL {label}: unexpected PASS line')
            return
        self.passed += 1
        print(f'{label}: {lines[-1]}')


def discovered_sources(test, unixnu):
    text = test.read_text(errors='replace')
    directive = re.search(r'host-test:\s*([^\n*]+)', text)
    if directive:
        resolved = []
        for item in directive.group(1).split():
            if item.startswith('kits/'):
                resolved.append(unixnu / item)
            elif item.startswith('drivers/'):
                resolved.append(REPO / item)
            else:
                resolved.append(ROOT / item)
        return resolved
    name = test.stem.removeprefix('test_')
    if name.startswith('sm8750_'):
        token = name.removeprefix('sm8750_').replace('_', '')
        platform = sorted((ROOT / 'platform/sm8750').glob('*.c'))
        candidates = platform + sorted((COMMON / 'scm').glob('*.c'))
        matched = [p for p in candidates if token in p.stem.lower()]
        return matched or platform
    token = name.replace('_', '')
    return [p for p in sorted(ROOT.glob('*.cpp')) if p.stem.lower().removeprefix('nativeadreno') == token
            or p.stem.lower() == token or p.stem.lower().removeprefix('adreno830') == token]


def register_tables(store, directory):
    """Use the same Mesa XML as Turnip. The C fixture cross-checks register names, ranges and widths."""
    pin = tomllib.loads((REPO / 'pins/mesa.lock.toml').read_text())['source']['commit']
    for suffix, filename in EXPECTED_TABLES.items():
        path = f'src/freedreno/registers/adreno/a6xx{suffix}.xml'
        xml = subprocess.check_output(['git', '-C', store, 'show', f'{pin}:{path}'])
        root = ET.fromstring(xml)
        with (directory / filename).open('w') as table:
            for reg in root.iter():
                tag = reg.tag.rsplit('}', 1)[-1]
                if tag not in ('reg32', 'reg64', 'array') or not reg.get('name') or not reg.get('offset'):
                    continue
                variants = reg.get('variants', '')
                if variants and 'A8XX' not in variants and not variants.endswith('-'):
                    continue
                name = reg.get('name')
                if tag == 'array':
                    name += f'[{int(reg.get("length"), 0)} x stride {int(reg.get("stride"), 0)}]'
                print(f"{int(reg.get('offset'), 0):#07x}", name, tag, file=table)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, default=ROOT.parent, help='tree containing kits/ (default: Sm8750Gpu)')
    parser.add_argument('--firmware', type=Path, default=os.environ.get('PIANO_GPU_FW_DIR') or None,
                        help='directory with the gen80000 images (default: PIANO_GPU_FW_DIR)')
    parser.add_argument('--pins', type=Path, default=ROOT.parent / 'board/sm8750-gpu-firmware.json',
                        help='firmware pins (default: Sm8750Gpu/board/sm8750-gpu-firmware.json)')
    parser.add_argument('--macos', action='store_true', help='exercise the native macOS conditional paths')
    parser.add_argument('--out', type=Path, default=ROOT / 'build/host-tests')
    parser.add_argument('--skip', action='append', default=[], metavar='NAME', help='skip an individual test (repeatable)')
    parser.add_argument('names', nargs='*', help='run only these tests (e.g. test_sha256)')
    args = parser.parse_args()
    tests = sorted(TESTS.glob('test_*.c*'))
    known_names = {test.stem for test in tests}
    unknown_skips = sorted(set(args.skip) - known_names)
    if unknown_skips:
        parser.error('unknown tests to skip: ' + ', '.join(unknown_skips))
    unknown_names = sorted(set(args.names) - known_names)
    if unknown_names:
        parser.error('unknown tests: ' + ', '.join(unknown_names))
    if args.firmware:
        os.environ.setdefault('A830_GMU_FW', str(args.firmware / 'gen80000_gmu.bin'))
        os.environ.setdefault('PIANO_GPU_FW_DIR', str(args.firmware))
    runner = Runner(args)
    for test in tests:
        name = test.stem
        if args.names and name not in args.names:
            continue
        if name in args.skip:
            print(f'SKIP {name}: requested by --skip')
            runner.skipped.append(name)
            continue
        if name in KNOWN:
            sources, kinds, expected, note = KNOWN[name]
            sources = [ROOT / s for s in sources]
        else:
            sources, kinds, expected, note = discovered_sources(test, args.unixnu), ['smmu', 'pm4'] if test.suffix == '.cpp' else [], None, 'discovered'
        binary, error = runner.build(name, test, sources, kinds)
        if not binary:
            runner.failures.append(f'{name}: build failed\n{error}')
            print(f'FAIL {name}: build')
            continue
        if note and note != 'M0':
            print(f'  ({name}: {note})')
        if name == 'test_a830regs':
            if not os.environ.get('METAL_MESA_SOURCE'):
                runner.failures.append('test_a830regs needs METAL_MESA_SOURCE (checkout of the pinned Mesa commit)')
                continue
            register_tables(os.environ['METAL_MESA_SOURCE'], args.out)
            runner.check(name, binary, expected, [args.out])
            continue
        if name != 'test_sha256':
            runner.check(name, binary, expected)
            continue
        runner.check(name, binary, 'PASS: 4 FIPS vectors; no firmware path supplied', label='test_sha256 (vectors)')
        if not args.firmware:
            print('SKIP test_sha256 gen80000 images: no --firmware')
            runner.skipped.append('test_sha256 firmware')
            continue
        firmware = json.loads(args.pins.read_text())['firmware']
        pins = firmware['files']
        for variant in firmware.get('variants', ()):
            files = variant['files']
            if set(files) == EXPECTED_FIRMWARE and all(
                    (args.firmware / file).is_file() and (args.firmware / file).stat().st_size == pin['bytes']
                    and hashlib.sha256((args.firmware / file).read_bytes()).hexdigest() == pin['sha256']
                    for file, pin in files.items()):
                pins = files
                break
        if set(pins) != EXPECTED_FIRMWARE:
            runner.failures.append(f'firmware list must contain {sorted(EXPECTED_FIRMWARE)}')
            continue
        for file, pin in pins.items():
            path = args.firmware / file
            if not path.is_file():
                runner.failures.append(f'test_sha256: {path} missing')
                continue
            runner.check(name, binary,
                         f'PASS: 4 FIPS vectors and the pinned GPU firmware ({pin["bytes"]} bytes) validated, 6 malformed/limit refusals',
                         [path, pin['sha256']], label=f'test_sha256 {file}')
    for failure in runner.failures:
        print('\n' + failure, file=sys.stderr)
    print(f'\n{runner.passed} passed, {len(runner.failures)} failed, {len(runner.skipped)} skipped')
    sys.exit(1 if runner.failures else 0)


if __name__ == '__main__':
    main()
