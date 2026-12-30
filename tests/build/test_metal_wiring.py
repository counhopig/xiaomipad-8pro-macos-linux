# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The graphics product, from the accelerator's personality to the files on the booted project volume."""
import hashlib
import json
import os
from pathlib import Path
import plistlib
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
SUPPORT = REPO / 'tools/build-support'
METAL = REPO / 'userland/metal'
IMAGE = 'sha256:' + '1' * 64


class MetalWiringTests(unittest.TestCase):
    def test_shared_inputs_select_the_metal_tests(self):
        # Use pr-check's selector. With no external inputs it reports the selected suites without building Mesa.
        checker = runpy.run_path(str(REPO / 'tools/pr-check'))
        manifest = (REPO / 'tests/host-tests.toml').read_text()
        metal = ''.join('[[test]]' + row for row in manifest.split('[[test]]')[1:]
                        if row.strip().startswith(('name = "metal-backend"', 'name = "metal-compiler"')))
        select = checker['check_tests']
        with patch.dict(select.__globals__, git=lambda *args, **kw: metal), patch.dict(os.environ, METAL_COMPILER_LAB='', METAL_MESA_SOURCE=''):
            for source in ('userland/metal/mesa/nir_commands.h', 'tools/build-support/metal_backend.py',
                           'pins/mesa.lock.toml', 'drivers/common/include/SurfacePixels.h'):
                with self.subTest(source=source):
                    checker['findings'].clear()
                    select([('rev', 'rev', '')], {'rev': [checker['File'](source, source)]})
                    selected = {where for _, _, _, gate, where, _ in checker['findings'] if gate == 'tests'}
                    self.assertIn('metal-backend', selected)
                    if not source.endswith('SurfacePixels.h'):
                        self.assertIn('metal-compiler', selected)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.out = self.root / 'out'
        self.out.mkdir()
        self.inputs = self.root / 'inputs'
        self.build = runpy.run_path(str(REPO / 'tools/build'))
        self.driver = runpy.run_path(str(SUPPORT / 'metal_driver.py'))
        self.bundle = self.out / 'graphics/TurnipMetal.bundle'
        self.contents = self.bundle / 'Contents'
        self.plugin = self.contents / 'Resources/libAdrenoCompiler.dylib'
        self.identity = self.plugin.with_name('compiler.identity')
        self.executable = self.contents / 'MacOS/TurnipMetal'
        self.stamp = self.out / 'graphics.inputs.sha256'

    def assemble(self, image):
        self.assertEqual(image, IMAGE)
        self.plugin.parent.mkdir(parents=True, exist_ok=True)
        self.executable.parent.mkdir(parents=True, exist_ok=True)
        self.plugin.write_bytes(b'compiler')
        self.executable.write_bytes(b'driver')
        self.executable.chmod(0o755)
        self.plugin.chmod(0o755)
        self.identity.write_bytes(self.driver['compiler_identity'](self.plugin))
        signature = self.contents / '_CodeSignature/CodeResources'
        signature.parent.mkdir(exist_ok=True)
        signature.write_bytes(b'signed')
        shutil.copyfile(METAL / 'driver/Info.plist', self.contents / 'Info.plist')

    def product(self, build, image=IMAGE):
        self.build['graphics_product'](self.out, self.inputs, 'graphics', [(self.bundle.name, self.bundle)], image, build)

    def test_pins_and_mesa_series(self):
        source = tomllib.loads((REPO / 'pins/mesa.lock.toml').read_text())['source']
        self.assertRegex(source['commit'], '^[0-9a-f]{40}$')
        self.assertTrue(source['url'].startswith('https://'))
        self.assertEqual(source, runpy.run_path(str(SUPPORT / 'metal_backend.py'))['PIN'])
        pin = tomllib.loads((REPO / 'pins/metal-compiler.lock.toml').read_text())['llvm']
        self.assertRegex(pin['version'], r'^21\.\d+\.\d+$')
        self.assertIn(pin['version'], pin['url'])
        self.assertEqual(set(pin['sha256']), {'llvm', 'cmake', 'third-party'})
        for name, sha256 in pin['sha256'].items():
            self.assertRegex(sha256, '^[0-9a-f]{64}$')
            self.assertIn(name + '-', pin['url'].format(name=name))
        series = METAL / 'mesa/series'
        patches = [line for line in series.read_text().splitlines() if line and not line.startswith('#')]
        self.assertEqual(patches, sorted(p.name for p in series.parent.glob('*.patch')))
        self.assertTrue(any('-ir3-' in p for p in patches))
        self.assertTrue(any('-tu-' in p for p in patches))
        self.assertEqual([int(name[:4]) for name in patches], [*range(1, 49), 50, *range(54, 58), *range(60, 68)])
        for name in patches:
            self.assertRegex(name, r"^[0-9]{4}-")
            self.assertIn('diff --git ', (series.parent / name).read_text())

    def test_metal_programs_share_the_device_and_link_their_own_sources(self):
        script = SUPPORT / 'metal_programs.py'
        module = runpy.run_path(str(script))
        programs = module['PROGRAMS']
        self.assertEqual(set(programs), {'metal-bench', 'metal-rays', 'metal-conformance'})
        self.assertEqual(programs['metal-rays'], [module['BENCH'] / 'Rays.mm'])
        self.assertEqual(programs['metal-bench'], [module['BENCH'] / 'Benchmark.mm'])
        self.assertIn(module['CONFORMANCE'] / 'main.mm', programs['metal-conformance'])
        sources = [module['BENCH'] / 'MetalDevice.mm', *(f for units in programs.values() for f in units)]
        self.assertTrue(all(f.is_file() for f in sources))
        self.assertEqual(len({f.stem for f in sources}), len(sources))
        with patch.object(sys, 'argv', [str(script), str(self.out)]), patch.object(subprocess, 'run') as run:
            module['main']()
        calls = [call.args[0] for call in run.call_args_list]
        self.assertEqual(sum(str(sources[0]) in args for args in calls), 1)
        for name, units in programs.items():
            output = str(self.out / name)
            link, = [args for args in calls if args[0] == module['LD'] and output in args]
            self.assertEqual([f for f in link if f.endswith('.o')],
                             [str(self.out / (f.stem + '.o')) for f in [sources[0], *units]])
            self.assertTrue(any(args[:2] == ['rcodesign', 'sign'] and output in args for args in calls))

    def test_accelerator_and_bundle_have_the_same_discovery_contract(self):
        descriptor = json.loads((REPO / 'drivers/soc/gpu/Sm8750Gpu.json').read_text())
        info = plistlib.loads((METAL / 'driver/Info.plist').read_bytes())
        accel = descriptor['personalities']['AGXAccelerator']
        self.assertEqual(descriptor['bundle'], 'org.piano.driver.Sm8750Gpu')
        self.assertIn('com.apple.iokit.IOSurface', descriptor['libraries'])
        self.assertEqual(accel['CFBundleIdentifier'], descriptor['bundle'])
        self.assertIn('org.piano.driver.ARMPlatformStandIn', descriptor['libraries'])
        self.assertEqual(accel['gpu-core-count'], 6)
        self.assertEqual(accel['IOGLBundleName'], 'AppleMetalOpenGLRenderer')
        self.assertEqual(accel['IOMatchCategory'], 'IOAccelerator')
        self.assertEqual(accel['MetalPluginName'], info['CFBundleExecutable'])
        self.assertEqual(accel['MetalPluginClassName'], info['NSPrincipalClass'])
        self.assertEqual(self.driver['PRINCIPAL'], '_OBJC_CLASS_$_' + info['NSPrincipalClass'])
        self.assertEqual(info['CFBundleIdentifier'], 'org.piano.TurnipMetal')
        self.assertEqual(info['LSMinimumSystemVersion'], self.driver['DEPLOYMENT'])
        self.assertEqual(info['CFBundleExecutable'] + '.bundle', self.bundle.name)
        self.assertEqual(info['CFBundleSupportedPlatforms'], ['MacOSX'])

    def test_compiler_identity_binds_the_plugin_to_the_shader_abi(self):
        self.assemble(IMAGE)
        compute = self.driver['compiler_identity']
        before = self.identity.read_bytes()
        self.assertEqual(len(before), 32)
        self.assertEqual(before, hashlib.sha256(b'compiler' + (METAL / 'shader_abi.h').read_bytes()).digest())
        self.plugin.write_bytes(b'another compiler')
        self.assertNotEqual(before, compute(self.plugin))
        self.plugin.write_bytes(b'compiler')
        (self.root / 'shader_abi.h').write_bytes(b'another layout')
        with patch.dict(compute.__globals__, METAL=self.root):
            self.assertNotEqual(before, compute(self.plugin))
        self.assertEqual(before, compute(self.plugin))

    def test_incomplete_bundle_never_keeps_or_publishes_a_stamp(self):
        self.assemble(IMAGE)
        self.assertTrue(self.driver['bundle_complete'](self.bundle))
        for raw in (b'<?xml version="1.0"?><plist><dict>', b'bad', plistlib.dumps([]),
                    plistlib.dumps({'NSPrincipalClass': 'TurnipMetalDevice', 'CFBundleExecutable': 'TurnipMetal'})):
            with self.subTest(raw=raw):
                (self.contents / 'Info.plist').write_bytes(raw)
                self.assertFalse(self.driver['bundle_complete'](self.bundle))
        self.assemble(IMAGE)
        for target in (self.identity, self.plugin, self.executable, self.contents / 'Info.plist',
                       self.contents / '_CodeSignature/CodeResources'):
            with self.subTest(target.name):
                target.unlink()
                self.assertFalse(self.driver['bundle_complete'](self.bundle))
                self.assemble(IMAGE)
        key = self.build['graphics_versions'](image=IMAGE)['graphics']
        self.stamp.write_text(f'{key}\n{IMAGE}')
        self.identity.write_bytes(b'short')
        with self.assertRaisesRegex(ValueError, 'Incomplete graphics product'):
            self.product(lambda _: None)
        self.assertFalse(self.stamp.exists())
        self.assertFalse(list(self.inputs.rglob('.complete')))
        self.plugin.unlink()
        with self.assertRaisesRegex(RuntimeError, 'compile failed'):
            self.product(lambda _: self.fail_build())
        self.assertFalse(self.stamp.exists())
        self.assertFalse(list(self.inputs.rglob('.complete')))

    @staticmethod
    def fail_build():
        raise RuntimeError('compile failed')

    def test_product_restores_the_whole_signed_bundle_with_docker_offline(self):
        self.product(self.assemble)
        key = self.build['graphics_versions'](image=IMAGE)['graphics']
        self.assertEqual(self.stamp.read_text(), f'{key}\n{IMAGE}')
        self.assertEqual(len(list(self.inputs.rglob('.complete'))), 1)
        self.plugin.unlink()
        self.executable.write_bytes(b'partial')
        scope = self.build['graphics_product'].__globals__
        with patch.dict(scope, graphics_image=lambda *_, **kw: None):
            self.product(lambda _: self.fail('cache hit should not compile'), image=None)
            self.assertEqual(self.plugin.read_bytes(), b'compiler')
            self.assertEqual(self.executable.read_bytes(), b'driver')
            self.assertTrue(self.executable.stat().st_mode & 0o111)
            self.assertEqual(self.identity.read_bytes(), self.driver['compiler_identity'](self.plugin))
            self.stamp.unlink()
            shutil.rmtree(self.bundle)
            self.product(lambda _: self.fail('restore from image metadata should not compile'), image=None)
        self.assertTrue(self.driver['bundle_complete'](self.bundle))
        self.assertEqual(self.stamp.read_text(), f'{key}\n{IMAGE}')

    def test_missing_backend_outputs_invalidate_the_local_build(self):
        backend = self.build['metal_backend']
        root = self.out / 'metal-backend'
        root.mkdir()
        stamp = root / 'inputs.sha256'
        key = self.build['graphics_versions'](image=IMAGE)['metal-backend']
        stamp.write_text(key)
        with patch.dict(backend.__globals__, checkout=lambda *a, **kw: self.fail_build()):
            with self.assertRaisesRegex(RuntimeError, 'compile failed'):
                backend(self.out, self.inputs, IMAGE)
        self.assertFalse(stamp.exists())

    def test_empty_backend_files_retry_and_never_receive_a_stamp(self):
        backend = self.build['metal_backend']
        root = self.out / 'metal-backend'
        stamp = root / 'inputs.sha256'
        products = ('driver/libadreno.a', 'compiler/libturnip.a', 'driver/flags', 'compiler/flags',
                    'mesa/include/vulkan/vulkan.h', 'mesa/src/freedreno/vulkan/tu_compiler.h')
        for name in products:
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'complete')
        key = self.build['graphics_versions'](image=IMAGE)['metal-backend']
        stamp.write_text(key)
        with patch.dict(backend.__globals__, checkout=lambda *a, **kw: self.fail_build()):
            backend(self.out, self.inputs, IMAGE)
            for name in products:
                with self.subTest(name=name):
                    (root / name).write_bytes(b'')
                    stamp.write_text(key)
                    with self.assertRaisesRegex(RuntimeError, 'compile failed'):
                        backend(self.out, self.inputs, IMAGE)
                    self.assertFalse(stamp.exists())
                    (root / name).write_bytes(b'complete')
        # A successful compiler exit with a partial output must not make that output reusable.
        (root / 'compiler/flags').unlink()
        module = runpy.run_path(str(SUPPORT / 'metal_backend.py'))
        module['prepare'] = lambda *_: None
        with patch.dict(backend.__globals__, checkout=lambda *a, **kw: None, graphics_compile=lambda *_: None,
                        graphics_versions=lambda **kw: {'metal-backend': key}), patch.object(runpy, 'run_path', return_value=module):
            with self.assertRaisesRegex(ValueError, 'Incomplete Mesa backend'):
                backend(self.out, self.inputs, IMAGE)
        self.assertFalse(stamp.exists())

    def test_desktop_stages_only_the_selected_driver_and_its_compiler(self):
        self.assemble(IMAGE)
        graphics = self.bundle.parent
        (graphics / 'unrelated.bundle').mkdir()
        (graphics / 'unrelated.bundle/unwanted').write_bytes(b'stale')
        for helper in ('adreno-firmware', 'piano-metal-probe'):
            (graphics / helper).write_bytes(b'helper')
        desktop = runpy.run_path(str(SUPPORT / 'desktop.py'))
        render = desktop['desktop_recipe']
        work = self.root / 'work'
        work.mkdir()
        override = work / 'override.plist'
        override.write_bytes(b'override')
        original = runpy.run_path

        def module(path, *args, **kwargs):
            if Path(path).name == 'project_identity.py':
                return {'stage': lambda target: target}
            if Path(path).name in ('wifi.py', 'rotate.py', 'utilities.py'):
                return {'install_entries': lambda *_a, **_kw: [], 'firmware_entries': lambda *_: []}
            return original(path, *args, **kwargs)

        with patch.dict(render.__globals__, firmware_entries=lambda *_: [], video_firmware=lambda *_: None,
                        display_override=lambda _: (override, 'Library/Displays/override.plist')), \
                patch.object(runpy, 'run_path', side_effect=module):
            profile = tomllib.loads(render(self.out, None, work).read_text())
            self.plugin.unlink()
            with self.assertRaisesRegex(ValueError, 'Incomplete TurnipMetal'):
                render(self.out, None, work)
        self.assertIn('System/Library/Extensions', profile['project_mounts'])
        files = {f['path']: f for f in profile['file']}
        base = 'System/Library/Extensions/TurnipMetal.bundle/Contents/'
        self.assertEqual({p.split('/')[3] for p in files if p.startswith('System/Library/Extensions/')}, {self.bundle.name})
        for rel in ('Info.plist', 'MacOS/TurnipMetal', 'Resources/compiler.identity', 'Resources/libAdrenoCompiler.dylib',
                    '_CodeSignature/CodeResources'):
            self.assertEqual(files[base + rel]['volume'], 'Project')
            self.assertEqual(files[base + rel]['source'], str(self.contents / rel))
        self.assertEqual(files[base + 'MacOS/TurnipMetal']['mode'], 0o755)
        self.assertEqual(files[base + 'Resources/libAdrenoCompiler.dylib']['mode'], 0o755)
        for helper in ('adreno-firmware', 'piano-metal-probe'):
            self.assertEqual(files['opt/piano/libexec/' + helper]['mode'], 0o755)

    def test_piano_touch_reaches_the_prewake_before_the_hid_report(self):
        touch = REPO / 'drivers/board/piano/touch'
        source = (touch / 'PianoTouch.cpp').read_text()
        report = source.index('fScreen->handleReport(report)')
        self.assertIn('gGpuBoost.note();', source[source.rindex('\n}', 0, report):report])
        sender = (touch / 'PianoGpuBoost.h').read_text()
        self.assertIn('withCStringNoCopy("sm8750-gpu-boost")', sender)
        self.assertIn('callPlatformFunction(function, false, nullptr, nullptr, nullptr, nullptr)', sender)
        board = (REPO / 'drivers/soc/gpu/Sm8750Gpu/board/Sm8750Gpu.cpp').read_text()
        self.assertIn('bootArg("sm8750-gpu-boost", 1)', board)
        self.assertIn('return gpuBoost(uintptr_t(param1), uintptr_t(param2), uintptr_t(param4))', board)
        self.assertRegex(board, r'if \(!mhzOrLevel && !holdMs && !capMhz\) \{\s*if \(!sm8750_gpu_input_boost\(\)\)')
        self.assertIn('kIOReturnOffline', board)
        for path in ('menubar/SystemMetrics.m', 'diag/DiagCore.m'):
            self.assertIn('MetalPluginName', (REPO / 'userland' / path).read_text())

    def test_graphics_is_the_public_entry_point(self):
        proc = subprocess.run([sys.executable, str(REPO / 'tools/build'), '--help'], check=True, capture_output=True, text=True)
        choices = next(line.strip() for line in proc.stdout.splitlines() if line.lstrip().startswith('{'))
        targets = choices.strip('{}').split(',')
        for target in ('graphics', 'desktop', 'boot', 'collection', 'kernel', 'torch', 'dp', 'camera'):
            self.assertIn(target, targets)
        self.assertEqual(set(self.build['graphics_versions']()), {'metal-backend', 'metal-compiler', 'graphics'})
        self.assertEqual(self.build['load_board']()['gpu'], {'mapped_cap_mib': 0, 'render_reserve_mib': 1536})


if __name__ == '__main__':
    unittest.main()
