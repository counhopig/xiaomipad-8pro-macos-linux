# SPDX-License-Identifier: BSD-2-Clause-Patent
import contextlib
import email.utils
import errno
import http.client
import io
import json
import os
import ssl
import subprocess
from pathlib import Path
import runpy
import signal
import sys
import tempfile
import time
import tomllib
import unittest
from unittest.mock import MagicMock, Mock, call, patch

REPO = Path(__file__).resolve().parents[2]
OPEN = 'urllib.request.AbstractHTTPHandler.do_open'
sys.path.insert(0, str(REPO / 'tools/installer'))
import owner_inputs as owner
from owner_inputs import calibration as cal


def fixture(panel=26):
    cfg = dict(project_vendor_id=panel, hal_row_num=40, hal_col_num=60, normal_super_resolution=10,
               display_x_resolution=2136, display_y_resolution=3200, cfg_lcd_base_edge=100)
    for side in cal.SUFFIXES:
        cfg['cfg_lcd_' + side + '_edge'] = 2
        cfg['cfg_k_' + side + '_edge'] = 5
    cfg['default_mapping_x'] = '{' + ','.join(str(i // 60 * 50) for i in range(2400)) + ',}'
    cfg['default_mapping_y'] = '{' + ','.join(str(i % 60 * 50) for i in range(2400)) + '}'
    return '\n'.join(f'{k}={v}' for k, v in cfg.items()).encode()


class Touch(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def test_panel_numeric_only(self):
        for vendor, panel in ((4, 'csot'), (26, 'boe')):
            data = cal.extract(fixture(vendor) + b'\nother=PRIVATE', panel)
            self.assertEqual(len(data.split()), 104)
            self.assertTrue(all(n.isdigit() for n in data.split()))
            self.assertRaises(ValueError, cal.validate, data, 'boe' if panel == 'csot' else 'csot')

    def test_invalid_geometry_and_syntax(self):
        raw = fixture()
        for invalid in [raw[:-1], raw + b'\nproject_vendor_id=26', raw.replace(b'=40', b'=41'),
                        raw.replace(b'{0,0', b'{0,1'), raw.replace(b'=26', b'=26+0'), raw.replace(b'=26', b'=4'),
                        raw.replace(b'edge=5', b'edge=-1'), raw.replace(b'=2136', b'=3200'),
                        raw.replace(b'{0,50', b'{0,0'), b'x' * (cal.MAX_INI + 1)]:
            self.assertRaises(ValueError, cal.extract, invalid, 'boe')

    def test_allowlist_and_no_follow(self):
        for d in ('vendor/etc', 'odm/etc'):
            (self.root / d).mkdir(parents=True)
        path = self.root / 'odm/etc/piano_nova_boe_thp_config.ini'
        path.write_bytes(fixture())
        self.assertEqual(cal.probe(self.root, 'boe'), cal.extract(fixture(), 'boe'))
        other = self.root / 'vendor/etc' / path.name
        other.write_bytes(fixture())
        self.assertRaises(ValueError, cal.probe, self.root, 'boe')
        other.unlink()
        other.symlink_to(path)
        self.assertRaises(OSError, cal.probe, self.root, 'boe')

    def test_no_cross_device_or_modified_cache(self):
        data = cal.extract(fixture(), 'boe')
        args = ('UNIT', 'boe', 'a' * 64)
        cal.publish(self.root, *args, data)
        self.assertRaises(FileNotFoundError, cal.cached, self.root, 'OTHER', *args[1:])
        (self.root / cal.name(*args)).write_bytes(data)
        self.assertRaises(ValueError, cal.cached, self.root, *args)

    def test_no_partial_radio_on_bad_firmware(self):
        dest = self.root / 'ram'
        for wireless in (True, False):
            with self.assertRaises(ValueError):
                owner.aliases(self.root, dest, wireless=wireless)
            self.assertFalse(dest.exists())


class Wireless(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.net = runpy.run_path(str(REPO / 'boot/installer/installer-net'))['main'].__globals__
        self.net.update(NET=self.root, RESOLV=self.root / 'resolv', READY=self.root / 'ready', quiet=Mock())

    def test_phy_and_temporary_address(self):
        device = self.root / 'wlan0'
        (device / 'phy80211').mkdir(parents=True)
        self.assertEqual(self.net['interface'](), 'wlan0')
        (device / 'address').write_text('00:02:03:04:05:06')
        self.net['ensure_address']('wlan0')
        self.net['quiet'].assert_not_called()
        (device / 'address').write_text('00:00:00:00:00:00')
        self.net['ensure_address']('wlan0')
        self.assertEqual(int(self.net['quiet'].call_args.args[0][-1][:2], 16) & 3, 2)

    def test_staging_before_insmod(self):
        with patch.object(owner, 'aliases', side_effect=ValueError):
            self.assertRaises(ValueError, self.net['start'])
            self.net['quiet'].assert_not_called()
        with patch.object(owner, 'aliases'), patch.dict(self.net, interface=Mock(), ensure_address=Mock()):
            self.net['start']()
        self.assertTrue(self.net['quiet'].call_args.args[0][-1].endswith('/ath12k_wifi7.ko'))

    def test_secret_never_passed_to_process_or_log(self):
        wpa = Mock(ifname='wlan0')
        wpa.request.side_effect = lambda cmd: '1' if cmd == 'ADD_NETWORK' else 'OK'
        wpa.status.return_value = dict(wpa_state='COMPLETED', id='1')
        secret = 'synthetic-passphrase'
        logs = io.StringIO()
        with patch('subprocess.run', return_value=Mock(returncode=0)) as run, \
                contextlib.redirect_stdout(logs), contextlib.redirect_stderr(logs), \
                patch.dict(self.net, check_names=Mock(), set_clock=Mock()):
            self.net['connect'](wpa, '测试', secret)
        self.assertNotIn(secret, str(run.call_args_list) + logs.getvalue())
        self.assertNotIn(secret.encode(), self.net['READY'].read_bytes())
        self.assertIn('SET_NETWORK 1 ssid ' + '测试'.encode().hex(), str(wpa.request.call_args_list))
        for ssid, psk in [('abc', 'bad\npassword'), ('bad\nssid', secret), ('abc', 'short')]:
            self.assertRaisesRegex(SystemExit, 'auth', self.net['connect'], wpa, ssid, psk)

    def test_dhcp_and_dns_fail_closed(self):
        wpa = Mock(ifname='wlan0')
        wpa.request.side_effect = lambda cmd: '2' if cmd == 'ADD_NETWORK' else 'OK'
        wpa.status.return_value = dict(wpa_state='COMPLETED', id='2')
        with patch('subprocess.run', return_value=Mock(returncode=1)):
            self.assertRaisesRegex(SystemExit, 'dhcp', self.net['connect'], wpa, 'test', '')
        self.assertFalse(self.net['READY'].exists())
        with patch('urllib.request.getproxies', return_value={}):
            self.assertRaisesRegex(SystemExit, 'dns', self.net['check_names'])

    def test_only_sanitized_reason_reaches_setup(self):
        for exc, reason in ((SystemExit('auth'), 'auth'), (SystemExit('dhcp'), 'dhcp'),
                            (SystemExit('dns'), 'dns'), (SystemExit('sensitive data'), 'timeout'),
                            (ValueError('sensitive data'), 'timeout')):
            with patch.dict(self.net, main=Mock(side_effect=exc)), contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(self.net['run'](), 1)
                self.assertEqual(out.getvalue(), reason + '\n')

    def test_untrusted_clock(self):
        with patch(OPEN, side_effect=OSError) as request, patch('time.clock_settime') as clock:
            self.assertRaisesRegex(SystemExit, 'timeout', self.net['set_clock'])
            lock = tomllib.loads((REPO / 'pins/installer.lock.toml').read_text())
            self.assertEqual([c.args[1].full_url for c in request.call_args_list], lock['clock']['head_urls'])
            self.assertTrue(request.call_args.args[1].full_url.startswith('https://'))
            self.assertTrue(request.call_args.kwargs['context'].check_hostname)
            clock.assert_not_called()

    def test_scan_and_select_preserve_trailing_spaces(self):
        wpa = self.net['Supplicant'].__new__(self.net['Supplicant'])
        wpa.sock = Mock()
        wpa.sock.recv.side_effect = [b'OK\n', b'OK\n', b'<3>CTRL-EVENT-SCAN-RESULTS\n',
                                     b'header\nxx\t1\t-70\t[RSN]\tCafe\nzz\t1\t-50\t[RSN]\tCafe  \r\n']
        wpa.events = []
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.net['scan'](wpa)
        names = [json.loads(line)['ssid'] for line in out.getvalue().splitlines()]
        self.assertEqual(names, ['Cafe  ', 'Cafe'])
        wpa.sock.recv.side_effect = [b'OK', b'0', b'FAIL']
        self.assertRaisesRegex(SystemExit, 'auth', self.net['connect'], wpa, names[0], '')
        wpa.sock.send.assert_called_with(b'SET_NETWORK 0 ssid 436166652020')

    def test_lease_without_optional_fields(self):
        hook = (REPO / 'boot/installer/udhcpc.script').read_text().replace('/run/', str(self.root) + '/')
        hook = 'ip() { echo "$*"; }\n' + hook
        shell = [os.environ['ARM_QEMU'], os.environ['ARM_BUSYBOX'], 'sh'] if 'ARM_BUSYBOX' in os.environ else ['sh']
        resolver = self.root / 'resolv.conf'

        def lease(event, **opts):
            return subprocess.check_output([*shell, '-s', event], text=True, input=hook,
                                           env=dict(opts, interface='wlan0', ip='192.0.2.5', PATH='/usr/bin:/bin'))
        self.assertIn('route add default', lease('bound', router='192.0.2.1', dns='192.0.2.2 192.0.2.3'))
        self.assertEqual(resolver.read_text(), 'nameserver 192.0.2.2\nnameserver 192.0.2.3\n')
        for event in ('renew', 'bound', 'deconfig'):
            resolver.write_text('stale')
            self.assertNotIn('route add default', lease(event))
            self.assertEqual(resolver.read_text(), '')
            self.assertFalse(resolver.with_suffix('.conf.new').exists())
        lease('renew', dns='192.0.2.2')
        self.assertEqual(resolver.read_text(), 'nameserver 192.0.2.2\n')
        lease('bound', router='192.0.2.1')
        self.assertEqual(resolver.read_text(), '')

    def test_scan_redaction(self):
        wpa = Mock()
        wpa.event.return_value = 'CTRL-EVENT-SCAN-RESULTS'
        wpa.request.side_effect = ['OK', 'OK', 'header\nxx\t1\t-70\t[RSN]\tCafe\nzz\t1\t-50\t[RSN]\tCafe\n']
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.net['scan'](wpa)
        self.assertEqual(json.loads(out.getvalue()), dict(ssid='Cafe', signal=4, secure=True))


class Clock(unittest.TestCase):
    floor = 1798436078
    ceiling = 4102444800
    downgrade = 'http://github.com/'

    def setUp(self):
        self.net = runpy.run_path(str(REPO / 'boot/installer/installer-net'))['main'].__globals__
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.marker = self.root / 'clock-unconfirmed'
        self.clock = Mock(CLOCK_REALTIME=time.CLOCK_REALTIME)
        self.clock.time.return_value = 17.25
        self.clock.monotonic.return_value = 16
        self.clock.clock_settime.side_effect = self.set_time
        self.net.update(time=self.clock, CLOCK_FLOOR=self.floor, CLOCK_UNCONFIRMED=self.marker)
        self.sync = self.net['set_clock']
        self.flags = ssl.create_default_context().verify_flags

    def set_time(self, clock, epoch):
        self.assertEqual(clock, time.CLOCK_REALTIME)
        if epoch < self.clock.monotonic():
            raise OSError(errno.EINVAL, 'below monotonic')
        self.clock.time.return_value = epoch

    def test_floor_from_board(self):
        board = self.root / 'installer-board'
        read = self.net['clock_floor']
        self.assertEqual(read(board), 1767225600)
        for epoch in (0, self.floor):
            board.write_text(f'DISK=/dev/sda\nCLOCK_FLOOR={epoch}\nSESSION_SECONDS=900\n')
            self.assertEqual(read(board), max(epoch, 1767225600))

    def reply(self, epoch, age=None, url='https://www.apple.com.cn/', code=200, location=None):
        headers = {}
        if epoch is not None:
            headers['Date'] = epoch if isinstance(epoch, str) else email.utils.formatdate(epoch, usegmt=True)
        if age is not None:
            headers['Age'] = age
        if location:
            headers['location'] = location
        response = MagicMock(url=url, headers=headers, code=code)
        response.info.return_value = headers
        response.__enter__.return_value = response
        return response

    def check_head(self, request, provisional=False, url='https://www.apple.com.cn/'):
        connection, head = request.args
        self.assertIs(connection, http.client.HTTPSConnection)
        self.assertEqual((head.get_method(), head.full_url), ('HEAD', url))
        self.assertEqual(head.get_header('Cache-control'), 'no-cache')
        context = request.kwargs['context']
        self.assertTrue(context.check_hostname)
        self.assertEqual(context.verify_mode, ssl.CERT_REQUIRED)
        self.assertEqual(context.verify_flags, self.flags | (0x200000 if provisional else 0))
        return context

    def test_strict_rtc_drift(self):
        for drift in (0, 60, -60, 61, -61, 86400, -86400, 86401, -86401):
            now = self.floor + 86401
            self.clock.time.return_value = now
            self.clock.clock_settime.reset_mock()
            with self.subTest(drift=drift), patch(OPEN, return_value=self.reply(now + drift)) as url:
                if abs(drift) > 86400:
                    self.assertRaisesRegex(SystemExit, 'timeout', self.sync)
                else:
                    self.sync()
                url.assert_called_once()
                self.check_head(url.call_args)
                if 60 < abs(drift) <= 86400:
                    self.clock.clock_settime.assert_called_once_with(time.CLOCK_REALTIME, now + drift)
                else:
                    self.clock.clock_settime.assert_not_called()

    def test_invalid_time_never_sets_clock(self):
        for local in (0, self.floor):
            self.clock.time.return_value = local
            for args in [(None,), ('not a date',), ('Tue, 01 Jan 2030 00:00:00',),
                         (self.floor - 1,), (self.floor - 1, '1'), (self.ceiling,), (self.ceiling - 1, '1'),
                         (self.floor, '0', self.downgrade),
                         *((self.floor, age) for age in ('-1', '3601', '9' * 5000, 'foo', '1.5', '+5'))]:
                with self.subTest(local=local, args=str(args)[:70]), patch(
                        OPEN, return_value=self.reply(*args)) as url:
                    self.assertRaisesRegex(SystemExit, 'timeout', self.sync)
                    first, second = url.call_args_list
                    self.check_head(first, provisional=local == 0)
                    self.check_head(second, provisional=local == 0, url='https://github.com/')
                    self.clock.clock_settime.assert_not_called()
                    self.assertFalse(self.marker.exists())

    def test_embedded_clock_fallback_avoids_github(self):
        fallback = 'https://www.apple.com/'
        self.net['PREBUILT'] = self.root
        with patch(OPEN, side_effect=[TimeoutError(), self.reply(self.floor, url=fallback),
                                      self.reply(self.floor, url=fallback)]) as url:
            self.sync()
        primary, provisional, strict = url.call_args_list
        self.check_head(primary, True)
        self.check_head(provisional, True, fallback)
        self.check_head(strict, False, fallback)

    def test_fallback_confirms_on_same_host(self):
        fallback = 'https://github.com/'
        for failure in (TimeoutError(), ssl.SSLError(), self.reply(self.floor, code=403),
                        self.reply(self.floor - 1), self.reply('bad')):
            with self.subTest(failure=failure):
                self.clock.time.return_value = 17.25
                with patch(OPEN, side_effect=[failure, self.reply(self.floor, url=fallback),
                                              self.reply(self.floor, url=fallback)]) as url:
                    self.sync()
                primary, provisional, strict = url.call_args_list
                self.assertEqual(self.clock.time(), self.floor)
                self.check_head(primary, provisional=True)
                self.assertIsNot(self.check_head(provisional, True, fallback), self.check_head(strict, False, fallback))
                self.assertFalse(self.marker.exists())

    def test_bootstrap_requires_fresh_strict_context(self):
        now = self.floor + 3600
        with patch(OPEN, side_effect=[self.reply(self.floor, '3600'), self.reply(now + 60)]) as url:
            self.sync()
        first, second = url.call_args_list
        self.assertIsNot(self.check_head(first, provisional=True), self.check_head(second))
        self.clock.clock_settime.assert_called_once_with(time.CLOCK_REALTIME, now)
        self.assertFalse(self.marker.exists())

    def prepare_connect(self):
        wpa = Mock(ifname='wlan0')
        wpa.request.side_effect = lambda cmd: '2' if cmd == 'ADD_NETWORK' else 'OK'
        wpa.status.return_value = dict(wpa_state='COMPLETED', id='2')
        self.net.update(READY=self.root / 'ready', RESOLV=self.root / 'resolv', check_names=Mock(),
                        interface=Mock(return_value='wlan0'), Supplicant=Mock(return_value=wpa))
        self.enterContext(patch('subprocess.run', return_value=Mock(returncode=0)))
        return wpa

    def test_failed_confirmation_rolls_back_before_ready(self):
        wpa = self.prepare_connect()
        ready = self.net['READY']
        now = self.floor + 100
        for bad in (ssl.SSLError(), TimeoutError(), SystemExit('timeout'),
                    self.reply(now + 61), self.reply(now - 61), self.reply(None),
                    self.reply(now, '-1'), self.reply(now, '0', self.downgrade), self.reply(self.floor - 1)):
            ready.write_text('2')
            self.clock.clock_settime.reset_mock()
            with self.subTest(bad=bad), patch(OPEN, side_effect=[self.reply(now), bad]) as url:
                with self.assertRaises((OSError, SystemExit)):
                    self.net['connect'](wpa, 'test', '')
                self.assertFalse(ready.exists())
                self.assertTrue(self.marker.is_file())
                self.check_head(url.call_args_list[1])
                self.assertEqual(self.clock.clock_settime.call_args_list,
                                 [call(time.CLOCK_REALTIME, now), call(time.CLOCK_REALTIME, 17.25)])

    def test_rollback_error_preserves_original_failure(self):
        self.clock.clock_settime.side_effect = [None, PermissionError()]
        with patch(OPEN, side_effect=[self.reply(self.floor), ssl.SSLError()]):
            self.assertRaises(ssl.SSLError, self.sync)
        self.assertEqual(self.clock.clock_settime.call_args_list[-1], call(time.CLOCK_REALTIME, 17.25))
        self.assertTrue(self.marker.is_file())

    def test_delayed_rollback_tracks_linux_monotonic_limit(self):
        for offset in (0.05, 30):
            self.clock.monotonic.return_value = 90
            self.clock.time.return_value = 90 + offset

            def delayed(context, url):
                if self.clock.time() < self.floor:
                    return self.floor
                self.clock.monotonic.return_value += 0.25
                raise ssl.SSLError()

            with self.subTest(offset=offset), patch.dict(self.net, https_time=delayed):
                self.assertRaises(ssl.SSLError, self.sync)
                self.assertGreater(self.clock.time(), self.clock.monotonic())
                self.assertLess(self.clock.time(), self.floor)
                self.assertAlmostEqual(self.clock.time(), 90.25 + max(1, offset))
                self.assertTrue(self.marker.is_file())

    def test_failed_rollback_requires_bootstrap_on_retry(self):
        def denied(clock, epoch):
            self.assertEqual(self.marker.stat().st_mode & 0o777, 0o600)
            if epoch < self.floor:
                raise OSError(errno.EINVAL, 'cannot restore')
            self.set_time(clock, epoch)

        self.clock.clock_settime.side_effect = denied
        with patch(OPEN, side_effect=[self.reply(self.floor), ssl.SSLError()]):
            self.assertRaises(ssl.SSLError, self.sync)
        self.assertEqual(self.clock.time(), self.floor)
        self.assertTrue(self.marker.is_file())
        # The previous provisional value is above the floor. Never restore it on another failure.
        self.clock.clock_settime.reset_mock()
        with patch(OPEN, side_effect=[self.reply(self.floor + 1), ssl.SSLError()]):
            self.assertRaises(ssl.SSLError, self.sync)
        self.clock.clock_settime.assert_called_once_with(time.CLOCK_REALTIME, self.floor + 1)
        self.assertTrue(self.marker.is_file())
        with patch(OPEN, side_effect=[self.reply(self.floor), self.reply(self.floor)]) as url:
            self.sync()
        first, second = url.call_args_list
        self.check_head(first, provisional=True)
        self.check_head(second)
        self.assertFalse(self.marker.exists())

    def test_missing_marker_directory_blocks_tentative_write(self):
        self.net['CLOCK_UNCONFIRMED'] = self.root / 'missing' / 'clock-unconfirmed'
        with patch(OPEN, return_value=self.reply(self.floor)):
            self.assertRaises(OSError, self.sync)
        self.clock.clock_settime.assert_not_called()

    def test_alarm_rolls_back_before_cli_timeout(self):
        self.prepare_connect()
        self.net['READY'].write_text('2')
        self.addCleanup(signal.signal, signal.SIGALRM, signal.getsignal(signal.SIGALRM))

        def interrupt(context, url):
            if self.clock.time() < self.floor:
                return self.floor
            self.clock.monotonic.return_value += 0.25
            signal.raise_signal(signal.SIGALRM)

        with (patch.dict(self.net, https_time=interrupt), patch('os.umask') as mask, patch('signal.alarm') as alarm,
              patch.object(sys, 'argv', ['installer-net', 'connect']), contextlib.redirect_stdout(io.StringIO()) as out,
              patch.object(sys, 'stdin', Mock(buffer=io.BytesIO(b'{"ssid":"test","psk":""}')))):
            self.assertEqual(self.net['run'](), 1)
        mask.assert_called_once_with(0o077)
        alarm.assert_called_once_with(90)
        self.assertEqual(out.getvalue(), 'timeout\n')
        self.assertEqual(self.clock.time(), 17.5)
        self.assertTrue(self.marker.is_file())
        self.assertFalse(self.net['READY'].exists())

    def test_never_follows_clock_redirects(self):
        # Exercise the actual opener, with only the connection layer replaced.
        for code in (301, 302, 303, 307, 308):
            for target in (self.downgrade, 'https://api.github.com/', '/elsewhere'):
                self.clock.time.return_value = 17.25
                responses = [self.reply(None, code=code, location=target),
                             self.reply(None, code=301, location='https://github.com/'),
                             self.reply(self.floor), self.reply(self.floor)]
                with self.subTest(code=code, target=target), patch(OPEN, side_effect=responses) as url:
                    self.assertRaisesRegex(SystemExit, 'timeout', self.sync)
                    first, second = url.call_args_list
                    self.check_head(first, provisional=True)
                    self.check_head(second, True, 'https://github.com/')
                    self.clock.clock_settime.assert_not_called()
                    self.assertFalse(self.marker.exists())

    def test_strict_redirects_also_stop_before_next_request(self):
        redirect = self.reply(None, code=302, location=self.downgrade)
        self.clock.time.return_value = self.floor
        with patch(OPEN, return_value=redirect) as url:
            self.assertRaisesRegex(SystemExit, 'timeout', self.sync)
            first, second = url.call_args_list
            self.check_head(first)
            self.check_head(second, url='https://github.com/')
            self.clock.clock_settime.assert_not_called()
        self.clock.time.return_value = 17.25
        with patch(OPEN, side_effect=[self.reply(self.floor), redirect]) as url:
            self.assertRaises(OSError, self.sync)
            self.assertEqual(url.call_count, 2)
            self.check_head(url.call_args)
            self.assertEqual(self.clock.time(), 17.25)
            self.assertTrue(self.marker.is_file())

    def test_proxy_tunnels_both_heads(self):
        proxy = 'http://192.0.2.1:3128'
        with patch.dict(os.environ, http_proxy=proxy, https_proxy=proxy, clear=True), \
                patch('http.client.HTTPSConnection') as connection:
            self.net['check_names']()
            response = MagicMock(code=200, status=200, reason='OK',
                                 headers={'Date': email.utils.formatdate(self.floor, usegmt=True)})
            response.__enter__.return_value = response
            connection.return_value.getresponse.return_value = response
            self.sync()
        self.assertEqual([c.args[0] for c in connection.call_args_list], ['192.0.2.1:3128'] * 2)
        self.assertEqual([c.args[0] for c in connection.return_value.set_tunnel.call_args_list], ['www.apple.com.cn'] * 2)
        self.assertEqual([c.kwargs['context'].verify_flags for c in connection.call_args_list],
                         [self.flags | 0x200000, self.flags])


if __name__ == '__main__':
    unittest.main()
