#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests for the jobs image/project-links.sh keeps disabled in launchd's overrides."""
from pathlib import Path
import plistlib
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
        (tmp / 'defaults').write_text('#!/bin/sh\nprintf \'defaults %s\\n\' "$*" >> "$STATE/calls"\ncase $1 in read) exit 1 ;; *) exit 0 ;; esac\n')
        for tool in ('launchctl', 'plistbuddy', 'defaults'):
            (tmp / tool).chmod(0o755)
        (tmp / 'relocated').write_text('')
        (tmp / 'Users').mkdir()
        for uid in uids:
            (tmp / 'Users' / str(uid)).mkdir()
        (tmp / 'disabled-jobs').write_text(''.join(f'{job}\n' for job in listed))
        if applied is not None:
            (tmp / 'applied').write_text(''.join(f'{job}\n' for job in applied))

        text = SCRIPT.read_text()
        for old, new in [
            ('/bin/launchctl', tmp / 'launchctl'),
            ('/usr/libexec/PlistBuddy', tmp / 'plistbuddy'),
            ('/usr/bin/defaults', tmp / 'defaults'),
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
        written = {int(f.name.split('.')[1]): plistlib.loads(f.read_bytes()) for f in db.glob('disabled.*.plist')}
        return (
            (state / 'calls').read_text().splitlines(),
            (state / 'pb_calls').read_text().splitlines(),
            (tmp / 'applied').read_text().split(),
            written,
        )


class DisabledJobs(unittest.TestCase):
    def test_screen_sharing_offers_no_high_performance_mode(self):
        calls, _, _, _ = run([])
        self.assertIn('defaults write /Library/Preferences/com.apple.ScreenSharingServer hostSettings -dict-add '
                      'preventHighPerformanceConnections -bool true', calls)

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

    def test_running_job_is_not_booted_out_but_loaded_idle_job_is(self):
        calls, _, _, _ = run(
            ['run.job', 'idle.job'],
            running=['system/run.job'],
            loaded=['system/idle.job'],
        )
        self.assertIn('disable system/run.job', calls)
        self.assertNotIn('bootout system/run.job', calls)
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


if __name__ == '__main__':
    unittest.main()
