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
        # Even a staged Data tree under the output must leave public archives byte-identical.
        with tempfile.TemporaryDirectory(dir=self.output) as data:
            assets = Path(data) / 'private/var/piano/fingerprint'
            assets.mkdir(parents=True)
            for name in ('cap-s-2.bin', 'mistouch.bin', 'fingerprint_version', 'gfpia.mdt'):
                (assets / name).write_bytes(b'private fixture ' + name.encode())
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

    def test_private_key_in_embedded_archive(self):
        name = 'Info.plist'
        self.layout['boot'] = {name: 0o644}
        for kind in ('RSA', 'EC', 'OPENSSH'):
            data = plistlib.dumps({'note': f'-----BEGIN {kind} PRIVATE KEY-----\n' + 'A' * 24})
            blob = P['_compress'](P['_tar']({name: (0o644, data)}))
            self.resign(archive=blob, originals={name: [SHA(data), []]})
            files = P['read_dist'](self.dist)
            members = {A['BUNDLE'] + key: value for key, value in files.items()}
            members.update({A['BUNDLE'][:-1]: b'', A['PIN']: files[SUM], A['IDENTITY']: P['_json'](self.ident)})
            with self.subTest(kind=kind, audit='release'), self.assertRaisesRegex(ValueError, 'Info[.]plist: private key'):
                P['verify_files'](files, self.build)
            with self.subTest(kind=kind, audit='embedded'), patch.object(runpy, 'run_path', return_value=P):
                with self.assertRaisesRegex(ValueError, 'Info[.]plist: private key'):
                    A['_ram_bundle'](members)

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


