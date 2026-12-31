# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Synthetic release, adversarial archive and input-isolation regression tests."""
from contextlib import redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import runpy
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
SUPPORT = ROOT / 'tools/build-support'
P = runpy.run_path(str(SUPPORT / 'prebuilt.py'))
A = P['AUDIT']
SHA = P['_sha']
SUM = P['SUMS_NAME']
MANIFEST = P['MANIFEST_NAME']
KEYBOARD = 'utilities/install/Library/Input Methods/PianoTouchKeyboard.app/Contents/MacOS/PianoTouchKeyboard'
ARCHIVE = P['ARCHIVE_NAMES']['boot']


def macho(literal, label=b'__cstring', kind=1):
    data = bytearray(184)
    struct.pack_into('<7I', data, 0, 0xfeedfacf, 0x100000c, 2, kind, 1, 152, 0)
    struct.pack_into('<II', data, 32, 0x19, 152)
    struct.pack_into('<I', data, 96, 1)
    struct.pack_into('<16s', data, 104, label)
    struct.pack_into('<QI', data, 144, len(literal), len(data))
    return bytes(data) + literal


class Temporary(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.output = self.root / 'out'
        self.repo = self.root / 'src'
        self.inputs = self.root / 'inputs'
        for path in (self.output, self.repo, self.inputs):
            path.mkdir()


class FingerprintHelpers(Temporary):
    ASSET_TOOLS = ('validate-assets.pl', 'assemble-mdt.py')

    def setUp(self):
        super().setUp()
        self.fp = runpy.run_path(str(SUPPORT / 'fingerprint_utilities.py'))
        self.enterContext(patch.dict(os.environ, BOARD='piano', PIANO_PUBLIC_PREBUILT='0'))

    def test_public_and_default_inventory_and_cli(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        for public in ('0', '1'):
            with patch.dict(os.environ, PIANO_PUBLIC_PREBUILT=public):
                layout = P['_layout']('userland', {}, {}, None)
                self.assertTrue(set(self.fp['BINARIES']).isdisjoint(Path(p).name for p in layout))
                self.assertTrue(set(self.ASSET_TOOLS).isdisjoint(Path(p).name for p in layout))
                self.assertFalse(any('/fingerprint/' in p for p in layout))
                target = 'prebuilt' if public == '0' else 'desktop'
                argv = ['tools/build', target, '--output', str(self.output), '--inputs', str(self.inputs),
                        '--fingerprint-helpers']
                with patch.object(sys, 'argv', argv), patch.object(sys, 'stderr', io.StringIO()) as err:
                    with self.assertRaises(SystemExit):
                        build['main']()
                    self.assertIn('personal piano desktop', err.getvalue())
        with patch.dict(os.environ, PIANO_PUBLIC_PREBUILT='1'), self.assertRaises(ValueError):
            self.fp['artifacts'](self.output, self.inputs, {})

    def test_only_explicit_desktop_stages_helpers(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        noop = lambda *a, **kw: None
        utility = dict(artifacts=noop)
        original = runpy.run_path
        staged = []

        def desktop(*args, **kwargs):
            staged.append(kwargs['fingerprint_helpers'])
            return self.output

        def load(path, *args, **kwargs):
            modules = {'utilities.py': utility, 'desktop.py': dict(build=desktop),
                       'fingerprint_utilities.py': dict(artifacts=lambda *_: 'personal')}
            if Path(path).name in modules:
                return modules[Path(path).name]
            return original(path, *args, **kwargs)

        with patch.dict(build['main'].__globals__, run=noop, graphics=noop, wifi_tools=lambda: utility,
                        rotate_tools=lambda: utility), patch.object(runpy, 'run_path', load):
            for flag, public in ((True, '0'), (False, '0'), (False, '1')):
                argv = ['tools/build', 'desktop', '--output', str(self.output), '--inputs', str(self.inputs),
                        '--persistent-data']
                if flag:
                    argv.append('--fingerprint-helpers')
                with patch.object(sys, 'argv', argv), patch.dict(os.environ, PIANO_PUBLIC_PREBUILT=public):
                    build['main']()
        self.assertEqual(staged, ['personal', None, None])

    def test_personal_key_covers_sources_and_shared_headers_only_when_selected(self):
        normal = runpy.run_path(str(SUPPORT / 'utilities.py'))['version']
        public_key, key = normal(), self.fp['version']()
        read = Path.read_bytes
        for rel in ('userland/fingerprint/piano_fpd.c', 'userland/fingerprint/piano_fp_cli.c',
                    'userland/fingerprint/piano_lock_agent.c', 'userland/fingerprint/pam_piano_fp.c',
                    'userland/fingerprint/install.sh', 'userland/fingerprint/PianoFingerprintAbi.h',
                    *(f'userland/fingerprint/{name}' for name in self.ASSET_TOOLS),
                    'drivers/board/piano/fingerprint/PianoFingerprintWire.h',
                    'drivers/board/piano/fingerprint/PianoFingerprintAbi.h'):
            with patch.object(Path, 'read_bytes', lambda p: read(p) + (b'changed' if p == ROOT / rel else b'')):
                self.assertNotEqual(self.fp['version'](), key, rel)
                self.assertEqual(normal(), public_key, rel)

    @staticmethod
    def signed(name):
        # Minimal Mach-O with one segment and a SHA-256 CodeDirectory for the host readers.
        data = bytearray(macho(b'code', b'__text', 8 if name.endswith('.so') else 2))
        struct.pack_into('<II', data, 16, 2, 168)
        struct.pack_into('<I', data, 152, 200)
        directory = bytearray(44) + name.encode()
        struct.pack_into('>II', directory, 0, 0xfade0c02, len(directory))
        directory[37] = 2
        sig = struct.pack('>5I', 0xfade0cc0, 20 + len(directory), 1, 0, 20) + directory
        data[184:184] = struct.pack('<4I', 0x1d, 16, 204, len(sig))
        return bytes(data + sig)

    def test_audited_helpers_and_final_project_trust(self):
        directory = self.output / 'fingerprint-helpers/bin'

        def compile_helpers(output, inputs, script, image):
            for name in self.fp['BINARIES']:
                (directory / name).write_bytes(self.signed(name))

        build = dict(graphics_compile=compile_helpers, container_image=lambda *_: 'fixture')
        helpers = self.fp['artifacts'](self.output, self.inputs, build)
        self.assertEqual(self.fp['artifacts'](self.output, self.inputs, {}), helpers)
        self.assertEqual(len(helpers['hashes']), 4)
        for name in self.ASSET_TOOLS:
            self.assertIn((ROOT / 'userland/fingerprint' / name, f'opt/piano/fingerprint/{name}', 0o755),
                          helpers['entries'])
        for source, path, mode in helpers['entries']:
            self.assertTrue(source.is_file())
            self.assertTrue(path.startswith('opt/piano/fingerprint/'))
            self.assertEqual(mode, 0o644 if path.endswith('.plist') else 0o755)
        records = [dict(path='/image/Project/' + target, cdhash=digest.hex(), hash_type=2,
                        filetype=8 if target.endswith('.so') else 2, cpu=0x100000c)
                   for target, digest in helpers['hashes'].items()]
        base = struct.pack('<III16sI', 1, 8, 2, bytes(16), 0)
        with patch.object(sys, 'path', [str(ROOT / 'image'), *sys.path]):
            import trust_gate
        registered = self.fp['trust'](helpers, records, base)
        self.assertEqual(len(trust_gate.trusted(registered)), 4)
        cache = trust_gate.make_trust(records, registered)
        self.assertEqual(trust_gate.trusted(cache), {(h.hex(), 2) for h in helpers['hashes'].values()})
        with self.assertRaisesRegex(ValueError, 'pam_piano_fp'):
            self.fp['trust'](helpers, [r for r in records if r['filetype'] != 8], base)
        with patch.object(self, 'signed', return_value=b'invalid'):
            (directory / 'piano_fpd').unlink()
            with self.assertRaisesRegex(ValueError, 'Mach-O'):
                self.fp['artifacts'](self.output, self.inputs, build)


class Distribution(Temporary):
    """Use tiny synthetic projects, retaining the real archive, format and content gates."""
    def setUp(self):
        super().setUp()
        self.dist = self.root / 'release'
        self.dist.mkdir()
        self.build = {'REPO': self.repo}
        self.ident = dict(schema=1, board='piano', commit='c' * 40, keyless=True, components={})
        self.target = self.root / 'private'
        self.layout = {
            'boot': {'stage0.bin': 0o644},
            'host-tools': {'host-tools.json': 0o644},
            'kernel': {'native-kexts/Sm8750Wifi/Sm8750Wifi.o': 0o644},
            'userland': {KEYBOARD: 0o755},
        }
        for role, listing in self.layout.items():
            for name in listing:
                path = P['_root'](self.output, role) / name
                path.parent.mkdir(parents=True, exist_ok=True)
                data = {'kernel': macho(b'prefix\0amss20.bin\0'), 'userland': macho(b'code', b'__text', 2)}
                path.write_bytes(data.get(role, b'{}'))
        self.enterContext(patch.dict(P['_write_dist'].__globals__,
                                     _identity=lambda _: self.ident,
                                     _layout=lambda role, *_: self.layout[role]))
        self.write(self.dist)

    def write(self, dest):
        P['_write_dist'](self.output, dest, self.build, self.ident)

    def hydrate(self):
        return P['hydrate'](self.dist, self.inputs, self.target, self.build)

    def resign(self, edit=lambda _: None, archive=None, originals=None):
        manifest = json.loads((self.dist / MANIFEST).read_text())
        edit(manifest)
        if archive:
            (self.dist / ARCHIVE).write_bytes(archive)
            entry = manifest['archives']['boot']
            entry.update(size=len(archive), sha256=SHA(archive))
            if originals:
                entry['originals'] = originals
        (self.dist / MANIFEST).write_bytes(P['_json'](manifest))
        files = {p.name: p.read_bytes() for p in self.dist.iterdir() if p.name != SUM}
        (self.dist / SUM).write_bytes(P['_sums'](files))

    def rejects(self):
        with self.assertRaises(ValueError):
            self.hydrate()
        self.assertFalse(self.target.exists())

    @unittest.skipUnless(all(os.environ.get(k) for k in ('SDK', 'CC', 'LD', 'SIGNER')),
                         'requires macOS SDK, cross compiler, linker and rcodesign')
    def test_signed_apps_survive_release_round_trip(self):
        work = self.output / 'utilities'
        for source in ('diag', 'menubar'):
            subprocess.run([sys.executable, ROOT / 'userland' / source / 'build.py', work], check=True)

        prefix = 'utilities/install/Applications/'
        apps = self.output / prefix
        # Keep the other synthetic products, but select these apps with the real release layout.
        layout = P['_layout']('userland', {}, {}, None)
        self.layout['userland'].update((p, mode) for p, mode in layout.items() if p.startswith(prefix))
        self.dist = self.root / 'signed'
        self.dist.mkdir()
        self.write(self.dist)
        self.hydrate()
        restored = self.target / prefix
        self.assertEqual({p.relative_to(apps) for p in apps.rglob('*') if p.is_file()},
                         {p.relative_to(restored) for p in restored.rglob('*') if p.is_file()})
        for name in ('HardwareDiag', 'PianoStatus'):
            contents = restored / f'{name}.app' / 'Contents'
            binary = contents / 'MacOS' / name
            directory = subprocess.check_output([os.environ['SIGNER'], 'extract', '--config-file', '/dev/null',
                                                 'code-directory-raw', binary])
            # CodeDirectory special slots precede the page hashes in reverse order.
            offset, _, slots = struct.unpack_from('>III', directory, 16)
            self.assertEqual(directory[36:38], bytes((32, 2)))  # SHA-256
            self.assertGreaterEqual(slots, 3)
            for slot, path in ((1, 'Info.plist'), (3, '_CodeSignature/CodeResources')):
                file = contents / path
                self.assertEqual(stat.S_IMODE(file.stat().st_mode), 0o644)
                start = offset - slot * 32
                self.assertEqual(directory[start:start + 32], hashlib.sha256(file.read_bytes()).digest(), path)
            sealed = plistlib.loads((contents / '_CodeSignature/CodeResources').read_bytes())['files2']
            for path, record in sealed.items():
                self.assertEqual(hashlib.sha256((contents / path).read_bytes()).digest(), record['hash2'], path)

    def test_deterministic_artifacts_and_hydrate(self):
        second = self.root / 'other'
        second.mkdir()
        os.utime(self.output / 'stage0.bin', (12345, 12345))
        self.write(second)
        self.assertEqual(set(P['LIMITS']), {p.name for p in second.iterdir()})
        for file in second.iterdir():
            self.assertEqual(file.read_bytes(), (self.dist / file.name).read_bytes())
        blob = (self.dist / P['ARCHIVE_NAMES']['kernel']).read_bytes()
        entries, _ = P['_unpack'](blob, 1 << 20)
        self.assertNotIn(b'amss20.bin', next(iter(entries.values()))[1])
        verified = P['verify_prebuilt_dist'](self.dist, self.build)
        self.assertEqual(verified[Path(KEYBOARD)], (0o755, (self.output / KEYBOARD).read_bytes()))
        self.assertEqual(self.hydrate(), self.target / 'prebuilt-host-tools')
        for path in self.output.rglob('*'):
            if path.is_file():
                self.assertEqual(path.read_bytes(), (self.target / path.relative_to(self.output)).read_bytes())
        self.assertEqual((self.target / KEYBOARD).stat().st_mode & 0o777, 0o755)
        with self.assertRaises(ValueError):
            self.hydrate()

    def test_tampering_and_missing_artifacts(self):
        for file in list(self.dist.iterdir()):
            data = file.read_bytes()
            file.write_bytes(data + b'x')
            self.rejects()
            file.unlink()
            self.rejects()
            file.write_bytes(data)
        (self.dist / 'extra').write_bytes(b'evil')
        self.rejects()

    def test_hidden_skippable_frame(self):
        blob = (self.dist / ARCHIVE).read_bytes()
        self.resign(archive=blob + struct.pack('<II', 0x184d2a50, 6) + b'hidden')
        self.rejects()

    def test_incompatible_even_with_new_checksums(self):
        for key, value in [('board', 'another'), ('keyless', False), ('schema', 2), ('commit', 'd' * 40),
                           ('components', {'power': 'keyed'}), ('unexpected', {})]:
            self.resign(lambda obj: obj.update({key: value}))
            self.rejects()
            (self.dist / MANIFEST).write_bytes(P['_json'](dict(self.ident, archives=json.loads(
                (self.dist / MANIFEST).read_text())['archives'])))
        self.resign(lambda obj: obj['archives']['kernel'].update(size=1))
        self.rejects()

    def test_alias_duplicate_traversal_and_link(self):
        for name, typ, repeat in (('stage0.bin', tarfile.SYMTYPE, 1), ('stage0.bin', tarfile.LNKTYPE, 1),
                                  ('../../escaped', tarfile.REGTYPE, 1), ('/escaped', tarfile.REGTYPE, 1),
                                  ('stage0.bin', tarfile.REGTYPE, 2), ('spare', tarfile.REGTYPE, 1),
                                  ('./stage0.bin', tarfile.REGTYPE, 1), ('stage0.bin', tarfile.FIFOTYPE, 1)):
            stream = io.BytesIO()
            with tarfile.open(mode='w:', fileobj=stream) as tar:
                item = tarfile.TarInfo(name)
                item.type = typ
                item.size = 2
                for _ in range(repeat):
                    tar.addfile(item, io.BytesIO(b'{}'))
            self.resign(archive=P['_compress'](stream.getvalue()))
            self.rejects()
        self.assertFalse((self.root / 'escaped').exists())

    def test_substitutions_with_updated_member_digests(self):
        for data in (b'MiPpsKeys', b'{"keyed":true}', b'prefix\0PMIPKEY1\x01\x00\x00\x00', b'Apple/KDK/file',
                     b'/Users/test/canary', b'libclang_rt.cc_kext.a', b'KC/blob', b'Piano-Sensors.Pack',
                     b'IDENTITY.BIN', b'KERNELCOLLECTION.bin', b'MacOSX26.1.sdk', b'stock.SecParti.cfg',
                     b'/tmp/x', b'fake.trustcache', b'MIPPS_KEYS_LOCAL.H', b'PK\x03\x04private',
                     P['_tar']({'hidden': (0o644, b'fake')}), P['_compress'](b'fake')):
            with self.subTest(data=data[:32]):
                blob = P['_compress'](P['_tar']({'stage0.bin': (0o644, data)}))
                self.resign(archive=blob, originals={'stage0.bin': [SHA(data), []]})
                self.rejects()

    def test_failed_local_literal_reconstruction(self):
        self.resign(lambda obj: next(iter(obj['archives']['kernel']['originals'].values()))[1][0].__setitem__(1, 999))
        self.rejects()

    def test_mirror_pin_and_offline_verification(self):
        class Response(io.BytesIO):
            def geturl(self):
                return 'https://example.invalid/asset'
        def fetch(url, **kwargs):
            return Response((self.dist / url.rsplit('/', 1)[1]).read_bytes())
        url = 'https://example.invalid/release#sha256='
        (self.repo / 'VERSION').write_text('1')
        with patch('urllib.request.urlopen', side_effect=fetch):
            with self.assertRaises(ValueError):
                P['hydrate'](url + '0' * 64, self.inputs, self.target, self.build)
            self.assertFalse(self.target.exists())
            P['hydrate'](url + SHA((self.dist / SUM).read_bytes()), self.inputs, self.target, self.build)
        self.assertTrue((self.target / 'stage0.bin').is_file())


class MemberPaths(unittest.TestCase):
    def test_release_layouts(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        host = P['HOST']['identity']()
        components = dict(host=host, drivers={'ufs': 'fake'})
        binaries = ('mkapfs', 'apfsck', 'macho-inventory', 'apfs-' + host['guest_release'] + '.ko')
        files = dict.fromkeys(binaries, b'binary')
        files['host-tools.json'] = P['_json'](dict(host, files={n: SHA(files[n]) for n in binaries}))
        owner = 'persistent-kexts/NativeUfs'
        files[owner + '.json'] = P['_json'](dict(name='NativeUfs', objects='/build/' + owner + '/objects.json'))
        files[owner + '/objects.json'] = P['_json'](['/build/' + owner + '/NativeUfs.o'])
        for role in P['ARCHIVE_NAMES']:
            layout = P['_layout'](role, build, components, files.__getitem__)
            if role == 'userland':
                self.assertIn(KEYBOARD, layout)
                apps = 'utilities/install/Applications/'
                for name in ('HardwareDiag', 'PianoStatus'):
                    self.assertEqual(layout[f'{apps}{name}.app/Contents/_CodeSignature/CodeResources'], 0o644)
                self.assertEqual(layout[apps + 'PianoStatus.app/Contents/Resources/zh-Hant.lproj/Localizable.strings'], 0o644)
            for name in layout:
                with self.subTest(role=role, name=name):
                    self.assertEqual(P['_safe'](name), name)

    def test_invalid_member_paths(self):
        invalid = ['', '/a', 'a/', 'a//b', 'a/./b', 'a/../b', '../a', ' a', 'a ', 'a/ b/c',
                   'a/b /c', 'a/ /c', 'a  b', 'a\u00a0b', 'x' * 241]
        invalid.extend('a' + chr(code) + 'b' for code in (*range(32), 127))
        invalid.extend('a' + char + 'b' for char in "\\\"'`$;&|<>*?[](){}!~#")
        for name in invalid:
            with self.subTest(name=name), self.assertRaises(ValueError):
                P['_safe'](name)


class Isolation(Temporary):
    def test_public_mode_precedes_versioning_without_selecting_headers(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        scope = build['driver_versions'].__globals__
        versions = build['driver_versions']

        def guarded(*args, **kwargs):
            self.assertTrue(scope['PUBLIC'])
            self.assertTrue(all(os.environ.get(k) == v for k, v in P['PUBLIC_ENV'].items()))
            self.assertNotIn('CPATH', os.environ)
            return versions(*args, **kwargs)

        def forbidden(*args):
            raise AssertionError('unexpected header selection or firmware staging')

        with patch.dict(os.environ, PIANO_MIPPS_KEYS_MODE='external', CPATH='/canary'), \
                patch.dict(scope, _select_mipps_header=forbidden, stage_piano_firmware=forbidden), \
                patch.dict(build, driver_versions=unittest.mock.Mock(wraps=guarded)):
            components = P['expected_components'](build)
            self.assertIn('power', components['drivers'])
            self.assertFalse(scope['PUBLIC'])
            self.assertEqual(os.environ['PIANO_MIPPS_KEYS_MODE'], 'external')

    def test_stat_only_before_any_build_or_cache_lookup(self):
        build = {'REPO': self.repo}
        with patch.dict(os.environ, {}, clear=True):
            for path in (self.repo / 'drivers/soc/power/mipps_keys_local.h', self.inputs / 'mipps_keys_local.h',
                         self.inputs / 'piano-firmware', self.inputs / 'products', self.inputs / 'compile-cache'):
                path.parent.mkdir(exist_ok=True, parents=True)
                path.write_bytes(b'{"keyed":true,"synthetic":true}')
                for dangling in (False, True):
                    if dangling:
                        path.unlink()
                        path.symlink_to('absent')
                    with patch.object(Path, 'open', side_effect=AssertionError('read canary')), \
                            self.assertRaisesRegex(ValueError, 'isolated inputs'):
                        P['pack'](self.output, self.inputs, self.root / 'dist', build)
                path.unlink()
            (self.output / 'native-kexts').mkdir()
            (self.output / 'native-kexts/power-inputs.sha256').write_text('{"keyed":true}')
            with self.assertRaisesRegex(ValueError, 'empty directory'):
                P['pack'](self.output, self.inputs, self.root / 'dist', build)
            with patch.dict(os.environ, PIANO_BUILD_CACHE=str(self.output)), self.assertRaises(ValueError):
                P['_guard'](self.repo, self.inputs)

    def test_prebuilt_bundle_links_without_source_policy(self):
        bundle = runpy.run_path(str(ROOT / 'tools/build'))['bundle']
        kernel = self.output / 'builder/out/k27/kernel.macho'
        kernel.parent.mkdir(parents=True)
        kernel.write_bytes(b'prebuilt')
        modules = {'preflight.py': dict(check=lambda *a, **kw: []),
                   'firmware_cache.py': dict(bundle_inventory=lambda *a, **kw: None),
                   'desktop.py': dict(build=lambda *a, **kw: self.output)}
        prebuilt = dict(hydrate=lambda *a: self.output, expected_components=lambda *a: {'drivers': {}})
        link = unittest.mock.Mock()
        pack = unittest.mock.Mock(side_effect=StopIteration)
        with patch.dict(os.environ), redirect_stdout(io.StringIO()), \
                patch.object(runpy, 'run_path', side_effect=lambda path: modules[Path(path).name]), \
                patch.dict(bundle.__globals__, prebuilt_tools=lambda: prebuilt, run=unittest.mock.Mock(),
                           _layout_names=lambda: {'DISK_PRESETS': {512: 1}}, disk_capacity=lambda *a, **kw: 1,
                           ensure_collection_env=unittest.mock.Mock(), in_container=link, pack_boot=pack,
                           collection_link_version=lambda *a: 'release'), self.assertRaises(StopIteration):
            bundle(self.output, self.inputs, 'macos', prebuilt='local')
        self.assertEqual(link.call_args.args[3:], ('collection.py', '--persistent-data'))
        self.assertTrue(pack.call_args.kwargs['prebuilt'])
        self.assertEqual((self.output / 'kernelcollection-persistent.link-version').read_text(), 'release keyless')

    def test_hydrated_collection_needs_no_sdk_headers(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        prepare = build['ensure_collection_env']
        pin = build['PIN']['desktop_collection']
        source = self.inputs / 'apple' / pin['build'] / pin['member']
        source.parent.mkdir(parents=True)
        source.write_bytes(b'synthetic')
        calls = []
        with patch.dict(prepare.__globals__, container_image=lambda *_: 'mock',
                        digest=lambda _: 'pinned', in_container=lambda *args: calls.append(args),
                        product_cache_tools=lambda: {'resolve': lambda p: p, 'restore_tree': lambda *a, **k: None}), \
                patch('tomllib.loads', return_value={'member': [{'file': pin['member'], 'source': pin['build'],
                                                                'sha256': 'pinned'}]}), \
                patch.dict(prepare.__globals__, display_abi_version=lambda: 'abi'):
            prepare(self.output, self.inputs)
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0][3], 'decompress-kernelcache.py')
        self.assertEqual(calls[0][-1], pin['sha256'])
        self.assertFalse((self.output / 'native-kexts/include').exists())

    def test_reject_stale_power_before_restore(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        (self.output / 'native-kexts/PianoPower').mkdir(parents=True)
        (self.output / 'native-kexts/PianoPower/canary.o').write_bytes(b'{"keyed":true}')
        with P['_public'](build), self.assertRaisesRegex(ValueError, 'existing driver output'):
            build['ensure_driver_groups'](self.output, self.inputs, {'power': 'fake'}, persistent=True)

    def test_exact_persistent_descriptor_and_no_foreign_objects(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        name = 'persistent-kexts/NativeUfs'
        files = {name + '.json': json.dumps({'name': 'NativeUfs', 'objects': '/build/' + name + '/objects.json'})}
        for suffix in ('NativeUfs.o', '../other.o', 'bad.incbin', '/elsewhere.o'):
            files[name + '/objects.json'] = json.dumps(['/build/' + name + '/' + suffix])
            def layout():
                return P['_kernel_layout'](build, dict(drivers={'ufs': 'fake'}), files.__getitem__)
            if suffix == 'NativeUfs.o':
                self.assertIn(name + '/' + suffix, layout())
            else:
                with self.assertRaises(ValueError):
                    layout()

    def test_macho_private_sections_and_unapproved_reference_destination(self):
        for data in (macho(b'canary', b'__firmware'), macho(b'MiPpsKeys'), macho(b'clean')[:-1],
                     macho(P['_compress'](b'synthetic')), macho(b'canary', b'__llvm_prf_data')):
            with self.assertRaises(ValueError):
                A['validate']('object.o', data, 0o644)
        name = 'native-kexts/Sm8750Wifi/Sm8750Wifi.o'
        with self.assertRaises(ValueError):
            A['assemble'](name, macho(bytes(32), b'__text'), [[0, 0, 0]])
        for name, data in [('mkapfs', b'fake'), ('piano-esp.fd', b'_FVH'), ('UniXNU.efi', b'MZ')]:
            with self.assertRaises(ValueError):
                A['validate'](name, data, 0o644)

    def test_abl_and_runtime_literals_round_trip(self):
        literal = b'MCU_Upgrade.bin\0'
        data = bytearray(40) + literal
        struct.pack_into('>III', data, 0, 0xd00dfeed, len(data), 40)
        struct.pack_into('>I', data, 36, len(literal))
        for name, original in ((P['ABL'], bytes(data)), (P['KERNEL'], macho(b'site.TrustCache_t\0', kind=2))):
            template, fields = A['separate'](name, original)
            self.assertTrue(fields)
            A['validate'](name, template, 0o644)
            self.assertEqual(A['assemble'](name, template, fields), original)
            with self.assertRaises(ValueError):
                A['validate'](name, original, 0o644)

    def test_stock_uefi_build_inputs_retired(self):
        for name in ('tools/fw-prepare-diagnostic.py', 'pins/firmware.lock.toml', 'tools/stock-inputs.py', 'tools/build'):
            self.assertNotIn('secpart', (ROOT / name).read_text().lower(), name)
        for suffix in ('', '.license'):
            self.assertFalse((ROOT / ('firmware/vendor/piano/SecParti.cfg' + suffix)).exists())

    def test_freestanding_kernel_link_map(self):
        manifest = b'# Object files:\n[ 1] /build/%s\n# Sections:\n# Symbols:\n'
        A['link_map'](manifest % b'libkext_pgo_stub.a(stub.o)')
        for member in (b'libclang_rt.cc_kext.a(stub.o)', b'Apple.sdk/lib.o', b'kdk/obj.o'):
            with self.assertRaises(ValueError):
                A['link_map'](manifest % member)

    def test_all_pins_and_renamed_windows(self):
        self.assertEqual(len(A['PINS']), 18)
        for pin in A['PINS']:
            for data in (pin['path'].encode(), pin['sha256'].encode(), bytes.fromhex(pin['sha256'])):
                with self.assertRaises(ValueError):
                    A['scan']('fake', b'prefix' + data + b'suffix')
        blob = hashlib.shake_256(b'synthetic').digest(64)
        fake = dict(size=100, sha256='0' * 64, windows=[[8, int.from_bytes(blob[:2], 'big'), SHA(blob)]])
        with patch.dict(A['scan'].__globals__, PINS=[fake]), self.assertRaisesRegex(ValueError, 'window'):
            A['scan']('renamed', b'prefix' + blob + b'suffix')

    def test_variant_and_global_exclusions(self):
        variants = [v for pin in A['PINS'] for v in pin.get('variants', ())]
        self.assertEqual(sorted(v['size'] for v in variants), [12088, 25340, 111892, 125292, 2413256])
        for variant in variants:
            self.assertIn(variant['sha256'], A['_owner_digests']())
            for data in (variant['sha256'].upper().encode(), bytes.fromhex(variant['sha256'])):
                with self.assertRaisesRegex(ValueError, 'stock digest'):
                    A['scan']('renamed', b'prefix' + data)
        for name in ('bd_p81.elf', 'bd_p81gl.elf', 'regdb_xiaomi.bin', 'gen80000_aqe.fw'):
            with self.assertRaises(ValueError):
                A['scan']('some/path/' + name, b'changed')
            with self.assertRaises(ValueError):
                A['_ram_member']('opt/' + name, stat.S_IFREG, b'changed')
        for name, header, size in (('zap.mbn', b'\x7fELF', 12088), ('aqe.fw', bytes(4) + b'\1\0P\1', 25340)):
            blob = header.ljust(size, b'x')
            fake = dict(path=name, size=1, sha256='0' * 64, windows=[],
                        variants=[dict(size=size, sha256=SHA(blob))])
            with patch.dict(A['scan'].__globals__, PINS=[fake]):
                for data in (blob, b'pad' + blob + b'other'):
                    with self.assertRaisesRegex(ValueError, 'stock payload'):
                        A['scan']('renamed', data)
                    with self.assertRaisesRegex(ValueError, 'stock payload'):
                        A['_ram_member']('renamed', stat.S_IFREG, data)

    def test_generation_rollback_and_corrupt_current(self):
        cache = runpy.run_path(str(SUPPORT / 'firmware_cache.py'))
        parent = self.output / 'EFI/DARWIN/firmware'
        current, previous = parent / 'current', parent / 'previous'
        name = 'MCU_Upgrade.bin'

        def stage(data):
            (self.inputs / name).write_bytes(data)
            pin = dict(path=name, size=len(data), sha256=SHA(data))
            with patch.dict(cache['stage_esp'].__globals__, pins=lambda: [pin]):
                cache['stage_esp'](self.inputs, self.output)

        stage(b'A')
        stage(b'B')
        original = {p: p.read_bytes() for p in parent.rglob('*') if p.is_file()}
        rename = Path.rename

        def fail_publish(src, dst):
            if src.name == 'generation' and dst == current:
                raise OSError('simulated publish failure')
            return rename(src, dst)

        with patch.object(Path, 'rename', fail_publish), self.assertRaisesRegex(OSError, 'publish'):
            stage(b'C')
        self.assertEqual({p: p.read_bytes() for p in parent.rglob('*') if p.is_file()}, original)
        (current / name).write_bytes(b'!')
        stage(b'C')
        self.assertEqual((current / name).read_bytes(), b'C')
        self.assertEqual((previous / name).read_bytes(), b'A')
        (current / 'COMPLETE').write_text('{}')
        stage(b'D')
        self.assertEqual((current / name).read_bytes(), b'D')
        self.assertEqual((previous / name).read_bytes(), b'A')
        stage(b'E')
        self.assertEqual((previous / name).read_bytes(), b'D')

    def test_changed_wlan_requires_complete_default_bundle(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        cache = runpy.run_path(str(SUPPORT / 'firmware_cache.py'))
        owner = self.inputs / 'piano-firmware'
        board = owner / 'WCN7860/bdwlan.elf'
        nvm = owner / 'Bluetooth/gngbtnv20.b2e'
        pins = []
        for entry in cache['pins']():
            path = owner / entry['path']
            path.parent.mkdir(exist_ok=True, parents=True)
            data = entry['path'].encode()
            if path == board:
                data = bytearray(32768)
                data[:7] = b'\x7fELF\1\1\1'
                struct.pack_into('<I', data, 28, 52)
                struct.pack_into('<3H', data, 40, 52, 32, 1)
                struct.pack_into('<8I', data, 52, 1, 1024, 0, 0, 4096, 4096, 6, 4096)
            pin = dict(path=entry['path'], size=len(data), sha256=SHA(data))
            if path == board:
                pin = dict(entry, **pin, bytes=len(data))
            pins.append(pin)
            if path != nvm:
                path.write_bytes(data)
        (self.output / 'UniXNU.efi').write_bytes(b'fixture')
        self.enterContext(patch.dict(cache['stage_esp'].__globals__, pins=lambda: pins))
        self.enterContext(patch.dict(cache, pins=lambda: pins))
        original = runpy.run_path
        steps = []

        def load(path, *args, **kwargs):
            if Path(path).name == 'preflight.py':
                return dict(check=lambda *a, **kw: [])
            if Path(path).name == 'firmware_cache.py':
                return cache
            return original(path, *args, **kwargs)

        def run(python, script, *args):
            steps.append(Path(script).name)
            if steps[-1] == 'installer-pack':
                index = args[args.index('--esp-files') + 1] / 'EFI/DARWIN/firmware/current/COMPLETE'
                self.assertEqual('--require-firmware' in args, nvm.exists())
                self.assertEqual(index.exists(), nvm.exists())
                if index.exists():
                    files = json.loads(index.read_bytes())['files']
                    self.assertEqual(len(files), 17)
                    self.assertEqual(files['WCN7860/bdwlan.elf'], SHA(board.read_bytes()))
                args[args.index('--output') + 1].mkdir()

        with patch.dict(build['bundle'].__globals__, run=run, _pin_boot_batch=lambda *args: args), \
                patch.object(runpy, 'run_path', load), redirect_stdout(io.StringIO()):
            build['bundle'](self.output, self.inputs, 'macos')
            self.assertIn('installer-pack', steps)
            steps.clear()
            board.write_bytes(board.read_bytes()[:-1] + b'X')
            with self.assertRaisesRegex(ValueError, 'WCN7860.*complete.*ESP.*gngbtnv20.b2e'):
                build['bundle'](self.output, self.inputs, 'macos')
            self.assertEqual(steps, [])
            nvm.write_bytes(b'Bluetooth/gngbtnv20.b2e')
            build['bundle'](self.output, self.inputs, 'macos')
            self.assertIn('installer-pack', steps)

    def test_source_bundle_uses_one_relative_owner_root_for_drivers_and_esp(self):
        build = runpy.run_path(str(ROOT / 'tools/build'))
        scope = build['main'].__globals__
        cache = runpy.run_path(str(SUPPORT / 'firmware_cache.py'))
        owner = self.root / 'owner'
        pins = []
        for pin in cache['pins']():
            target = owner / pin['path']
            target.parent.mkdir(parents=True, exist_ok=True)
            data = ('fixture-' + pin['path']).encode()
            target.write_bytes(data)
            pins.append(dict(path=pin['path'], size=len(data), sha256=SHA(data)))
        self.enterContext(patch.dict(cache['stage_esp'].__globals__, pins=lambda: pins))
        builds = []
        original = runpy.run_path

        def desktop(output, inputs, *args, **kwargs):
            self.assertEqual(kwargs['firmware_root'], owner)
            return output / 'desktop'

        def load(path, *args, **kwargs):
            modules = {'firmware_cache.py': cache, 'preflight.py': dict(check=lambda *a, **kw: []),
                       'desktop.py': dict(build=desktop), 'utilities.py': dict(artifacts=lambda *a: None)}
            if Path(path).name in modules:
                return modules[Path(path).name]
            return original(path, *args, **kwargs)

        def versions():
            return {group: build['DRIVER_GROUP_BY_NAME'][group].version_fn(self.inputs)
                    for group in ('keyboard', 'touch', 'audio')}

        baseline = versions()

        def collection(output, inputs, persistent, reuse):
            self.assertTrue(persistent and reuse)
            self.assertEqual(build['driver_firmware_root'](inputs), owner)
            for key, value in versions().items():
                self.assertNotEqual(value, baseline[key], key)
            build['stage_piano_firmware'](output, inputs)
            build['_build_keyboard'](output, inputs, 'fixture')
            build['_build_audio'](output, inputs, 'fixture')
            return 'fixture', False

        def run(python, script, *args):
            if Path(script).name == 'installer-pack':
                self.assertIn('--require-firmware', args)
                current = args[args.index('--esp-files') + 1] / 'EFI/DARWIN/firmware/current'
                for pin in pins:
                    self.assertEqual(SHA((current / pin['path']).read_bytes()), pin['sha256'])
                self.assertTrue((current / 'COMPLETE').exists())
                args[args.index('--output') + 1].mkdir()
                builds.append('pack')
            elif args[0] in ('desktop', 'boot'):
                self.assertEqual(args[args.index('--firmware-root') + 1], owner)
                builds.append(args[0])
                with patch.object(sys, 'argv', [str(script), *map(str, args)]):
                    build['main']()

        environments = []
        noop = lambda *a, **kw: None
        (self.output / 'UniXNU.efi').write_bytes(b'fixture')
        with patch.dict(scope, run=run, collection=collection, _pin_boot_batch=lambda *args: args,
                        in_container=lambda *a, **kw: environments.extend(kw.get('extra_env', ())),
                        wifi_tools=lambda: dict(artifacts=noop), rotate_tools=lambda: dict(artifacts=noop),
                        graphics=noop, firmware=noop, pack_boot=noop), \
                patch.object(runpy, 'run_path', load), redirect_stdout(io.StringIO()), \
                patch.object(sys, 'argv', ['tools/build', 'bundle', '--layout', 'macos', '--from-source',
                                            '--inputs', str(self.inputs), '--output', str(self.output),
                                            '--firmware-root', os.path.relpath(owner)]):
            build['main']()
        self.assertEqual(builds, ['desktop', 'boot', 'pack'])
        self.assertEqual(build['driver_firmware_root'](self.inputs), self.inputs / 'piano-firmware')
        staged = self.output / 'driver-inputs/piano-firmware'
        self.assertEqual(len(list(staged.iterdir())), 4)
        for path in staged.iterdir():
            self.assertEqual(path.read_bytes(), (owner / path.name).read_bytes())
        self.assertIn('PIANO_KEYBOARD_FW=/build/driver-inputs/piano-firmware/MCU_Upgrade.bin', environments)
        self.assertIn('FS19XX_PRESET_PATH=/build/driver-inputs/piano-firmware/fs19xx.fsm', environments)

    def test_private_esp_and_wifi_split(self):
        wifi = runpy.run_path(str(SUPPORT / 'wifi.py'))
        paths = [str(p) for p, _ in wifi['install_entries'](self.output)]
        self.assertFalse(any('Library/Firmware' in name for name in paths))
        cache = runpy.run_path(str(SUPPORT / 'firmware_cache.py'))
        blob = b'synthetic'
        path = self.inputs / 'WCN7860/test.bin'
        path.parent.mkdir()
        path.write_bytes(blob)
        pin = dict(name='test.bin', path='WCN7860/test.bin', size=len(blob), sha256=SHA(blob))
        with patch.dict(wifi['firmware_entries'].__globals__, board=lambda: {'firmware': [pin]}):
            self.assertEqual(list(wifi['firmware_entries'](self.inputs)), [(path, 'Library/Firmware/' + pin['path'])])
        (self.repo / 'pins').mkdir()
        (self.repo / 'pins/prebuilt-exclusions.lock.toml').write_text(
            f'[[file]]\npath="{pin["path"]}"\nsize={len(blob)}\nsha256="{SHA(blob)}"\n')
        with patch.dict(cache['stage_esp'].__globals__, pins=lambda: [pin]):
            cache['stage_esp'](self.inputs, self.output)
            current = self.output / 'EFI/DARWIN/firmware/current'
            self.assertEqual((current / pin['path']).read_bytes(), blob)
            self.assertTrue((current / 'COMPLETE').is_file())
            for _ in range(2):
                cache['stage_esp'](self.inputs, self.output)
                self.assertEqual((current.parent / 'previous' / pin['path']).read_bytes(), blob)
            path.write_bytes(b'bad')
            with self.assertRaises(ValueError):
                cache['stage_esp'](self.inputs, self.output)
            self.assertEqual((current / pin['path']).read_bytes(), blob)


if __name__ == '__main__':
    unittest.main()
