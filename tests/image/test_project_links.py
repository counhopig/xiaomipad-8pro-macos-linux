#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests for the jobs image/project-links.sh keeps disabled in launchd's overrides, and for the entries of Apple's
Data template it adds to the Data volume."""
from pathlib import Path
import plistlib
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[2] / 'image/project-links.sh'

# launchd's domains: system, and gui/<uid> for each uid listed in $STATE/sessions (an account logged in).
# $STATE/overrides holds system labels; $STATE/gui_overrides holds gui/<uid>/<label> entries.
LAUNCHCTL = r'''#!/bin/sh
printf '%s\n' "$*" >> "$STATE/calls"
session() { grep -qx "${1#gui/}" "$STATE/sessions"; }
case $1 in
print-disabled)
    case $2 in
    gui/*)
        session "$2" || exit 112
        printf 'disabled services = {\n'
        sed -n "s|^$2/||p" "$STATE/gui_overrides" | sed 's/.*/\t"&" => disabled/'
        printf '}\n'
        ;;
    *)
        printf 'disabled services = {\n'
        sed 's/.*/\t"&" => disabled/' "$STATE/overrides"
        printf '}\n'
        ;;
    esac
    ;;
print)
    case $2 in
    gui/*/*)
        if grep -qx "$2" "$STATE/running"; then
            printf 'state = running\n'
            exit 0
        fi
        grep -qx "$2" "$STATE/loaded" && exit 0
        exit 113
        ;;
    gui/*)
        session "$2" || exit 112
        ;;
    *)
        if grep -qx "$2" "$STATE/running"; then
            printf 'state = running\n'
            exit 0
        fi
        grep -qx "$2" "$STATE/loaded" && exit 0
        exit 113
        ;;
    esac
    ;;
esac
'''

# PlistBuddy's Print, Set and Add of a top-level boolean, on a real property list.
# Set requires the key to exist; Add requires the key to be absent.
PLISTBUDDY = r'''import os, plistlib, sys
from pathlib import Path
command, path = sys.argv[2], Path(sys.argv[3])
verb, rest = command.split(' ', 1)
parts = rest.lstrip(':').split(' ')
key = parts[0]
pb_log = Path(os.environ['STATE']) / 'pb_calls'
with pb_log.open('a') as f:
    f.write(f'{verb} {key} {path.name}\n')
data = plistlib.loads(path.read_bytes()) if path.exists() else {}
if verb == 'Print':
    if key not in data:
        sys.exit(1)
    print(str(data[key]).lower())
elif (verb == 'Set' and key in data and len(parts) == 2) or (
        verb == 'Add' and key not in data and len(parts) == 3 and parts[1] == 'bool'):
    data[key] = parts[-1] == 'true'
    path.write_bytes(plistlib.dumps(data))
else:
    sys.exit(1)
'''


def run(listed, applied=None, overrides=(), gui_overrides=(), running=(), loaded=(), uids=(), sessions=(), files=None):
    """Return launchctl calls, pb calls, record, and account override files after one simulated boot."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        state = tmp / 'state'
        state.mkdir()
        (state / 'calls').write_text('')
        (state / 'pb_calls').write_text('')
        (state / 'overrides').write_text(''.join(f'{job}\n' for job in overrides))
        (state / 'gui_overrides').write_text(''.join(f'{target}\n' for target in gui_overrides))
        (state / 'running').write_text(''.join(f'{target}\n' for target in running))
        (state / 'loaded').write_text(''.join(f'{target}\n' for target in loaded))
        (state / 'sessions').write_text(''.join(f'{uid}\n' for uid in sessions))
        db = tmp / 'db'
        db.mkdir()
        for uid, values in (files or {}).items():
            (db / f'disabled.{uid}.plist').write_bytes(plistlib.dumps(values))
        (tmp / 'launchctl').write_text(LAUNCHCTL)
        (tmp / 'plistbuddy.py').write_text(PLISTBUDDY)
        (tmp / 'plistbuddy').write_text(f'#!/bin/sh\nexec {sys.executable} {tmp / "plistbuddy.py"} "$@"\n')
        (tmp / 'defaults').write_text(
            '#!/bin/sh\nprintf \'defaults %s\\n\' "$*" >> "$STATE/calls"\n'
            '[ "$1" != read ]\n'
        )
        for tool in ('launchctl', 'plistbuddy', 'defaults'):
            (tmp / tool).chmod(0o755)
        (tmp / 'relocated').write_text('')
        (tmp / 'Users').mkdir()
        for uid in uids:
            (tmp / 'Users' / str(uid)).mkdir()
        (tmp / 'disabled-jobs').write_text(''.join(f'{job}\n' for job in listed))
        if applied is not None:
            (tmp / 'applied').write_text(''.join(f'{job}\n' for job in applied))

        text = SCRIPT.read_text().replace('/private/var/log/piano-project-links.log', str(tmp / 'boot.log'))
        for old, new in [
            ('/private/var/db/.AppleSetupDone', tmp / 'setup-done'),
            ('/Library/Managed Preferences', tmp / 'managed'),
            ('/Library/Preferences/com.apple.Sharing', tmp / 'com.apple.Sharing'),
            ('/bin/launchctl', tmp / 'launchctl'),
            ('/usr/libexec/PlistBuddy', tmp / 'plistbuddy'),
            ('/usr/bin/defaults', tmp / 'defaults'),
            ('/usr/bin/sw_vers', 'true'),
            ('/private/var/db/com.apple.xpc.launchd', db),
            ('/opt/piano/share/disabled-jobs', tmp / 'disabled-jobs'),
            ('/private/var/db/piano-disabled-jobs', tmp / 'applied'),
            ('/private/etc/rc.server', tmp / 'no-rc-server'),
            ('"$root"/usr/local/bin/* "$root"/Applications/*', ''),
            ('/Users/*', f'{tmp}/Users/*'),
            ('/usr/bin/stat -f %u', 'basename'),
        ]:
            assert str(old) in text, old
            text = text.replace(str(old), str(new))
        for tool in ('/usr/bin/grep', '/usr/bin/sed', '/usr/bin/tr', '/bin/cat', '/bin/mv'):
            resolved = shutil.which(Path(tool).name)
            assert resolved, tool
            text = text.replace(tool, resolved)

        subprocess.run(
            ['sh', '-c', text, 'project-links', str(tmp / 'relocated')],
            env={'PATH': '/usr/bin:/bin', 'STATE': str(state)},
            capture_output=True,
            check=True,
        )
        pages = tmp / 'managed/com.apple.SetupAssistant.managed.plist'
        assert not pages.exists()
        written = {int(f.name.split('.')[1]): plistlib.loads(f.read_bytes()) for f in db.glob('disabled.*.plist')}
        return (
            (state / 'calls').read_text().splitlines(),
            (state / 'pb_calls').read_text().splitlines(),
            (tmp / 'applied').read_text().split(),
            written,
        )


requires_ruby = unittest.skipUnless(shutil.which('ruby'), 'requires host Ruby with Fiddle for Darwin file flag simulation')


def managed_script(owner='Process.euid'):
    source = SCRIPT.read_text()
    script = source[source.index('managed_policy() ('):source.index('[ ! -e /private/var/db/.AppleSetupDone ]')]
    script = script.replace('/usr/bin/ruby', shutil.which('ruby') or 'false').replace('st.uid == 0', 'st.uid == ' + owner)
    script = script.replace('tmp.chown(0, 0)', 'tmp.chown(Process.euid, Process.egid)')
    # Exercise real file operations, substituting only Darwin APIs on the host.
    publish = next(line for line in script.splitlines() if line.startswith('publish = '))
    script = script.replace(publish, """publish = lambda do |src, dst, flags|
  raise unless flags == 4
  File.link(src, dst)
  File.unlink(src)
  0
rescue Errno::EEXIST
  -1
end""")
    lock = next(line for line in script.splitlines() if line.startswith('lock = '))
    script = script.replace(lock, """lock = lambda do |fd, flags|
  File.open('flags', 'a') { |log| log.puts "#{IO.for_fd(fd, autoclose: false).stat.ino} #{flags}" }
  0
end""")
    getter = next(line for line in script.splitlines() if line.startswith('getattr = '))
    return script.replace(getter, """getattr = lambda do |fd, attrs, result, size, options|
  raise unless attrs.unpack('S2L5') == [5, 0, 0x40000, 0, 0, 0, 0] && size == 8 && options == 0
  result.replace([8, File.exist?('allow-flags') ? 0x42 : 0x40].pack('L2'))
  0
end""")


