#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Link and sign the Metal driver without editing a Mach-O bind stream after the link."""
import contextlib
import importlib.util
import io
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('metal_driver', REPO / 'tools/build-support/metal_driver.py')
driver = importlib.util.module_from_spec(spec)
spec.loader.exec_module(driver)


class MetalLinkageTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.output = Path(folder.name)
        self.executable = self.output / 'TurnipMetal'
        self.plugin = self.output / 'compiler.dylib'

    def test_link_exports_the_registered_device_class_and_resolves_the_backend(self):
        objects = ['Device.o', 'Queue.o']
        archives = ['libfreedreno.a', 'libvulkan.a']
        frameworks = self.output / 'frameworks'
        with patch.object(driver, 'run') as run:
            driver.link(objects, archives, frameworks, self.executable, '-S')
        run.assert_called_once()
        args = run.call_args.args
        self.assertEqual(args[0], driver.LD)
        self.assertEqual(args[args.index('-arch') + 1], 'arm64e')
        self.assertIn('-bundle', args)
        self.assertNotIn('-undefined', args)
        self.assertNotIn('dynamic_lookup', args)
        self.assertEqual(args.count('-exported_symbol'), 1)
        self.assertEqual(args[args.index('-exported_symbol') + 1], '_OBJC_CLASS_$_TurnipMetalDevice')
        self.assertEqual(args[args.index('-o') + 1], self.executable)
        self.assertEqual(args[args.index(objects[0]):args.index(archives[-1]) + 1], tuple(objects + archives))
        linked = [args[i + 1] for i, arg in enumerate(args) if arg == '-framework']
        for name in ('Metal', 'IOGPU', 'IOSurface', 'IOKit'):
            self.assertIn(name, linked)
        self.assertNotIn('Vulkan', linked)
        stub = (frameworks / 'IOGPU.framework/IOGPU.tbd').read_text()
        self.assertIn('arm64e-macos', stub)
        self.assertIn('IOGPUMetalDevice', stub)
        self.assertIn('IOGPU.framework/Versions/A/IOGPU', stub)

    def test_object_check_accepts_only_backend_lookups(self):
        # llvm-nm -m distinguishes a symbol bound to a framework from dynamic lookup.
        listing = '''                 (undefined) external _objc_retain (from libobjc)
                 (undefined) external __ZN6adreno6Device4openEv (dynamically looked up)
                 (undefined) external __ZNK6adreno5Queue4idleEv (dynamically looked up)
                 (undefined) external _vkCreateInstance (dynamically looked up)
                 (undefined) external _vkbad (dynamically looked up)
                 (undefined) weak external _shaderCacheLookup (dynamically looked up)
                 (undefined) external _OBJC_CLASS_$_MissingDevice (dynamically looked up)
'''
        with patch.object(driver, 'run', return_value=subprocess.CompletedProcess([], 0, listing)) as run:
            missing = driver.missing_symbols(self.executable)
        run.assert_called_once_with(driver.LLVM / 'llvm-nm', '-m', '--undefined-only', self.executable,
                                    capture_output=True, text=True)
        self.assertEqual(missing, ['_vkbad', '_shaderCacheLookup', '_OBJC_CLASS_$_MissingDevice'])

    def test_backend_and_plugin_are_an_indivisible_pair(self):
        for incomplete in (['--backend', 'turnip.a'], ['--compiler', 'compiler.dylib']):
            with self.subTest(incomplete=incomplete):
                args = ['driver', '--vulkan', 'include', '--output', str(self.output), *incomplete]
                with patch.object(sys, 'argv', args), contextlib.redirect_stderr(io.StringIO()) as errors, \
                        patch.object(driver, 'compile_units') as compile_units, self.assertRaises(SystemExit) as error:
                    driver.main()
                self.assertEqual(error.exception.code, 2)
                self.assertIn('--backend and --compiler go together', errors.getvalue())
                compile_units.assert_not_called()

    def test_sign_nested_plugin_first_and_do_not_rewrite_the_linked_bytes(self):
        self.executable.write_bytes(b'linked driver')
        self.plugin.write_bytes(b'unsigned compiler')
        calls = []

        def sign(*args):
            self.assertEqual(args[:4], ('rcodesign', 'sign', '--config-file', '/dev/null'))
            calls.append(args[4:])
            if len(args) == 5:
                plugin = args[4]
                self.assertEqual(plugin.name, 'libAdrenoCompiler.dylib')
                self.assertEqual(plugin.read_bytes(), self.plugin.read_bytes())
                plugin.write_bytes(b'signed compiler')
            else:
                src, dst = args[4:]
                contents = src / 'Contents'
                self.assertEqual((contents / 'Resources/libAdrenoCompiler.dylib').read_bytes(), b'signed compiler')
                self.assertEqual((contents / 'Resources/compiler.identity').read_bytes(), driver.compiler_identity(self.plugin))
                self.assertEqual((contents / 'MacOS/TurnipMetal').read_bytes(), self.executable.read_bytes())
                shutil.copytree(src, dst)
                signature = dst / 'Contents/_CodeSignature'
                signature.mkdir()
                (signature / 'CodeResources').write_bytes(b'signed bundle')

        with patch.object(driver, 'run', side_effect=sign):
            bundle = driver.assemble(self.executable, self.plugin, self.output)
        self.assertEqual(list(map(len, calls)), [1, 2])
        self.assertTrue(driver.bundle_complete(bundle))
        self.assertEqual(self.plugin.read_bytes(), b'unsigned compiler')
        self.assertEqual(self.executable.read_bytes(), b'linked driver')


if __name__ == '__main__':
    unittest.main()
