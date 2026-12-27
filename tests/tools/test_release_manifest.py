# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
"""Unit tests for tools/build-support/release_manifest.py and installer-pack metadata."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / 'tools/build-support/release_manifest.py'
RM = runpy.run_path(str(SCRIPT))


class ReleaseManifestTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _make_release_dir(self):
        rel = self.root / 'release'
        rel.mkdir()
        (rel / 'BOOT.BIN').write_bytes(b'boot-payload-data')
        (rel / 'ram-only-piano.img').write_bytes(b'ram-only-image')
        efi = rel / 'EFI/UniXNU'
        efi.mkdir(parents=True)
        (efi / 'UniXNU.efi').write_bytes(b'unixnu-efi')
        return rel

    def test_write_and_verify_standalone_release_and_cli(self):
        rel = self._make_release_dir()
        env = dict(os.environ, SOURCE_DATE_EPOCH='1700000000', BOARD='piano')
        res = subprocess.run([
            sys.executable, str(SCRIPT), 'write', str(rel),
            'BOOT.BIN', 'EFI/UniXNU/UniXNU.efi', 'ram-only-piano.img',
            '--version', '1.1.0-test', '--revision', 'deadbeefcafe',
            '--boot-batch-id', 'deadbeefcafe-0123456789abcdef',
            '--build-param', 'mode=ram-only',
            '--sha256sums',
        ], env=env, capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)

        self.assertEqual((rel / 'VERSION').read_text(encoding='utf-8'), '1.1.0-test\n')
        self.assertEqual((rel / 'REVISION').read_text(encoding='utf-8'), 'deadbeefcafe\n')
        manifest = json.loads((rel / 'BUILD-MANIFEST.json').read_text(encoding='utf-8'))
        self.assertEqual(manifest['format'], 1)
        self.assertEqual(manifest['project'], 'xiaomipad-8pro-macos-linux')
        self.assertEqual(manifest['version'], '1.1.0-test')
        self.assertEqual(manifest['revision'], 'deadbeefcafe')
        self.assertEqual(manifest['board'], 'piano')
        self.assertEqual(manifest['built_utc'], '2023-11-14T22:13:20Z')
        self.assertEqual(manifest['boot_batch_id'], 'deadbeefcafe-0123456789abcdef')
        self.assertEqual(manifest['build_params'], {'mode': 'ram-only'})
        self.assertEqual(list(manifest['files'].keys()),
                         ['BOOT.BIN', 'EFI/UniXNU/UniXNU.efi', 'ram-only-piano.img'])
        expected_sha = hashlib.sha256(b'boot-payload-data').hexdigest()
        self.assertEqual(manifest['files']['BOOT.BIN'],
                         {'sha256': expected_sha, 'size': len(b'boot-payload-data')})

        sums_lines = (rel / 'SHA256SUMS').read_text(encoding='utf-8').splitlines()
        self.assertEqual(len(sums_lines), 3)
        self.assertEqual(sums_lines[0], f'{expected_sha}  BOOT.BIN')

        verify = subprocess.run([sys.executable, str(SCRIPT), 'verify', str(rel)],
                                capture_output=True, text=True)
        self.assertEqual(verify.returncode, 0, verify.stderr)
        self.assertIn('Verified', verify.stdout)

    def test_verify_detects_tampering_and_missing_metadata(self):
        rel = self._make_release_dir()
        RM['write_release_manifest'](
            rel, ['BOOT.BIN', 'ram-only-piano.img'],
            version='1.1.0', revision='abc123def456', board='piano',
            built_utc='2026-01-01T00:00:00Z', write_sha256sums=True,
        )
        RM['verify_release_manifest'](rel)

        # Same-size byte flip in artifact.
        orig = (rel / 'BOOT.BIN').read_bytes()
        (rel / 'BOOT.BIN').write_bytes(b'X' + orig[1:])
        with self.assertRaisesRegex(ValueError, 'SHA-256 mismatch'):
            RM['verify_release_manifest'](rel)
        (rel / 'BOOT.BIN').write_bytes(orig)

        # Size mismatch in artifact.
        (rel / 'BOOT.BIN').write_bytes(orig + b'!')
        with self.assertRaisesRegex(ValueError, 'Size mismatch'):
            RM['verify_release_manifest'](rel)
        (rel / 'BOOT.BIN').write_bytes(orig)

        # Missing artifact.
        (rel / 'ram-only-piano.img').unlink()
        with self.assertRaisesRegex(ValueError, 'missing'):
            RM['verify_release_manifest'](rel)
        (rel / 'ram-only-piano.img').write_bytes(b'ram-only-image')

        # Tampered REVISION.
        (rel / 'REVISION').write_text('000000000000\n', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'REVISION mismatch'):
            RM['verify_release_manifest'](rel)
        (rel / 'REVISION').write_text('abc123def456\n', encoding='utf-8')

        # Tampered VERSION.
        (rel / 'VERSION').write_text('9.9.9\n', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'VERSION mismatch'):
            RM['verify_release_manifest'](rel)
        (rel / 'VERSION').write_text('1.1.0\n', encoding='utf-8')

        # Tampered SHA256SUMS (missing entry, extra entry, empty, duplicate).
        orig_sums = (rel / 'SHA256SUMS').read_text(encoding='utf-8')
        (rel / 'SHA256SUMS').write_text('', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'file set mismatch'):
            RM['verify_release_manifest'](rel)
        (rel / 'SHA256SUMS').write_text(orig_sums.splitlines()[0] + '\n', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'file set mismatch'):
            RM['verify_release_manifest'](rel)
        (rel / 'SHA256SUMS').write_text(orig_sums.replace('BOOT.BIN', 'MISSING.BIN'), encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'SHA256SUMS'):
            RM['verify_release_manifest'](rel)
        extra_sha = hashlib.sha256(b'unixnu-efi').hexdigest()
        (rel / 'SHA256SUMS').write_text(orig_sums + f'{extra_sha}  EFI/UniXNU/UniXNU.efi\n', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'file set mismatch'):
            RM['verify_release_manifest'](rel)
        (rel / 'SHA256SUMS').write_text(orig_sums + orig_sums.splitlines()[0] + '\n', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'Duplicate SHA256SUMS'):
            RM['verify_release_manifest'](rel)
        (rel / 'SHA256SUMS').write_text(orig_sums, encoding='utf-8')
        RM['verify_release_manifest'](rel)

    def test_verify_rejects_invalid_schema_traversal_bool_and_symlinks(self):
        rel = self._make_release_dir()
        base_manifest = RM['write_release_manifest'](
            rel, ['BOOT.BIN'],
            version='1.1.0', revision='abc123def456', board='piano',
            built_utc='2026-01-01T00:00:00Z',
        )
        boot_sha = base_manifest['files']['BOOT.BIN']['sha256']
        boot_size = base_manifest['files']['BOOT.BIN']['size']

        bad_cases = [
            {**base_manifest, 'format': True},
            {**base_manifest, 'format': 1.0},
            {**base_manifest, 'format': 2},
            {**base_manifest, 'format': '1'},
            {**base_manifest, 'version': ''},
            {**base_manifest, 'revision': 'abc\n123'},
            {**base_manifest, 'board': ' '},
            {**base_manifest, 'board': 'piano\x07'},
            {**base_manifest, 'boot_batch_id': True},
            {**base_manifest, 'boot_batch_id': ''},
            {**base_manifest, 'build_params': ['not', 'a', 'dict']},
            {**base_manifest, 'files': []},
            {**base_manifest, 'files': {'BOOT.BIN': {'size': True, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'BOOT.BIN': {'size': float(boot_size), 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'BOOT.BIN': {'size': -1, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'BOOT.BIN': {'size': str(boot_size), 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'BOOT.BIN': {'size': boot_size, 'sha256': boot_sha.upper()}}},
            {**base_manifest, 'files': {'BOOT.BIN': {'size': boot_size, 'sha256': boot_sha[:63]}}},
            {**base_manifest, 'files': {'BOOT\n.BIN': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'BOOT\r.BIN': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'BOOT\t.BIN': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'BOOT\x7f.BIN': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'../BOOT.BIN': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'/etc/passwd': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'EFI\\BOOT.BIN': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'EFI//BOOT.BIN': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'.': {'size': boot_size, 'sha256': boot_sha}}},
            {**base_manifest, 'files': {'..': {'size': boot_size, 'sha256': boot_sha}}},
        ]
        manifest_path = rel / 'BUILD-MANIFEST.json'
        for case in bad_cases:
            manifest_path.write_text(json.dumps(case), encoding='utf-8')
            with self.assertRaises(ValueError, msg=f'accepted invalid manifest: {case}'):
                RM['verify_release_manifest'](rel)

        # Reject symlink artifact on write and verify.
        outside = self.root / 'outside.bin'
        outside.write_bytes(b'secret')
        sym = rel / 'link.bin'
        sym.symlink_to(outside)
        with self.assertRaises(ValueError):
            RM['write_release_manifest'](rel, ['link.bin'], version='1.1.0', revision='abc123def456')
        with self.assertRaises(ValueError):
            RM['write_release_manifest'](rel, [str(outside)], version='1.1.0', revision='abc123def456')
        sym_sha = hashlib.sha256(b'secret').hexdigest()
        manifest_path.write_text(json.dumps({
            **base_manifest,
            'files': {'link.bin': {'size': len(b'secret'), 'sha256': sym_sha}},
        }), encoding='utf-8')
        with self.assertRaises(ValueError):
            RM['verify_release_manifest'](rel)

        # Reject parent-directory symlink traversal.
        # Reject parent-directory symlink traversal (including in-tree alias -> real).
        real_in_tree = rel / 'real-sub'
        real_in_tree.mkdir()
        (real_in_tree / 'a.bin').write_bytes(b'in-tree')
        (rel / 'alias').symlink_to(real_in_tree)
        with self.assertRaisesRegex(ValueError, 'symlink'):
            RM['write_release_manifest'](rel, ['alias/a.bin'], version='1.1.0', revision='abc123def456')
        with self.assertRaisesRegex(ValueError, 'symlink'):
            RM['write_release_manifest'](rel, [str(rel / 'alias/a.bin')], version='1.1.0', revision='abc123def456')

        # Reject control characters in artifact filenames on write.
        with self.assertRaisesRegex(ValueError, 'Invalid artifact path'):
            RM['write_release_manifest'](rel, ['BOOT\n.BIN'], version='1.1.0', revision='abc123def456')

        # Reject invalid precomputed entries (float size, bool size, uppercase/bad sha256) by recomputing.
        for bad_pre in (
            {'BOOT.BIN': {'size': float(boot_size), 'sha256': '0' * 64}},
            {'BOOT.BIN': {'size': True, 'sha256': '0' * 64}},
            {'BOOT.BIN': {'size': boot_size, 'sha256': boot_sha.upper()}},
            {'BOOT.BIN': {'size': boot_size, 'sha256': 'bad'}},
        ):
            rebuilt = RM['build_release_manifest'](
                rel, ['BOOT.BIN'],
                version='1.1.0', revision='abc123def456', board='piano',
                built_utc='2026-01-01T00:00:00Z', precomputed=bad_pre,
            )
            self.assertEqual(rebuilt['files']['BOOT.BIN'], {'size': boot_size, 'sha256': boot_sha})

        # Reject precomputed entries missing stat identity or invalidated by same-length mutation.
        boot_path = rel / 'BOOT.BIN'
        st = boot_path.stat()
        bogus = '0' * 64
        for stale_pre in (
            {'BOOT.BIN': {'size': boot_size, 'sha256': bogus}},
            {'BOOT.BIN': {'size': boot_size, 'mtime_ns': st.st_mtime_ns - 1, 'dev': st.st_dev, 'ino': st.st_ino, 'sha256': bogus}},
        ):
            rebuilt = RM['build_release_manifest'](
                rel, ['BOOT.BIN'],
                version='1.1.0', revision='abc123def456', board='piano',
                built_utc='2026-01-01T00:00:00Z', precomputed=stale_pre,
            )
            self.assertEqual(rebuilt['files']['BOOT.BIN'], {'size': boot_size, 'sha256': boot_sha})

        # Same-length in-place mutation invalidates precomputed digest.
        old_bytes = boot_path.read_bytes()
        mutated = bytes([old_bytes[0] ^ 0xFF]) + old_bytes[1:]
        assert len(mutated) == len(old_bytes)
        boot_path.write_bytes(mutated)
        os.utime(boot_path, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000))
        rebuilt = RM['build_release_manifest'](
            rel, ['BOOT.BIN'],
            version='1.1.0', revision='abc123def456', board='piano',
            built_utc='2026-01-01T00:00:00Z',
            precomputed={'BOOT.BIN': {'size': boot_size, 'mtime_ns': st.st_mtime_ns, 'dev': st.st_dev, 'ino': st.st_ino, 'sha256': boot_sha}},
        )
        self.assertEqual(rebuilt['files']['BOOT.BIN'], {'size': len(mutated), 'sha256': hashlib.sha256(mutated).hexdigest()})
        boot_path.write_bytes(old_bytes)
        os.utime(boot_path, ns=(st.st_atime_ns, st.st_mtime_ns))

        sub_real = self.root / 'real-sub'
        sub_real.mkdir()
        (sub_real / 'item.bin').write_bytes(b'x')
        (rel / 'sym-dir').symlink_to(sub_real)
        manifest_path.write_text(json.dumps({
            **base_manifest,
            'files': {'sym-dir/item.bin': {'size': 1, 'sha256': hashlib.sha256(b'x').hexdigest()}},
        }), encoding='utf-8')
        with self.assertRaises(ValueError):
            RM['verify_release_manifest'](rel)

    def test_installer_pack_writes_release_metadata_preserving_install_json_and_version(self):
        layout_mod = runpy.run_path(str(REPO / 'tools/installer/layout.py'))
        src = self.root / 'pack-src'
        esp_dir = src / 'esp-files'
        (esp_dir / 'EFI/UniXNU').mkdir(parents=True)
        (esp_dir / 'EFI/UniXNU/UniXNU.efi').write_bytes(b'unixnu-efi-binary')

        stage0 = src / 'stage0.bin'
        uefi_esp = src / 'uefi-esp.img'
        installer_img = src / 'installer.img'
        sys.path.insert(0, str(REPO))
        try:
            from tests.installer import test_install
            stage0_bytes = (
                b'\x1f\x20\x03\xd5' * 4 + test_install.HOOK['STAGE0_META_MAGIC']
                + bytes(test_install.HOOK['STAGE0_META_BYTES'] - 16 + test_install.HOOK['STAGE0_STACK_BYTES'])
            )
            splash_dtb = test_install.HOOK['ensure_splash_dtb'](test_install.FDT_12, 0xFC800000, 0x2B00000)
            shim = test_install.make_arm64_image(b'bootshim', size=4096, image_size=4096, efi_stub=False)
            uefi_esp_bytes = test_install.HOOK['write_v2_boot'](shim, b'', splash_dtb, b'', 0, (0xA8000000, 0, 0, 0))
            installer_bytes = test_install.sealed_boot(b'installer rdinit=/init piano.installer=1', test_install.BOOT_BYTES)
        finally:
            sys.path.pop(0)
        stage0.write_bytes(stage0_bytes)
        uefi_esp.write_bytes(uefi_esp_bytes)
        installer_img.write_bytes(installer_bytes)

        out_dir = self.root / 'packed'
        out_dir.mkdir()
        disk = out_dir / 'disk.img'
        size_bytes = layout_mod['disk_capacity_mib']('macos') * 1024 * 1024
        with disk.open('wb') as stream:
            stream.truncate(size_bytes)
            stream.seek(5 * 4096)
            stream.write(b'apfs')
        seed = struct.pack('<8sIIQQ', b'DBRDISK1', 1, 4096, size_bytes, 0)
        payload = out_dir / 'BOOT.BIN'
        payload.write_bytes(struct.pack('<4I1024s', 0, 0, len(seed), 0, b'') + seed)

        # Publish a boot-products batch so installer-pack verifies and records boot_batch_id.
        batch_dir = self.root / 'boot-out/boot-products/abc123-0123456789abcdef'
        batch_dir.mkdir(parents=True)
        shutil.copyfile(payload, batch_dir / 'BOOT.BIN')
        shutil.copyfile(uefi_esp, batch_dir / 'boot-esp-persistent.img')
        batch_manifest = {
            'format': 1,
            'build_id': 'abc123-0123456789abcdef',
            'payload_filename': 'BOOT.BIN',
            'image_filename': 'boot-esp-persistent.img',
            'files': {
                'BOOT.BIN': {'size': (batch_dir / 'BOOT.BIN').stat().st_size,
                             'sha256': hashlib.sha256((batch_dir / 'BOOT.BIN').read_bytes()).hexdigest()},
                'boot-esp-persistent.img': {
                    'size': (batch_dir / 'boot-esp-persistent.img').stat().st_size,
                    'sha256': hashlib.sha256((batch_dir / 'boot-esp-persistent.img').read_bytes()).hexdigest(),
                },
            },
        }
        (batch_dir / 'manifest.json').write_text(json.dumps(batch_manifest), encoding='utf-8')

        res = subprocess.run([
            sys.executable, str(REPO / 'tools/installer-pack'),
            '--native', '--inputs', str(src), '--output', str(out_dir),
            '--layout', 'macos', '--version', '1.1.0-bundle', '--disk', str(disk),
            '--root-code-sha256', 'c' * 64,
            '--payload', str(batch_dir / 'BOOT.BIN'), '--esp-files', str(esp_dir),
            '--stage0', str(stage0), '--uefi-esp', str(batch_dir / 'boot-esp-persistent.img'),
            '--installer-image', str(installer_img),
        ], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)

        # install.json and JSON VERSION remain intact.
        install_manifest = json.loads((out_dir / 'install.json').read_text(encoding='utf-8'))
        self.assertEqual(install_manifest['format'], 2)
        self.assertEqual(install_manifest['version'], '1.1.0-bundle')
        version_json = json.loads((out_dir / 'VERSION').read_text(encoding='utf-8'))
        self.assertEqual(version_json['version'], '1.1.0-bundle')
        self.assertEqual(version_json['disk_bytes'], size_bytes)

        # REVISION and BUILD-MANIFEST.json are written and verify cleanly against the bundle.
        verified = RM['verify_release_manifest'](out_dir)
        self.assertEqual(verified['version'], '1.1.0-bundle')
        self.assertEqual(verified['boot_batch_id'], 'abc123-0123456789abcdef')
        self.assertEqual(verified['build_params']['layout'], 'macos')
        self.assertEqual((out_dir / 'REVISION').read_text(encoding='utf-8').strip(), verified['revision'])
        for role_info in install_manifest['files'].values():
            self.assertIn(role_info['name'], verified['files'])
            self.assertEqual(verified['files'][role_info['name']]['sha256'], role_info['sha256'])
            self.assertEqual(verified['files'][role_info['name']]['size'], role_info['bytes'])

        # Disagreeing --boot-batch-id must fail closed against verified boot-products manifest.
        bad_batch = subprocess.run([
            sys.executable, str(REPO / 'tools/installer-pack'),
            '--native', '--inputs', str(src), '--output', str(self.root / 'packed-mismatch'),
            '--layout', 'macos', '--version', '1.1.0-bundle', '--disk', str(disk),
            '--root-code-sha256', 'c' * 64,
            '--boot-batch-id', 'wrong-batch-id',
            '--payload', str(batch_dir / 'BOOT.BIN'), '--esp-files', str(esp_dir),
            '--stage0', str(stage0), '--uefi-esp', str(batch_dir / 'boot-esp-persistent.img'),
            '--installer-image', str(installer_img),
        ], capture_output=True, text=True)
        self.assertNotEqual(bad_batch.returncode, 0)
        self.assertIn('does not match boot product manifest build_id', bad_batch.stderr)


if __name__ == '__main__':
    unittest.main()