class SoftwareUpdate(unittest.TestCase):
    keys = ('SplatEnabled', 'AutomaticDownload', 'AutomaticallyInstallMacOSUpdates',
            'ConfigDataInstall', 'CriticalUpdateInstall')

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.plist = self.root / 'com.apple.SoftwareUpdate.plist'
        self.managed = self.root / 'Managed Preferences' / self.plist.name
        self.allow = self.root / 'piano-allow-macos-updates'
        self.writes = self.root / 'writes'
        self.writes.touch()
        tool = self.root / 'tool'
        tool.write_text(f'#!{sys.executable}\n' + r'''
import plistlib, sys
from pathlib import Path
args = sys.argv[1:]
p = Path(args[1]) if args[0] == '-lint' else Path('com.apple.SoftwareUpdate.plist')
raw = p.read_bytes() if p.exists() else b''
data = plistlib.loads(raw) if p.exists() else {}
if args == ['-lint', str(p.absolute())]:
    sys.exit(0)
if args[0] == '-extract':
    assert args[2:] == ['raw', '-expect', 'bool', '-o', '-', str(p.absolute())]
    value = data.get(args[1])
    if type(value) is not bool:
        sys.exit(1)
    print(str(value).lower())
else:
    assert args[:2] == ['write', str(p.absolute().with_suffix(''))] and args[3:] == ['-bool', 'false']
    with open('writes', 'a') as log:
        print(args[2], file=log)
    data[args[2]] = False
    p.write_bytes(plistlib.dumps(data, fmt=plistlib.FMT_BINARY if raw.startswith(b'bplist') else plistlib.FMT_XML))
''')
        tool.chmod(0o755)
        script = SCRIPT.read_text()
        script = script[script.index('disable_macos_updates()'):script.index('\ndisable_macos_updates\n') + 1]
        script = script.replace('/Library/Preferences/', str(self.root) + '/').replace('/private/var/db/', './')
        script = script.replace('/Library/Managed Preferences', str(self.managed.parent))
        script = managed_script() + script
        self.flags = self.root / 'flags'
        self.flags.touch()
        self.script = script.replace('/usr/bin/plutil', './tool').replace('/usr/bin/defaults', './tool')

    def boot(self):
        self.writes.write_text('')
        script = 'say() { echo "$*"; }\n' + self.script + 'disable_macos_updates\necho continued'
        result = subprocess.run(['sh', '-euc', script], cwd=self.root, check=True, capture_output=True, text=True)
        self.assertEqual(result.stdout, 'continued\n')
        self.stderr = result.stderr
        return self.writes.read_text().splitlines()

    def test_missing_then_unchanged(self):
        self.assertCountEqual(self.boot(), self.keys)
        before = self.plist.read_bytes()
        self.assertEqual(set(plistlib.loads(before)), set(self.keys))
        self.assertTrue(all(value is False for value in plistlib.loads(before).values()))
        self.assertEqual(self.boot(), [])
        self.assertEqual(self.plist.read_bytes(), before)

    @requires_ruby
    def test_managed_policy_matches_seed_and_opt_out_removes_only_ours(self):
        self.boot()
        seed = runpy.run_path(str(SCRIPT.with_name('seed_settings.py')))
        files = {name: data for name, data, *_ in seed['files']({}, {})}
        policy = self.managed.read_bytes()
        self.assertEqual(policy, files['Library/Managed Preferences/' + self.plist.name])
        self.assertEqual(self.managed.stat().st_mode & 0o777, 0o644)
        inode = self.managed.stat().st_ino
        self.assertEqual(self.flags.read_text(), f'{inode} 66\n')
        (self.root / 'allow-flags').touch()
        before = self.managed.stat().st_mtime_ns
        self.assertEqual(self.boot(), [])
        self.assertEqual(self.managed.stat().st_mtime_ns, before)
        self.allow.touch()
        self.assertEqual(self.boot(), [])
        self.assertFalse(self.managed.exists())
        self.assertEqual(self.flags.read_text(), f'{inode} 66\n{inode} 64\n')
        (self.root / 'allow-flags').unlink()
        self.allow.unlink()
        self.boot()
        self.assertEqual(self.managed.read_bytes(), policy)

    @requires_ruby
    def test_seed_lock_and_unverified_metadata(self):
        seed = runpy.run_path(str(SCRIPT.with_name('seed_settings.py')))
        policy = next(data for name, data, *_ in seed['files']({}, {}) if name == seed['MANAGED_UPDATE'])
        self.managed.parent.mkdir()
        self.managed.write_bytes(policy)
        inode = self.managed.stat().st_ino
        for mode in (0o600, 0o664, 0o4644):
            self.managed.chmod(mode)
            self.boot()
            self.allow.touch()
            self.boot()
            self.allow.unlink()
            self.assertEqual(self.managed.stat().st_ino, inode)
        self.managed.chmod(0o644)
        alias = self.root / 'alias'
        alias.hardlink_to(self.managed)
        self.boot()
        self.allow.touch()
        self.boot()
        alias.unlink()
        original = self.script
        self.script = original.replace('st.uid == Process.euid', 'st.uid == Process.euid + 1')
        self.boot()
        self.allow.unlink()
        self.boot()
        self.assertEqual(self.flags.read_text(), '')
        self.assertEqual(self.managed.stat().st_ino, inode)
        self.script = original
        self.boot()
        self.assertEqual(self.flags.read_text(), f'{inode} 66\n')

    @requires_ruby
    def test_upgrade_exact_legacy_seed(self):
        self.managed.parent.mkdir()
        keys = ('AutomaticCheckEnabled', *self.keys[1:], 'SplatEnabled')
        entries = ''.join(f'<key>{key}</key><false/>' for key in keys)
        legacy = f'<plist version="1.0"><dict><!-- piano -->{entries}</dict></plist>\n'.encode()
        self.managed.write_bytes(legacy)
        self.managed.chmod(0o644)
        self.boot()
        self.assertTrue(self.managed.read_bytes().startswith(b'<?xml'))
        self.assertEqual(self.flags.read_text(), f'{self.managed.stat().st_ino} 66\n')
        self.managed.write_bytes(legacy)
        self.allow.touch()
        self.boot()
        self.assertFalse(self.managed.exists())

    @requires_ruby
    def test_unlock_failure_keeps_policy(self):
        self.boot()
        self.allow.touch()
        (self.root / 'allow-flags').touch()
        self.script = self.script.replace('lock.call(file.fileno, wanted)', '(-1)')
        self.boot()
        self.assertIn('Software Update policy', self.stderr)
        self.assertTrue(self.managed.exists())

    @requires_ruby
    def test_in_place_edit_before_lock_restores_prior_flags(self):
        self.boot()
        inode = self.managed.stat().st_ino
        original = self.managed.read_bytes()
        edited = original.replace(b'<false/>', b'<true />', 1)
        self.assertNotEqual(edited, original)
        self.flags.write_text('')
        hook = 'lock = lambda do |fd, flags|'
        edit = 'File.binwrite(path, policy.sub("<false/>", "<true />")) if flags == 0x42'
        self.script = self.script.replace(hook, hook + '\n  ' + edit)
        self.boot()
        self.assertEqual(self.managed.stat().st_ino, inode)
        self.assertEqual(self.managed.read_bytes(), edited)
        self.assertEqual(self.flags.read_text(), f'{inode} 66\n{inode} 64\n')
        self.assertIn('Software Update policy', self.stderr)

    @requires_ruby
    def test_post_lock_read_error_restores_prior_flags(self):
        self.script = self.script.replace('  file.rewind', "  raise IOError if File.size?('flags')\n  file.rewind")
        self.boot()
        inode = self.managed.stat().st_ino
        self.assertEqual(self.flags.read_text(), f'{inode} 66\n{inode} 64\n')
        self.assertIn('Software Update policy', self.stderr)

    @requires_ruby
    def test_replacement_before_lock_is_untouched(self):
        self.script = self.script.replace('    unless wanted == flags',
                                          '    File.rename(path, "owned"); File.write(path, "mdm")\n'
                                          '    unless wanted == flags')
        self.boot()
        self.assertEqual(self.managed.read_bytes(), b'mdm')
        inode = (self.root / 'owned').stat().st_ino
        self.assertEqual(self.flags.read_text(), f'{inode} 66\n')

    def replace_after_comparison(self):
        self.boot()
        self.allow.touch()
        (self.root / 'allow-flags').touch()
        replacement = self.root / 'mdm'
        replacement.write_bytes(plistlib.dumps({'Catalog': ['managed']}))
        self.script = self.script.replace('File.rename(path, saved)', 'File.rename("mdm", path); File.rename(path, saved)')
        return replacement.stat().st_ino

    @requires_ruby
    def test_opt_out_preserves_replacement_after_comparison(self):
        identity = self.replace_after_comparison()
        self.assertEqual(self.boot(), [])
        self.assertEqual(self.managed.stat().st_ino, identity)
        self.assertEqual(plistlib.loads(self.managed.read_bytes()), {'Catalog': ['managed']})
        self.assertNotIn(f'{identity} ', self.flags.read_text())

    @requires_ruby
    def test_restore_never_clobbers_a_second_writer(self):
        identity = self.replace_after_comparison()
        (self.root / 'second').write_bytes(b'newer')
        self.script = self.script.replace('raise "policy retained', 'File.rename("second", path); raise "policy retained')
        self.assertEqual(self.boot(), [])
        self.assertEqual(self.managed.read_bytes(), b'newer')
        saved, = self.managed.parent.glob('.piano.*/policy')
        self.assertEqual(saved.stat().st_ino, identity)
        self.assertIn(str(saved), self.stderr)

    @requires_ruby
    def test_comparison_error_logged_and_boot_continues(self):
        self.boot()
        self.allow.touch()
        self.script = self.script.replace('file.rewind', 'raise IOError')
        self.assertEqual(self.boot(), [])
        self.assertIn('Software Update policy', self.stderr)
        self.assertTrue(self.managed.exists())

    def test_bad_plists_logged_and_boot_continues(self):
        self.managed.parent.mkdir()
        self.managed.write_bytes(b'bad managed')
        self.plist.write_bytes(b'bad ordinary')
        self.assertEqual(self.boot(), [])
        self.assertIn('Software Update policy', self.stderr)
        self.assertIn('Software Update preferences', self.stderr)
        self.assertEqual(self.managed.read_bytes(), b'bad managed')
        self.assertEqual(self.plist.read_bytes(), b'bad ordinary')
        self.managed.unlink()
        self.managed.mkdir()
        self.plist.unlink()
        self.assertCountEqual(self.boot(), self.keys)
        self.assertIn('Software Update policy', self.stderr)
        self.assertTrue(self.managed.is_dir())

    @requires_ruby
    def test_preserve_custom_policy_and_neighbors(self):
        self.managed.parent.mkdir()
        pages = self.managed.with_name('com.apple.SetupAssistant.managed.plist')
        user = self.managed.parent / 'admin' / self.plist.name
        user.parent.mkdir()
        custom = plistlib.dumps(dict.fromkeys(('AutomaticCheckEnabled', *self.keys[1:], 'SplatEnabled'), False),
                                sort_keys=False)
        for path in (pages, user, self.managed):
            path.write_bytes(custom)
        self.boot()
        self.allow.touch()
        self.assertEqual(self.boot(), [])
        self.assertEqual(self.flags.read_text(), '')
        for path in (pages, user, self.managed):
            self.assertEqual(path.read_bytes(), custom)

    def test_upgrade_preserves_other_keys_and_only_writes_changes(self):
        for fmt in (plistlib.FMT_XML, plistlib.FMT_BINARY):
            data = dict.fromkeys(self.keys, False)
            data.update(ConfigDataInstall=True, CriticalUpdateInstall=True, AutomaticDownload=0, Other={'a': [1]})
            self.plist.write_bytes(plistlib.dumps(data, fmt=fmt))
            self.assertCountEqual(self.boot(), ['ConfigDataInstall', 'CriticalUpdateInstall', 'AutomaticDownload'])
            values = plistlib.loads(self.plist.read_bytes())
            for key in self.keys:
                self.assertIs(values.pop(key), False)
            self.assertEqual(values, {'Other': {'a': [1]}})
            self.assertEqual(self.boot(), [])

    def test_invalid_link_read_only_and_opt_out(self):
        self.plist.write_bytes(b'invalid')
        self.assertEqual(self.boot(), [])
        self.assertEqual(self.plist.read_bytes(), b'invalid')
        self.plist.unlink()
        self.plist.symlink_to('missing')
        self.assertEqual(self.boot(), [])
        self.plist.unlink()
        original = plistlib.dumps({'AutomaticDownload': True})
        self.plist.write_bytes(original)
        if self.plist.stat().st_uid != 0:
            self.plist.chmod(0o444)
            self.assertEqual(self.boot(), [])
            self.plist.chmod(0o644)
        (self.root / 'piano-allow-macos-updates').touch()
        self.assertEqual(self.boot(), [])
        self.assertEqual(self.plist.read_bytes(), original)


