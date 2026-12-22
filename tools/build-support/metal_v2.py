#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and sign NativeAdrenoMetalV2.bundle (zero-translation AIR -> NIR -> IR3 -> PM4) inside Docker."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile
import tomllib

PROJECT = Path('/project')
V2_SRC = PROJECT / 'userland/metal-v2'
UNM = V2_SRC / 'unixnu-nativemetal'
STAGE4 = V2_SRC / 'stage4-tools'
F1TOOLS = V2_SRC / 'f1-tools'
BUILD = Path('/build/metal-v2')
MESA_SRC = BUILD / 'mesa'
MESA_BLD = BUILD / 'mesa-build'
RUST_TARGET = BUILD / 'rust-target'
OUT_BUNDLE = BUILD / 'NativeAdrenoMetalV2.bundle'
SDK = Path(os.environ.get('MACOS_SDK', '/macos-sdk'))
LLVM = Path('/usr/lib/llvm-21/bin')
LD64 = Path('/opt/apple-toolchain/bin/aarch64-apple-darwin-ld')
SIGNER = Path('/usr/local/bin/rcodesign')
BUNDLE_ID = 'org.piano.NativeAdrenoMetalV2'

MESA_TARGETS = (
    'src/freedreno/ir3/libfreedreno_ir3.a',
    'src/freedreno/isa/libir3encode.a',
    'src/freedreno/isa/libir3decode.a',
    'src/compiler/isaspec/libisaspec.a',
    'src/freedreno/common/libfreedreno_common.a',
    'src/compiler/nir/libnir.a',
    'src/compiler/libcompiler.a',
    'src/util/libmesa_util.a',
    'src/c11/impl/libmesa_util_c11.a',
    'src/util/libmesa_util_simd.a',
    'src/util/blake3/libblake3.a',
)

PAC_RENAMES = (
    '_pthread_create=_nmb_pac_pthread_create',
    '__tlv_atexit=_nmb_pac_tlv_atexit',
    '_atexit=_nmb_pac_atexit',
    '___cxa_atexit=_nmb_pac_cxa_atexit',
    '__dyld_register_func_for_add_image=_nmb_pac_dyld_register_func_for_add_image',
    '__Unwind_Backtrace=_nmb_pac_Unwind_Backtrace',
    '_dlsym=_nmb_pac_dlsym',
)

REQUIRED_SYMBOLS = (
    '_nmb_pac_call_x0',
    '_nmb_pac_call_x29',
    '_nm_pm4_a740_emit_batch_inprocess',
    '_nm_air_compiler_create',
    '_nmv2_a830_ffi_open_iokit',
    '_OBJC_CLASS_$_NativeAdrenoMetalDevice',
    '_OBJC_CLASS_$_NativeAdrenoMetalV2Device',
    '_nmv2_caps_get_limits',
    '_nmv2_caps_get_features',
    '_nmv2_caps_supports_family',
    '_nmv2_caps_supports_feature_set',
    '_nmv2_caps_astc_supported',
    '_nmv2_ws_gate_ws_allowed',
    '_nmv2_ws_gate_level1',
    '_nmv2_ws_gate_flag_exists',
    '_nmv2_ws_gate_boot_arg_contains',
)


