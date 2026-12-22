# SPDX-License-Identifier: BSD-2-Clause-Patent
import ast
from pathlib import Path
import re
import runpy
import sys
import tomllib
import unittest

REPO = Path(__file__).resolve().parents[2]


class MetalV2WiringTests(unittest.TestCase):
    def test_pin_lock_valid(self):
        pin = tomllib.loads((REPO / 'pins/metal-v2.lock.toml').read_text(encoding='utf-8'))
        self.assertIn('mesa', pin)
        self.assertIn('rust', pin)
        self.assertTrue(re.fullmatch(r'[0-9a-f]{40}', pin['mesa']['commit']))
        self.assertTrue(pin['mesa']['url'].startswith('https://'))
        self.assertTrue(pin['rust']['toolchain'].startswith('nightly-'))
        self.assertIn('rust-src', pin['rust']['components'])

    def test_origin_and_required_sources_present(self):
        v2 = REPO / 'userland/metal-v2'
        origin = tomllib.loads((v2 / 'ORIGIN.toml').read_text(encoding='utf-8'))
        self.assertTrue(re.fullmatch(r'[0-9a-f]{40}', origin['commit']))
        self.assertGreater(len(origin['paths']), 50)
        for rel in (
            'patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch',
            'f1-tools/check_bundle_macho.py',
            'f1-tools/f1_pac_rewrite.py',
            'stage4-tools/prepare-air-sources.py',
            'stage4-tools/rust-pac-rewrite.py',
            'stage4-tools/X1EAirDigest.hpp',
            'unixnu-nativemetal/Cargo.toml',
            'unixnu-nativemetal/Cargo.lock',
            'unixnu-nativemetal/objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm',
        ):
            self.assertTrue((v2 / rel).is_file(), f'missing {rel}')

    def test_metal_v2_builder_structure(self):
        src = (REPO / 'tools/build-support/metal_v2.py').read_text(encoding='utf-8')
        tree = ast.parse(src)
        funcs = {node.name for node in ast.walk(tree) if isinstance(node, ast.FunctionDef)}
        self.assertTrue({'_build_mesa', '_build_rust', '_compile_objects', 'main'} <= funcs)
        self.assertIn('aarch64-apple-darwin-ld', src)
        self.assertIn('f1_pac_rewrite.py', src)
        self.assertIn('check_bundle_macho.py', src)
        self.assertIn('rcodesign', src)
        self.assertIn('NativeAdrenoMetalV2Device', src)

    def test_build_and_desktop_wiring(self):
        build_src = (REPO / 'tools/build').read_text(encoding='utf-8')
        self.assertIn("'metal-v2'", build_src)
        self.assertIn('def metal_v2(', build_src)
        self.assertIn('metal_v2(output, inputs)', build_src)
        self.assertIn('sm8750-metal-v2=1 piano-metal-v2-ws=1', build_src)
        desktop_src = (REPO / 'tools/build-support/desktop.py').read_text(encoding='utf-8')
        self.assertIn("BUNDLE_V2 = 'NativeAdrenoMetalV2.bundle'", desktop_src)
        self.assertIn("output / 'metal-v2' / BUNDLE_V2", desktop_src)
        self.assertIn("Path('System/Library/Extensions') / BUNDLE_V2", desktop_src)

    def test_pac_rewrite_default_script_shallow_safe(self):
        mod = runpy.run_path(str(REPO / 'userland/metal-v2/f1-tools/f1_pac_rewrite.py'))
        script = mod['default_rewrite_script']()
        self.assertTrue(Path(script).is_file())


if __name__ == '__main__':
    unittest.main()