class Arm64BundleTests(Temporary):
    def setUp(self):
        super().setUp()
        self.root = self.root.resolve()
        self.ab = runpy.run_path(str(SUPPORT / 'arm64_bundle.py'))
        self.g = self.ab['assemble'].__globals__
        self.installer_build = runpy.run_path(str(ROOT / 'tools/installer-build'))
        self._export_seq = 0
        self.proj, self.port, self.inp, self.work = [self.root / n for n in ('project', 'port', 'input', 'work')]
        for path in (self.proj, self.port, self.inp, self.work):
            path.mkdir()
        self.build_link = self.root / 'build'
        self.build_link.symlink_to(self.work / 'build')
        self.identity = dict(schema=1, board='piano', profile='esp-persistent', keyless=True, vendor_firmware=False,
                             project='counhopig/xiaomipad-8pro-macos-linux',
                             version=(ROOT / 'VERSION').read_text(encoding='utf-8').strip(), commit='a' * 40,
                             components={})
        self.enterContext(patch.dict(self.g, PROJECT=self.proj, PORT=self.port, INPUT=self.inp,
                                     WORK=self.work, BUILD_LINK=self.build_link))

    def test_contract_rejects_invalid_inputs_and_env(self):
        import platform
        valid = ('0' * 64, '1' * 64, '2' * 64, 100000, 16)
        with patch.object(sys, 'platform', 'linux'), patch.object(platform, 'machine', return_value='aarch64'), \
                patch.dict(os.environ, {}, clear=True), patch.object(subprocess, 'check_output', return_value=''):
            self.ab['_check_contract'](*valid)
            self.assertEqual((os.environ['BOARD'], os.environ['PYTHONDONTWRITEBYTECODE']), ('piano', '1'))
        for plat, arch in (('darwin', 'aarch64'), ('linux', 'x86_64')):
            with patch.object(sys, 'platform', plat), patch.object(platform, 'machine', return_value=arch), \
                    patch.dict(os.environ, {}, clear=True), self.assertRaisesRegex(ValueError, 'native Linux arm64'):
                self.ab['_check_contract'](*valid)
        with patch.object(sys, 'platform', 'linux'), patch.object(platform, 'machine', return_value='aarch64'), \
                patch.object(subprocess, 'check_output', return_value=''):
            for idx, bad, label in ((0, 'short', 'sums_sha256'), (1, 'A' * 64, 'manifest_sha256'),
                                    (2, 123, 'disk_sha256'), (2, None, 'disk_sha256'),
                                    (3, 0, 'disk_sectors'), (3, True, 'disk_sectors'),
                                    (4, -1, 'android_gib'), (4, False, 'android_gib')):
                args = [*valid[:idx], bad, *valid[idx + 1:]]
                with patch.dict(os.environ, {}, clear=True), self.assertRaisesRegex(ValueError, f'invalid {label}'):
                    self.ab['_check_contract'](*args)
            with patch.dict(os.environ, {}, clear=True), self.assertRaisesRegex(ValueError, 'invalid disk_sha256'):
                self.ab['assemble'](sums_sha256=valid[0], manifest_sha256=valid[1], disk_sha256=None,
                                    disk_sectors=valid[3], android_gib=valid[4])
            self.assertEqual(list(self.work.iterdir()), [])
            for env, pat in (({'PROJECT_REVISION': 'deadbeef'}, 'PROJECT_REVISION'), ({'BOARD': 'other'}, 'BOARD')):
                with patch.dict(os.environ, env, clear=True), self.assertRaisesRegex(ValueError, pat):
                    self.ab['_check_contract'](*valid)
            with patch.dict(os.environ, {}, clear=True), \
                    patch.object(subprocess, 'check_output', return_value=' M VERSION\n'), \
                    self.assertRaisesRegex(ValueError, 'clean'):
                self.ab['_check_contract'](*valid)
            self.build_link.unlink()
            self.build_link.symlink_to(self.work / 'other')
            with patch.dict(os.environ, {}, clear=True), self.assertRaisesRegex(ValueError, '/build must symlink'):
                self.ab['_check_contract'](*valid)
            self.build_link.unlink()
            self.build_link.symlink_to(self.work / 'build')
            (self.work / 'bundle').mkdir()
            with patch.dict(os.environ, {}, clear=True), self.assertRaisesRegex(ValueError, '/work'):
                self.ab['_check_contract'](*valid)

    def _write_installer_inputs(self, initramfs, *, overrides=None, drop=()):
        self._export_seq += 1
        export_dir = self.root / f'installer-export-{self._export_seq}'
        export_dir.mkdir()
        kernel = bytearray(64)
        kernel[:2], kernel[16:24], kernel[56:60] = b'MZ', (64).to_bytes(8, 'little'), b'ARM\x64'
        dtb = struct.pack('>II', 0xd00dfeed, 40) + bytes(32)
        cmdline = f'piano.installer=1 piano.initrd_sha256={SHA(initramfs)}'.encode()
        hdr = bytearray(4096)
        hdr[:8], hdr[64:64 + len(cmdline)] = b'ANDROID!', cmdline
        struct.pack_into('<I4xI16xII', hdr, 8, len(kernel), len(initramfs), 4096, 2)
        struct.pack_into('<II', hdr, 1644, 1660, len(dtb))
        pad = lambda b: b + bytes((-len(b)) % 4096)
        image = bytes(hdr) + pad(bytes(kernel)) + pad(initramfs) + pad(dtb)
        parts = {'Image': bytes(kernel), 'initramfs.img': initramfs, 'piano.dtb': dtb, 'cmdline': cmdline + b'\n'}
        with redirect_stdout(io.StringIO()):
            self.installer_build['exports'](export_dir, 900, create=True)(image, image, len(kernel), parts)
        raw = (export_dir / 'installer-manifest.json').read_bytes()
        if overrides or drop:
            doc = json.loads(raw)
            doc.update(overrides or {})
            for key in drop:
                doc.pop(key, None)
            raw = P['_json'](doc)
        (self.inp / 'installer.img').write_bytes(image)
        (self.inp / 'installer-manifest.json').write_bytes(raw)
        return image, SHA(raw)

    def _newc_xz(self, members):
        import lzma
        self._export_seq += 1
        tree = self.root / f'initramfs-{self._export_seq}'
        for rel, data in members.items():
            path = tree / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        cpio_path = self.root / f'initramfs-{self._export_seq}.cpio'
        self.installer_build['newc'](tree, cpio_path)
        return lzma.compress(cpio_path.read_bytes(), format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC32)

    def _write_bundle(self, bundle, rel_mod, captured_fw, fw_blobs, *, disk_bytes=64 << 20, store_bytes=32 << 20,
                      disk_sectors=100000, android_gib=16, packed_sha=None, root_code_sha=None,
                      installer_bytes=None, edit=None, edit_version=None, tamper=None):
        packed_sha = packed_sha or SHA(b'proj')
        root_code_sha = root_code_sha or SHA(b'root-code')
        roles = {'payload': 'BOOT.BIN', 'installer': 'installer.img', 'stage0': 'stage0.bin',
                 'uefi_esp': 'uefi-esp.img', 'uni_xnu_efi': 'UniXNU.efi', 'unixnu_toml': 'unixnu.toml',
                 'disk': 'disk.sparse', 'disk_header': 'disk-header.sparse', 'version': 'VERSION',
                 'esp': 'esp.fat', 'esp_firmware': 'esp-firmware.json',
                 'esp_firmware_00': 'esp-firmware-00.bin', 'esp_firmware_01': 'esp-firmware-01.bin'}
        fw_json = json.dumps(dict(schema=1, board='piano', files={e['path']: e['sha256'] for e in captured_fw},
                                  sizes={e['path']: e['size'] for e in captured_fw}), sort_keys=True).encode()
        version_doc = dict(version=self.identity['version'], disk_bytes=disk_bytes, root_code_sha256=root_code_sha,
                           project_sha256=packed_sha, esp_firmware_sha256=SHA(fw_json))
        ver = dict(version_doc)
        if edit_version:
            edit_version(ver)
        data_map = {n: f'body-{r}'.encode() for r, n in roles.items()}
        if installer_bytes is not None:
            data_map['installer.img'] = installer_bytes
        data_map.update({'VERSION': (json.dumps(ver, sort_keys=True) + '\n').encode(),
                         'esp-firmware.json': fw_json, 'esp-firmware-00.bin': fw_blobs[0][1],
                         'esp-firmware-01.bin': fw_blobs[1][1]})
        files = {}
        for role, name in roles.items():
            (bundle / name).write_bytes(data_map[name])
            files[role] = dict(name=name, bytes=len(data_map[name]), sha256=SHA(data_map[name]))
        install = dict(format=2, layout='android-macos', **version_doc, store_bytes=store_bytes, files=files)
        if edit:
            edit(install)
        (bundle / 'install.json').write_text(json.dumps(install), encoding='utf-8')
        rel_mod['write_release_manifest'](
            bundle, list(roles.values()), version=self.identity['version'], revision=self.identity['commit'][:12],
            board='piano', built_utc='2026-01-01T00:00:00Z', write_version=False,
            build_params=dict(layout='android-macos', disk_sectors=disk_sectors, disk_bytes=disk_bytes,
                              store_bytes=store_bytes, android_gib=android_gib))
        if tamper:
            (bundle / tamper).write_bytes(b'tampered')
        return files

    def test_verify_installer_identity_pins_and_xz(self):
        import lzma
        sums = ('0' * 64 + '  prebuilt-manifest.json\n').encode()
        (self.inp / 'dist').mkdir()
        (self.inp / 'dist' / SUM).write_bytes(sums)
        self_img = runpy.run_path(str(ROOT / 'boot/installer/installer-self-image'))
        valid_xz = lzma.compress(b'synthetic-cpio', format=lzma.FORMAT_XZ)
        scanner = b'\x7fELFsynthetic-scanner'
        base = {'opt/installer/release-identity.json': P['_json'](self.identity),
                'opt/installer/prebuilt.sha256': sums, 'opt/installer/bin/macho-inventory': scanner}
        seq = 0

        def invoke(initramfs=valid_xz, members=None, overrides=None, drop=(), pin=None):
            nonlocal seq
            seq += 1
            stage = self.root / f'stage-{seq}'
            stage.mkdir()
            image, manifest_sha = self._write_installer_inputs(initramfs, overrides=overrides, drop=drop)
            table = dict(base if members is None else members)
            def extract(_, member):
                if member not in table:
                    raise ValueError(f'missing initramfs member: {member}')
                return table[member]
            with patch.dict(self.g, _load=lambda rel: {'boot/installer/installer-self-image': self_img}[rel],
                            _cpio_extract=extract):
                return image, self.ab['_verify_installer'](self.identity, P, pin or manifest_sha, stage, sums)

        image, (inst_copy, inst_sha, scanner_path, scanner_sha) = invoke()
        self.assertEqual(set(json.loads((self.inp / 'installer-manifest.json').read_bytes())),
                         {'format', 'board', 'version', 'files'})
        self.assertEqual((inst_sha, inst_copy.read_bytes()), (SHA(image), image))
        self.assertEqual((scanner_sha, scanner_path.read_bytes()), (SHA(scanner), scanner))
        self.assertEqual(stat.S_IMODE(scanner_path.stat().st_mode), 0o755)
        image_c, (inst_c, inst_sha_c, _, _) = invoke(overrides={'commit': self.identity['commit']})
        self.assertEqual((inst_sha_c, inst_c.read_bytes()), (SHA(image_c), image_c))
        with self.assertRaisesRegex(ValueError, 'manifest SHA-256 mismatch'):
            invoke(pin='f' * 64)
        for overrides, drop in (({'commit': 'b' * 40}, ()), ({'commit': self.identity['commit'][:12]}, ()),
                                ({'commit': None}, ()), ({'commit': ''}, ()),
                                ({'revision': self.identity['commit'][:12]}, ()),
                                ({'version': '9.9.9'}, ()), ({'board': 'other'}, ())):
            with self.subTest(overrides=overrides, drop=drop), self.assertRaises(ValueError):
                invoke(overrides=overrides, drop=drop)
        with self.assertRaises((lzma.LZMAError, ValueError)):
            invoke(initramfs=b'not-an-xz-stream')
        with self.assertRaisesRegex(ValueError, 'xz'):
            invoke(initramfs=valid_xz + b'trailing')
        wrong_id = P['_json'](dict(self.identity, commit='b' * 40))
        same_prefix_id = P['_json'](dict(self.identity, commit=self.identity['commit'][:12] + 'b' * 28))
        no_commit_id = P['_json']({k: v for k, v in self.identity.items() if k != 'commit'})
        for case, bad in (('missing-id', {k: v for k, v in base.items() if k != 'opt/installer/release-identity.json'}),
                          ('wrong-id', {**base, 'opt/installer/release-identity.json': wrong_id}),
                          ('same-prefix-id', {**base, 'opt/installer/release-identity.json': same_prefix_id}),
                          ('no-commit-id', {**base, 'opt/installer/release-identity.json': no_commit_id}),
                          ('missing-sums', {k: v for k, v in base.items() if k != 'opt/installer/prebuilt.sha256'}),
                          ('wrong-sums', {**base, 'opt/installer/prebuilt.sha256': b'f' * 64 + b'  prebuilt-manifest.json\n'}),
                          ('missing-scanner', {k: v for k, v in base.items() if k != 'opt/installer/bin/macho-inventory'})):
            with self.subTest(case=case), self.assertRaises(ValueError):
                invoke(members=bad)

    def test_crosscheck_bundle_roles_firmware_and_digests(self):
        rel_mod = runpy.run_path(str(SUPPORT / 'release_manifest.py'))
        fw_mod = runpy.run_path(str(SUPPORT / 'firmware_cache.py'))
        fw_blobs = [('fw0.bin', b'fw00'), ('fw1.bin', b'fw11')]
        captured_fw = [dict(path=p, size=len(b), sha256=SHA(b)) for p, b in fw_blobs]
        fw_cache = dict(parse_inventory=fw_mod['parse_inventory'], pins=lambda: captured_fw)
        packed_sha, root_code_sha = SHA(b'proj'), SHA(b'root-code')
        disk_bytes, store_bytes, disk_sectors, android_gib = 64 << 20, 32 << 20, 100000, 16

        def check(tag, *, edit=None, edit_version=None, tamper=None, fw_arg=None):
            bundle = self.root / f'bundle-{tag}'
            bundle.mkdir()
            files = self._write_bundle(
                bundle, rel_mod, captured_fw, fw_blobs, disk_bytes=disk_bytes, store_bytes=store_bytes,
                disk_sectors=disk_sectors, android_gib=android_gib, packed_sha=packed_sha,
                root_code_sha=root_code_sha, edit=edit, edit_version=edit_version, tamper=tamper)
            with patch.dict(self.g, _load=lambda rel: {'tools/build-support/release_manifest.py': rel_mod}[rel]):
                self.ab['_crosscheck_bundle'](
                    bundle, self.identity, disk_bytes, store_bytes, disk_sectors, android_gib, packed_sha,
                    files['installer']['sha256'], captured_fw if fw_arg is None else fw_arg, fw_cache)

        check('ok')
        with self.assertRaises(ValueError):
            check('missing-role', edit=lambda d: d['files'].pop('stage0'))
        with self.assertRaises(ValueError):
            check('swapped-roles', edit=lambda d: d['files'].update(
                payload=d['files']['stage0'], stage0=d['files']['payload']))
        with self.assertRaises(ValueError):
            check('mismatched-root-code', edit=lambda d: d.update(root_code_sha256='f' * 64))
        with self.assertRaisesRegex(ValueError, 'firmware'):
            check('bad-fw', fw_arg=[dict(captured_fw[0], sha256='f' * 64), captured_fw[1]])
        with self.assertRaisesRegex(ValueError, 'digest|size|mismatch'):
            check('bad-install-sha', edit=lambda d: d['files']['stage0'].update(sha256='0' * 64))
        with self.assertRaisesRegex(ValueError, 'SHA-256|Size|mismatch'):
            check('tampered-disk', tamper='stage0.bin')
        for tag, ver_edit in (
            ('ver-no-fw', lambda d: d.pop('esp_firmware_sha256')),
            ('ver-bad-fw', lambda d: d.update(esp_firmware_sha256='f' * 64)),
            ('ver-bad-proj', lambda d: d.update(project_sha256='f' * 64)),
            ('ver-bad-disk', lambda d: d.update(disk_bytes=disk_bytes + 4096)),
            ('ver-bad-version', lambda d: d.update(version='9.9.9')),
            ('ver-extra-key', lambda d: d.update(extra=1)),
        ):
            with self.subTest(tag=tag), self.assertRaisesRegex(
                ValueError, 'VERSION mismatch in ' if tag == 'ver-bad-version' else r'install\.json/VERSION mismatch'
            ):
                check(tag, edit_version=ver_edit)

    def _write_apple_inputs(self, *, edit=None, extra=(), skip_files=()):
        import shutil
        apple_root = self.inp / 'apple'
        if apple_root.is_symlink():
            apple_root.unlink()
        elif apple_root.exists():
            shutil.rmtree(apple_root)
        apple_dir = apple_root / '26C62'
        apple_dir.mkdir(parents=True)
        specs = (
            ('OS', 'os.dmg.aea', 'os.dmg', b'synthetic-os-plain'),
            ('Cryptex1,SystemOS', 'sys.dmg.aea', 'sys.dmg', b'synthetic-syscryptex-plain'),
            ('Cryptex1,AppOS', 'app.dmg', None, b'synthetic-appcryptex'),
            ('StaticTrustCache', 'static.trustcache', None, b'synthetic-static-tc'),
            ('Cryptex1,SystemTrustCache', 'sys.trustcache', None, b'synthetic-sys-tc'),
            ('Cryptex1,AppTrustCache', 'app.trustcache', None, b'synthetic-app-tc'),
            ('KernelCache', 'kernelcache.release.mac17j', None, b'synthetic-kernelcache'),
        )
        members, files_map = [], {}
        for comp, fname, plain, data in specs:
            entry = dict(source='26C62', component=comp, file=fname, bytes=len(data), sha256=SHA(data))
            disk_name = plain or fname
            if plain:
                entry.update(bytes=len(data) + 8, sha256='0' * 64,
                             plain=plain, plain_bytes=len(data), plain_sha256=SHA(data))
            members.append(entry)
            files_map[comp] = (disk_name, data)
            if comp not in skip_files:
                (apple_dir / disk_name).write_bytes(data)
        members.extend([
            dict(source='26C62', component='DeviceTree', file='dt.im4p', bytes=4, sha256=SHA(b'dt00')),
            dict(source='25A00', component='OS', file='old.aea', bytes=12, sha256='1' * 64,
                 plain='old.dmg', plain_bytes=4, plain_sha256=SHA(b'old0')),
            *extra,
        ])
        if edit:
            edit(members)
        lines = []
        for m in members:
            lines.append('[[member]]')
            for k, v in m.items():
                lines.append(f'{k} = {json.dumps(v) if isinstance(v, str) else v}')
        (self.proj / 'pins').mkdir(exist_ok=True)
        (self.proj / 'pins/apple.lock.toml').write_text('\n'.join(lines) + '\n', encoding='utf-8')
        return apple_dir, files_map

    def _write_seeding_files(self, *, mismatch=None, missing=None):
        for root in (self.proj, self.port):
            img = root / 'image'
            img.mkdir(exist_ok=True)
            for name in ('seed_settings.py', 'disabled-jobs', 'data-template.sh', 'system-cryptex.sh'):
                path = img / name
                if root == self.port and name == missing:
                    path.unlink(missing_ok=True)
                    continue
                body = f'# {name} mismatch\n' if (root == self.port and name == mismatch) else f'# {name}\n'
                path.write_text(body, encoding='utf-8')

    def _write_board(self, preboot_uuid='0BAB6062-B9B4-4F63-BA6D-B774C1509568', *, raw=None, missing=False):
        board_file = self.proj / 'boards/piano/board.toml'
        if missing:
            board_file.unlink(missing_ok=True)
            return
        board_file.parent.mkdir(parents=True, exist_ok=True)
        body = raw if raw is not None else (
            f'[adt.chosen.string]\nowner-preboot-uuid = "{preboot_uuid}"\n'
            '[adt.defaults.u32]\nsleep-disabled = 1\n'
        )
        board_file.write_text(body, encoding='utf-8')

    def test_assemble_publishes_with_real_installer_exports_and_gnu_cpio(self):
        import platform, shutil
        from types import SimpleNamespace
        if sys.platform != 'linux':
            self.skipTest('requires Linux GNU cpio')
        try:
            if 'GNU cpio' not in subprocess.check_output(['cpio', '--version'], text=True, stderr=subprocess.STDOUT):
                self.skipTest('requires Linux GNU cpio')
        except (OSError, subprocess.CalledProcessError):
            self.skipTest('requires Linux GNU cpio')

        rel_mod = runpy.run_path(str(SUPPORT / 'release_manifest.py'))
        fw_mod = runpy.run_path(str(SUPPORT / 'firmware_cache.py'))
        self_img = runpy.run_path(str(ROOT / 'boot/installer/installer-self-image'))
        proj_id = runpy.run_path(str(ROOT / 'tools/project_identity.py'))
        fw_blobs = [('fw0.bin', b'fw00'), ('fw1.bin', b'fw11')]
        captured_fw = [dict(path=p, size=len(b), sha256=SHA(b)) for p, b in fw_blobs]
        sums = ('0' * 64 + '  prebuilt-manifest.json\n').encode()
        scanner = b'\x7fELFsynthetic-scanner'
        dc = b'desktop-collection-fixture'
        (self.proj / 'VERSION').write_text(self.identity['version'] + '\n', encoding='utf-8')
        (self.proj / 'pins').mkdir()
        (self.proj / 'pins/apple.lock.toml').write_text('member = []\n', encoding='utf-8')
        (self.inp / 'dist').mkdir()
        (self.inp / 'dist' / SUM).write_bytes(sums)
        (self.inp / 'desktop_collection.bin').write_bytes(dc)
        recipe_calls, project_profiles, base_kc_calls, apple_bundle_calls = [], [], [], []
        populate_calls, check_calls, scan_layouts, boot_layouts = [], [], [], []
        vol_tools_obj = object()
        checked_layout = {'checked': True}

        def hydrate(dist, p_in, build_out, helpers, *a, **k):
            (build_out / 'builder').mkdir(parents=True, exist_ok=True)
            (build_out / 'UniXNU.efi').write_bytes(b'unixnu')
            (build_out / 'stage0.bin').write_bytes(b'stage0')

        def desktop_recipe(build_out, recipe_path, desktop_dir, **kw):
            self.assertTrue(Path(recipe_path).is_file())
            empty_text = Path(recipe_path).read_text(encoding='utf-8')
            desktop_dir.mkdir(parents=True, exist_ok=True)
            profile = desktop_dir / 'desktop.toml'
            profile.write_text(
                'project_mounts = []\n\n[settings]\n\n'
                '[[file]]\nvolume = "Data"\nsource = "sentinel.dat"\npath = "opt/piano/sentinel"\nmode = 420\n',
                encoding='utf-8')
            recipe_calls.append({'empty': empty_text, 'profile': profile})
            return profile

        def project_image(vol_tools, profile, project_dir):
            project_profiles.append(profile)
            packed = project_dir / 'project.img'
            packed.write_bytes(b'proj')
            return packed

        def boot_files(build, build_out, work_disk, inv_path, seed, trust, packed, disk_layout, boot_dir):
            boot_layouts.append(disk_layout)
            boot_dir.mkdir(parents=True, exist_ok=True)
            payload, uefi = boot_dir / 'BOOT.BIN', boot_dir / 'uefi-esp.img'
            payload.write_bytes(b'boot')
            uefi.write_bytes(b'uefi')
            return payload, uefi

        def scan(work_disk, seed, inv_dir, scanner_path, **kw):
            scan_layouts.append(kw.get('layout'))
            (inv_dir / 'root-inventory.json').write_text('{}', encoding='utf-8')
            return {'records': []}

        def prep_disk(sd, bv, tg, vol_tools, expected_bytes, disk_sha, scan_dir):
            disk = scan_dir / 'disk.img'
            disk.write_bytes(b'disk')
            return disk, {}

        preboot_uuid = '0BAB6062-B9B4-4F63-BA6D-B774C1509568'
        apfs_vm = SimpleNamespace(Arm64VolumeTools=lambda *a: vol_tools_obj, Arm64InventoryTools=lambda *a: object())
        trust_gate = SimpleNamespace(scan=scan, make_trust=lambda *a: b'tc', gate=lambda *a, **k: True)
        system_disk = SimpleNamespace(empty_seed=lambda p, *a: p.write_bytes(b'seed'))
        build_volumes = SimpleNamespace(UUID={'Preboot': preboot_uuid})
        fw_cache = {**fw_mod, 'pins': lambda: captured_fw, 'bundle_inventory': lambda *a, **k: captured_fw,
                    'stage_esp': lambda *a, **k: None, 'resolve': lambda *a, **k: captured_fw}
        mods = {
            'tools/build': {'PIN': {'desktop_collection': {'build': '26C62', 'member': 'kernelcache.release.mac17j',
                                                           'sha256': SHA(dc)}},
                            '_prebuilt_helpers': lambda: {}},
            'tools/build-support/tablet.py': {'desktop_dir': lambda b: b / 'desktop',
                                              'project_image': project_image, 'boot_files': boot_files},
            'tools/build-support/prebuilt.py': {**P, '_identity': lambda _: self.identity, 'hydrate': hydrate},
            'tools/build-support/desktop.py': {'desktop_recipe': desktop_recipe},
            'tools/build-support/firmware_cache.py': fw_cache,
            'tools/installer/layout.py': {'disk_capacity_mib': lambda *a, **k: 64, 'macos_bytes': lambda *a, **k: 32 << 20},
            'image/apple_trust.py': {'apple_bundle': lambda cache_dir, members: (apple_bundle_calls.append((cache_dir, members)), b'apple')[1]},
            'tools/project_identity.py': proj_id,
            'boot/installer/installer-self-image': self_img,
            'tools/build-support/release_manifest.py': rel_mod,
        }
        orig_run = subprocess.run

        def dispatch_run(cmd, *a, **kw):
            if cmd and cmd[0] in ('cpio', 'cp'):
                return orig_run(cmd, *a, **kw)
            name = Path(cmd[1]).name if len(cmd) > 1 else ''
            if name == 'collection.py':
                return subprocess.CompletedProcess(cmd, 0)
            if name == 'installer-pack':
                out_dir = Path(cmd[cmd.index('--output') + 1])
                inst_arg = Path(cmd[cmd.index('--installer-image') + 1])
                out_dir.mkdir(parents=True, exist_ok=True)
                self._write_bundle(out_dir, rel_mod, captured_fw, fw_blobs, installer_bytes=inst_arg.read_bytes())
                return subprocess.CompletedProcess(cmd, 0)
            raise AssertionError(f'unexpected subprocess command: {cmd}')

        def run_assemble(members, *, from_apple=False, extra_globals=None):
            image, manifest_sha = self._write_installer_inputs(self._newc_xz(members))
            g_patch = dict(_load=lambda rel: mods[rel],
                           _load_port_modules=lambda: (apfs_vm, trust_gate, system_disk, build_volumes),
                           _prepare_disk=prep_disk)
            g_patch.update(extra_globals or {})
            with patch.object(sys, 'platform', 'linux'), patch.object(platform, 'machine', return_value='aarch64'), \
                    patch.dict(os.environ, {'PATH': os.environ.get('PATH', '')}, clear=True), \
                    patch.object(subprocess, 'check_output', return_value=''), \
                    patch.object(subprocess, 'run', side_effect=dispatch_run), \
                    patch.dict(self.g, **g_patch):
                if from_apple:
                    return image, self.ab['assemble_from_apple'](
                        sums_sha256=SHA(sums), manifest_sha256=manifest_sha, disk_sectors=100000, android_gib=16)
                return image, self.ab['assemble'](sums_sha256=SHA(sums), manifest_sha256=manifest_sha,
                                                   disk_sha256='2' * 64, disk_sectors=100000, android_gib=16)

        base = {'opt/installer/release-identity.json': P['_json'](self.identity),
                'opt/installer/prebuilt.sha256': sums, 'opt/installer/bin/macho-inventory': scanner}
        image, published = run_assemble(base)
        self.assertEqual(published, self.work / 'bundle')
        self.assertEqual((published / 'installer.img').read_bytes(), image)
        self.assertEqual(set(json.loads((self.inp / 'installer-manifest.json').read_bytes())),
                         {'format', 'board', 'version', 'files'})
        self.assertEqual({p.name for p in self.work.iterdir()}, {'bundle'})
        shutil.rmtree(published)

        bad_id = P['_json'](dict(self.identity, commit=self.identity['commit'][:12] + 'b' * 28))
        for case, bad, pat in (
            ('bad-inner-identity', {**base, 'opt/installer/release-identity.json': bad_id}, 'installer identity mismatch'),
            ('missing-sums', {k: v for k, v in base.items() if k != 'opt/installer/prebuilt.sha256'}, 'missing initramfs member'),
        ):
            with self.subTest(case=case), self.assertRaisesRegex(ValueError, pat):
                run_assemble(bad)
            self.assertFalse((self.work / 'bundle').exists())
            self.assertEqual(list(self.work.iterdir()), [])

        # Exercise assemble_from_apple with the same real installer/cpio/manifest fixtures and no disk.img or desktop_collection.bin.
        (self.inp / 'desktop_collection.bin').unlink()
        self.assertFalse((self.inp / 'disk.img').exists())
        self.assertFalse((self.inp / 'desktop_collection.bin').exists())
        apple_dir, files_map = self._write_apple_inputs()
        apple_before = {p.name: p.read_bytes() for p in apple_dir.iterdir()}
        self._write_seeding_files()
        self._write_board(preboot_uuid)
        (self.port / 'boards/piano').mkdir(parents=True, exist_ok=True)
        (self.port / 'boards/piano/board.toml').write_text(
            f'[adt.chosen.string]\nowner-preboot-uuid = "{preboot_uuid}"\n[adt.defaults.u32]\nsleep-disabled = 0\n',
            encoding='utf-8')
        for seq_list in (recipe_calls, project_profiles, base_kc_calls, apple_bundle_calls,
                         populate_calls, check_calls, scan_layouts, boot_layouts):
            seq_list.clear()

        def populate_system(tools, disk, size, image_fn, recipe, in_system, tmp=None, grown=None):
            self.assertIs(tools, vol_tools_obj)
            self.assertFalse(Path(disk).exists())
            self.assertEqual(size, 64 << 20)
            self.assertIs(in_system, False)
            self.assertIsNone(grown)
            self.assertTrue(tmp is not None and Path(tmp).is_dir() and Path(tmp) != Path(disk).parent)
            self.assertEqual(recipe.get('base'), recipe_calls[-1]['profile'].parent)
            self.assertEqual(recipe.get('settings'), {})
            self.assertEqual(recipe.get('file'), [
                {'volume': 'Data', 'source': 'sentinel.dat', 'path': 'opt/piano/sentinel', 'mode': 420},
            ])
            for comp in ('OS', 'Cryptex1,SystemOS', 'Cryptex1,AppOS'):
                staged = Path(image_fn(comp))
                self.assertTrue(staged.is_relative_to(self.work) and not staged.is_relative_to(self.inp))
                self.assertEqual(staged.read_bytes(), files_map[comp][1])
            Path(disk).write_bytes(b'populated-disk')
            populate_calls.append(Path(disk))
            return {'initial': True}

        def check_disk(sd, bv, tg, vt, expected_bytes, disk):
            self.assertIs(vt, vol_tools_obj)
            self.assertEqual((expected_bytes, Path(disk).read_bytes()), (64 << 20, b'populated-disk'))
            check_calls.append(Path(disk))
            return checked_layout

        def base_collection(kernelcache, build_out):
            kc = Path(kernelcache)
            self.assertTrue(kc.is_relative_to(self.work) and not kc.is_relative_to(self.inp))
            self.assertEqual(kc.read_bytes(), files_map['KernelCache'][1])
            base_kc_calls.append(kc)
            target = Path(build_out) / 'driver-inputs/desktop_collection.bin'
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(dc)

        def apple_bundle_staged(cache_dir, members):
            cdir = Path(cache_dir)
            self.assertTrue(cdir.is_relative_to(self.work) and cdir != apple_dir)
            by_comp = {m['component']: m for m in members}
            for comp in ('StaticTrustCache', 'Cryptex1,SystemTrustCache', 'Cryptex1,AppTrustCache'):
                self.assertIn(comp, by_comp)
                self.assertEqual((cdir / by_comp[comp]['file']).read_bytes(), files_map[comp][1])
            apple_bundle_calls.append(cdir)
            return b'apple'

        def forbid_prep(*a, **k):
            raise AssertionError('legacy _prepare_disk must not run in assemble_from_apple')

        build_volumes._populate_system = populate_system
        mods['tools/build-support/tablet.py']['base_collection'] = base_collection
        mods['image/apple_trust.py']['apple_bundle'] = apple_bundle_staged
        apple_globals = dict(_prepare_disk=forbid_prep, _check_disk=check_disk)
        image_a, published_a = run_assemble(base, from_apple=True, extra_globals=apple_globals)
        self.assertEqual(published_a, self.work / 'bundle')
        self.assertEqual((published_a / 'installer.img').read_bytes(), image_a)
        self.assertEqual({p.name for p in self.work.iterdir()}, {'bundle'})
        self.assertEqual(len(recipe_calls), 1)
        self.assertEqual(recipe_calls[0]['empty'], '')
        self.assertEqual(project_profiles, [recipe_calls[0]['profile']])
        self.assertEqual((len(populate_calls), len(check_calls), len(base_kc_calls), len(apple_bundle_calls)), (1, 1, 1, 1))
        self.assertEqual((scan_layouts, boot_layouts), ([checked_layout], [checked_layout]))
        self.assertEqual({p.name: p.read_bytes() for p in apple_dir.iterdir()}, apple_before)
        self.assertFalse((self.inp / 'disk.img').exists())
        self.assertFalse((self.inp / 'desktop_collection.bin').exists())
        shutil.rmtree(published_a)

        with self.assertRaisesRegex(ValueError, 'installer identity mismatch'):
            run_assemble({**base, 'opt/installer/release-identity.json': bad_id}, from_apple=True, extra_globals=apple_globals)
        self.assertFalse((self.work / 'bundle').exists())
        self.assertEqual(list(self.work.iterdir()), [])

    def test_assemble_cleans_up_without_publishing_on_early_failure(self):
        import platform
        (self.proj / 'VERSION').write_text(self.identity['version'] + '\n', encoding='utf-8')
        (self.inp / 'dist').mkdir()
        sums = b'sums-fixture\n'
        (self.inp / 'dist' / SUM).write_bytes(sums)
        args = dict(sums_sha256=SHA(sums), manifest_sha256='1' * 64, disk_sha256='2' * 64,
                    disk_sectors=100000, android_gib=16)
        for phase, exc in (('hydrate', RuntimeError), ('verify_installer', ValueError)):
            with self.subTest(phase=phase):
                def hydrate(dist, p_in, build_out, helpers, *a, **k):
                    build_out.mkdir(parents=True, exist_ok=True)
                    (build_out / 'partial').write_bytes(b'tmp')
                    if phase == 'hydrate':
                        raise RuntimeError('hydrate boom')
                def verify_inst(identity, prebuilt, manifest_sha, stage, *a, **k):
                    (stage / 'partial-inst').write_bytes(b'tmp')
                    raise ValueError('installer boom')
                mods = {'build': {'PIN': {'desktop_collection': {'build': '26C62'}}, '_prebuilt_helpers': lambda: {}},
                        'tablet.py': {}, 'desktop.py': {}, 'apple_trust.py': {},
                        'prebuilt.py': {'SUMS_NAME': SUM, 'LIMITS': P['LIMITS'], '_identity': lambda _: self.identity, 'hydrate': hydrate},
                        'firmware_cache.py': {'bundle_inventory': lambda *a, **k: []},
                        'layout.py': {'disk_capacity_mib': lambda *a, **k: 64, 'macos_bytes': lambda *a, **k: 32 << 20},
                        'project_identity.py': {'version_parts': lambda v: (v, 'release')}}
                with patch.object(sys, 'platform', 'linux'), patch.object(platform, 'machine', return_value='aarch64'), \
                        patch.dict(os.environ, {}, clear=True), patch.object(subprocess, 'check_output', return_value=''), \
                        patch.dict(self.g, _load_port_modules=lambda: (None, None, None, None),
                                   _verify_installer=verify_inst), \
                        patch.object(runpy, 'run_path', side_effect=lambda p: mods[Path(p).name]), \
                        self.assertRaisesRegex(exc, 'boom'):
                    self.ab['assemble'](**args)
                self.assertFalse((self.work / 'bundle').exists())
                self.assertEqual(list(self.work.iterdir()), [])

    def test_prepare_disk_windows_validation_and_apfsck_cleanup(self):
        from types import SimpleNamespace
        gpt, isc_b, gap = b'G' * 512, b'I' * 512 + b'J' * 512, b'X' * 512
        main_b, gpt_bak = b'M' * 512 + b'N' * 512 + b'O' * 512, b'B' * 512
        raw = gpt + isc_b + gap + main_b + gpt_bak
        src = self.inp / 'disk.img'
        src.write_bytes(raw)
        uuids = {'iSCPreboot': 'u-ip', 'xART': 'u-xa', 'Data': 'u-da', 'Preboot': 'u-pr', 'VM': 'u-vm'}
        bv = SimpleNamespace(UUID=uuids)
        tg = SimpleNamespace(VOLUME_ROLES={'System': 0x1, 'Data': 0x40, 'Preboot': 0x10, 'VM': 0x8})
        vt = SimpleNamespace(ROLES={'P': 0x10, 'X': 0x40})
        tools = SimpleNamespace(mkapfs=lambda: Path('/tools/mkapfs'), apfsck=lambda: Path('/tools/apfsck'))
        seq, last = 0, {}

        def make_layout():
            return {
                'isc': {'offset': 512, 'size': 1024, 'volumes': [
                    {'role': 0x10, 'uuid': 'u-ip'}, {'role': 0x40, 'uuid': 'u-xa'}]},
                'main': {'offset': 2048, 'size': 1536, 'volumes': [
                    {'role': 0x1, 'uuid': 'u-sy', 'group': 'u-da'}, {'role': 0x40, 'uuid': 'u-da', 'group': 'u-da'},
                    {'role': 0x10, 'uuid': 'u-pr', 'group': None}, {'role': 0x8, 'uuid': 'u-vm', 'group': None}]},
            }

        def run_prep(*, gpt_spec=None, layout=None, cp_corrupt=False, second_exc=None):
            nonlocal seq
            seq += 1
            scan = self.root / f'scan-{seq}'
            scan.mkdir()
            lay = make_layout() if layout is None else layout
            sd = SimpleNamespace(
                ISC_VOLUMES={'iSCPreboot': 'P', 'xART': 'X'}, volume_tools=lambda: vt,
                gpt=lambda n: [(0, gpt), (3584, gpt_bak)] if gpt_spec is None else gpt_spec,
                volumes=lambda d, mk: lay)
            dd_calls, checked, windows = [], [], []
            last.update(scan=scan, dd=dd_calls, checked=checked, windows=windows)

            def fake_run(cmd, **kw):
                self.assertTrue(kw.get('check'))
                if cmd[0] == 'cp':
                    self.assertEqual(cmd[:3], ['cp', '--sparse=always', '--'])
                    data = Path(cmd[3]).read_bytes()
                    Path(cmd[4]).write_bytes(data[:-1] + b'Z' if cp_corrupt else data)
                elif cmd[0] == 'dd':
                    kv = dict(a.split('=', 1) for a in cmd[1:])
                    self.assertEqual((kv['bs'], kv['iflag'], kv['conv'], kv['status']),
                                     ('1048576', 'skip_bytes,count_bytes', 'sparse,excl', 'none'))
                    dst, skip, count = Path(kv['of']), int(kv['skip']), int(kv['count'])
                    self.assertFalse(dst.exists())
                    dd_calls.append((dst.name, skip, count))
                    dst.write_bytes(Path(kv['if']).read_bytes()[skip:skip + count])
                elif cmd[0] == str(tools.apfsck()):
                    self.assertEqual(kw.get('timeout'), 600)
                    win = Path(cmd[1])
                    checked.append((win.name, win.read_bytes()))
                    windows.append(win)
                    if second_exc is not None and len(checked) == 2:
                        raise second_exc
                else:
                    raise AssertionError(f'unexpected command: {cmd}')

            with patch.object(subprocess, 'run', side_effect=fake_run):
                return self.ab['_prepare_disk'](sd, bv, tg, tools, len(raw), SHA(raw), scan)

        work_disk, got_layout = run_prep()
        self.assertEqual((work_disk, work_disk.read_bytes(), got_layout), (last['scan'] / 'disk.img', raw, make_layout()))
        self.assertEqual(last['dd'], [('isc.img', 512, 1024), ('main.img', 2048, 1536)])
        self.assertEqual(last['checked'], [('isc.img', isc_b), ('main.img', main_b)])
        self.assertTrue(all(not w.exists() for w in last['windows']) and not list(last['scan'].glob('.apfsck-*')))
        direct_sd = SimpleNamespace(
            ISC_VOLUMES={'iSCPreboot': 'P', 'xART': 'X'}, volume_tools=lambda: vt,
            gpt=lambda n: [(0, gpt), (3584, gpt_bak)], volumes=lambda d, mk: make_layout())
        def direct_run(cmd, **kw):
            if cmd[0] == 'dd':
                kv = dict(a.split('=', 1) for a in cmd[1:])
                Path(kv['of']).write_bytes(Path(kv['if']).read_bytes()[int(kv['skip']):int(kv['skip']) + int(kv['count'])])
        with patch.object(subprocess, 'run', side_effect=direct_run):
            self.assertEqual(self.ab['_check_disk'](direct_sd, bv, tg, tools, len(raw), work_disk), make_layout())
        self.assertFalse(list(last['scan'].glob('.apfsck-*')))
        work_disk.write_bytes(b'mutated')
        self.assertEqual(src.read_bytes(), raw)
        with self.assertRaisesRegex(ValueError, 'digest'):
            run_prep(cp_corrupt=True)
        with self.assertRaisesRegex(ValueError, 'GPT mismatch'):
            run_prep(gpt_spec=[(0, gpt), (3584, b'Z' * 512)])
        bad_isc, bad_grp, bad_role = make_layout(), make_layout(), make_layout()
        bad_isc['isc']['volumes'][0]['role'] = 0x99
        bad_grp['main']['volumes'][0]['group'] = 'u-wrong'
        bad_role['main']['volumes'][3]['role'] = 0x99
        for lay, pat in ((bad_isc, 'iSC volume'), (bad_grp, 'main container'), (bad_role, 'main container')):
            with self.assertRaisesRegex(ValueError, pat):
                run_prep(layout=lay)
        for exc in (subprocess.CalledProcessError(1, ['apfsck']), subprocess.TimeoutExpired(['apfsck'], 600)):
            with self.assertRaises(type(exc)):
                run_prep(second_exc=exc)
            self.assertEqual([n for n, _ in last['checked']], ['isc.img', 'main.img'])
            self.assertTrue(all(not w.exists() for w in last['windows']) and not list(last['scan'].glob('.apfsck-*')))
        self.assertEqual(src.read_bytes(), raw)

    def test_stage_apple_selection_validation_and_isolation(self):
        import shutil
        seq = 0

        def next_stage():
            nonlocal seq
            seq += 1
            stage = self.root / f'apple-stage-{seq}'
            stage.mkdir()
            return stage

        apple_dir, files_map = self._write_apple_inputs()
        before = {p.name: p.read_bytes() for p in apple_dir.iterdir()}
        stage = next_stage()
        cache, images = self.ab['_stage_apple'](stage)
        self.assertTrue(cache.is_dir() and not cache.is_symlink() and cache.is_relative_to(stage) and cache != stage)
        self.assertEqual(set(images), set(files_map))
        for comp, (fname, data) in files_map.items():
            staged = images[comp]
            self.assertEqual((staged.parent, staged.name, staged.is_file(), staged.is_symlink(), staged.read_bytes()),
                             (cache, fname, True, False, data))
        self.assertEqual({p.name for p in cache.iterdir()}, {fname for fname, _ in files_map.values()})
        images['OS'].write_bytes(b'mutated-copy')
        self.assertEqual((apple_dir / files_map['OS'][0]).read_bytes(), files_map['OS'][1])
        self.assertEqual({p.name: p.read_bytes() for p in apple_dir.iterdir()}, before)

        # Never trust stamps; fresh copy + hash must reject modified input even with stamp files present.
        (apple_dir / 'COMPLETE').write_text('ok\n', encoding='utf-8')
        (apple_dir / '.staged').write_text('ok\n', encoding='utf-8')
        kc_name, kc_data = files_map['KernelCache']
        (apple_dir / kc_name).write_bytes(kc_data[:-1] + b'X')
        with self.assertRaisesRegex(ValueError, 'staged Apple input mismatch: KernelCache'):
            self.ab['_stage_apple'](next_stage())

        # Missing required component, wrong source, and duplicate component in apple.lock.toml.
        for case, edit, pat in (
            ('missing-os', lambda ms: ms.remove(next(m for m in ms if m['source'] == '26C62' and m['component'] == 'OS')), 'missing Apple pin components'),
            ('missing-kc', lambda ms: ms.remove(next(m for m in ms if m['source'] == '26C62' and m['component'] == 'KernelCache')), 'missing Apple pin components'),
            ('wrong-source', lambda ms: next(m for m in ms if m['source'] == '26C62' and m['component'] == 'KernelCache').update(source='99Z99'), 'missing Apple pin components'),
            ('dup-os', lambda ms: ms.append(dict(next(m for m in ms if m['source'] == '26C62' and m['component'] == 'OS'))), 'duplicate Apple pin component: OS'),
            ('dup-kc', lambda ms: ms.append(dict(next(m for m in ms if m['source'] == '26C62' and m['component'] == 'KernelCache'))), 'duplicate Apple pin component: KernelCache'),
        ):
            with self.subTest(case=case):
                self._write_apple_inputs(edit=edit)
                with self.assertRaisesRegex(ValueError, pat):
                    self.ab['_stage_apple'](next_stage())

        # Missing input files, wrong size (rejected before copying that member), wrong digest (plain and non-plain).
        for comp in ('OS', 'KernelCache'):
            with self.subTest(missing_file=comp):
                self._write_apple_inputs(skip_files=(comp,))
                with self.assertRaisesRegex(ValueError, f'missing Apple input: {comp}'):
                    self.ab['_stage_apple'](next_stage())
            with self.subTest(wrong_size=comp):
                adir, fmap = self._write_apple_inputs()
                (adir / fmap[comp][0]).write_bytes(fmap[comp][1] + b'x')
                orig_copy = shutil.copyfile
                def checked_copy(src, dst, *, bad=fmap[comp][0], label=comp):
                    if Path(src).name == bad:
                        self.fail(f'copied wrong-size Apple member before rejection: {label}')
                    return orig_copy(src, dst)
                with patch.object(shutil, 'copyfile', side_effect=checked_copy), \
                        self.assertRaisesRegex(ValueError, f'invalid Apple input file: {comp}'):
                    self.ab['_stage_apple'](next_stage())
            with self.subTest(wrong_digest=comp):
                adir, fmap = self._write_apple_inputs()
                (adir / fmap[comp][0]).write_bytes(fmap[comp][1][:-1] + b'!')
                with self.assertRaisesRegex(ValueError, f'staged Apple input mismatch: {comp}'):
                    self.ab['_stage_apple'](next_stage())

        # Unsafe names in lockfile for both file and plain fields.
        for comp, key in (('KernelCache', 'file'), ('OS', 'plain')):
            for bad in ('../escape', 'sub/name', '/abs/name', '..', '.', ''):
                with self.subTest(comp=comp, bad_name=bad):
                    self._write_apple_inputs(
                        edit=lambda ms, c=comp, k=key, b=bad: next(
                            m for m in ms if m['source'] == '26C62' and m['component'] == c).update({k: b}))
                    with self.assertRaisesRegex(ValueError, 'unsafe Apple member filename'):
                        self.ab['_stage_apple'](next_stage())

        # Non-regular file (directory in place of file).
        adir, fmap = self._write_apple_inputs()
        kc_path = adir / fmap['KernelCache'][0]
        kc_path.unlink()
        kc_path.mkdir()
        with self.assertRaisesRegex(ValueError, 'invalid Apple input file: KernelCache'):
            self.ab['_stage_apple'](next_stage())

        # Symlink path components: leaf file, build dir (26C62), and apple parent dir.
        adir, fmap = self._write_apple_inputs()
        real_kc = self.root / 'real-kc'
        real_kc.write_bytes(fmap['KernelCache'][1])
        (adir / fmap['KernelCache'][0]).unlink()
        (adir / fmap['KernelCache'][0]).symlink_to(real_kc)
        with self.assertRaisesRegex(ValueError, 'invalid Apple input file: KernelCache'):
            self.ab['_stage_apple'](next_stage())

        adir, _ = self._write_apple_inputs()
        real_build = self.root / 'real-26C62'
        shutil.move(str(adir), str(real_build))
        adir.symlink_to(real_build)
        with self.assertRaisesRegex(ValueError, 'invalid Apple input directory'):
            self.ab['_stage_apple'](next_stage())

        self._write_apple_inputs()
        real_apple = self.root / 'real-apple'
        shutil.move(str(self.inp / 'apple'), str(real_apple))
        (self.inp / 'apple').symlink_to(real_apple)
        with self.assertRaisesRegex(ValueError, 'invalid Apple input directory'):
            self.ab['_stage_apple'](next_stage())

        # Corrupt only the staged destination (same size), leaving the valid input untouched.
        adir, fmap = self._write_apple_inputs()
        kc_name, kc_data = fmap['KernelCache']
        orig_copy = shutil.copyfile
        def corrupt_staged(src, dst):
            orig_copy(src, dst)
            if Path(src).name == kc_name:
                Path(dst).write_bytes(kc_data[:-1] + (b'Y' if kc_data[-1:] != b'Y' else b'Z'))
        with patch.object(shutil, 'copyfile', side_effect=corrupt_staged), \
                self.assertRaisesRegex(ValueError, 'staged Apple input mismatch: KernelCache'):
            self.ab['_stage_apple'](next_stage())
        self.assertEqual((adir / kc_name).read_bytes(), kc_data)

    def test_assemble_from_apple_rejects_seeding_and_cleans_up_on_failures(self):
        import platform
        from types import SimpleNamespace
        (self.proj / 'VERSION').write_text(self.identity['version'] + '\n', encoding='utf-8')
        (self.inp / 'dist').mkdir()
        sums = b'sums-fixture\n'
        (self.inp / 'dist' / SUM).write_bytes(sums)
        dc = b'desktop-collection-fixture'
        preboot_uuid = '0BAB6062-B9B4-4F63-BA6D-B774C1509568'
        args = dict(sums_sha256=SHA(sums), manifest_sha256='1' * 64, disk_sectors=100000, android_gib=16)

        self._write_seeding_files()
        self._write_board(preboot_uuid)
        (self.port / 'boards/piano').mkdir(parents=True, exist_ok=True)
        (self.port / 'boards/piano/board.toml').write_text(
            f'[adt.chosen.string]\nowner-preboot-uuid = "{preboot_uuid}"\n[adt.defaults.u32]\nsleep-disabled = 0\n',
            encoding='utf-8')
        self.ab['_check_port_helpers'](SimpleNamespace(UUID={'Preboot': preboot_uuid}))

        omitted = object()
        pop_seen = []

        def run_case(*, mismatch=None, missing=None, board_raw=None, board_missing=False,
                     port_uuid=preboot_uuid, nonempty_settings=False, pop_exc=None,
                     check_exc=None, inst_exc=None, bad_dc=False, bad_id=False, mapped_root=omitted):
            pop_seen.clear()
            self._write_apple_inputs()
            self._write_seeding_files(mismatch=mismatch, missing=missing)
            self._write_board(preboot_uuid, raw=board_raw, missing=board_missing)
            self.assertFalse((self.inp / 'disk.img').exists())
            self.assertFalse((self.inp / 'desktop_collection.bin').exists())
            orig_stage = self.ab['_stage_apple']

            def hydrate(dist, p_in, build_out, helpers, *a, **k):
                if bad_id:
                    self.fail('progressed past release identity check')
                (build_out / 'builder').mkdir(parents=True, exist_ok=True)
                (build_out / 'UniXNU.efi').write_bytes(b'unixnu')
                (build_out / 'stage0.bin').write_bytes(b'stage0')

            def verify_inst(identity, prebuilt, manifest_sha, stage, *a, **k):
                if inst_exc is not None:
                    raise inst_exc
                inst, scanner = stage / 'installer.img', stage / 'macho-inventory'
                inst.write_bytes(b'inst')
                scanner.write_bytes(b'scan')
                return inst, SHA(b'inst'), scanner, SHA(b'scan')

            def stage_apple(stage):
                if inst_exc is not None:
                    self.fail('progressed past installer verification')
                if mismatch or missing or board_missing or board_raw is not None or port_uuid != preboot_uuid:
                    self.fail('progressed past port helper parity check')
                return orig_stage(stage)

            def desktop_recipe(build_out, recipe_path, desktop_dir, **kw):
                desktop_dir.mkdir(parents=True, exist_ok=True)
                profile = desktop_dir / 'desktop.toml'
                body = 'project_mounts = []\n\n[settings]\nuser = "alice"\n' if nonempty_settings else 'project_mounts = []\n\n[settings]\n'
                profile.write_text(body, encoding='utf-8')
                return profile

            def populate_system(tools, disk, size, image_fn, recipe, in_system, tmp=None, grown=None, *, mapped_root=omitted):
                pop_seen.append(mapped_root)
                if nonempty_settings:
                    self.fail('progressed past nonempty recipe settings check')
                if pop_exc is not None:
                    raise pop_exc
                Path(disk).write_bytes(b'populated')
                return {'initial': True}

            def check_disk(sd, bv, tg, vt, expected_bytes, disk):
                if pop_exc is not None:
                    self.fail('progressed past populate failure')
                if check_exc is not None:
                    raise check_exc
                return {'checked': True}

            def base_collection(kc, build_out):
                target = Path(build_out) / 'driver-inputs/desktop_collection.bin'
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(b'wrong-dc' if bad_dc else dc)

            def project_image(vt, profile, project_dir):
                if check_exc is not None:
                    self.fail('progressed past disk checker failure')
                packed = project_dir / 'project.img'
                packed.write_bytes(b'proj')
                return packed

            def scan(work_disk, seed, inv_dir, scanner_path, **kw):
                (inv_dir / 'root-inventory.json').write_text('{}', encoding='utf-8')
                return {'records': []}

            ident = dict(self.identity, board='other') if bad_id else self.identity
            apfs_vm = SimpleNamespace(Arm64VolumeTools=lambda *a: object(), Arm64InventoryTools=lambda *a: object())
            trust_gate = SimpleNamespace(scan=scan, make_trust=lambda *a: b'tc', gate=lambda *a, **k: True)
            system_disk = SimpleNamespace(empty_seed=lambda p, *a: p.write_bytes(b'seed'))
            build_volumes = SimpleNamespace(
                _populate_system=populate_system,
                UUID={} if port_uuid is None else {'Preboot': port_uuid},
            )
            mods = {
                'tools/build': {'PIN': {'desktop_collection': {'build': '26C62', 'member': 'kernelcache.release.mac17j',
                                                               'sha256': SHA(dc)}},
                                '_prebuilt_helpers': lambda: {}},
                'tools/build-support/tablet.py': {'desktop_dir': lambda b: b / 'desktop',
                                                  'base_collection': base_collection,
                                                  'project_image': project_image, 'boot_files': lambda *a: (None, None)},
                'tools/build-support/prebuilt.py': {'SUMS_NAME': SUM, 'LIMITS': P['LIMITS'],
                                                    '_identity': lambda _: ident, 'hydrate': hydrate},
                'tools/build-support/desktop.py': {'desktop_recipe': desktop_recipe},
                'tools/build-support/firmware_cache.py': {'bundle_inventory': lambda *a, **k: []},
                'tools/installer/layout.py': {'disk_capacity_mib': lambda *a, **k: 64, 'macos_bytes': lambda *a, **k: 32 << 20},
                'image/apple_trust.py': {'apple_bundle': lambda *a: b'apple'},
                'tools/project_identity.py': {'version_parts': lambda v: (v, 'release')},
            }
            with patch.object(sys, 'platform', 'linux'), patch.object(platform, 'machine', return_value='aarch64'), \
                    patch.dict(os.environ, {'PATH': os.environ.get('PATH', '')}, clear=True), \
                    patch.object(subprocess, 'check_output', return_value=''), \
                    patch.object(subprocess, 'run', side_effect=lambda cmd, *a, **kw: self.fail(f'progressed past decompressed KC check: {cmd}')), \
                    patch.dict(self.g, _load=lambda rel: mods[rel],
                               _load_port_modules=lambda: (apfs_vm, trust_gate, system_disk, build_volumes),
                               _verify_installer=verify_inst, _stage_apple=stage_apple, _check_disk=check_disk,
                               _prepare_disk=lambda *a, **k: (_ for _ in ()).throw(AssertionError('legacy _prepare_disk'))):
                if mapped_root is omitted:
                    self.ab['assemble_from_apple'](**args)
                else:
                    self.ab['assemble_from_apple'](**args, mapped_root=mapped_root)

        cases = (
            ('mismatch-seed', dict(mismatch='seed_settings.py'), ValueError, 'port helper mismatch: image/seed_settings.py'),
            ('mismatch-disabled-jobs', dict(mismatch='disabled-jobs'), ValueError, 'port helper mismatch: image/disabled-jobs'),
            ('mismatch-data-template', dict(mismatch='data-template.sh'), ValueError, 'port helper mismatch: image/data-template.sh'),
            ('mismatch-system-cryptex', dict(mismatch='system-cryptex.sh'), ValueError, 'port helper mismatch: image/system-cryptex.sh'),
            ('missing-seed', dict(missing='seed_settings.py'), ValueError, 'port helper mismatch: image/seed_settings.py'),
            ('missing-disabled-jobs', dict(missing='disabled-jobs'), ValueError, 'port helper mismatch: image/disabled-jobs'),
            ('missing-data-template', dict(missing='data-template.sh'), ValueError, 'port helper mismatch: image/data-template.sh'),
            ('missing-system-cryptex', dict(missing='system-cryptex.sh'), ValueError, 'port helper mismatch: image/system-cryptex.sh'),
            ('board-uuid-mismatch', dict(port_uuid='11111111-2222-3333-4444-555555555555'), ValueError, 'port Preboot UUID mismatch'),
            ('board-missing', dict(board_missing=True), ValueError, 'missing or invalid piano board.toml'),
            ('board-invalid-uuid', dict(board_raw='[adt.chosen.string]\nowner-preboot-uuid = "not-a-uuid"\n'), ValueError, 'port Preboot UUID mismatch'),
            ('port-missing-uuid', dict(port_uuid=None), ValueError, 'port Preboot UUID mismatch'),
            ('nonempty-settings', dict(nonempty_settings=True), ValueError, 'empty recipe must not set account or settings'),
            ('populate-failure', dict(pop_exc=RuntimeError('populate boom')), RuntimeError, 'populate boom'),
            ('populate-failure-mapped-root', dict(mapped_root=True, pop_exc=RuntimeError('populate boom')), RuntimeError, 'populate boom'),
            ('checker-failure', dict(check_exc=ValueError('check boom')), ValueError, 'check boom'),
            ('installer-identity-failure', dict(inst_exc=ValueError('installer identity mismatch')), ValueError, 'installer identity mismatch'),
            ('release-identity-failure', dict(bad_id=True), ValueError, 'invalid release identity'),
            ('desktop-collection-digest', dict(bad_dc=True), ValueError, 'staged desktop_collection.bin mismatch'),
        )
        for name, kw, exc, pat in cases:
            with self.subTest(case=name):
                with self.assertRaisesRegex(exc, pat):
                    run_case(**kw)
                if 'pop_exc' in kw:
                    self.assertEqual(len(pop_seen), 1, name)
                    self.assertIs(pop_seen[0], kw.get('mapped_root', omitted), name)
                self.assertFalse((self.work / 'bundle').exists())
                self.assertEqual(list(self.work.iterdir()), [])