def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def _write_exec(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8')
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return path


def _make_wrappers():
    wbin = BUILD / 'bin'
    compile_pat = '*" -c "*|*" -S "*|*" -E "*|*" -fsyntax-only "*|*" -M "*|*" -MM "*|*" -v "*|*" --version "*|*" -dumpmachine "*|*" -dumpversion "*|*" -print-*"'
    cc = _write_exec(
        wbin / 'darwin-a830-cc',
        f'#!/bin/sh\n'
        f'case " $* " in\n'
        f'  {compile_pat})\n'
        f'    exec {LLVM / "clang"} -target arm64e-apple-macos14.0 -isysroot {SDK} "$@" ;;\n'
        f'  *)\n'
        f'    exec {LLVM / "clang"} -target arm64e-apple-macos14.0 -isysroot {SDK} --ld-path={LD64} "$@" ;;\n'
        f'esac\n',
    )
    cxx = _write_exec(
        wbin / 'darwin-a830-cxx',
        f'#!/bin/sh\n'
        f'case " $* " in\n'
        f'  {compile_pat})\n'
        f'    exec {LLVM / "clang++"} -target arm64e-apple-macos14.0 -isysroot {SDK} '
        f'-nostdinc++ -isystem {SDK}/usr/include/c++/v1 "$@" ;;\n'
        f'  *)\n'
        f'    exec {LLVM / "clang++"} -target arm64e-apple-macos14.0 -isysroot {SDK} '
        f'-nostdinc++ -isystem {SDK}/usr/include/c++/v1 --ld-path={LD64} "$@" ;;\n'
        f'esac\n',
    )
    return cc, cxx


def _prepare_cargo_home(cargo_home):
    cargo_ro = Path('/cargo-ro')
    if not cargo_ro.is_dir():
        return
    cargo_home.mkdir(parents=True, exist_ok=True)
    for name in ('bin', 'registry'):
        src = cargo_ro / name
        dst = cargo_home / name
        if not src.exists():
            continue
        if dst.is_symlink():
            if os.readlink(dst) == str(src):
                continue
            dst.unlink()
        elif dst.is_dir():
            shutil.rmtree(dst)
        dst.symlink_to(src)


def _build_mesa(cc, cxx, jobs):
    tmpl = (V2_SRC / 'meson-cross-darwin-arm64e.ini.in').read_text(encoding='utf-8')
    cross = BUILD / 'mesa-cross.ini'
    for token, value in (
        ('@CC@', str(cc)),
        ('@CXX@', str(cxx)),
        ('@OBJC@', str(cc)),
        ('@OBJCPP@', str(cxx)),
        ('@AR@', str(LLVM / 'llvm-ar')),
        ('@STRIP@', str(LLVM / 'llvm-strip')),
        ('@SDK@', str(SDK)),
    ):
        tmpl = tmpl.replace(token, value)
    cross.write_text(tmpl, encoding='utf-8')

    pin = tomllib.loads((PROJECT / 'pins/metal-v2.lock.toml').read_text())['mesa']['commit']
    patch_file = V2_SRC / 'patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch'
    input_id = hashlib.sha256(
        (pin + '\0' + str(SDK) + '\0' + cross.read_text() + '\0').encode() + patch_file.read_bytes()
    ).hexdigest()
    stamp = MESA_BLD / '.v2-mesa-inputs'
    if MESA_BLD.is_dir() and (not stamp.is_file() or stamp.read_text().strip() != input_id):
        shutil.rmtree(MESA_BLD)
    if not (MESA_BLD / 'build.ninja').is_file():
        run(
            'meson', 'setup', MESA_BLD, MESA_SRC,
            '--cross-file', cross,
            '--buildtype=release',
            '--default-library=static',
            '-Dplatforms=', '-Dgallium-drivers=', '-Dvulkan-drivers=',
            '-Dtools=freedreno', '-Dfreedreno-kmds=',
            '-Dglx=disabled', '-Degl=disabled', '-Dgles1=disabled', '-Dgles2=disabled',
            '-Dopengl=false', '-Dllvm=disabled', '-Dexpat=disabled', '-Dxmlconfig=disabled',
            '-Dshader-cache=disabled', '-Dzstd=disabled', '-Dzlib=disabled',
            '-Dlibunwind=disabled', '-Dvalgrind=disabled', '-Dbuild-tests=false',
            '--wrap-mode=nodownload',
        )
        stamp.write_text(input_id + '\n', encoding='utf-8')
    run('ninja', '-C', MESA_BLD, '-j', str(jobs), *MESA_TARGETS)
    archives = [MESA_BLD / t for t in MESA_TARGETS]
    for archive in archives:
        if not archive.is_file():
            raise RuntimeError(f'Missing Mesa archive: {archive}')
    return archives


def _build_rust(cc, cxx, jobs):
    rust = tomllib.loads((PROJECT / 'pins/metal-v2.lock.toml').read_text())['rust']['toolchain']
    cargo_home = BUILD / 'cargo'
    _prepare_cargo_home(cargo_home)
    rustup_home = Path('/rustup') if Path('/rustup').is_dir() else (BUILD / 'rustup')
    env = dict(
        os.environ,
        CARGO_HOME=str(cargo_home),
        RUSTUP_HOME=str(rustup_home),
        CARGO_TARGET_DIR=str(RUST_TARGET),
        CARGO_BUILD_JOBS=str(jobs),
        CARGO_TARGET_ARM64E_APPLE_DARWIN_LINKER=str(cc),
        CARGO_TARGET_ARM64E_APPLE_DARWIN_AR=str(LLVM / 'llvm-ar'),
        CC_arm64e_apple_darwin=str(cc),
        CXX_arm64e_apple_darwin=str(cxx),
        AR_arm64e_apple_darwin=str(LLVM / 'llvm-ar'),
        CFLAGS_arm64e_apple_darwin=f'-target arm64e-apple-macos14.0 -isysroot {SDK} -O2 -fPIC',
        CXXFLAGS_arm64e_apple_darwin=f'-target arm64e-apple-macos14.0 -isysroot {SDK} -O2 -fPIC',
        SDKROOT=str(SDK),
        NMV2_A830_VENDOR_DIR=str(UNM / 'cpp/transport-a830-ffi/vendor_nmv2'),
        RUSTFLAGS='-C opt-level=3',
        PATH=f'{cargo_home / "bin"}:{os.environ.get("PATH", "")}',
    )
    if not (cargo_home / 'bin/rustup').is_file():
        run('/usr/local/bin/rustup-init', '-y', '--no-modify-path', '--profile', 'minimal',
            '--default-toolchain', rust, '--component', 'rust-src', env=env)
    run(
        'cargo', '+' + rust, 'build',
        '--manifest-path', UNM / 'Cargo.toml',
        '-p', 'native-metal-v2-ffi',
        '--release', '--locked',
        '--target', 'arm64e-apple-darwin',
        '-Z', 'build-std=std,panic_unwind',
        '-j', str(jobs),
        env=env,
    )
    lib = RUST_TARGET / 'arm64e-apple-darwin/release/libnative_metal_v2_ffi.a'
    if not lib.is_file():
        raise RuntimeError(f'Missing Rust staticlib: {lib}')
    return lib


def _compile_objects(obj, jobs):
    air_dir = obj / 'air'
    air_dir.mkdir(parents=True, exist_ok=True)
    run(sys.executable, STAGE4 / 'prepare-air-sources.py', UNM / 'cpp/air-to-nir/src', air_dir)
    shutil.copy2(STAGE4 / 'X1EAirDigest.hpp', air_dir / 'X1EAirDigest.hpp')

    c_driver = [LLVM / 'clang', '-target', 'arm64e-apple-macos14.0', '-isysroot', str(SDK)]
    cxx_driver = [LLVM / 'clang++', '-target', 'arm64e-apple-macos14.0', '-isysroot', str(SDK),
                  '-nostdinc++', '-isystem', str(SDK / 'usr/include/c++/v1')]
    common = ['-O2', '-g', '-fPIC', '-fstack-protector-strong', '-Wall', '-Wextra', '-Werror']
    air_flags = [
        *common, '-std=c++20', '-DNM_AIR_HAS_MESA=1', '-DNDEBUG', '-DBUILDING_MESA',
        '-DMESA_SYSTEM_HAS_KMS_DRM=0', '-DHAVE_FUNC_ATTRIBUTE_PACKED=1',
        '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0',
        '-DHAVE_PTHREAD=1', '-DHAVE_TIMESPEC_GET=1', '-DHAVE_STRUCT_TIMESPEC=1',
        f'-I{UNM / "cpp/air-to-nir/include"}', f'-I{UNM / "cpp/air-to-nir/src"}',
        f'-I{UNM / "cpp/air-to-nir-gen8/include"}', f'-I{UNM / "cpp/stage_c/include"}',
        '-isystem', str(MESA_SRC / 'include'), '-isystem', str(MESA_SRC / 'src'),
        '-isystem', str(MESA_SRC / 'src/compiler'), '-isystem', str(MESA_SRC / 'src/compiler/nir'),
        '-isystem', str(MESA_SRC / 'src/freedreno'), '-isystem', str(MESA_SRC / 'src/freedreno/common'),
        '-isystem', str(MESA_SRC / 'src/freedreno/ir3'),
        '-isystem', str(MESA_BLD / 'src'), '-isystem', str(MESA_BLD / 'src/compiler'),
        '-isystem', str(MESA_BLD / 'src/compiler/nir'), '-isystem', str(MESA_BLD / 'src/freedreno'),
        '-isystem', str(MESA_BLD / 'src/freedreno/common'), '-isystem', str(MESA_BLD / 'src/freedreno/ir3'),
        '-isystem', str(MESA_BLD / 'src/freedreno/isa'), '-isystem', str(MESA_BLD / 'src/util'),
    ]
    pm4_c = [*common, '-std=c11', '-DNDEBUG',
             f'-I{UNM / "cpp/pm4-a830/vendor_nmv2/include"}', f'-I{UNM / "cpp/stage_c/include"}']
    pm4_cxx = [*common, '-std=c++20', '-DNDEBUG',
               f'-I{UNM / "schema/include"}', f'-I{UNM / "cpp/pm4-a830/include"}',
               f'-I{UNM / "cpp/pm4-a830/include/pm4_a830_compat"}',
               f'-I{UNM / "cpp/pm4-a830/vendor_nmv2/include"}', f'-I{UNM / "cpp/stage_c/include"}']
    trans_c = [*common, '-std=c11', '-DNDEBUG',
               f'-I{UNM / "cpp/transport-a830-ffi/include"}',
               f'-I{UNM / "cpp/transport-a830-ffi/vendor_nmv2/include"}']
    stage_c = [*common, '-std=c11', '-DNDEBUG',
               f'-I{UNM / "cpp/stage_c/include"}', f'-I{UNM / "cpp/pm4-a830/vendor_nmv2/include"}']
    # Upstream Objective-C++ plugin unit uses macOS SDK APIs that trigger availability/deprecation
    # diagnostics; compile without -Werror (matching tools/build-support/metal.py) instead of silencing.
    objc_flags = ['-O2', '-g', '-fPIC', '-fstack-protector-strong', '-Wall', '-Wextra',
                  '-std=c++20', '-fobjc-arc',
                  f'-I{UNM / "objc/NativeAdrenoMetalV2"}', f'-I{UNM / "schema/include"}',
                  f'-I{UNM / "cpp/pm4-a830/include/pm4_a830_compat"}',
                  f'-I{UNM / "cpp/pm4-a830/include"}', f'-I{UNM / "cpp/air-to-nir/include"}',
                  f'-I{UNM / "cpp/stage_c/include"}', '-x', 'objective-c++']

    tasks = []
    for name in ('air_cache.cpp', 'air_metadata.cpp', 'air_to_nir.cpp', 'air_to_nir_cabi.cpp',
                 'bitcode_reader.cpp', 'ir3_pipeline.cpp', 'mtlb_parser.cpp'):
        unit = air_dir / name if (air_dir / name).is_file() else (UNM / 'cpp/air-to-nir/src' / name)
        tasks.append((cxx_driver, air_flags, unit, obj / f'air_{name[:-4]}.o'))
    tasks.append((cxx_driver, [*common, '-std=c++20', '-DNDEBUG', f'-I{UNM / "cpp/air-to-nir-gen8/include"}'],
                  UNM / 'cpp/air-to-nir-gen8/src/air_to_nir_gen8_errata.cpp', obj / 'air_gen8_errata.o'))
    for src, out in (
        (UNM / 'cpp/pm4-a830/vendor_nmv2/src/nmv2_pm4_encoder.c', 'nmv2_pm4_encoder.o'),
        (UNM / 'cpp/pm4-a830/vendor_nmv2/src/nmv2_owned_tex_pool.c', 'nmv2_owned_tex_pool.o'),
    ):
        tasks.append((c_driver, pm4_c, src, obj / out))
    for name in ('descriptors_a830.cpp', 'gmem_a830.cpp', 'pm4_a830_cabi.cpp'):
        tasks.append((cxx_driver, pm4_cxx, UNM / 'cpp/pm4-a830/src' / name, obj / f'pm4_{name[:-4]}.o'))
    tasks.append((c_driver, trans_c, UNM / 'cpp/transport-a830-ffi/vendor_nmv2/src/nmv2_transport_iokit.c',
                  obj / 'nmv2_transport_iokit.o'))
    tasks.append((c_driver, trans_c, UNM / 'cpp/transport-a830-ffi/src/nmv2_transport_a830_ffi.c',
                  obj / 'nmv2_transport_a830_ffi.o'))
    for name in ('nmv2_device_caps.c', 'nmv2_ws_gate.c', 'nmv2_air_cache.c',
                 'nmv2_air_sampler.c', 'nmv2_air_xr10.c'):
        tasks.append((c_driver, stage_c, UNM / 'cpp/stage_c/src' / name, obj / f'stagec_{name[:-2]}.o'))
    tasks.append((c_driver, [*common, '-std=c11'], UNM / 'objc/NativeAdrenoMetalV2/RustPacBoundary.c',
                  obj / 'RustPacBoundary.o'))
    tasks.append((cxx_driver, objc_flags, UNM / 'objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
                  obj / 'NativeAdrenoMetalV2.o'))

    def compile_one(item):
        driver, flags, src, dst = item
        run('/usr/bin/ccache', *driver, *flags, '-c', src, '-o', dst)
        return dst

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        return list(pool.map(compile_one, tasks))


def main():
    jobs = max(1, int(os.environ.get('JOBS', '4')))
    BUILD.mkdir(parents=True, exist_ok=True)
    cc, cxx = _make_wrappers()
    mesa_archives = _build_mesa(cc, cxx, jobs)
    rust_lib = _build_rust(cc, cxx, jobs)

    obj = BUILD / 'obj'
    if obj.exists():
        shutil.rmtree(obj)
    obj.mkdir(parents=True)
    objects = _compile_objects(obj, jobs)

    rust_pac = obj / 'libnative_metal_v2_ffi_pac.a'
    run(LLVM / 'llvm-objcopy', *(f'--redefine-sym={r}' for r in PAC_RENAMES), rust_lib, rust_pac)

    with tempfile.TemporaryDirectory(dir=BUILD, prefix='.stage-') as scratch:
        work = Path(scratch)
        assembled = work / 'assembled/NativeAdrenoMetalV2.bundle'
        (assembled / 'Contents/MacOS').mkdir(parents=True)
        (assembled / 'Contents/Resources').mkdir(parents=True)
        exe = assembled / 'Contents/MacOS/NativeAdrenoMetalV2'
        map_file = work / 'NativeAdrenoMetalV2.map'
        pac_retain = [f'-Wl,-u,_nmb_pac_call_x{i}' for i in range(30)]

        run(
            cxx, '-O2', '-g', '-fPIC', '-fobjc-arc', '-bundle',
            f'--ld-path={LD64}',
            '-Wl,-fixup_chains', '-Wl,-headerpad,400', f'-Wl,-map,{map_file}', '-Wl,-dead_strip',
            *pac_retain,
            *objects, rust_pac, *mesa_archives,
            '-lz', '-lobjc',
            '-framework', 'CoreFoundation', '-framework', 'Foundation', '-framework', 'Metal',
            '-framework', 'IOSurface', '-framework', 'IOKit',
            f'-F{SDK / "System/Library/PrivateFrameworks"}', '-framework', 'IOGPU',
            '-o', exe,
        )

        run(sys.executable, F1TOOLS / 'check_bundle_macho.py', exe)
        run(sys.executable, F1TOOLS / 'f1_pac_rewrite.py',
            '--rewrite-script', STAGE4 / 'rust-pac-rewrite.py',
            exe, map_file, rust_pac.name)

        nm_out = subprocess.check_output([str(LLVM / 'llvm-nm'), str(exe)], text=True)
        syms = {line.split()[-1] for line in nm_out.splitlines() if line.strip()}
        for sym in REQUIRED_SYMBOLS:
            if sym not in syms:
                raise RuntimeError(f'NativeAdrenoMetalV2 missing required symbol: {sym}')

        run(LLVM / 'llvm-strip', '-x', exe)

        info = dict(
            CFBundleDevelopmentRegion='en',
            CFBundleExecutable='NativeAdrenoMetalV2',
            CFBundleIdentifier=BUNDLE_ID,
            CFBundleInfoDictionaryVersion='6.0',
            CFBundleName='NativeAdrenoMetalV2',
            CFBundlePackageType='BNDL',
            CFBundleShortVersionString='1.0',
            CFBundleSupportedPlatforms=['MacOSX'],
            CFBundleVersion='1',
            LSMinimumSystemVersion='14.0',
            NSPrincipalClass='NativeAdrenoMetalV2Device',
        )
        (assembled / 'Contents/Info.plist').write_bytes(plistlib.dumps(info))
        (assembled / 'Contents/Resources/NativeAdrenoMetalV2.publish').write_text(
            'stageA2-non-compositor-opt-in\n', encoding='utf-8'
        )

        signed = work / 'NativeAdrenoMetalV2.bundle'
        run(SIGNER, 'sign', '--config-file', '/dev/null', assembled, signed, umask=0o022)
        if not (signed / 'Contents/_CodeSignature/CodeResources').is_file():
            raise RuntimeError('rcodesign produced no CodeResources seal')
        run(sys.executable, F1TOOLS / 'check_bundle_macho.py', signed / 'Contents/MacOS/NativeAdrenoMetalV2')

        if OUT_BUNDLE.exists():
            shutil.rmtree(OUT_BUNDLE)
        signed.rename(OUT_BUNDLE)


if __name__ == '__main__':
    main()