class PairingPreference(unittest.TestCase):
    def check_boot(self, contents, *, write=False, error=None, unreadable=False, dangling=False):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            domain = root / 'com.apple.Sharing'
            plist = root / 'com.apple.Sharing.plist'
            if contents is not None:
                plist.write_bytes(contents)
                if unreadable:
                    plist.chmod(0)
            if dangling:
                plist.symlink_to('missing')
            # Model plutil's binary/XML conversion and defaults' write on actual files.
            tool = root / 'tool'
            tool.write_text(f'#!{sys.executable}\n' + r'''
import plistlib, sys
from pathlib import Path
args = sys.argv[1:]
if args[0] == '-convert':
    assert args[:-1] == ['-convert', 'xml1', '-o', '-', '--']
    path = Path(args[-1])
    if Path('error').exists():
        print(Path('error').read_text(), file=sys.stderr)
        sys.exit(1)
    if path.stat().st_mode & 0o444 == 0:
        sys.exit('Permission denied')
    sys.stdout.buffer.write(plistlib.dumps(plistlib.loads(path.read_bytes())))
elif args[0] == '--nonet':
    import xml.etree.ElementTree as ET
    assert args == ['--nonet', '--xpath', 'count(/plist/dict[not(key="PINPairingAirDrop")])', '-']
    root_el = ET.fromstring(sys.stdin.buffer.read())
    count = 0
    if root_el.tag == 'plist':
        for child in root_el:
            if child.tag == 'dict' and not any(k.tag == 'key' and k.text == 'PINPairingAirDrop' for k in child):
                count += 1
    print(count)
else:
    Path('writes').write_text(' '.join(args))
    assert args == ['write', str(Path.cwd() / 'com.apple.Sharing'), 'PINPairingAirDrop', '-bool', 'false']
    path = Path(args[1] + '.plist')
    data = plistlib.loads(path.read_bytes()) if path.exists() else {}
    data['PINPairingAirDrop'] = False
    path.write_bytes(plistlib.dumps(data))
''')
            tool.chmod(0o755)
            if error is not None:
                (root / 'error').write_text(error.replace('DOMAIN', str(domain)))
            script = SCRIPT.read_text()
            say = next(line for line in script.splitlines() if line.startswith('say()'))
            script = say + '\n' + script[script.index('airdrop_missing()'):script.index('bt=/Library/Preferences')]
            script = script.replace('/Library/Preferences/com.apple.Sharing', str(domain))
            script = script.replace('/usr/bin/plutil', str(tool)).replace('/usr/bin/defaults', str(tool))
            if not Path('/usr/bin/xmllint').exists():
                script = script.replace('/usr/bin/xmllint', str(tool))
            try:
                before = plist.lstat() if contents is not None or dangling else None
                subprocess.run(['sh', '-uc', script], cwd=root, check=True, capture_output=True)
                self.assertEqual((root / 'writes').exists(), write)
                if write:
                    expected = plistlib.loads(contents) if contents else {}
                    self.assertEqual(plistlib.loads(plist.read_bytes()), dict(expected, PINPairingAirDrop=False))
                else:
                    self.assertEqual(plist.lstat().st_ino, before.st_ino)
                    self.assertEqual(plist.lstat().st_mtime_ns, before.st_mtime_ns)
                    self.assertEqual(plist.lstat().st_mode, before.st_mode)
            finally:
                if unreadable:
                    plist.chmod(0o600)
            if dangling:
                self.assertTrue(plist.is_symlink())
                self.assertFalse((root / 'missing').exists())
            elif not write:
                self.assertEqual(plist.read_bytes(), contents)

    def test_absent_file_and_missing_top_level_key(self):
        self.check_boot(None, write=True)
        for fmt in (plistlib.FMT_XML, plistlib.FMT_BINARY):
            self.check_boot(plistlib.dumps({'Other': {'PINPairingAirDrop': True}}, fmt=fmt), write=True)

    def test_explicit_value_and_non_dictionary_are_untouched(self):
        for data in ({'PINPairingAirDrop': True}, {'PINPairingAirDrop': False}, ['unrelated']):
            self.check_boot(plistlib.dumps(data, fmt=plistlib.FMT_BINARY))
        self.check_boot(None, dangling=True)

    def test_airdrop_read_errors_preserve_preferences(self):
        self.check_boot(plistlib.dumps({'Other': True}), unreadable=True)
        self.check_boot(b'<plist><dict><key>Other')
        hint = 'The domain/default pair of (DOMAIN, PINPairingAirDrop) does not exist'
        for error in ('Permission denied', 'Input/output error', '', hint, 'Permission denied\n' + hint,
                      'Malformed plist\n' + hint, hint + '\nInput/output error'):
            with self.subTest(error=error):
                self.check_boot(plistlib.dumps({'Other': True}), error=error)


