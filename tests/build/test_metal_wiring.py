# SPDX-License-Identifier: LicenseRef-MITNC-1.1
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]


def _clone_for_metal_v2(base):
    """Lightweight repo copy with userland/metal-v2 and drivers/soc/usb copied for key mutation checks."""
    dest = base / 'repo'
    dest.mkdir()
    for entry in REPO.iterdir():
        if entry.name in ('pins', 'boards', 'tools'):
            shutil.copytree(entry, dest / entry.name)
        elif entry.name == 'userland':
            (dest / 'userland').mkdir()
            for sub in entry.iterdir():
                if sub.name == 'metal-v2':
                    shutil.copytree(sub, dest / 'userland/metal-v2')
                else:
                    (dest / 'userland' / sub.name).symlink_to(sub)
        elif entry.name == 'drivers':
            (dest / 'drivers').mkdir()
            for sub in entry.iterdir():
                if sub.name == 'soc':
                    (dest / 'drivers/soc').mkdir()
                    for soc in sub.iterdir():
                        if soc.name == 'usb':
                            shutil.copytree(soc, dest / 'drivers/soc/usb')
                        else:
                            (dest / 'drivers/soc' / soc.name).symlink_to(soc)
                else:
                    (dest / 'drivers' / sub.name).symlink_to(sub)
        elif entry.is_file():
            shutil.copyfile(entry, dest / entry.name)
        else:
            (dest / entry.name).symlink_to(entry)
    return dest


