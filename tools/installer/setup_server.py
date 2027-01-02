# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run a single local transaction from the LVGL JSON-lines interface, yielding permanently to a connected host."""
import fcntl
import contextlib
import http.client
import io
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import threading
import time
import urllib.request

import tablet
from layout import GIB, LAYOUT_SYSTEMS, need, plan
from tablet import LAYOUTS, LEAST_GIB, shares
import seed_settings  # in image/, which main puts on the path

RELEASE = Path('/opt/installer/release.json')
UI = '/bin/installer-ui'
# Init returns the tablet to fastboot after a while without a mark: each user action and progress update makes one.
MARK = '/bin/installer-mark'
# installer-server leaves this once a computer has run a command in this session.
HOST = '/run/installer-host'
WRITER = '/run/installer-writer'


class HostBusy(Exception):
    pass


@contextlib.contextmanager
def writer():
    # The shell opens the same inode on fd 9. Never unlink the lock file.
    with open(WRITER, 'a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise HostBusy() from exc
        if Path(HOST).exists():
            raise HostBusy()
        yield


def account_fault(user, password):
    if not isinstance(user, str) or not re.fullmatch('[a-z][a-z0-9_]{0,30}', user):
        return 'user'
    if user in seed_settings.RESERVED:
        return 'reserved'
    if not isinstance(password, str) or not password or len(password) > 128 or '\0' in password:
        return 'password'
    return None


STEPS = {
    'install': ('check', 'partition', 'download', 'assemble', 'boot'),
    'reinstall-macos': ('check', 'partition', 'download', 'assemble', 'boot'),
    'update': ('check', 'download', 'boot'),
    'update-installer': ('check', 'download'),
    'restore-android': ('check', 'boot', 'partition'),
}
# Nominal sizes and rates until the steps report their own: the progress bar weighs each step by its bytes.
NOMINAL_BYTES = dict(check=64 << 20, partition=1 << 30, download=13 * GIB, assemble=24 * GIB, boot=256 << 20)
INSTALLER_DOWNLOAD_BYTES = 96 << 20   # installer.img, sealed to boot_a's size
WRITE_RATE = 300e6
DOWNLOAD_RATE = 20e6
# On the tablet the assembly's 24 GiB take 11 minutes.
ASSEMBLE_RATE = 40e6
# A 25 KB/s link (#428) delivers one of _get's 256 KiB reads in about 10 s: a shorter window reads 0 between them.
RATE_WINDOW = 10
# Under 2 s a step's span is mostly its first request's setup (name, TCP, TLS, then again after the redirect).
RATE_MIN_SPAN = 2
REBOOT_SECONDS = 10
# host:port, the host a name, an IPv4 address or a bracketed IPv6 one.
PROXY = re.compile(r'(?:http://)?([A-Za-z0-9.-]+|\[[0-9A-Fa-f:.]+\]):([0-9]{1,5})')
# Linux sends a SYN at 0, 1 and 3 s (initial RTO 1 s, RFC 6298 2.1, doubled each time): three tries.
PROXY_TIMEOUT = 5
PROXY_ENV = ('http_proxy', 'https_proxy', 'HTTP_PROXY', 'HTTPS_PROXY')


class Log(io.TextIOBase):
    """Everything the transactions print, kept in memory."""

    def __init__(self):
        self.lines = []
        self.lock = threading.Lock()

    def write(self, text):
        with self.lock:
            self.lines.append(text)
        return len(text)

    def text(self):
        with self.lock:
            return ''.join(self.lines)


def nominal_rate(name):
    return dict(download=DOWNLOAD_RATE, assemble=ASSEMBLE_RATE).get(name, WRITE_RATE)


class Progress:
    """Step states, byte counts and the remaining time of one transaction."""

    def __init__(self, steps, totals):
        self.steps = list(steps)
        self.state = {name: 'pending' for name in self.steps}
        self.done = {name: 0 for name in self.steps}
        self.total = {name: totals.get(name, NOMINAL_BYTES.get(name, 1 << 20)) for name in self.steps}
        self.started = {}
        self.samples = {}
        self.shown = 0
        self.check_note = None

    def activate(self, name):
        if name not in self.state:
            return
        index = self.steps.index(name)
        for earlier in self.steps[:index]:
            if self.state[earlier] != 'done':
                self.state[earlier] = 'done'
                self.done[earlier] = self.total[earlier]
        self.state[name] = 'active'
        if name not in self.started:
            self.started[name] = (time.monotonic(), self.done[name])
            self.samples[name] = [self.started[name]]

    def update(self, name, done, total):
        if name not in self.state:
            return
        if self.state[name] == 'pending':
            self.activate(name)
        if total:
            self.total[name] = total
        self.done[name] = min(done, self.total[name])
        now = time.monotonic()
        samples = self.samples[name]
        samples.append((now, self.done[name]))
        # The first sample kept is the count at the start of any window rate() can still ask for.
        while len(samples) > 1 and samples[1][0] <= now - RATE_WINDOW:
            samples.pop(0)

    def finish(self):
        for name in self.steps:
            self.state[name] = 'done'
            self.done[name] = self.total[name]

    def rate(self, name):
        """Bytes a second of a running step. The download's over the last RATE_WINDOW seconds up to now (or since it
        began), so a stall or a slower network shows at once. The local steps report in a few coarse stages, minutes
        apart: their average since they began, the nominal rate until they first move."""
        if name not in self.started:
            return None
        now = time.monotonic()
        began, at_start = self.started[name]
        elapsed = now - began
        if name != 'download':
            return (self.done[name] - at_start) / elapsed if elapsed > 0 and self.done[name] > at_start else nominal_rate(name)
        if elapsed < RATE_MIN_SPAN:
            return None
        start = max(now - RATE_WINDOW, began)
        base = [done for at, done in self.samples[name] if at <= start][-1]
        return (self.done[name] - base) / (now - start)

    def message(self):
        total = sum(self.total.values())
        # Totals become known as steps report them; what was shown is not taken back.
        self.shown = percent = max(self.shown, int(100 * sum(self.done.values()) / total) if total else 0)
        eta = 0
        steps = []
        for name in self.steps:
            state = self.state[name]
            step = dict(id=name, state=state)
            # LVGL name_of displays literal labels for steps outside its translation table.
            if name == 'check' and state == 'done' and self.check_note:
                step['id'] = self.check_note
            if state != 'done':
                # The running step at its measured rate, those not started at their nominal ones.
                rate = self.rate(name) if state == 'active' else nominal_rate(name)
                eta = eta + (self.total[name] - self.done[name]) / rate if eta is not None and rate else None
            if name == 'download' and state == 'active':
                step.update(done_bytes=self.done[name], total_bytes=self.total[name],
                            rate_bps=None if rate is None else int(rate))
            steps.append(step)
        return dict(screen='progress', percent=percent, eta_s=None if eta is None else int(eta), steps=steps)


def diagnostic(error):
    # Only stable categories cross the UI boundary, never an exception string.
    for match, code in (('Unfinished LP snapshot', 'cow'), ('Protected partition', 'gpt'),
                        ('Wrong active slot', 'slot'), ('Inactive slot A', 'slot'),
                        ('Wrong tablet identity', 'identity'), ('Cannot verify unlocked', 'locked'),
                        ('Not running the RAM installer', 'ram'), ('No space left', 'space'),
                        ('Input/output error', 'io'), ('timed out', 'timeout')):
        if match in str(error):
            return code
    return 'check' if isinstance(error, ValueError) else 'stopped'


class Server(tablet.Events):
    def __init__(self, send, installer=tablet.TabletInstaller, net='installer-net', release=None, reboot=None,
                 installer_options=None, mark=None, latest_release=None):
        self.send_line = send
        self.make = installer
        self.options = installer_options or {}
        self.net = net
        self.release = release or {}
        self.reboot_command = reboot or (lambda action: subprocess.run(['sh', '-c', f'sync; {action} -f']))
        self.latest_release = latest_release or tablet.latest_release
        self.log = Log()
        self.lock = threading.Lock()
        self.turn = threading.Lock()   # one action, or one release check's result, at a time
        self.history = []
        self.screen = self.touch = None
        self.mode = self.layout = None
        self.sizes = {}   # GiB by system, of the layout chosen
        self.checking = None   # the thread of the release check the welcome screen waits for
        self.target_release = None
        self.region = 'zh_CN'
        self.account = {}
        self.lang = 'zh'
        self.worker = None
        self.network_change = threading.Event()   # the user wants the download ended to choose another network
        self.progress = None
        self.last_sent = 0.0
        self.esp_ready = False
        self.probe = None
        self.retry_cleanup = False
        self.update_downloads = tablet.UpdateDownloads()
        self.stopping = False
        self.mark = mark or (lambda: subprocess.run([MARK]))

    # Messages.

    def send(self, message, remember=True):
        with self.lock:
            self.screen = message['screen']
            self.send_line(json.dumps(message, separators=(',', ':')))
        if remember and message['screen'] not in ('progress', 'error'):
            if not self.history or self.history[-1]['screen'] != message['screen']:
                self.history.append(message)
            else:
                self.history[-1] = message

    def current(self):
        return self.history[-1] if self.history else None

    def resend(self):
        if self.current():
            self.send(self.current())

    def report(self, text):
        self.log.write(time.strftime('%H:%M:%S ') + text + '\n')

    # A computer that drives the session over USB.

    def yield_to_host(self):
        """Show that a computer works on the tablet, without a button that could end that, and whether it is shown: not while
        this side works, nor over its result, whose restart starts what it installed."""
        if not Path(HOST).exists() or (self.worker and self.worker.is_alive()) or (self.current() or {}).get('screen') == 'done':
            return False
        self.checking = None   # what a release check still finds is not shown
        self.send(dict(screen='host_busy'), remember=False)
        return True

    def watch_host(self):
        while not Path(HOST).exists():
            time.sleep(1)
        self.guarded(self.yield_to_host)

    # The tablet.

    def confirm_environment(self, *, recover=False):
        self.retry_cleanup = False
        try:
            self.retry_cleanup = self.probe.confirm_environment(recover=recover) is True
        except (OSError, http.client.HTTPException, KeyError, ValueError, TypeError, RuntimeError,
                subprocess.SubprocessError):
            self.report('Installer generation unconfirmed. Keeping rollback files.')

    def start(self):
        probe = None
        try:
            with writer(), contextlib.redirect_stdout(self.log):
                probe = self.probe = self.make('install', **self.options)
                self.probe.connect()
                self.esp = self.probe.read_esp()
                if self.esp.get('android_backup_required'):
                    self.send(dict(screen='android_backup'), remember=False)
                    return
                starting = self.touch is None or self.touch.poll() is not None
                if starting:
                    # Missing touch calibration can require an unavailable Android snapshot.
                    self.confirm_environment()
                    node = self.probe.bootstrap()
                    self.touch = subprocess.Popen(['/bin/thp-touch', str(node)], stdin=subprocess.DEVNULL,
                                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                self.esp_ready = bool(self.esp)
                self.stopped = self.esp.get('state') or {}
                self.region = self.stopped.get('region', self.region)
            # Radio startup only uses staged RAM files. Let ACM take ownership
            # immediately, including while the radio or supplicant times out.
            if starting and not Path(HOST).exists():
                try:
                    self.network_command(('start',), None)
                except (RuntimeError, OSError, subprocess.TimeoutExpired):
                    self.report('Wi-Fi unavailable. USB recovery remains available.')
            if Path(HOST).exists():
                raise HostBusy()
            self.send(self.welcome())
        except HostBusy:
            self.send(dict(screen='host_busy'), remember=False)
        except (Exception, SystemExit) as error:
            self.send(dict(screen='read_only', reason=diagnostic(error)), remember=False)
        finally:
            if probe is not None:
                probe.cleanup()

    def welcome(self, saved=False):
        probe = self.probe
        battery, charging = probe.power()
        layout = self.present_layout()
        systems = list(LAYOUT_SYSTEMS[layout]) if layout else ['android'] + (
            ['linux'] if probe.existing == 'linux' else [])
        version = (self.esp.get('version') or {}).get('version') if layout else None
        modes = probe.modes(self.esp)
        meminfo = probe.path('/proc/meminfo')
        ram = int(meminfo.read_text().split()[1]) * 1024 if meminfo.is_file() else 0
        disk = probe.table.sectors * 4096
        device = dict(model=probe.model['name'].upper(), ram_gb=round(ram / 1e9 / 4) * 4,
                      disk_gb=min((128, 256, 512, 1024), key=lambda size: abs(size * 1e9 - disk)), battery=battery,
                      charging=charging, systems=systems)
        installed = dict(version=version, layout=layout, finished=not self.stopped) if layout else None
        return dict(screen='welcome', device=device, version=self.release.get('version'),
                    macos=self.release.get('macos'),
                    installed=installed, modes=modes,
                    update_check=None)

    def show_check(self, state, version=None, detail=None):
        """The welcome screen with a release check's state; Back to it later shows it without."""
        welcome = self.welcome()
        self.history = [welcome]
        self.send(dict(welcome, update_check=dict(state=state, version=version, detail=detail)), remember=False)

    def check_for_update(self):
        self.show_check('checking')
        self.checking = threading.Thread(target=self.find_release, daemon=True)
        self.checking.start()

    def find_release(self):
        """The release check, in a thread of its own: the buttons work while the network takes its time."""
        latest = failure = None
        try:
            latest = self.latest_release()
        except Exception as error:
            failure = 'Release metadata unavailable. Use USB host recovery.'
        self.guarded(self.checked, latest, failure)

    def checked(self, latest, failure):
        if self.yield_to_host() or self.checking is not threading.current_thread():   # the user has gone on
            return
        self.checking = None
        own = self.release.get('version')
        if 'update-installer' not in self.probe.modes(self.esp):
            self.show_check('error', detail='Use USB recovery for installer updates.')
        elif failure:
            self.show_check('error', detail=failure)
        elif latest and tablet.parse_version(latest['version']) > (tablet.parse_version(own) or ()):
            self.history = [self.welcome()]
            self.mode, self.target_release = 'update-installer', latest
            self.send(self.confirm())
        else:
            self.show_check('up_to_date', version=own)

    def present_layout(self):
        """The layout the tablet has, also when boot_a does not hold it yet."""
        installed = self.probe.installed_layout()
        return installed and (self.stopped.get('layout') or installed)

    def planned(self, layout, sizes):
        return plan(self.probe.table, layout, 0, android_gib=sizes.get('android'), linux_gib=sizes.get('linux'))

    def sizes_with(self, layout):
        """The GiB of Android and Linux with LAYOUT: chosen, the ones they have now, or the default."""
        if layout == self.layout and self.sizes:
            return self.sizes
        if layout == self.present_layout():
            now = shares(self.probe.table, layout)
            if all(gib >= LEAST_GIB[system] for system, gib in now.items()):
                return now
        return shares(self.planned(layout, {}), layout)

    def layouts(self):
        """The layouts to choose from; each part is a system, its GiB and the least it can be given, None where the
        partitions stay as they are."""
        probe = self.probe
        if self.mode == 'reinstall-macos' or self.stopped:
            name = probe.installed_layout()
            options = [dict(id=name, parts=[[system, gib, None] for system, gib in shares(probe.table, name).items()])]
        else:
            options = [dict(id=name, parts=[[system, gib, LEAST_GIB[system]] for system, gib in
                                            shares(self.planned(name, self.sizes_with(name)), name).items()])
                       for name in LAYOUTS]
        names = [option['id'] for option in options]
        selected = next(name for name in (self.layout, self.stopped.get('layout'), names[0]) if name in names)
        return dict(screen='layouts', disk_gb=probe.table.sectors * 4096 // GIB, options=options, selected=selected,
                    region=self.region, regions=list(tablet.REGIONS))

    def download_bytes(self):
        if self.mode in ('check-update', 'update-installer'):
            return INSTALLER_DOWNLOAD_BYTES
        if self.mode == 'update':
            return 0 if self.esp.get('txn') else self.probe.assembly()['update_bytes']()
        return NOMINAL_BYTES['download']

    def wifi(self, networks=None, connecting=None, error=None):
        previous = self.current() if self.current() and self.current()['screen'] == 'wifi' else {}
        can_back = len(self.history) > (1 if previous else 0)
        return dict(screen='wifi', can_back=can_back, networks=networks if networks is not None else previous.get('networks', []),
                    connecting=connecting, error=error, download_mib=self.download_bytes() >> 20)

    def online(self):
        try:
            status = json.loads(self.installer_net('status'))
            return status.get('state') == 'COMPLETED' and bool(status.get('ip'))
        except (RuntimeError, ValueError, AttributeError):
            return False

    def installer_net(self, *args, request=None, env=None):
        # A cancelled worker already owns the device lock.
        if threading.current_thread() is self.worker:
            return self.network_command(args, request, env)
        with writer():
            return self.network_command(args, request, env)

    def network_command(self, args, request, env=None):
        result = subprocess.run([self.net, *args], env=env, input=json.dumps(request) if request is not None else '',
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=100)
        if result.returncode:
            reason = result.stdout.strip()
            raise RuntimeError(reason if reason in ('auth', 'dhcp', 'dns') else 'timeout')
        return result.stdout

    def scan(self):
        networks = []
        try:
            for line in self.installer_net('scan').splitlines():
                if line.strip():
                    item = json.loads(line)
                    networks.append(dict(ssid=item['ssid'], signal=item.get('signal', 0), secure=item.get('secure', True)))
        except (RuntimeError, ValueError, KeyError, OSError, subprocess.TimeoutExpired) as error:
            self.report(f'Wi-Fi scan failed: {error}')
        return networks

    def connect(self, ssid, psk, proxy):
        self.use_proxy(None)
        typed, proxy = proxy.strip(), PROXY.fullmatch(proxy.strip())
        if typed and not (proxy and 1 <= int(proxy[2]) <= 65535):
            self.send(self.wifi(error='proxy'))
            return
        # Only installer-net may use the candidate until association and the TCP probe succeed.
        url = f'http://{proxy[1]}:{int(proxy[2])}' if typed else None
        env = os.environ.copy() | dict.fromkeys(PROXY_ENV, url) if url else None
        self.send(self.wifi(connecting=ssid))
        try:
            self.installer_net('connect', request=dict(ssid=ssid, psk=psk), env=env)
        except RuntimeError as error:
            reason = str(error).split()[0] if str(error).split() else 'timeout'
            self.send(self.wifi(error=reason if reason in ('auth', 'dhcp', 'dns', 'timeout') else 'timeout'))
            return
        except (OSError, subprocess.TimeoutExpired):
            self.send(self.wifi(error='timeout'))
            return
        if typed:
            try:
                socket.create_connection((proxy[1].strip('[]'), int(proxy[2])), timeout=PROXY_TIMEOUT).close()
            except OSError as error:
                self.report('Proxy unreachable')
                self.send(self.wifi(error='proxy'))
                return
            self.use_proxy(url)
        # Back from the next screen shows the list, not the connection that has finished.
        self.history[-1] = self.wifi()
        if self.mode == 'check-update':
            if not self.yield_to_host():
                self.check_for_update()
            return
        self.send(self.confirm())

    def use_proxy(self, url):
        """Requests of this process and of the programs it starts go through URL, or straight out when it is None."""
        for name in PROXY_ENV:
            if url:
                os.environ[name] = url
            else:
                os.environ.pop(name, None)
        # urlopen keeps the opener, and with it the proxies, it built at its first call.
        urllib.request.install_opener(None)

    def confirm(self):
        probe = self.probe
        need(self.mode in probe.modes(self.esp), 'Mode not available')
        probe.check_power()
        if self.mode == 'update-installer':
            need(tablet.SELF_IMAGE.is_file(), 'Installer update support is missing. Use USB host recovery.')
        installed = probe.installed_layout()
        had = set(LAYOUT_SYSTEMS[installed]) if installed else {'android'} | (
            {'linux'} if probe.existing == 'linux' else set())
        layout = self.layout or installed
        keep, erase = [], []
        if self.mode == 'install':
            erase = ['android_data'] + [f'{s}_data' for s in ('linux', 'macos') if s in had]
            keep = ['android_system'] if 'android' in LAYOUT_SYSTEMS[layout] else []
            table = self.probe.table if self.stopped else self.planned(layout, self.sizes)
        elif self.mode == 'reinstall-macos':
            erase = ['macos_data']
            keep = [k for s, k in (('android', 'android_data'), ('android', 'android_system'), ('linux', 'linux_data'))
                    if s in had]
            table = probe.table
        elif self.mode in ('update', 'update-installer'):
            keep = [k for s, k in (('android', 'android_data'), ('android', 'android_system'), ('linux', 'linux_data'),
                                   ('macos', 'macos_data')) if s in had]
            table = probe.table if self.mode == 'update' else None
        else:
            erase, keep, layout, table = ['all'], ['android_system'], None, None
        sizes = [] if table is None else [[system, gib] for system, gib in reversed(shares(table, layout).items())]
        progress = self.new_progress()
        seconds = sum(progress.total[n] / nominal_rate(n) for n in progress.steps)
        return dict(screen='confirm', mode=self.mode, erase=erase, keep=keep, sizes=sizes, minutes=max(1, round(seconds / 60)),
                    reserved=self.reserved(layout),
                    target_version=self.target_release['version'] if self.target_release else None)

    def reserved(self, layout):
        """The systems whose partitions an installation creates empty, for their own projects to install."""
        return ['linux'] if self.mode == 'install' and 'linux' in LAYOUT_SYSTEMS[layout] else []

    def new_progress(self):
        totals = dict(download=self.download_bytes())
        if self.mode == 'restore-android':
            totals['boot'] = 200 << 20
        return Progress(STEPS[self.mode], totals)

    def show_progress(self):
        battery, charging = self.probe.power()
        self.send(dict(self.progress.message(), mode=self.mode, battery=battery, charging=charging))

    # Events from the transaction (tablet.Events).

    def step(self, name):
        self.report('STEP ' + name)
        self.progress.activate(name)
        self.mark()
        self.show_progress()

    def installer_deferred(self):
        super().installer_deferred()
        self.progress.check_note = ('Boot-menu installer skipped.\nPC: fastboot boot installer.img'
                                    if self.lang == 'en' else
                                    '已跳过菜单安装器。\n电脑可用 fastboot boot installer.img')

    def transferred(self, name, done, total):
        if name == 'download' and self.network_change.is_set():
            return False   # ends the download
        if name == 'assemble' and total:
            # The assembly counts its stages, not bytes: weigh them as the step's nominal bytes.
            done, total = NOMINAL_BYTES['assemble'] * done // total, NOMINAL_BYTES['assemble']
        self.progress.update(name, done, total)
        now = time.monotonic()
        if now - self.last_sent >= 0.5:
            self.last_sent = now
            self.mark()
            self.show_progress()

    def run(self):
        stopped = threading.Event()

        def heartbeat():
            while not stopped.wait(10):
                self.mark()

        try:
            with writer():
                if self.touch is None or self.touch.poll() is not None:
                    self.send(dict(screen='read_only', reason='touch'), remember=False)
                    return
                threading.Thread(target=heartbeat, daemon=True).start()
                self.transaction()
        except HostBusy:
            self.send(dict(screen='host_busy'), remember=False)
        except (Exception, SystemExit) as error:
            self.fail(self.active_step(), error)
        finally:
            stopped.set()
            if self.screen != 'wifi':
                self.account = {}

    def transaction(self):
        self.progress = self.new_progress()
        self.show_progress()
        try:
            with contextlib.redirect_stdout(self.log):
                options = dict(self.options, events=self)
                if self.mode == 'update':
                    options['update_downloads'] = self.update_downloads
                else:
                    self.update_downloads.clear()
                options['layout'] = self.layout
                options['sizes'] = self.sizes
                options['region'] = self.region
                if self.account:
                    options['account'] = self.account
                if self.target_release:
                    options['target_release'] = self.target_release
                if self.retry_cleanup and self.mode in ('update', 'update-installer'):
                    # Still under writer(), now with networking and before prepare measures free space.
                    self.confirm_environment(recover=True)
                self.installer = self.make(self.mode, **options)
                self.installer.run(confirmed=True)
        except InterruptedError:   # the download ended for change_network, and the disk is read-only again
            self.progress = None
            # Partitioning may already have started. Never revisit stale layouts or confirmation.
            self.history.clear()
            self.send(self.wifi(networks=self.scan()))
            return
        except (Exception, SystemExit) as error:
            self.fail(self.active_step(), error)
            return
        self.progress.finish()
        self.show_progress()
        # The interface sends reboot when its countdown ends or the button is pressed; no countdown over a note to read.
        unmarked = self.installer.boot_unmarked
        self.send(dict(screen='done', mode=self.mode,
                       reboot_in=0 if (unmarked or self.mode == 'update-installer') else REBOOT_SECONDS,
                       reserved=self.reserved(self.installer.args.layout), unmarked=unmarked))

    def active_step(self):
        if self.progress is None:
            return 'check'
        active = [n for n in self.progress.steps if self.progress.state[n] == 'active']
        return active[-1] if active else self.progress.steps[0]

    def fail(self, step, error):
        # Never show a subprocess command line or retain raw diagnostics on the ESP.
        steps = ('check', 'partition', 'download', 'assemble', 'boot')
        tail = [line.split()[-1] for line in self.log.text().splitlines()
                if any(line.endswith(' STEP ' + name) for name in steps)]
        self.send(dict(screen='error', step=step if step in steps else 'check',
                       reason=diagnostic(error), tail=tail[-2:], log=None))

    # Actions from the interface.

    def handle(self, action):
        self.guarded(self.dispatch, action)

    def guarded(self, act, *args):
        # A fault in any action ends on the error screen, not a frozen one with the interface gone.
        with self.turn:
            try:
                act(*args)
            except HostBusy:
                self.send(dict(screen='host_busy'), remember=False)
            except Exception as error:
                self.fail(self.active_step(), error)

    def dispatch(self, action):
        self.mark()
        kind = action.get('action')
        if self.worker and self.worker.is_alive() and kind != 'lang':
            if self.screen in ('wifi', 'error', 'done'):
                # The worker publishes its final screen before releasing writer and finishing
                # history/account updates. It never takes turn, so the first tap can wait here.
                self.worker.join()
            else:
                if kind == 'change_network' and self.active_step() == 'download':
                    self.network_change.set()
                return
        screen = self.screen
        if screen in ('host_busy', 'read_only', 'android_backup') or self.stopping:
            return
        if kind == 'lang':
            self.lang = action.get('value', self.lang)
            return
        if self.yield_to_host():
            return
        if kind == 'back' and action.get('screen', screen) != screen:
            return
        if screen == 'wifi' and self.current().get('connecting'):
            return
        if kind in ('check_update', 'change_network') and screen == 'welcome':
            self.checking = None
            self.mode = 'check-update'
            self.target_release = None
            if kind == 'check_update' and self.online():
                self.check_for_update()
            else:
                self.send(self.wifi(networks=self.scan()))
        elif kind == 'mode' and screen == 'welcome' and action.get('value') in self.probe.modes(self.esp):
            self.checking = None
            self.mode = action['value']
            self.target_release = None
            self.account = {}
            self.layout, self.sizes = None, {}
            if self.mode in ('install', 'reinstall-macos'):
                self.send(self.layouts())
            elif self.mode == 'update-installer':
                self.mode = 'check-update'
                if self.online():
                    self.check_for_update()
                else:
                    self.send(self.wifi(networks=self.scan()))
            elif self.mode == 'update':
                self.layout = self.probe.installed_layout()
                self.send(self.confirm() if self.esp.get('txn') or self.online() else self.wifi(networks=self.scan()))
            else:
                self.send(self.confirm())
        elif kind == 'layout' and screen == 'layouts':
            self.layout, self.sizes = action['id'], action.get('sizes') or {}
            need(self.layout in [item['id'] for item in self.layouts()['options']], 'Invalid layout')
            self.region = action.get('region', self.region)
            need(self.region in tablet.REGIONS and isinstance(self.sizes, dict), 'Invalid region or sizes')
            if self.stopped:
                need(self.region == self.stopped['region'], 'Resume the saved region')
            self.history[-1] = self.layouts()   # what Back shows
            self.send(dict(screen='account', error=None))
        elif kind in ('account', 'default_account') and screen == 'account':
            self.account = {}
            if kind == 'account':
                user, password = action['user'], action['password']
                fault = account_fault(user, password) or (password != action['confirm'] and 'password')
                if fault:
                    self.send(dict(screen='account', error=fault))
                    return
                self.account = dict(user=user, password=password)
            # Back from the next screen shows the fields, not a fault that has been corrected.
            self.history[-1] = dict(screen='account', error=None)
            self.send(self.wifi(networks=self.scan()) if not self.online() else self.confirm())
        elif kind == 'wifi_scan' and screen == 'wifi':
            self.send(self.wifi(networks=self.scan()))
        elif kind == 'wifi_connect' and screen == 'wifi':
            self.connect(action['ssid'], action.get('psk', ''), action.get('proxy', ''))
        elif kind == 'confirm' and screen == 'confirm':
            self.network_change.clear()
            self.screen = 'progress'  # consume the confirmation before starting a worker
            self.worker = threading.Thread(target=self.run)
            self.worker.start()
        elif kind in ('back', 'retry') and (screen == 'error' or (
                screen in ('layouts', 'account', 'wifi', 'confirm') and len(self.history) > 1)):
            self.back()
        elif kind in ('reboot', 'poweroff') and screen in ('done', 'welcome', 'error'):
            self.checking = None
            with writer():
                self.stopping = True
                self.reboot_command(kind)

    def back(self):
        if self.screen == 'wifi':
            self.use_proxy(None)
        if self.screen == 'error' or not self.history:
            self.progress = None
            self.history.clear()
            self.start()
            return
        if len(self.history) > 1:
            self.history.pop()
        self.resend()

    def needs_network(self):
        return self.mode != 'restore-android'


def main():
    release = json.loads(RELEASE.read_text()) if RELEASE.is_file() else {}
    ui = subprocess.Popen([UI], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def send(line):
        try:
            ui.stdin.write(line + '\n')
            ui.stdin.flush()
        except BrokenPipeError:
            pass  # A disconnected UI cannot cancel a write in flight.

    server = Server(send, release=release)
    server.start()
    threading.Thread(target=server.watch_host, daemon=True).start()
    for line in ui.stdout:
        try:
            action = json.loads(line)
        except json.JSONDecodeError:
            server.report('Unreadable message from the interface')
            continue
        server.handle(action)
    if server.worker:
        server.worker.join()
    server.update_downloads.clear()
    if server.touch is not None:
        server.touch.terminate()
        server.touch.wait(timeout=5)
    sys.exit(ui.wait())


if __name__ == '__main__':
    main()
