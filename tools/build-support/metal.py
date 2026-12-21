#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the native desktop Metal frontend, plugin objects and Rust bridge from source."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import subprocess
import tomllib

PROJECT = Path('/project')
GFX = Path('/build/metal')
METAL = PROJECT / 'userland/metal/NativeMetal'
PLUGIN = PROJECT / 'userland/metal/macOS-DroidVM/overlay/metal'
SDK = Path(os.environ.get('MACOS_SDK', '/macos-sdk'))
BRIDGE = GFX / 'bridge'
LLVM = Path('/usr/lib/llvm-21/bin')


def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, **kwargs)


def _write_arm64e_target_spec(rust, dest):
    raw = subprocess.check_output(
        ['rustc', '+' + rust, '-Z', 'unstable-options', '--print', 'target-spec-json',
         '--target', 'aarch64-apple-darwin'], text=True)
    spec = json.loads(raw)
    spec.pop('is-builtin', None)
    spec['llvm-target'] = 'arm64e-apple-macosx'
    spec['abi'] = 'pauthtest'
    spec['llvm-abiname'] = 'pauthtest'
    spec['metadata'] = {
        'description': 'ARM64e Apple Darwin with clang arm64e pointer authentication',
        'host_tools': True, 'std': True, 'tier': 3,
    }
    dest.write_text(json.dumps(spec, indent=2) + '\n')
    return dest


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


def _compile_objc(item):
    name, src = item
    run('/usr/bin/ccache', '/usr/lib/llvm-21/bin/clang++', '-target', 'arm64e-apple-macos14.0', '-isysroot', SDK,
        '-fobjc-arc', '-O2', '-std=c++17', '-Wno-deprecated-declarations', '-c', '-x', 'objective-c++',
        '-I', METAL, src, '-o', GFX / (name + '.o'))


def _bridge(rust):
    """NativeMetal's Rust bridge (bridge/NativeMetalBridge.rs: the metal2vulkan runtime behind a C ABI) as a static
    library for arm64e macOS, with the translator patched by userland/metal/patches. arm64e-apple-darwin is a tier 3
    target: nightly, -Zbuild-std, through configs/arm64e-apple-darwin.json (pointer authentication as clang's ABI);
    the dependencies' C builds with LLVM 21 against the SDK."""
    translator = GFX / 'metal2vulkan'
    series = PROJECT / 'userland/metal/patches'
    for line in (series / 'series').read_text().splitlines():
        if line.strip() and not line.startswith('#'):
            run('git', '-C', translator, 'apply', series / line.strip())
    BRIDGE.mkdir(parents=True, exist_ok=True)
    # The runtime's example library, the function-constant fixture and the GPU scanout's half-float conversion kernel,
    # assembled to AIR for the bridge. llvm-as names the module after its input as given: relative names keep the
    # workspace's path out of the embedded AIR.
    air, fc_air, scanout_air = (BRIDGE / name for name in ('runtime_examples.air', 'function_constant.air',
                                                           'scanout_convert.air'))
    fixtures = translator / 'crates/metal2vulkan-validation/fixtures/public'
    run(LLVM / 'llvm-as', '-o', air, 'examples/runtime_examples.ll', cwd=fixtures)
    run(LLVM / 'llvm-as', '-o', fc_air, 'kernel_function_constant_gate_fold.ll', cwd=fixtures)
    run(LLVM / 'llvm-as', '-o', scanout_air, 'shaders/scanout_convert.ll', cwd=METAL)
    # The same library wherever the workspace is: the sources are reached through links inside this workspace, so cargo
    # hashes their packages by relative path (an absolute one went into every crate's metadata and symbol), and
    # trim-paths drops the workspace, registry and sysroot paths from panic locations and debug information.
    links = BRIDGE / 'src'
    links.mkdir(exist_ok=True)
    for name, target in (('NativeMetal', METAL), ('metal2vulkan', translator)):
        if (links / name).is_symlink():
            (links / name).unlink()
        (links / name).symlink_to(target)
    manifest = BRIDGE / 'Cargo.toml'
    manifest.write_text('\n'.join([
        'cargo-features = ["trim-paths"]',
        '[package]', 'name = "native-metal-bridge"', 'version = "0.1.0"', 'edition = "2024"', '[workspace]',
        'exclude = ["src"]',   # the translator's crates keep their own workspace
        '[lib]', 'crate-type = ["staticlib"]', 'path = "src/NativeMetal/bridge/NativeMetalBridge.rs"',
        '[dependencies]',
        'metal2vulkan = { path = "src/metal2vulkan/crates/metal2vulkan", features = ["ash"] }',
        'metal2vulkan-runtime = { path = "src/metal2vulkan/crates/metal2vulkan-runtime" }',
        'libc = "0.2"',
        # WindowServer's update thread spends much of a frame in the runtime's small functions across the
        # translator's crates: one optimisation unit with link-time optimisation inlines them across crate boundaries
        '[profile.release]', 'panic = "unwind"', 'debug = 1', 'lto = "fat"', 'codegen-units = 1',
        'trim-paths = "all"', '',
    ]))
    shutil.copyfile(PROJECT / 'userland/metal/Cargo.lock', BRIDGE / 'Cargo.lock')
    triple = 'arm64e-apple-darwin'
    key = triple.replace('-', '_')
    env = dict(os.environ, NMB_RUNTIME_ID='upstream-rate-map-20261113', RUSTFLAGS='-Zpointer-authentication=-init-fini',
               NMB_FIXTURE_AIR=str(air), NMB_FC_AIR=str(fc_air), NMB_SCANOUT_AIR=str(scanout_air),
               MACOSX_DEPLOYMENT_TARGET='14.0', SDKROOT=str(SDK),
               **{f'CC_{key}': str(LLVM / 'clang'), f'CXX_{key}': str(LLVM / 'clang++'),
                  f'AR_{key}': str(LLVM / 'llvm-ar'), f'CXXFLAGS_{key}': f'-isysroot {SDK}',
                  f'CFLAGS_{key}': f'-target arm64e-apple-macos14.0 -isysroot {SDK} -O2'},
               # cc-rs would derive a Linux triple from the target spec's target_abi (pauthtest): its defaults off, the
               # triple and SDK are the CFLAGS above
               CRATE_CC_NO_DEFAULTS='1')
    target = BRIDGE / 'target'
    spec = _write_arm64e_target_spec(rust, BRIDGE / 'arm64e-apple-darwin.json')
    log = BRIDGE / 'build.log'
    with log.open('w') as stream:
        result = subprocess.run(['cargo', '+' + rust, 'build', '--release', '--locked', '-Zbuild-std=std,panic_unwind',
                                 '-Zjson-target-spec', '--manifest-path', str(manifest),
                                 '--target', str(spec),
                                 '--target-dir', str(target)],
                                env=env, stdout=stream, stderr=subprocess.STDOUT, timeout=3600)
    if result.returncode:
        raise SystemExit(log.read_text()[-6000:])
    shutil.copyfile(target / triple / 'release/libnative_metal_bridge.a', BRIDGE / 'libnative_metal_bridge.a')


