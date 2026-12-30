# SPDX-License-Identifier: BSD-2-Clause-Patent
"""LVGL protocol gates and the actual ACM shell sharing the tablet's advisory lock."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
import pty
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from urllib.parse import urlsplit, urlunsplit
from unittest.mock import Mock, patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
sys.path.insert(0, str(REPO / 'tests/installer'))
import setup_server as setup
import tablet
from transport import Serial
from test_tablet import factory


class Server(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.object(setup, 'HOST', str(self.root / 'installer-host')))
        self.enterContext(patch.object(setup, 'WRITER', str(self.root / 'installer-writer')))
        self.sent = []
        self.reboot = Mock()
        self.server = setup.Server(lambda line: self.sent.append(json.loads(line)), mark=Mock(), reboot=self.reboot,
                                   release={'version': '2.0.0', 'macos': '27.3 (26C62)'})
        self.probe = Mock(table=factory(), existing='stock', model={'name': 'Xiaomi Pad 8 Pro'})
        self.probe.power.return_value = (65, True)
        self.probe.installed_layout.return_value = None
        self.probe.modes.return_value = ['install']
        self.probe.path.return_value = self.root / 'meminfo'
        self.server.probe = self.probe
        self.server.esp, self.server.stopped = {}, {}
        self.server.touch = Mock()
        self.server.touch.poll.return_value = None
        self.server.send(self.server.welcome())

    def action(self, kind, **kwargs):
        self.server.handle(dict(action=kind, **kwargs))

    def confirm_screen(self):
        self.action('mode', value='install')
        self.assertEqual(self.sent[-1]['screen'], 'layouts')
        self.assertEqual({item['id'] for item in self.sent[-1]['options']}, set(tablet.LAYOUTS))
        self.action('layout', id='android-macos', sizes={'android': 40}, region='en_US')
        self.assertEqual(self.sent[-1]['screen'], 'account')
        with patch.object(self.server, 'online', return_value=True):
            self.action('default_account')
        self.assertEqual(self.sent[-1]['screen'], 'confirm')
        self.assertEqual(self.sent[-1]['erase'], ['android_data'])
        self.assertEqual(self.sent[-1]['keep'], ['android_system'])

    def test_confirm_requires_current_screen_and_consumes_once(self):
        self.action('confirm')
        self.assertIsNone(self.server.worker)
        self.action('mode', value='restore-android')
        self.assertEqual(self.sent[-1]['screen'], 'welcome')
        self.confirm_screen()
        self.action('back')
        self.action('confirm')
        self.assertIsNone(self.server.worker)
        with patch.object(self.server, 'online', return_value=True):
            self.action('default_account')
        with patch.object(self.server, 'transaction') as run:
            self.action('confirm')
            self.server.worker.join(2)
            self.action('confirm')
            run.assert_called_once_with()

    def test_error_is_not_an_old_confirmation(self):
        self.confirm_screen()
        self.server.fail('check', RuntimeError('super secret diagnostic'))
        self.action('confirm')
        self.assertIsNone(self.server.worker)
        self.assertNotIn('secret', str(self.sent))
        self.assertIsNone(self.sent[-1]['log'])

    def test_only_safe_step_tail_and_reason_reach_screen(self):
        for step in ('check', 'download', 'assemble'):
            self.server.report('STEP ' + step)
        self.server.report('STEP /home/private/serial')
        self.server.fail('private', ValueError('Protected partition /home/private/secret'))
        self.assertEqual(self.sent[-1], dict(screen='error', step='check', reason='gpt',
                                             tail=['download', 'assemble'], log=None))
        self.server.fail('boot', ValueError('serial private password'))
        self.assertEqual(self.sent[-1]['reason'], 'check')
        self.assertNotIn('private', str(self.sent))

    def test_disconnect_refuses_write(self):
        self.confirm_screen()
        self.server.touch.poll.return_value = 1
        with patch.object(self.server, 'transaction') as run:
            self.action('confirm')
            self.server.worker.join(2)
            run.assert_not_called()
        self.assertEqual(self.sent[-1]['screen'], 'read_only')
        self.assertEqual(self.sent[-1]['reason'], 'touch')
        self.action('reboot')
        self.reboot.assert_not_called()

    def test_worker_blocks_reboot_and_cancel_only_during_download(self):
        self.server.worker = threading.current_thread()
        with patch.object(self.server, 'active_step', return_value='boot'):
            self.action('change_network')
            self.action('reboot')
        self.reboot.assert_not_called()
        self.assertFalse(self.server.network_change.is_set())
        with patch.object(self.server, 'active_step', return_value='download'):
            self.action('change_network')
        self.assertFalse(self.server.transferred('download', 1, 10))

    def test_psk_on_stdin_only_and_no_diagnostics(self):
        self.server.send(dict(screen='wifi', networks=[]))
        key = 'not-a-real-key'
        with patch('subprocess.run', return_value=Mock(returncode=1, stdout=key)) as network:
            self.action('wifi_connect', ssid='客厅', psk=key)
        args = network.call_args
        self.assertEqual(args.args[0], ['installer-net', 'connect'])
        self.assertEqual(json.loads(args.kwargs['input']), {'ssid': '客厅', 'psk': key})
        self.assertNotIn(key, self.server.log.text() + str(self.sent))
        self.assertEqual(self.sent[-1]['error'], 'timeout')

    def test_confirm_before_missing_touch_cache_hits_allocated_cow(self):
        self.server.make = Mock(return_value=self.probe)
        self.server.touch = None
        self.probe.read_esp.return_value = {}
        self.probe.bootstrap.side_effect = ValueError('Unfinished LP snapshot')
        self.server.start()
        self.assertEqual([c[0] for c in self.probe.method_calls[-3:]],
                         ['confirm_environment', 'bootstrap', 'cleanup'])
        self.assertEqual(self.sent[-1]['screen'], 'read_only')

        self.assertEqual(self.sent[-1]['reason'], 'cow')

    def test_wrong_board_read_only_and_network_never_started(self):
        self.server.make = Mock(return_value=self.probe)
        self.probe.connect.side_effect = ValueError('wrong board')
        self.server.touch = None
        with patch('subprocess.Popen') as start:
            self.server.start()
            start.assert_not_called()
        self.probe.cleanup.assert_called_once_with()
        self.assertEqual(self.sent[-1]['screen'], 'read_only')
        self.action('mode', value='install')
        self.assertEqual(self.server.screen, 'read_only')

    def test_low_power_no_confirmation(self):
        self.probe.check_power.side_effect = ValueError('low power')
        self.action('mode', value='install')
        self.action('layout', id='android-macos')
        with patch.object(self.server, 'online', return_value=True):
            self.action('default_account')
        self.assertEqual(self.server.screen, 'error')
        self.action('confirm')
        self.assertIsNone(self.server.worker)

    def test_host_latch_overrides_pending_confirmation(self):
        self.confirm_screen()
        Path(setup.HOST).touch()
        self.action('confirm')
        self.assertEqual(self.server.screen, 'host_busy')
        self.assertIsNone(self.server.worker)
        with self.assertRaises(setup.HostBusy), setup.writer():
            self.fail('host latch bypassed')

    @unittest.skipUnless(shutil.which('flock'), 'requires POSIX flock utility')
    def test_real_acm_server_excludes_local_worker_both_directions(self):
        script = (REPO / 'boot/installer/server').read_text()
        board = self.root / 'board'
        board.touch()
        script = script.replace('/etc/installer-board', str(board)).replace('/run/', str(self.root) + '/')
        with setup.writer():
            response = subprocess.check_output(['sh', '-c', script], input='I1 echo host-wrote\n', text=True)
            self.assertIn('END I1 75', response)
            self.assertNotIn('host-wrote', response)
            self.assertFalse(Path(setup.HOST).exists())
        with subprocess.Popen(['sh', '-c', script], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as host:
            host.stdin.write('I2 echo acquired\n')
            host.stdin.flush()
            self.assertEqual([host.stdout.readline().strip() for _ in range(5)], ['', 'BEGIN I2', 'acquired', '', 'END I2 0'])
            with self.assertRaises(setup.HostBusy), setup.writer():
                self.fail('concurrent writer')
            host.stdin.close()
        self.assertTrue(Path(setup.HOST).is_file())
        with self.assertRaises(setup.HostBusy), setup.writer():
            self.fail('UI could race a reconnect')

    @unittest.skipUnless(shutil.which('flock'), 'requires POSIX flock utility')
    def test_host_first_inspection_waits_for_probe_once(self):
        script = (REPO / 'boot/installer/server').read_text()
        board = self.root / 'board'
        board.touch()
        script = script.replace('/etc/installer-board', str(board)).replace('/run/', str(self.root) + '/')
        script = script.replace('PATH=/bin', f'PATH={self.root}:/bin')
        device = self.root / 'installer-device'
        counter = self.root / 'calls'
        device.write_text(f'#!/bin/sh\necho "$1" >>{counter}\necho MODEL=fixture\n')
        device.chmod(0o755)
        master, slave = pty.openpty()
        self.addCleanup(os.close, slave)
        self.addCleanup(os.close, master)
        serial = Serial(os.ttyname(slave))
        self.addCleanup(serial.close)
        begun, probing = threading.Event(), threading.Event()
        original = serial.line

        def line(deadline):
            value = original(deadline)
            if value == b'BEGIN I1':
                begun.set()
            return value

        def bootstrap():
            probing.set()
            if not begun.wait(5):
                raise TimeoutError()
            return 'fixture'

        self.server.make = Mock(return_value=self.probe)
        self.server.touch = None
        self.probe.read_esp.return_value = {}
        self.probe.bootstrap.side_effect = bootstrap
        host = subprocess.Popen(['sh', '-c', script], stdin=master, stdout=master)
        try:
            with patch.object(serial, 'line', line), patch('subprocess.Popen'), \
                    patch.object(self.server, 'network_command'), ThreadPoolExecutor() as jobs:
                start = jobs.submit(self.server.start)
                self.assertTrue(probing.wait(5))
                self.assertEqual(serial.run('installer-device inspect', quiet=True, timeout=8), 'MODEL=fixture')
                start.result(timeout=5)
        finally:
            host.terminate()
            host.wait(timeout=3)
        self.assertTrue(Path(setup.HOST).is_file())
        self.assertEqual(counter.read_text().splitlines(), ['inspect'])
        with self.assertRaises(setup.HostBusy), setup.writer():
            self.fail('lost ACM ownership')

    def test_resume_skips_network(self):
        self.probe.modes.return_value = ['update']
        self.probe.installed_layout.return_value = 'android-macos'
        self.probe.table = tablet.new_table(factory(), 'android-macos', {})
        self.server.esp = {'txn': True}
        self.server.send(self.server.welcome())
        with patch.object(self.server, 'online', side_effect=AssertionError('network used')):
            self.action('mode', value='update')
        self.assertEqual(self.server.screen, 'confirm')

    def test_candidate_waits_for_its_final_instead_of_offering_a_downgrade(self):
        self.probe.modes.return_value = ['update-installer']
        self.server.release['version'] = '2.0.0-rc1'
        self.server.checking = threading.current_thread()
        self.server.checked({'version': '1.4.0'}, None)
        self.assertEqual(self.sent[-1]['update_check']['state'], 'up_to_date')
        self.server.checking = threading.current_thread()
        with patch.object(tablet, 'SELF_IMAGE', Path(__file__)):
            self.server.checked({'version': '2.0.0'}, None)
        self.assertEqual(self.sent[-1]['screen'], 'confirm')
        self.assertEqual(self.sent[-1]['target_version'], '2.0.0')

    def release_action(self, kind, **kwargs):
        # Capture the worker while its result still waits for the dispatch lock.
        with self.server.turn:
            self.server.dispatch(dict(action=kind, **kwargs))
            return self.server.checking

    def test_online_proxy_failure_then_one_release_check_on_the_new_route(self):
        self.probe.modes.return_value = ['update-installer']
        server = self.server
        server.online = Mock(return_value=True)
        server.installer_net = Mock(return_value='')
        routes = []

        def latest():
            routes.append(urlsplit(os.environ['https_proxy']).netloc)
            if len(routes) == 1:
                raise OSError('private proxy diagnostic')
            return None

        server.latest_release = latest
        broken = urlunsplit(('http', 'broken.invalid:1234', '', '', ''))
        with patch.dict(os.environ, https_proxy=broken), patch.object(setup.socket, 'create_connection'):
            self.release_action('check_update').join(5)
            self.assertEqual(self.sent[-1]['update_check']['state'], 'error')
            self.assertNotIn('private', json.dumps(self.sent))
            self.action('change_network')
            self.assertEqual((server.screen, server.mode), ('wifi', 'check-update'))
            self.action('wifi_connect', ssid='home', proxy='bad')
            self.assertEqual(self.sent[-1]['error'], 'proxy')
            self.assertEqual(routes, ['broken.invalid:1234'])
            with server.turn:
                server.dispatch(dict(action='wifi_connect', ssid='home', proxy='good.invalid:8080'))
                retry = server.checking
                server.dispatch(dict(action='wifi_connect', ssid='home', proxy='good.invalid:8080'))
                self.assertIs(server.checking, retry)
            retry.join(5)
        self.assertEqual(routes, ['broken.invalid:1234', 'good.invalid:8080'])
        self.assertEqual(self.sent[-1]['update_check']['state'], 'up_to_date')

    def test_change_network_before_check_and_while_old_result_is_pending(self):
        self.probe.modes.return_value = ['update-installer']
        server = self.server
        server.online = Mock(return_value=True)
        server.installer_net = Mock(return_value='')
        server.latest_release = Mock(return_value={'version': '9.0.0'})
        self.action('change_network')
        self.assertEqual(server.screen, 'wifi')
        server.latest_release.assert_not_called()
        self.action('back')
        with server.turn:
            server.dispatch(dict(action='check_update'))
            old = server.checking
            server.dispatch(dict(action='change_network'))
        old.join(5)
        self.assertEqual((server.screen, server.mode, server.target_release), ('wifi', 'check-update', None))
        server.latest_release.assert_called_once_with()

    def test_host_takes_over_during_wifi_connection(self):
        self.probe.modes.return_value = ['update-installer']
        self.server.latest_release = Mock()
        self.server.scan = Mock(return_value=[])
        self.action('change_network')
        self.server.installer_net = lambda *args, **kwargs: Path(setup.HOST).touch()
        with patch.dict(os.environ):
            self.action('wifi_connect', ssid='home')
        self.assertEqual(self.server.screen, 'host_busy')
        self.server.latest_release.assert_not_called()

    def test_host_takes_over_during_retry(self):
        self.probe.modes.return_value = ['update-installer']
        self.server.installer_net = Mock(return_value='')
        self.server.latest_release = Mock(return_value={'version': '9.0.0'})
        self.action('change_network')
        with patch.dict(os.environ), self.server.turn:
            self.server.dispatch(dict(action='wifi_connect', ssid='home'))
            retry = self.server.checking
            Path(setup.HOST).touch()
        retry.join(5)
        self.assertEqual(self.server.screen, 'host_busy')
        self.assertIsNone(self.server.target_release)

    def test_obsolete_release_check_cannot_replace_progress(self):
        self.server.checking = None
        self.server.send(dict(screen='progress', steps=[]))
        self.server.checked({'version': '9.0.0'}, None)
        self.assertEqual(self.server.screen, 'progress')

    def test_account_validation(self):
        self.assertEqual(setup.account_fault('root', '123456'), 'reserved')
        self.assertEqual(setup.account_fault('../bad', '123456'), 'user')
        self.assertEqual(setup.account_fault('local', '\0'), 'password')
        self.assertIsNone(setup.account_fault('local', '密码'))


if __name__ == '__main__':
    unittest.main()