class Arm64CliTests(Temporary):
    REAL_LINUX = sys.platform == 'linux'

    def setUp(self):
        super().setUp()
        self.root = self.root.resolve()
        self.output, self.inputs = self.root / 'out', self.root / 'inputs'
        self.dist, self.release, self.ext_fw = self.root / 'dist', self.root / 'release', self.root / 'ext-fw'
        for p in (self.dist, self.release / '.git', self.ext_fw,
                  self.inputs / 'kit', self.inputs / 'apple/26C62', self.inputs / 'piano-firmware'):
            p.mkdir(parents=True, exist_ok=True)
        (self.inputs / 'installer.img').write_bytes(b'installer')
        (self.inputs / 'installer-manifest.json').write_bytes(b'{}')
        self.sums_pin, self.manifest_pin = SHA(b'arm64-cli-sums-pin'), SHA(b'arm64-cli-manifest-pin')
        self.sectors, self.android_gib = 124649472, 16
        self.build = runpy.run_path(str(ROOT / 'tools/build'))
        self.cli = runpy.run_path(str(SUPPORT / 'arm64_cli.py'))

    def _argv(self, extra=(), **kw):
        argv = ['tools/build', 'bundle', '--layout', kw.get('layout', 'android-macos'),
                '--inputs', str(kw.get('inputs', self.inputs)), '--output', str(kw.get('output', self.output))]
        for flag, key, default in (('--prebuilt', 'prebuilt', self.dist), ('--arm64-release', 'release', self.release),
                                   ('--sums-sha256', 'sums', self.sums_pin), ('--manifest-sha256', 'manifest', self.manifest_pin),
                                   ('--disk-sectors', 'sectors', self.sectors), ('--android-gib', 'android_gib', self.android_gib)):
            if (val := kw.get(key, default)) is not None:
                argv.extend((flag, str(val)))
        return argv + list(extra)

    def _host_env(self, *, plat='linux', arch='aarch64', uid=1234, gid=5678, free_gib=200):
        import contextlib, platform
        from types import SimpleNamespace
        real_access, real_is_file = os.access, Path.is_file
        stack = contextlib.ExitStack()
        dirty = {'PATH': '/usr/bin:/bin', 'LD_PRELOAD': '/evil.so', 'LD_LIBRARY_PATH': '/evil',
                 'GIT_DIR': '/evil', 'PYTHONPATH': '/evil', 'PIANO_BUILD_CACHE': '/evil'}
        vfs = SimpleNamespace(f_bsize=4096, f_frsize=4096, f_blocks=free_gib << 19,
                              f_bfree=free_gib << 18, f_bavail=free_gib << 18)
        for ctx in (
            patch.object(sys, 'platform', plat), patch.object(platform, 'machine', return_value=arch),
            patch.object(os, 'geteuid', return_value=uid), patch.object(os, 'getuid', return_value=uid),
            patch.object(os, 'getegid', return_value=gid), patch.object(os, 'getgid', return_value=gid),
            patch.object(os, 'statvfs', return_value=vfs),
            patch.object(os, 'access', side_effect=lambda p, m: True if str(p) == '/usr/bin/bwrap' else real_access(p, m)),
            patch.object(Path, 'is_file', autospec=True,
                         side_effect=lambda p: True if str(p) in ('/usr/bin/bwrap', '/etc/ld.so.cache') else real_is_file(p)),
            patch.dict(os.environ, dirty, clear=True),
            patch.object(sys, 'stderr', io.StringIO()), patch.object(sys, 'stdout', io.StringIO()),
        ):
            stack.enter_context(ctx)
        return stack

    @staticmethod
    def _parse_bwrap(cmd):
        ro, rw, sym, opts, i = {}, {}, {}, [], 1
        while i < len(cmd) and cmd[i] != '/usr/bin/python3':
            tok = cmd[i]
            if tok in ('--ro-bind', '--ro-bind-try', '--bind', '--symlink'):
                ({'--ro-bind': ro, '--ro-bind-try': ro, '--bind': rw, '--symlink': sym}[tok])[cmd[i + 2]] = cmd[i + 1]
                i += 3
            elif tok in ('--uid', '--gid', '--cap-drop', '--chdir', '--dev', '--proc', '--tmpfs', '--dir'):
                opts.append((tok, cmd[i + 1])); i += 2
            elif tok == '--setenv':
                opts.append((tok, cmd[i + 1], cmd[i + 2])); i += 3
            else:
                opts.append(tok); i += 1
        return ro, rw, sym, opts, cmd[i:]

    @unittest.skipUnless(REAL_LINUX, 'requires Linux renameat2')
    def test_bwrap_invocation_mounts_env_and_atomic_publish(self):
        for label, extra, expected_fw in (('default-fw', (), self.inputs / 'piano-firmware'),
                                          ('external-fw', ('--firmware-root', str(self.ext_fw)), self.ext_fw)):
            with self.subTest(case=label):
                out, seen = self.root / f'out-{label}', []
                out.mkdir()
                def fake_bwrap(cmd, **kw):
                    seen.append((list(cmd), kw))
                    scratch = Path(self._parse_bwrap(cmd)[1]['/work'])
                    self.assertEqual((scratch.parent, scratch.stat().st_mode & 0o777), (out.resolve(), 0o700))
                    (scratch / 'bundle').mkdir()
                    (scratch / 'bundle/install.json').write_text('{"ok":true}', encoding='utf-8')
                    return subprocess.CompletedProcess(cmd, 0)
                with self._host_env(), patch.object(sys, 'argv', self._argv(extra, output=out)), \
                        patch.object(subprocess, 'run', side_effect=fake_bwrap):
                    self.build['main']()
                self.assertEqual(len(seen), 1)
                cmd, kw = seen[0]
                self.assertEqual((cmd[0], kw.get('check'), kw.get('stdin')), ('/usr/bin/bwrap', True, subprocess.DEVNULL))
                self.assertIsInstance(kw.get('env'), dict)
                self.assertTrue(set(kw['env']).isdisjoint({'LD_PRELOAD', 'LD_LIBRARY_PATH', 'GIT_DIR', 'PYTHONPATH', 'PIANO_BUILD_CACHE'}))
                ro, rw, sym, opts, guest = self._parse_bwrap(cmd)
                for req in ('--unshare-all', '--unshare-user', '--new-session', '--die-with-parent', '--clearenv',
                            ('--uid', '0'), ('--gid', '0'), ('--cap-drop', 'ALL'), ('--chdir', '/port'),
                            ('--dev', '/dev'), ('--proc', '/proc'), ('--tmpfs', '/tmp')):
                    self.assertIn(req, opts)
                self.assertEqual((list(rw), cmd.count('--bind')), (['/work'], 1))
                self.assertEqual((ro.get('/usr'), ro.get('/etc/ld.so.cache')), ('/usr', '/etc/ld.so.cache'))
                self.assertEqual((sym.get('/bin'), sym.get('/lib'), sym.get('/build')), ('usr/bin', 'usr/lib', '/work/build'))
                for dst, src in (('/port', ROOT), ('/project', self.release), ('/input/dist', self.dist),
                                 ('/input/piano-firmware', expected_fw), ('/input/kit', self.inputs / 'kit'),
                                 ('/input/apple/26C62', self.inputs / 'apple/26C62'),
                                 ('/input/installer.img', self.inputs / 'installer.img'),
                                 ('/input/installer-manifest.json', self.inputs / 'installer-manifest.json')):
                    self.assertEqual(ro.get(dst), str(src.resolve()), dst)
                self.assertTrue('/input' not in ro and '/input' not in rw and str(self.inputs.resolve()) not in ro.values())
                self.assertEqual(guest, [
                    '/usr/bin/python3', '-I', '-B', '/port/tools/build-support/arm64_cli.py', '--worker',
                    '--sums-sha256', self.sums_pin, '--manifest-sha256', self.manifest_pin,
                    '--disk-sectors', str(self.sectors), '--android-gib', str(self.android_gib),
                    '--caller-uid', '1234', '--caller-gid', '5678',
                ])
                self.assertEqual((out / 'bundle-android-macos/install.json').read_text(encoding='utf-8'), '{"ok":true}')
                self.assertEqual([p.name for p in out.iterdir()], ['bundle-android-macos'])

    def test_failure_cleanup_and_late_preexisting_destination(self):
        fail_out, fail_calls = self.root / 'out-fail', []
        fail_out.mkdir()
        def fail_bwrap(cmd, **kw):
            fail_calls.append(cmd)
            (Path(self._parse_bwrap(cmd)[1]['/work']) / 'bundle').mkdir()
            raise subprocess.CalledProcessError(1, cmd)
        with self._host_env(), patch.object(sys, 'argv', self._argv(output=fail_out)), \
                patch.object(subprocess, 'run', side_effect=fail_bwrap), \
                self.assertRaises((SystemExit, subprocess.CalledProcessError)):
            self.build['main']()
        self.assertEqual(len(fail_calls), 1)
        self.assertEqual(list(fail_out.iterdir()), [])
        if not self.REAL_LINUX:
            return
        for label, write_sentinel in (('empty', False), ('nonempty', True)):
            with self.subTest(race=label):
                race_out, created_ino = self.root / f'out-race-{label}', []
                race_out.mkdir()
                def race_bwrap(cmd, **kw):
                    scratch = Path(self._parse_bwrap(cmd)[1]['/work'])
                    (scratch / 'bundle').mkdir()
                    (scratch / 'bundle/new').write_bytes(b'new')
                    dest = race_out / 'bundle-android-macos'
                    dest.mkdir()
                    if write_sentinel:
                        (dest / 'sentinel').write_bytes(b'keep')
                    created_ino.append(dest.stat().st_ino)
                    return subprocess.CompletedProcess(cmd, 0)
                with self._host_env(), patch.object(sys, 'argv', self._argv(output=race_out)), \
                        patch.object(subprocess, 'run', side_effect=race_bwrap), self.assertRaises((SystemExit, OSError)):
                    self.build['main']()
                dest = race_out / 'bundle-android-macos'
                self.assertEqual(dest.stat().st_ino, created_ino[0])
                self.assertEqual([p.name for p in race_out.iterdir()], ['bundle-android-macos'])
                if write_sentinel:
                    self.assertEqual((dest / 'sentinel').read_bytes(), b'keep')
                    self.assertFalse((dest / 'new').exists())
                else:
                    self.assertEqual(list(dest.iterdir()), [])

    def test_verify_sandbox_and_worker_gating(self):
        import contextlib, platform
        real_read = Path.read_text
        caps = ('CapInh', 'CapPrm', 'CapEff', 'CapBnd', 'CapAmb')

        def make_status(nnp='1', **overrides):
            fields = {'NoNewPrivs': nnp, **{c: '0000000000000000' for c in caps}, **overrides}
            return '\n'.join(f'{k}:\t{v}' for k, v in fields.items() if v is not None) + '\n'

        def sandbox_env(*, plat='linux', arch='aarch64', ids=(0, 0, 0, 0),
                        uid_map='0 1234 1\n', gid_map='0 5678 1\n', status=None):
            proc = {'/proc/self/uid_map': uid_map, '/proc/self/gid_map': gid_map,
                    '/proc/self/status': make_status() if status is None else status}
            def fake_read(p, *a, **kw):
                if str(p) in proc:
                    if proc[str(p)] is None:
                        raise FileNotFoundError(str(p))
                    return proc[str(p)]
                return real_read(p, *a, **kw)
            stack = contextlib.ExitStack()
            for ctx in (
                patch.object(sys, 'platform', plat), patch.object(platform, 'machine', return_value=arch),
                patch.object(os, 'getuid', return_value=ids[0]), patch.object(os, 'getgid', return_value=ids[1]),
                patch.object(os, 'geteuid', return_value=ids[2]), patch.object(os, 'getegid', return_value=ids[3]),
                patch.object(Path, 'read_text', autospec=True, side_effect=fake_read),
            ):
                stack.enter_context(ctx)
            return stack

        with sandbox_env():
            self.cli['_verify_sandbox'](1234, 5678)

        bad_cases = [
            ('non-linux', dict(plat='darwin')), ('non-arm64', dict(arch='x86_64')),
            ('uid-nonzero', dict(ids=(1, 0, 0, 0))), ('gid-nonzero', dict(ids=(0, 1, 0, 0))),
            ('euid-nonzero', dict(ids=(0, 0, 1, 0))), ('egid-nonzero', dict(ids=(0, 0, 0, 1))),
            ('uid-map-empty', dict(uid_map='')), ('gid-map-empty', dict(gid_map='')),
            ('uid-map-multi', dict(uid_map='0 1234 1\n1 1235 1\n')),
            ('gid-map-multi', dict(gid_map='0 5678 1\n1 5679 1\n')),
            ('uid-map-wrong-host', dict(uid_map='0 9999 1\n')), ('gid-map-wrong-host', dict(gid_map='0 9999 1\n')),
            ('uid-map-wrong-count', dict(uid_map='0 1234 2\n')), ('gid-map-wrong-inside', dict(gid_map='1 5678 1\n')),
            ('nnp-absent', dict(status=make_status(nnp=None))), ('nnp-zero', dict(status=make_status(nnp='0'))),
            *[(f'nonzero-{c}', dict(status=make_status(**{c: '0000000000000001'}))) for c in caps],
            *[(f'missing-{c}', dict(status=make_status(**{c: None}))) for c in caps],
        ]
        for label, kw in bad_cases:
            with self.subTest(sandbox_reject=label), sandbox_env(**kw), self.assertRaises(ValueError):
                self.cli['_verify_sandbox'](1234, 5678)
        for bad_uid, bad_gid in ((0, 5678), (1234, 0), (-1, 5678)):
            with self.subTest(caller=(bad_uid, bad_gid)), sandbox_env(), self.assertRaises(ValueError):
                self.cli['_verify_sandbox'](bad_uid, bad_gid)

        worker_argv = [
            '--worker', '--sums-sha256', self.sums_pin, '--manifest-sha256', self.manifest_pin,
            '--disk-sectors', str(self.sectors), '--android-gib', str(self.android_gib),
            '--caller-uid', '1234', '--caller-gid', '5678',
        ]
        worker_g = self.cli['_worker_main'].__globals__
        with sandbox_env(status=make_status(CapEff='0000000000000001')), \
                patch.object(runpy, 'run_path', side_effect=AssertionError('must not assemble')), \
                self.assertRaises(ValueError):
            self.cli['_worker_main'](worker_argv)
        with sandbox_env(), patch.dict(worker_g, _sandbox_preflight=unittest.mock.Mock(side_effect=RuntimeError('preflight'))), \
                patch.object(runpy, 'run_path', side_effect=AssertionError('must not assemble')), \
                self.assertRaisesRegex(RuntimeError, 'preflight'):
            self.cli['_worker_main'](worker_argv)

        assemble_mock = unittest.mock.Mock()
        with sandbox_env(), patch.dict(worker_g, _sandbox_preflight=lambda: None), \
                patch.object(runpy, 'run_path', return_value={'assemble_from_apple': assemble_mock}) as load_mock:
            self.cli['_worker_main'](worker_argv)
        load_mock.assert_called_once_with('/port/tools/build-support/arm64_bundle.py')
        assemble_mock.assert_called_once_with(
            sums_sha256=self.sums_pin, manifest_sha256=self.manifest_pin,
            disk_sectors=self.sectors, android_gib=self.android_gib, mapped_root=True,
        )

    def test_refusals_before_bwrap_and_legacy_x86_default_disk_gib(self):
        def refuse(argv, **host_kw):
            with self._host_env(**host_kw), patch.object(sys, 'argv', argv), \
                    patch.object(subprocess, 'run', side_effect=AssertionError('bwrap must not run')):
                with self.assertRaises((SystemExit, ValueError, OSError)) as ctx:
                    self.build['main']()
                if isinstance(ctx.exception, SystemExit):
                    self.assertNotEqual(ctx.exception.code, 0)

        nonempty = self.root / 'nonempty'
        nonempty.mkdir(); (nonempty / 'user.txt').write_bytes(b'keep')
        refuse(self._argv(output=nonempty))
        self.assertEqual((nonempty / 'user.txt').read_bytes(), b'keep')

        for label, bad_out, extra in (('eq-inputs', self.inputs, ()), ('in-inputs', self.inputs / 'sub', ()),
                                      ('contains-inputs', self.root, ()), ('in-port', ROOT / '.tmp-arm64-test', ()),
                                      ('eq-release', self.release, ()), ('eq-dist', self.dist, ()),
                                      ('eq-ext-fw', self.ext_fw, ('--firmware-root', str(self.ext_fw)))):
            with self.subTest(overlap=label):
                if label == 'in-inputs':
                    bad_out.mkdir()
                try:
                    refuse(self._argv(extra, output=bad_out))
                finally:
                    if label == 'in-inputs':
                        bad_out.rmdir()

        sym, bad_in = self.root / 'sym-dir', self.root / 'bad-inputs'
        sym.symlink_to(self.dist)
        for bad_argv in (self._argv(prebuilt=sym), self._argv(release=sym), self._argv(('--firmware-root', str(sym)))):
            refuse(bad_argv)
        for name in ('kit', 'apple/26C62', 'piano-firmware', 'installer.img'):
            (bad_in / name).mkdir(parents=True)
        (bad_in / 'installer-manifest.json').write_bytes(b'{}')
        refuse(self._argv(inputs=bad_in))
        (bad_in / 'installer.img').rmdir(); (bad_in / 'installer.img').symlink_to(self.inputs / 'installer.img')
        refuse(self._argv(inputs=bad_in))

        recipe, sums_file, esp_dir = self.root / 'r.toml', self.root / 's.txt', self.root / 'esp'
        recipe.write_text(''); sums_file.write_text(''); esp_dir.mkdir()
        for label, argv, host_kw in (
            ('only-release', self._argv(sums=None, manifest=None, prebuilt=None), {}),
            ('empty-sums', self._argv(sums=''), {}), ('missing-manifest', self._argv(manifest=None), {}),
            ('missing-sectors', self._argv(sectors=None), {}), ('missing-android-gib', self._argv(android_gib=None), {}),
            ('wrong-layout', self._argv(layout='macos'), {}), ('disk-gib-512', self._argv(('--disk-gib', '512')), {}),
            ('disk-size-mib-0', self._argv(('--disk-size-mib', '0')), {}), ('dry-run', self._argv(('--dry-run',)), {}),
            ('recipe', self._argv(('--recipe', str(recipe))), {}), ('prebuilt-sums', self._argv(('--prebuilt-sums', str(sums_file))), {}),
            ('linux-gib', self._argv(('--linux-gib', '32')), {}), ('development', self._argv(('--development',)), {}),
            ('from-source', self._argv(('--from-source',)), {}), ('esp-files', self._argv(('--esp-files', str(esp_dir))), {}),
            ('cryptex-in-system', self._argv(('--cryptex-in-system',)), {}), ('bad-sums', self._argv(sums='g' * 64), {}),
            ('bad-manifest', self._argv(manifest='a' * 63), {}), ('zero-sectors', self._argv(sectors=0), {}),
            ('neg-android-gib', self._argv(android_gib=-1), {}),
            ('url-prebuilt', self._argv(prebuilt='https://example.invalid/rel#sha256=' + '0' * 64), {}),
            ('non-piano', self._argv(('--board', 'other')), {}), ('darwin-host', self._argv(), dict(plat='darwin', arch='aarch64')),
            ('x86-host', self._argv(), dict(plat='linux', arch='x86_64')), ('root-caller', self._argv(), dict(uid=0, gid=0)),
        ):
            with self.subTest(refuse=label):
                refuse(argv, **host_kw)

        dispatch = unittest.mock.Mock()
        legacy = ['tools/build', 'bundle', '--prebuilt', str(self.dist),
                  '--inputs', str(self.inputs), '--output', str(self.output), '--layout', 'macos']
        with self._host_env(plat='linux', arch='x86_64'), patch.object(sys, 'argv', legacy), \
                patch.dict(self.build['main'].__globals__, _dispatch=dispatch):
            self.build['main']()
        dispatch.assert_called_once()
        self.assertEqual(dispatch.call_args.args[0].disk_gib, 512)


if __name__ == '__main__':
    unittest.main()