def main():
    units = [('plugin', PLUGIN / 'NativeAdrenoMetalPlugin.mm'),
             ('frontend', METAL / 'NativeBridgeMetalFrontend.mm'),
             ('reporter', METAL / 'abort_reporter.mm')]
    jobs = max(1, int(os.environ.get('JOBS', '8')))
    with ThreadPoolExecutor(max_workers=min(jobs, len(units))) as pool:
        list(pool.map(_compile_objc, units))

    m2v = tomllib.loads((PROJECT / 'pins/metal2vulkan.lock.toml').read_text())
    rust = m2v['rust']['toolchain']
    cargo_home = GFX / 'cargo'
    _prepare_cargo_home(cargo_home)
    rustup_home = Path('/rustup') if Path('/rustup').is_dir() else (GFX / 'rustup')
    os.environ.update(CARGO_HOME=str(cargo_home), RUSTUP_HOME=str(rustup_home),
                      MACOS_RUST_TOOLCHAIN=rust, CARGO_BUILD_JOBS=str(jobs),
                      RUSTC_WRAPPER='/usr/bin/sccache')
    os.environ['PATH'] = str(cargo_home / 'bin') + ':' + os.environ['PATH']
    if not (cargo_home / 'bin/rustup').is_file():
        run('/usr/local/bin/rustup-init', '-y', '--no-modify-path', '--profile', 'minimal',
            '--default-toolchain', rust, '--component', 'rust-src')
    run('rustup', 'component', 'list', '--toolchain', rust, '--installed')
    try:
        _bridge(rust)
    finally:
        stats = subprocess.run(['/usr/bin/sccache', '--show-stats'], capture_output=True, text=True)
        if stats.returncode == 0 and BRIDGE.is_dir():
            (BRIDGE / 'sccache-stats.txt').write_text(stats.stdout)
        subprocess.run(['/usr/bin/sccache', '--stop-server'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


if __name__ == '__main__':
    main()