class MetalV2WiringTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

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

    def test_pac_rewrite_default_script_shallow_safe(self):
        mod = runpy.run_path(str(REPO / 'userland/metal-v2/f1-tools/f1_pac_rewrite.py'))
        script = mod['default_rewrite_script']()
        self.assertTrue(Path(script).is_file())

    def test_input_change_invalidates_metal_v2_and_driver_fingerprints_and_rebuilds(self):
        cloned = _clone_for_metal_v2(self.root)
        build = runpy.run_path(str(cloned / 'tools/build'))
        g = build['graphics_product'].__globals__
        base_gfx = build['graphics_versions'](image='img-1')
        base_usb = build['driver_versions']()['usb']

        # Mutate a Metal V2 input file: metal-v2 key changes, unrelated keys stay stable.
        cargo = cloned / 'userland/metal-v2/unixnu-nativemetal/Cargo.toml'
        cargo.write_text(cargo.read_text(encoding='utf-8') + '\n# mutation\n', encoding='utf-8')
        after_v2 = build['graphics_versions'](image='img-1')
        self.assertNotEqual(after_v2['metal-v2'], base_gfx['metal-v2'])
        self.assertEqual(after_v2['metal'], base_gfx['metal'])
        self.assertEqual(after_v2['turnip'], base_gfx['turnip'])

        # Mutate a driver input file: corresponding driver key changes.
        usb_header = cloned / 'drivers/soc/usb/Sm8750Dwc3/Dwc3Wake.h'
        if not usb_header.is_file():
            usb_header = next(p for p in (cloned / 'drivers/soc/usb').rglob('*.h') if 'tests' not in p.parts)
        usb_header.write_text(usb_header.read_text(encoding='utf-8') + '\n// mutation\n', encoding='utf-8')
        self.assertNotEqual(build['driver_versions']()['usb'], base_usb)

        # Exercise graphics_product(): stale stamp triggers rebuild and updates stamp.
        out = self.root / 'out'
        inputs = self.root / 'inputs'
        out.mkdir()
        inputs.mkdir()
        bundle = out / 'metal-v2/NativeAdrenoMetalV2.bundle'
        bundle.mkdir(parents=True)
        (bundle / 'marker').write_text('old', encoding='utf-8')
        stamp = out / 'metal-v2.inputs.sha256'
        stamp.write_text(f"{base_gfx['metal-v2']}\nimg-1", encoding='utf-8')
        rebuilds = []
        stored = []
        orig_pc = g['product_cache_tools']
        fake_pc = {
            'resolve': lambda _inp: self.root / 'cache',
            'restore_tree': lambda *a, **kw: None,
            'store_tree': lambda _r, name, key, items, **kw: stored.append((name, key)),
        }
        try:
            g['product_cache_tools'] = lambda: fake_pc
            build['graphics_product'](
                out, inputs, 'metal-v2', [('NativeAdrenoMetalV2.bundle', bundle)], None, 'img-1',
                lambda img: (rebuilds.append(img), (bundle / 'marker').write_text('new', encoding='utf-8')),
            )
        finally:
            g['product_cache_tools'] = orig_pc
        self.assertEqual(rebuilds, ['img-1'])
        self.assertEqual((bundle / 'marker').read_text(encoding='utf-8'), 'new')
        self.assertEqual(stamp.read_text(encoding='utf-8'), f"{after_v2['metal-v2']}\nimg-1")
        self.assertEqual(stored, [('metal-v2', after_v2['metal-v2'])])

    def test_missing_bundle_and_failed_build_never_publish_stale_stamp(self):
        build = runpy.run_path(str(REPO / 'tools/build'))
        g = build['graphics_product'].__globals__
        out = self.root / 'out'
        inputs = self.root / 'inputs'
        out.mkdir()
        inputs.mkdir()
        bundle = out / 'metal-v2/NativeAdrenoMetalV2.bundle'
        expected_key = build['graphics_versions'](image='img-1')['metal-v2']
        stamp = out / 'metal-v2.inputs.sha256'
        # Matching stamp, missing bundle directory -> must rebuild.
        stamp.write_text(f'{expected_key}\nimg-1', encoding='utf-8')
        calls = []
        stored = []
        orig_pc = g['product_cache_tools']
        fake_pc = {
            'resolve': lambda _inp: self.root / 'cache',
            'restore_tree': lambda *a, **kw: None,
            'store_tree': lambda _r, name, key, items, **kw: stored.append((name, key)),
        }
        try:
            g['product_cache_tools'] = lambda: fake_pc
            build['graphics_product'](
                out, inputs, 'metal-v2', [('NativeAdrenoMetalV2.bundle', bundle)], None, 'img-1',
                lambda img: (calls.append('ok'), bundle.mkdir(parents=True)),
            )
            self.assertEqual(calls, ['ok'])
            self.assertTrue(stamp.is_file())
            self.assertEqual(len(stored), 1)

            # Build failure after stamp invalidation -> removes stale stamp and never stores cache.
            bundle.rmdir()
            def fail(_img):
                calls.append('fail')
                raise RuntimeError('metal-v2 build failed')
            with self.assertRaisesRegex(RuntimeError, 'metal-v2 build failed'):
                build['graphics_product'](
                    out, inputs, 'metal-v2', [('NativeAdrenoMetalV2.bundle', bundle)], None, 'img-1', fail,
                )
            self.assertEqual(calls, ['ok', 'fail'])
            self.assertFalse(stamp.exists())
            self.assertEqual(len(stored), 1)
        finally:
            g['product_cache_tools'] = orig_pc

    def test_desktop_recipe_stages_v2_or_falls_back_to_v1(self):
        desktop = runpy.run_path(str(REPO / 'tools/build-support/desktop.py'))
        out = self.root / 'out'
        v1_exec = out / 'graphics/NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal'
        v1_exec.parent.mkdir(parents=True)
        v1_exec.write_bytes(b'v1')
        (out / 'graphics/adreno-firmware').write_bytes(b'fw')
        (out / 'graphics/piano-metal-probe').write_bytes(b'probe')

        def render(tag):
            work = self.root / f'work-{tag}'
            work.mkdir()
            g = desktop['desktop_recipe'].__globals__
            orig_run_path = runpy.run_path
            orig_fw = g['firmware_entries']
            orig_vfw = g['video_firmware']
            orig_ov = g['display_override']

            def fake_run_path(path, *a, **kw):
                p = Path(path)
                if p.name == 'project_identity.py':
                    return {'stage': lambda root: (root.mkdir(parents=True, exist_ok=True), root)[1]}
                if p.name in ('wifi.py', 'rotate.py', 'utilities.py'):
                    return {'install_entries': lambda *_a, **_kw: []}
                return orig_run_path(path, *a, **kw)

            override = work / 'override.plist'
            override.write_bytes(b'ov')
            try:
                g['firmware_entries'] = lambda *_a, **_kw: []
                g['video_firmware'] = lambda *_a, **_kw: None
                g['display_override'] = lambda *_a, **_kw: (override, 'Library/Displays/override.plist')
                with patch.object(runpy, 'run_path', side_effect=fake_run_path):
                    cfg_path = desktop['desktop_recipe'](out, None, work)
            finally:
                g['firmware_entries'] = orig_fw
                g['video_firmware'] = orig_vfw
                g['display_override'] = orig_ov
            return tomllib.loads(cfg_path.read_text(encoding='utf-8'))['file']

        # Case 1: no V2 bundle -> V1 only.
        files_v1 = render('v1')
        paths_v1 = {f['path'] for f in files_v1}
        self.assertIn('System/Library/Extensions/NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal', paths_v1)
        self.assertFalse(any('NativeAdrenoMetalV2.bundle' in p for p in paths_v1))

        # Case 2: V2 fallback under graphics/.
        v2_gfx = out / 'graphics/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2'
        v2_gfx.parent.mkdir(parents=True)
        v2_gfx.write_bytes(b'v2-gfx')
        files_gfx = {f['path']: f['source'] for f in render('v2-gfx') if 'source' in f}
        v2_target = 'System/Library/Extensions/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2'
        self.assertEqual(files_gfx[v2_target], str(v2_gfx))

        # Case 3: dedicated metal-v2/ bundle takes precedence over graphics/.
        v2_dedicated = out / 'metal-v2/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2'
        v2_dedicated.parent.mkdir(parents=True)
        v2_dedicated.write_bytes(b'v2-dedicated')
        files_ded = {f['path']: f['source'] for f in render('v2-ded') if 'source' in f}
        self.assertEqual(files_ded[v2_target], str(v2_dedicated))

    def test_build_cli_exposes_metal_v2_and_desktop_targets(self):
        proc = subprocess.run([sys.executable, str(REPO / 'tools/build'), '--help'],
                              check=True, capture_output=True, text=True)
        for target in ('metal-v2', 'graphics', 'desktop', 'boot', 'collection', 'kernel', 'torch', 'dp', 'camera'):
            self.assertIn(target, proc.stdout)


if __name__ == '__main__':
    unittest.main()