# SPDX-License-Identifier: BSD-2-Clause-Patent
import contextlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/installer'))
import main
import safety


class Preflight(unittest.TestCase):
    def setUp(self):
        self.devices = 'PRIVATE123\tfastboot\n'
        self.values = dict(zip(safety.FIELDS, ['a', 'yes', 'no', 'no', 'no', 'yes', 'piano']))
        self.calls = []

    def fastboot(self, command, **kwargs):
        self.calls.append(command)
        if command == ['fastboot', '--version']:
            output = 'fastboot version 35.0.2-1234\nInstalled as /home/user/fastboot'
        elif command == ['fastboot', 'devices']:
            output = self.devices
        else:
            self.assertEqual(command[:-1], ['fastboot', '-s', 'PRIVATE123', 'getvar'])
            output = f'(bootloader) {command[-1]}: {self.values[command[-1]]}\r\n/home/user/keys'
        return subprocess.CompletedProcess(command, 0, output.encode())

    def run_card(self, *args, mock=None):
        out = io.StringIO()
        with patch('subprocess.run', side_effect=mock or self.fastboot), patch.object(main, 'Installer') as app, \
             patch('os.umask') as mask, contextlib.redirect_stdout(out):
            main.cli(['preflight', *args])
            app.assert_not_called()
            mask.assert_not_called()
        self.assertNotIn('/home', out.getvalue())
        if '--show-serial' not in args:
            self.assertNotIn('PRIVATE123', out.getvalue())
        return json.loads(out.getvalue()) if '--json' in args else out.getvalue()

    def test_images_never_boot(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stderr(io.StringIO()):
            image = Path(tmp) / 'installer.img'
            image.touch()
            for option, path in [('--installer-image', image), ('--bundle', tmp)]:
                with self.assertRaises(SystemExit) as error:
                    self.run_card('--serial', 'PRIVATE123', option, str(path))
                self.assertEqual(error.exception.code, 2)
            self.assertEqual(self.calls, [])

    def test_preflight_redacts_parser_errors(self):
        for args in [('--bundle=/home/private/b',), ('--installer-image=/home/private/a.img',),
                     ('--seria=SECRET42',), ('--bundle', '/home/private/b'), ('--json=SECRET42',)]:
            with self.subTest(args=args):
                out, err = io.StringIO(), io.StringIO()
                with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err), \
                     patch('subprocess.run') as run, self.assertRaises(SystemExit) as error:
                    main.cli(['preflight', *args])
                self.assertEqual(error.exception.code, 2)
                run.assert_not_called()
                self.assertIn('[redacted]', err.getvalue())
                for private in ('/home/private/b', '/home/private/a.img', 'SECRET42'):
                    self.assertNotIn(private, out.getvalue() + err.getvalue())

    def test_slot_switch_warning_matches_readmes(self):
        repo = Path(__file__).resolve().parents[2]
        self.assertIn('不强切槽位', (repo / 'README.md').read_text())
        self.assertIn('or force a slot switch', (repo / 'README.en.md').read_text())
        for slot, state in [('a', 'inspected'), ('b', 'slot_b')]:
            self.values['current-slot'] = slot
            card = self.run_card('--json')
            self.assertEqual(card['state'], state)
            warning = card['guardrails'][0]
            self.assertTrue(warning.startswith('DO NOT '))
            self.assertIn('or force a slot switch (fastboot --set-active=...)', warning)
            self.assertIn(warning, self.run_card())

    def test_wrapper_leaves_no_bytecode(self):
        repo = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for folder in ('tools/installer', 'boot/menu', 'image', 'boards/piano'):
                shutil.copytree(repo / folder, root / folder, ignore=shutil.ignore_patterns('__pycache__'))
            shutil.copy2(repo / 'tools/stock_schema.py', root / 'tools')
            command = shutil.copy2(repo / 'tools/install', root / 'tools')
            (root / 'python3').symlink_to(sys.executable)
            (root / 'installer.img').touch()
            result = subprocess.run([command, 'preflight', '--json'], cwd=root, env={'PATH': tmp},
                                    stdout=subprocess.PIPE, text=True, check=True)
            self.assertEqual(json.loads(result.stdout)['state'], 'fastboot_unavailable')
            self.assertEqual(list(root.rglob('__pycache__')), [])

    def test_schema(self):
        card = self.run_card('--json')
        self.assertEqual(set(card), {'state', 'safe_next_command', 'python', 'fastboot', 'serial', 'getvar', 'guardrails'})
        self.assertEqual(card['getvar'], self.values)
        self.assertEqual(card['fastboot'], '35.0.2')
        self.assertEqual(card['state'], 'inspected')
        self.assertEqual(card['safe_next_command'], 'tools/install preflight')
        self.assertEqual(len(self.calls), 9)
        self.assertEqual(len(card['guardrails']), 4)
        for rule in card['guardrails']:
            self.assertIn(rule, self.run_card())
        for action in ('flash boot_a/boot_b', 'erase userdata/super/metadata', 'flashing lock', 'delete unknown GPT'):
            self.assertTrue(any(rule.startswith('DO NOT ') and action in rule for rule in card['guardrails']))

    def test_multiple(self):
        self.devices += 'OTHER\tfastboot\n'
        self.assertEqual(self.run_card('--json')['state'], 'multiple_devices')
        self.assertEqual(len(self.calls), 2)
        self.assertIn('PRIVATE123', self.run_card('--serial', 'PRIVATE123', '--show-serial'))
        self.assertIn('device_not_found', self.run_card('--serial', 'absent'))

    def test_untrusted_values(self):
        self.values['product'] = 'PRIVATE123'
        self.values['current-slot'] = '/home/user'
        self.assertEqual(self.run_card('--json')['state'], 'wrong_device')
        self.values['product'] = 'piano'
        self.assertIn('incomplete', self.run_card())
        self.devices = '-s\tfastboot\n'
        self.assertIn('invalid_serial', self.run_card())

    def test_states(self):
        for key, value, state in [('slot-successful:a', 'no', 'slot_a_unhealthy'),
                                  ('unlocked', 'no', 'locked'), ('current-slot', 'b', 'slot_b')]:
            self.values[key] = value
            self.assertIn(state, self.run_card())
        self.devices = ''
        self.assertIn('device_not_found', self.run_card())
        for failure in [FileNotFoundError('/home/user'), subprocess.TimeoutExpired('PRIVATE123', 1)]:
            self.assertIn('fastboot_unavailable', self.run_card(mock=failure))

    def test_refuse_write_options(self):
        with contextlib.redirect_stderr(io.StringIO()):
            for flag in ['--execute', '--erase-android']:
                with self.assertRaises(SystemExit) as error:
                    self.run_card(flag)
                self.assertEqual(error.exception.code, 2)
        self.assertEqual(self.calls, [])

    def test_inspect_still_connects_to_ram(self):
        for flag in ('--installer-image', '--bundle'):
            with self.subTest(flag=flag), patch.object(main, 'Installer') as installer, patch('os.umask'):
                app = installer.return_value
                app.apply = False
                main.cli(['inspect', '--serial', 'PRIVATE123', flag, 'asset'])
                args = installer.call_args.args[0]
                self.assertEqual(getattr(args, flag[2:].replace('-', '_')), Path('asset'))
                app.connect.assert_called_once_with()
                app.inspect.assert_called_once_with()
                app.finish_preview.assert_called_once_with()

    def test_guardrails_preserve_refusals(self):
        for reason in ('Only active slot A is supported', 'Not running the RAM installer',
                       'This installer lacks host-only startup support',
                       'Protected partition pair x/y differs from the supported layout', 'Unfinished LP snapshot'):
            out = io.StringIO()
            error = ValueError(reason)
            with contextlib.redirect_stderr(out), patch.object(main, 'Installer', side_effect=error), \
                 self.assertRaises(ValueError) as raised:
                main.run_host(None)
            self.assertIs(raised.exception, error)
            for token in ('停止', 'DO NOT', 'tools/install preflight'):
                self.assertIn(token, out.getvalue())


if __name__ == "__main__":
    unittest.main()