@requires_ruby
class SetupPolicy(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.pages = self.root / 'com.apple.SetupAssistant.managed.plist'

    def install(self, fail=None, before_lock='', before_open='', owner='Process.euid'):
        script = managed_script(owner).replace('/Library/Managed Preferences', str(self.root)) + 'install_setup_pages\n'
        flags = self.root / 'flags'
        flags.write_text('')
        script = script.replace('File.open(path,', before_open + '\nFile.open(path,')
        script = script.replace("    unless wanted == flags", before_lock + "\n    unless wanted == flags")
        if fail == 'write':
            script = script.replace('tmp.write(policy)', 'tmp.write("partial")')
        if fail == 'concurrent':
            script = script.replace('original = tmp.stat', 'original = tmp.stat\n      File.write(path, "winner")')
        if fail == 'lock':
            script = script.replace('lock.call(file.fileno, wanted)', '(-1)')
        result = subprocess.run(['sh', '-uc', script], capture_output=True, text=True, cwd=self.root)
        self.assertEqual(bool(result.returncode), bool(fail), result.stderr)
        self.assertEqual(list(self.root.glob('*.plist.*')), [])
        self.lock_log = flags.read_text()
        if fail:
            self.assertEqual(self.lock_log, '')

    def test_setup_install_retries(self):
        self.install(fail='write')
        self.assertFalse(self.pages.exists())
        self.install(fail='lock')
        self.assertEqual(plistlib.loads(self.pages.read_bytes()), {'SkipSetupItems': ['All']})
        inode = self.pages.stat().st_ino
        self.assertEqual(self.pages.stat().st_mode & 0o777, 0o644)
        self.install()
        self.assertEqual(self.pages.stat().st_ino, inode)
        self.assertEqual(self.lock_log, f'{inode} 66\n')
        self.assertEqual(self.pages.stat().st_mode & 0o777, 0o644)

    def test_concurrent_creator_wins_without_replacement(self):
        self.install(fail='concurrent')
        self.assertEqual(self.pages.read_bytes(), b'winner')
        self.assertEqual(self.lock_log, '')

    def test_swap_before_fchflags_only_locks_the_verified_descriptor(self):
        self.install(before_lock='File.rename(path, "owned"); File.write(path, "foreign")')
        self.assertEqual(self.pages.read_bytes(), b'foreign')
        self.assertTrue(self.pages.stat().st_mode & 0o200)
        owned = self.root / 'owned'
        self.assertEqual(plistlib.loads(owned.read_bytes()), {'SkipSetupItems': ['All']})
        self.assertEqual(self.lock_log, f'{owned.stat().st_ino} 66\n')

    def test_swap_before_open_does_not_lock_a_byte_identical_replacement(self):
        self.install(before_open='File.rename(path, "owned"); File.write(path, policy); File.chmod(0644, path)')
        self.assertEqual(self.lock_log, '')
        self.assertTrue((self.root / 'owned').stat().st_mode & 0o200)

    def test_preserves_other_policies_links_and_unverified_owners(self):
        other = plistlib.dumps({'SkipSetupItems': ['Siri'], 'OtherPolicy': True})
        self.pages.write_bytes(other)
        self.pages.chmod(0o644)
        self.install()
        self.assertEqual(self.lock_log, '')
        self.assertEqual(self.pages.read_bytes(), other)
        self.assertEqual(self.pages.stat().st_mode & 0o777, 0o644)
        self.pages.unlink()
        self.install(fail='lock')
        self.install(owner='Process.euid + 1')
        self.assertEqual(self.lock_log, '')
        alias = self.root / 'alias'
        alias.hardlink_to(self.pages)
        self.install()
        self.assertEqual(self.lock_log, '')
        self.assertTrue(alias.stat().st_mode & 0o200)
        self.pages.unlink()
        self.pages.symlink_to(alias)
        self.install()
        self.assertEqual(self.lock_log, '')
        self.assertTrue(self.pages.is_symlink() and alias.stat().st_mode & 0o200)


class DisabledJobs(unittest.TestCase):
    def test_setup_pending_keeps_managed_preferences_absent(self):
        calls, *_ = run([])
        self.assertTrue(any(c.endswith('/com.apple.Sharing PINPairingAirDrop -bool false') for c in calls))

    def test_screen_sharing_offers_no_high_performance_mode(self):
        calls, _, _, _ = run([])
        self.assertIn('defaults write /Library/Preferences/com.apple.ScreenSharingServer hostSettings -dict-add '
                      'preventHighPerformanceConnections -bool true', calls)

    def test_airplay_uses_h264_and_avoids_444(self):
        calls, _, _, _ = run([])
        self.assertIn('defaults write /Library/Preferences/com.apple.airplay senderSupports4k60444 -int 0', calls)
        self.assertIn('defaults write /Library/Preferences/com.apple.airplay AVConferenceBasedScreenMirroring -int 0', calls)
        self.assertIn('defaults write /Library/Preferences/com.apple.coremedia '
                      'wirelessdisplay_encoder_codec_type -string avc1', calls)

    def test_a_job_the_list_no_longer_has_is_enabled(self):
        calls, _, record, _ = run(['a.job'], applied=['a.job', 'dropped.job'], overrides=['a.job', 'dropped.job'])
        self.assertIn('enable system/dropped.job', calls)
        self.assertNotIn('enable system/a.job', calls)
        self.assertEqual(record, ['a.job'])

    def test_jobs_disabled_by_others_stay_disabled(self):
        calls, _, _, _ = run(['a.job'], applied=['a.job'], overrides=['a.job', 'com.openssh.sshd'])
        self.assertFalse([c for c in calls if c.startswith('enable ')])

    def test_comments_are_not_jobs(self):
        calls, _, record, _ = run(['# why', 'a.job  # reason'])
        self.assertEqual([c for c in calls if c.startswith('disable ')], ['disable system/a.job'])
        self.assertEqual(record, ['a.job'])

    def test_running_watchdogd_is_kept_while_other_running_and_idle_jobs_are_booted_out(self):
        calls, _, _, _ = run(
            ['com.apple.watchdogd', 'com.apple.mobileactivationd', 'idle.job', 'gui/com.apple.ModelCatalogAgent'],
            running=['system/com.apple.watchdogd', 'system/com.apple.mobileactivationd', 'gui/501/com.apple.ModelCatalogAgent'],
            loaded=['system/idle.job'],
            uids=[501],
            sessions=[501],
        )
        self.assertIn('disable system/com.apple.watchdogd', calls)
        self.assertNotIn('bootout system/com.apple.watchdogd', calls)
        self.assertIn('disable system/com.apple.mobileactivationd', calls)
        self.assertIn('bootout system/com.apple.mobileactivationd', calls)
        self.assertIn('disable gui/501/com.apple.ModelCatalogAgent', calls)
        self.assertIn('bootout gui/501/com.apple.ModelCatalogAgent', calls)
        self.assertIn('disable system/idle.job', calls)
        self.assertIn('bootout system/idle.job', calls)

    def test_gui_jobs_are_written_for_accounts_without_a_session(self):
        # At boot no account is logged in: launchd reads disabled.<uid>.plist when it creates the session.
        calls, pb_calls, record, written = run(
            ['gui/a.agent'],
            applied=['gui/b.agent'],
            uids=[0, 501, 502],
            files={501: {'b.agent': True, 'user.choice': True}},
        )
        self.assertEqual(
            written,
            {501: {'a.agent': True, 'b.agent': False, 'user.choice': True}, 502: {'a.agent': True, 'b.agent': False}},
        )
        self.assertIn('Add a.agent disabled.501.plist', pb_calls)
        self.assertIn('Set b.agent disabled.501.plist', pb_calls)
        self.assertFalse([c for c in calls if c.split()[0] in ('enable', 'disable', 'bootout')])
        self.assertEqual(record, ['gui/a.agent'])

    def test_gui_jobs_also_go_to_a_running_session_and_respect_print_disabled(self):
        calls, pb_calls, _, written = run(
            ['gui/a.agent', 'gui/already.agent'],
            applied=['gui/b.agent'],
            gui_overrides=['gui/502/already.agent'],
            uids=[501, 502],
            sessions=[502],
            files={502: {'already.agent': True}},
        )
        self.assertEqual(written[502], {'a.agent': True, 'already.agent': True, 'b.agent': False})
        self.assertIn('print-disabled gui/502', calls)
        self.assertIn('disable gui/502/a.agent', calls)
        self.assertIn('enable gui/502/b.agent', calls)
        self.assertNotIn('disable gui/502/already.agent', calls)
        self.assertNotIn('disable gui/501/a.agent', calls)
        self.assertFalse([c for c in pb_calls if c in ('Set already.agent disabled.502.plist', 'Add already.agent disabled.502.plist')])

    def test_a_written_account_is_left_alone(self):
        calls, pb_calls, _, written = run(['gui/a.agent'], applied=['gui/a.agent'], uids=[501], files={501: {'a.agent': True}})
        self.assertEqual(written, {501: {'a.agent': True}})
        self.assertFalse([c for c in pb_calls if c.split()[0] in ('Set', 'Add')])
        self.assertFalse([c for c in calls if c.split()[0] in ('disable', 'enable', 'bootout')])

    def test_first_boot_records_the_list(self):
        calls, _, record, _ = run(['a.job', 'b.job'], overrides=['a.job'])
        self.assertFalse([c for c in calls if c.startswith('enable ')])
        self.assertIn('disable system/b.job', calls)
        self.assertNotIn('disable system/a.job', calls)
        self.assertEqual(record, ['a.job', 'b.job'])


def boot(tmp, build, fail=None, output=subprocess.PIPE):
    """One boot of the script on system BUILD, with TMP/template as the System volume's Data template, TMP/rootless.conf as
    its rootless.conf and TMP/data as the Data volume. Return the exit status for injected failures, stdout otherwise."""
    text = SCRIPT.read_text().replace('/private/var/log/piano-project-links.log', str(tmp / 'boot.log'))
    (tmp / 'sw_vers').write_text(f'#!/bin/sh\necho {build}\n')
    # ditto: a directory's contents merged into the target, or a file copied, with their metadata
    (tmp / 'ditto').write_text('#!/bin/sh\nif [ -d "$1" ]; then mkdir -p "$2" && cp -a "$1/." "$2"; else cp -a "$1" "$2"; fi\n')
    for tool in ('sw_vers', 'ditto'):
        (tmp / tool).chmod(0o755)
    if fail:
        stub = tmp / 'fail'
        if fail == 'collision':
            # A concurrent creator wins. BSD mv -n can return success without moving the source.
            stub.write_text('#!/bin/sh\nprintf user > "$3/${2##*/}"\nexit 0\n')
            text = text.replace('/bin/mv -n', f'{stub} -n')
        else:
            stub.write_text('#!/bin/sh\n' + ('echo partial > "$3"\n' if fail == '/bin/cp' else '') + 'exit 1\n')
            if fail == '/bin/mkdir':
                text = text.replace('/bin/mkdir -p', f'{stub} -p')
            elif fail == '/bin/rm':
                text = text.replace('/bin/rm -rf "$data', f'{stub} -rf "$data')
            else:
                text = text.replace(fail, str(stub))
        stub.chmod(0o755)
    for old, new in [('/bin/launchctl', 'true'), ('/usr/bin/defaults', 'true'), ('/usr/bin/sw_vers', tmp / 'sw_vers'),
                     ('/usr/bin/ditto "$template', str(tmp / 'ditto') + ' "$template'), ('/System/Library/Sandbox/rootless.conf', tmp / 'rootless.conf'),
                     ('/System/Library/Templates/Data', tmp / 'template'), ('/System/Volumes/Data', tmp / 'data'),
                     ('/private/var/db/piano-data-template', tmp / 'stamp'), ('/usr/share/firmlinks', tmp / 'firmlinks'),
                     ('/opt/piano/share/disabled-jobs', tmp / 'jobs'), ('/private/var/db/piano-disabled-jobs', tmp / 'applied'),
                     ('/private/etc/rc.server', tmp / 'rc.server'),
                     ('"$root"/usr/local/bin/* "$root"/Applications/*', '')]:
        if old.split()[0] == fail:
            continue
        assert str(old) in text, old
        text = text.replace(str(old), str(new))
    for tool in ('/usr/bin/grep', '/usr/bin/find', '/usr/bin/sort', '/usr/bin/readlink', '/usr/bin/sed', '/usr/bin/tr', '/bin/cat',
                 '/bin/cp', '/bin/mv', '/bin/mkdir', '/bin/ls', '/bin/rm', '/bin/ln'):
        text = text.replace(tool, shutil.which(Path(tool).name))
    (tmp / 'jobs').write_text('')
    (tmp / 'relocated').write_text('')
    result = subprocess.run(['sh', '-c', text, 'project-links', str(tmp / 'relocated')], env={'PATH': '/usr/bin:/bin'},
                            stdout=output, stderr=subprocess.PIPE, text=True)
    if fail:
        return result.returncode
    result.check_returncode()
    return result.stdout


def tree(root, files):
    for name, text in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if text is None:
            path.mkdir()
        else:
            path.write_text(text)


class ProjectLinks(unittest.TestCase):
    def test_boot_log(self):
        plist = plistlib.loads(SCRIPT.with_name('org.piano.project-links.plist').read_bytes())
        for key in ('StandardOutPath', 'StandardErrorPath'):
            self.assertEqual(plist[key], '/private/var/log/piano-project-links.log')

    def test_failed_log_write_does_not_abort_template_sync(self):
        with tempfile.TemporaryDirectory() as tmp, open('/dev/null', 'rb') as output:
            root = Path(tmp)
            tree(root, {'template/new': 'data', 'data': None, 'rootless.conf': '', 'firmlinks': ''})
            boot(root, 'build', output=output)
            self.assertEqual((root / 'stamp').read_text(), 'build\n')
            self.assertEqual((root / 'data/new').read_text(), 'data')

    def test_rotation_destinations(self):
        for job in ('project-links', 'piano-persist'):
            script = SCRIPT.with_name(job + '.sh').read_text()
            rotation = script.split('rotate_log() (', 1)[1].split('\n)\n', 1)[0]
            for case in ('old-link', 'dangling-link', 'archive-link', 'live-link', 'directory',
                         'short-write', 'failed-write', 'failed-move'):
                with self.subTest(job=job, case=case), tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    log, archive = root / 'boot.log', root / 'boot.log.1'
                    old = root / 'boot.log.new'
                    data = b'x' * 1048576 + b'last error'
                    archive.write_bytes(b'previous')
                    text = rotation.replace('/private/var/log/piano-' + job.removeprefix('piano-') + '.log', str(log))
                    if case == 'directory':
                        log.mkdir()
                    elif case == 'live-link':
                        (root / 'target').write_bytes(data)
                        log.symlink_to(root / 'target')
                    else:
                        log.write_bytes(data)
                    if case == 'old-link':
                        old.symlink_to(log)
                    elif case == 'dangling-link':
                        old.symlink_to(root / 'missing')
                    elif case == 'archive-link':
                        archive.rename(root / 'previous')
                        archive.symlink_to(root / 'previous')
                    if case in ('short-write', 'failed-write'):
                        text = text.replace('/usr/bin/tail', 'short_tail')
                        text = 'short_tail() { printf partial; return ' + str(int(case == 'failed-write')) + '; }\n' + text
                    if case == 'failed-move':
                        text = text.replace('/bin/mv', 'false')
                    result = subprocess.run(['sh', '-c', text])
                    self.assertEqual(result.returncode != 0, case in ('short-write', 'failed-write', 'failed-move'))
                    self.assertTrue(log.is_dir() if case == 'directory' else log.read_bytes() == data)
                    self.assertEqual(archive.read_bytes(), b'previous')
                    self.assertEqual(archive.is_symlink(), case == 'archive-link')
                    expected = {archive}
                    if case in ('old-link', 'dangling-link'):
                        self.assertEqual(old.readlink(), log if case == 'old-link' else root / 'missing')
                        expected.add(old)
                    self.assertEqual(set(root.glob('boot.log.*')), expected)

    def test_failed_archive_preserves_live_log(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree(root, {'template/new': 'data', 'data': None, 'rootless.conf': '', 'firmlinks': '',
                        'boot.log.1': 'older failure'})
            log = root / 'boot.log'
            log.write_text('x' * 1048576 + 'last failure\n')
            with log.open('a') as output:
                boot(root, 'build', fail='/usr/bin/tail', output=output)
            self.assertIn('last failure\n', log.read_text())
            self.assertIn('added /new', log.read_text())
            self.assertEqual((root / 'boot.log.1').read_text(), 'older failure')

    def test_previous_failure_survives_rotation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree(root, {'template/new': 'data', 'data': None, 'rootless.conf': '', 'firmlinks': ''})
            log = root / 'boot.log'
            log.write_text('x' * 1048576 + 'last failure\n')
            with log.open('a') as output:
                boot(root, 'build', output=output)
            self.assertIn('added /new', log.read_text())
            old = root / 'boot.log.1'
            self.assertTrue(old.read_text().endswith('last failure\n'))
            self.assertLessEqual(old.stat().st_size, 1048576)

    def test_input_method_bundle(self):
        repo = SCRIPT.parents[1]
        support = repo / 'tools/build-support'
        utilities = runpy.run_path(str(support / 'utilities.py'))
        relocate = runpy.run_path(str(support / 'desktop.py'))['relocate']
        bundle = 'Library/Input Methods/PianoTouchKeyboard.app'
        binary = bundle + '/Contents/MacOS/PianoTouchKeyboard'
        launch = 'Library/LaunchAgents/org.piano.touchkeyboard.plist'
        aqua = 'Library/LaunchAgents/org.piano.touchkeyboard.aqua.plist'
        target = 'opt/piano/Applications/PianoTouchKeyboard.app'
        self.assertIn(binary, utilities['BINARIES'])
        self.assertIn(launch, utilities['REQUIRED'])
        self.assertIn(aqua, utilities['REQUIRED'])
        self.assertIn(bundle + '/Contents/_CodeSignature/CodeResources', utilities['REQUIRED'])
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage = root / 'install'
            for name in (binary, bundle + '/Contents/Info.plist', launch, aqua):
                path = stage / name
                path.parent.mkdir(parents=True, exist_ok=True)
                if name in (launch, aqua):
                    shutil.copyfile(repo / 'userland/osk' / path.name, path)
                else:
                    path.touch()
            files = [dict(source=str(path), path=str(path.relative_to(stage)), mode=mode, volume='Project')
                     for path, mode in utilities['install_entries'](stage)]
            listing = relocate(files, root)
            self.assertEqual(listing.read_text(), f'{bundle}\t{target}\n')
            items = {item['path']: item for item in files}
            program = target + '/Contents/MacOS/PianoTouchKeyboard'
            self.assertEqual(items[program]['mode'], 0o755)
            agent = plistlib.loads(Path(items['System/' + launch]['source']).read_bytes())
            self.assertEqual(agent['ProgramArguments'], ['/' + program])
            self.assertEqual(agent['LimitLoadToSessionType'], ['LoginWindow'])
            self.assertTrue(agent['RunAtLoad'] and agent['KeepAlive'])
            opener = plistlib.loads(Path(items['System/' + aqua]['source']).read_bytes())
            self.assertNotEqual(agent['Label'], opener['Label'])
            self.assertEqual(opener['LimitLoadToSessionType'], ['Aqua'])
            self.assertTrue(opener['RunAtLoad'] and opener['KeepAlive'])
            self.assertEqual(opener['ProgramArguments'], ['/usr/bin/open', '-g', '-W', '-a', '/' + bundle])
            (root / target).mkdir(parents=True)
            subprocess.run(['sh', SCRIPT, listing, root], capture_output=True, check=True)
            self.assertEqual(str((root / bundle).readlink()), '/' + target)
            (root / target).rmdir()
            listing.write_text('')
            subprocess.run(['sh', SCRIPT, listing, root], capture_output=True, check=True)
            self.assertFalse((root / bundle).is_symlink())


    def test_only_project_links_are_replaced_or_removed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree(root, {'usr/local/bin/mine': 'user', 'Applications/Mine.app': None,
                        'opt/piano/bin/tool': 'new', 'opt/piano/bin/added': 'new'})
            bins = root / 'usr/local/bin'
            (bins / 'tool').symlink_to('/opt/erhai/bin/tool')
            (bins / 'foreign').symlink_to('/opt/vendor/bin/foreign')
            (bins / 'gone').symlink_to('/opt/piano/bin/gone')
            (root / 'Applications/Old.app').symlink_to('/opt/erhai/Applications/Old.app')
            (root / 'Applications/Other.app').symlink_to('/opt/homebrew/Other.app')
            listing = root / 'relocated'
            listing.write_text(''.join(f'usr/local/bin/{name}\topt/piano/bin/{name}\n'
                                       for name in ('mine', 'tool', 'added', 'foreign')) +
                               'Applications/Mine.app\topt/piano/Applications/Mine.app\n')
            for attempt in range(2):
                result = subprocess.run(['sh', SCRIPT, listing, root], capture_output=True, check=True)
                self.assertEqual((bins / 'mine').read_text(), 'user')
                self.assertFalse(list((root / 'Applications/Mine.app').iterdir()))
                self.assertEqual(str((bins / 'foreign').readlink()), '/opt/vendor/bin/foreign')
                self.assertTrue((root / 'Applications/Other.app').is_symlink())
                self.assertFalse((bins / 'gone').is_symlink())
                self.assertFalse((root / 'Applications/Old.app').is_symlink())
                for name in ('tool', 'added'):
                    self.assertEqual(str((bins / name).readlink()), f'/opt/piano/bin/{name}')
                if attempt:
                    self.assertFalse(result.stdout)

    def test_only_unmodified_regular_rc_seeds_migrate(self):
        seed = (SCRIPT.parent / 'desktop-rc.sh').read_text()
        old = seed.replace('piano', 'erhai')
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            rc = tmp / 'rc.server'
            (tmp / 'stamp').write_text('same\n')
            for custom in ('#!/bin/sh\necho user\n', old + 'echo user\n', old + '\n', seed):
                rc.write_text(custom)
                boot(tmp, 'same')
                self.assertEqual(rc.read_text(), custom)
            rc.unlink()
            (tmp / 'mine').write_text(old)
            rc.symlink_to(tmp / 'mine')
            boot(tmp, 'same')
            self.assertTrue(rc.is_symlink())
            self.assertEqual(rc.read_text(), old)
            rc.unlink()
            rc.write_text(old)
            boot(tmp, 'same', fail='/bin/chmod')
            self.assertEqual(rc.read_text(), old)
            gpu = old.replace('--watch', '--watch --start-gpu')
            paths = ('src=/private/var/ngpu/install/NativeAdrenoMetal.bundle\n'
                     'dst=/Library/GPUBundles/NativeAdrenoMetal.bundle\n')
            install = '/usr/bin/ditto "$src" "$dst"\n'
            guarded = paths + 'if [ -d "$src" ] && [ ! -f "$dst/Contents/MacOS/NativeAdrenoMetal" ]; then\n    ' + install + 'fi\n'
            script = gpu.replace('/opt/erhai/libexec/', '/Library/Scripts/')
            piano = seed.replace('--watch', '--watch --start-gpu')
            custom = piano.replace('exec ', guarded + 'exec ') + 'echo user\n'
            rc.write_text(custom)
            boot(tmp, 'same')
            self.assertEqual(rc.read_text(), custom)
            for legacy in (piano, piano.replace('exec ', paths + install + 'exec '), piano.replace('exec ', guarded + 'exec '),
                           old, gpu, gpu.replace('exec ', guarded + 'exec '),
                           script.replace('exec ', guarded + 'exec '), script.replace('exec ', paths + install + 'exec ')):
                rc.write_text(legacy)
                boot(tmp, 'same')
                self.assertEqual(rc.read_text(), seed)
                self.assertNotIn('migrated', boot(tmp, 'same'))


class DataTemplate(unittest.TestCase):
    def test_skipped_move_never_reuses_staged_content(self):
        for kind in ('file', 'directory', 'dangling'):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as tmp:
                tmp = Path(tmp)
                tree(tmp, {'template': None, 'data': None, 'rootless.conf': '', 'firmlinks': ''})
                for name in ('first', 'second'):
                    path = tmp / 'template' / name
                    if kind == 'file':
                        path.write_text(name)
                    elif kind == 'directory':
                        path.mkdir()
                    else:
                        path.symlink_to('absent')
                self.assertNotEqual(boot(tmp, 'new', fail='collision'), 0)
                self.assertFalse((tmp / 'stamp').exists())
                self.assertFalse(list(tmp.glob('stamp.*')))
                winner, = (tmp / 'data').iterdir()
                self.assertEqual(winner.read_text(), 'user')
                boot(tmp, 'new')
                self.assertEqual(winner.read_text(), 'user')
                self.assertEqual((tmp / 'stamp').read_text(), 'new\n')
                self.assertEqual(len(list((tmp / 'data').iterdir())), 2)

    def test_failed_sync_keeps_old_stamp_and_retries(self):
        for tool in ('/bin/cp', '/usr/bin/ditto', '/usr/bin/find', '/bin/ls', '/usr/bin/sort',
                     '/bin/rm', '/bin/mkdir', '/bin/ln', '/usr/bin/readlink', '/bin/mv'):
            with self.subTest(tool=tool), tempfile.TemporaryDirectory() as tmp:
                tmp = Path(tmp)
                template = tmp / 'template'
                tree(template, {'System/Apple/file': 'new', 'missing': 'complete'})
                (template / 'System/link').symlink_to('Apple')
                tree(tmp / 'data', {'System/Apple/gone': 'obsolete', 'System/Open/mine': 'user'})
                (tmp / 'rootless.conf').write_text(f'\t{template}/System\n*\t{template}/System/Open\n')
                (tmp / 'firmlinks').write_text('/local\tlocal\n')
                stamp = tmp / 'stamp'
                stamp.write_text('old\n')
                status = boot(tmp, 'new', fail=tool)
                self.assertEqual(stamp.read_text(), 'old\n')
                self.assertNotEqual(status, 0)
                boot(tmp, 'new')
                self.assertEqual(stamp.read_text(), 'new\n')
                self.assertEqual((tmp / 'data/missing').read_text(), 'complete')
                self.assertEqual((tmp / 'data/System/Open/mine').read_text(), 'user')
                self.assertTrue((tmp / 'data/local').is_dir())

    def test_a_new_system_brings_apples_paths_and_only_adds_elsewhere(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            template = tmp / 'template'
            # rootless.conf as macOS has it: no owner, Apple's installers alone; a service, or open (*)
            (tmp / 'rootless.conf').write_text(''.join(f'{owner}\t\t\t{template}/{path}\n' for owner, path in [
                ('', 'Library/Apple'), ('', 'System'), ('MobileAsset', 'System/Library/AssetsV2'), ('*', 'System/Library/Caches'),
                ('', 'Library/Preferences/SystemConfiguration/com.apple.Boot.plist'), ('', 'Applications/Safari.app'),
                ('SystemPolicyConfiguration', 'private/var/db/SystemPolicyConfiguration'), ('*', 'Users')]) +
                '# symlinks\n\t\t\t/etc\n')
            tree(template, {'Library/Apple/XProtect/changed': 'new', 'Library/Apple/XProtect/added': 'added',
                            'Library/Apple/Unchanged/file': 'same',
                            'System/Library/CoreServices/CoreTypes.bundle/Contents/Library/MobileDevices.bundle/icon': 'moved',
                            'System/Library/AssetsV2/asset': 'template asset', 'System/Library/Caches': None,
                            'Library/Preferences/SystemConfiguration/com.apple.Boot.plist': 'new boot',
                            'private/var/db/SystemPolicyConfiguration/gke': 'new gke', 'Library/New/a.plist': 'new',
                            'Library/Fonts/font': 'template font', 'Users/Shared/x': 'template'})
            (template / 'Applications').mkdir()
            (template / 'Applications/Safari.app').symlink_to('/System/Cryptexes/App/System/Applications/Safari.app')
            data = tmp / 'data'
            tree(data, {'Library/Apple/XProtect/changed': 'old', 'Library/Apple/Unchanged/file': 'same',
                        'Library/Apple/Gone/file': 'old only', 'Library/Apple/XProtect/gone': 'old only',
                        'System/Library/CoreServices/CoreTypes.bundle/Contents/Library/MobileDevices-0004.bundle/icon': 'old',
                        'System/Library/AssetsV2/downloaded': 'MobileAsset\'s', 'System/Library/Caches/cache': 'a cache',
                        'System/Library/Old/x': 'old only',
                        'Library/Preferences/SystemConfiguration/com.apple.Boot.plist': 'old boot',
                        'private/var/db/SystemPolicyConfiguration/gke': 'old gke',
                        'private/var/db/SystemPolicyConfiguration/SystemPolicy': 'syspolicyd\'s',
                        'Library/Fonts/font': 'the user\'s font', 'Library/Fonts/mine': 'the user\'s', 'Users/Shared': None})
            (data / 'Applications').mkdir()
            (data / 'Applications/Safari.app').symlink_to('/old/Safari.app')
            (tmp / 'firmlinks').write_text('/Applications\tApplications\n/Library\tLibrary\n/usr/local\tusr/local\n')
            printed = boot(tmp, '26C62')

            def text(path):
                return (data / path).read_text()
            # Apple's: what the template has, changed or new, and nothing it no longer has
            self.assertEqual(text('Library/Apple/XProtect/changed'), 'new')
            self.assertEqual(text('Library/Apple/XProtect/added'), 'added')
            self.assertEqual(text('Library/Apple/Unchanged/file'), 'same')
            self.assertFalse((data / 'Library/Apple/Gone').exists())
            self.assertFalse((data / 'Library/Apple/XProtect/gone').exists())
            core = 'System/Library/CoreServices/CoreTypes.bundle/Contents/Library'
            self.assertEqual(text(f'{core}/MobileDevices.bundle/icon'), 'moved')
            self.assertFalse((data / core / 'MobileDevices-0004.bundle').exists())
            self.assertFalse((data / 'System/Library/Old').exists())
            self.assertEqual(text('Library/Preferences/SystemConfiguration/com.apple.Boot.plist'), 'new boot')
            self.assertEqual(str((data / 'Applications/Safari.app').readlink()),
                             '/System/Cryptexes/App/System/Applications/Safari.app')
            # what rootless.conf leaves to a service or open, inside Apple's or not, and everything else: only added to
            self.assertEqual(text('System/Library/AssetsV2/downloaded'), 'MobileAsset\'s')
            self.assertEqual(text('System/Library/AssetsV2/asset'), 'template asset')
            self.assertEqual(text('System/Library/Caches/cache'), 'a cache')
            self.assertEqual(text('private/var/db/SystemPolicyConfiguration/gke'), 'old gke')
            self.assertEqual(text('private/var/db/SystemPolicyConfiguration/SystemPolicy'), 'syspolicyd\'s')
            self.assertEqual(text('Library/Fonts/font'), 'the user\'s font')
            self.assertEqual(text('Library/Fonts/mine'), 'the user\'s')
            self.assertEqual(text('Library/New/a.plist'), 'new')
            self.assertEqual(text('Users/Shared/x'), 'template')
            self.assertTrue((data / 'usr/local').is_dir())
            self.assertIn('added /Library/New\n', printed)
            self.assertNotIn('added /Library/New/a.plist', printed)
            self.assertEqual((tmp / 'stamp').read_text(), '26C62\n')
            # Once for each build: the same build again changes nothing, though the Data volume differs from the template now.
            (data / 'Library/Apple/XProtect/changed').write_text('changed again')
            (data / 'Library/New/a.plist').unlink()
            self.assertNotIn('project-links: added', boot(tmp, '26C62'))
            self.assertEqual(text('Library/Apple/XProtect/changed'), 'changed again')
            printed = boot(tmp, '26D1')
            self.assertEqual(text('Library/Apple/XProtect/changed'), 'new')
            self.assertIn('added /Library/New/a.plist', printed)

    def test_disabled_jobs_run_before_data_template_sync(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            events = tmp / 'events'
            events.write_text('')
            template = tmp / 'template'
            tree(template, {'Library/Apple/a': 'new'})
            (tmp / 'rootless.conf').write_text(f'\t\t\t{template}/Library/Apple\n')
            (tmp / 'firmlinks').write_text('')
            (tmp / 'data').mkdir()
            (tmp / 'jobs').write_text('com.apple.mobileactivationd\n')
            (tmp / 'relocated').write_text('')
            (tmp / 'launchctl').write_text(
                f'#!/bin/sh\nif [ "$1" = disable ]; then echo "disable:$2" >> "{events}"; exit 0; fi\nexit 113\n'
            )
            (tmp / 'sw_vers').write_text(f'#!/bin/sh\necho "sw_vers" >> "{events}"\necho 26C62\n')
            (tmp / 'ditto').write_text(
                f'#!/bin/sh\necho "ditto" >> "{events}"\nmkdir -p "$(dirname "$2")" && cp -a "$1" "$2"\n'
            )
            for tool in ('launchctl', 'sw_vers', 'ditto'):
                (tmp / tool).chmod(0o755)
            text = SCRIPT.read_text().replace('/private/var/log/piano-project-links.log', str(tmp / 'boot.log'))
            for old, new in [('/bin/launchctl', tmp / 'launchctl'), ('/usr/bin/defaults', 'true'),
                             ('/private/var/db/.AppleSetupDone', tmp / 'no-setup'),
                             ('/usr/bin/sw_vers', tmp / 'sw_vers'), ('/usr/bin/ditto "$template', str(tmp / 'ditto') + ' "$template'),
                             ('/System/Library/Sandbox/rootless.conf', tmp / 'rootless.conf'),
                             ('/System/Library/Templates/Data', tmp / 'template'),
                             ('/System/Volumes/Data', tmp / 'data'),
                             ('/private/var/db/piano-data-template', tmp / 'stamp'),
                             ('/usr/share/firmlinks', tmp / 'firmlinks'),
                             ('/opt/piano/share/disabled-jobs', tmp / 'jobs'),
                             ('/private/var/db/piano-disabled-jobs', tmp / 'applied'),
                             ('/private/etc/rc.server', tmp / 'no-rc-server'),
                             ('"$root"/usr/local/bin/* "$root"/Applications/*', '')]:
                assert str(old) in text, old
                text = text.replace(str(old), str(new))
            for tool in ('/usr/bin/grep', '/usr/bin/find', '/usr/bin/sort', '/usr/bin/readlink', '/usr/bin/sed',
                         '/usr/bin/tr', '/bin/cat', '/bin/cp', '/bin/mv', '/bin/mkdir', '/bin/ls', '/bin/rm', '/bin/ln'):
                text = text.replace(tool, shutil.which(Path(tool).name))
            subprocess.run(['sh', '-c', text, 'project-links', str(tmp / 'relocated')],
                           env={'PATH': '/usr/bin:/bin'}, capture_output=True, check=True)
            order = events.read_text().splitlines()
            self.assertIn('disable:system/com.apple.mobileactivationd', order)
            self.assertIn('ditto', order)
            self.assertLess(order.index('disable:system/com.apple.mobileactivationd'), order.index('sw_vers'))
            self.assertLess(order.index('disable:system/com.apple.mobileactivationd'), order.index('ditto'))


if __name__ == '__main__':
    unittest.main()
