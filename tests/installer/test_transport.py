#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise real host framing against a PTY and a command-recording executable."""
import base64
import contextlib
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import pty
import select
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import tracemalloc
import unittest
import unittest.mock
import zlib

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tools/installer'))
import transport
from transport import Fastboot, Serial


def usb_device(serial, *ports, children=(), kind='IOUSBHostDevice'):
    entry = {'IOObjectClass': kind, 'IOObjectInheritance': ['IOUSBDevice', 'IOUSBHostDevice'],
             'IORegistryEntryChildren': list(children)}
    if kind != 'IOUSBHostDevice':
        entry['IOObjectInheritance'].append(kind)
    if serial is not None:
        entry['USB Serial Number'] = serial
    for port in ports:
        client = {'IOObjectInheritance': ['IOSerialBSDClient'], 'IOCalloutDevice': port}
        driver = {'IOObjectInheritance': ['AppleUSBACMData'], 'IORegistryEntryChildren': [client]}
        entry['IORegistryEntryChildren'].append(
            {'IOObjectInheritance': ['IOUSBHostInterface'], 'IORegistryEntryChildren': [driver]})
    return entry


class TransportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Scratch files live under out/, which a clean checkout does not have.
        (REPO / 'out').mkdir(exist_ok=True)

    def test_serial_roundtrip_and_exit_status(self):
        master, slave = pty.openpty()
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'input.bin'
            # Two and a half pieces: incompressible bytes, then a padded image's zeros and text.
            source.write_bytes(os.urandom(transport.CHUNK) + bytes(transport.CHUNK) + bytes(range(256)) * 8192)
            upload = root / 'upload.bin'
            output = root / 'output.bin'
            # The actual target server is POSIX shell; run it through bash so the
            # host checks framing, terminal echo and exit propagation unchanged.
            server = REPO / 'boot/installer/server'
            command = ['bash', str(server)]
            if sys.platform == 'darwin':
                # The RAM image puts every BusyBox applet in /bin. macOS splits
                # the same utilities between /bin and /usr/bin.
                command = ['bash', '-c', server.read_text().replace('PATH=/bin ', 'PATH=/bin:/usr/bin ')]
            process = subprocess.Popen(command,
                                       stdin=master, stdout=master, stderr=master,
                                       start_new_session=True)
            try:
                log = io.StringIO()
                with contextlib.redirect_stdout(log):
                    serial = Serial(os.ttyname(slave))
                    self.assertEqual(serial.run("printf 'first\\nsecond\\n'"), 'first\nsecond')
                    self.assertEqual(serial.run("printf 'log \\356 byte'"), 'log \ufffd byte')
                    before = serial.sequence
                    serial.upload(source, str(upload))
                    # One command clears the target, then one per piece; the line is framed again right after.
                    self.assertEqual(serial.sequence - before, 1 + 3)
                    self.assertEqual(upload.read_bytes(), source.read_bytes())
                    self.assertEqual(serial.run('echo after'), 'after')
                    serial.download(str(upload), output)
                    self.assertEqual(source.read_bytes(), output.read_bytes())
                    with self.assertRaises(RuntimeError):
                        serial.run('exit 7')
                    with self.assertRaisesRegex(RuntimeError, 'Download of .* failed'):
                        serial.download(str(root / 'missing'), root / 'missing.out')
                    serial.close()
                # The log names the transfer once and then reports progress only.
                uploads = [line for line in log.getvalue().splitlines() if line.startswith('SERIAL upload')]
                self.assertEqual(uploads[0], f'SERIAL upload {source} -> {upload} ({source.stat().st_size} bytes)')
                self.assertEqual([line.split()[2] for line in uploads[1:]], ['40%', '80%', '100%'])
            finally:
                process.terminate()
                process.wait(timeout=5)
                os.close(master)
                os.close(slave)

    def test_installer_port_is_chosen_by_tablet_serial(self):
        # The trial boot's macOS debug gadget adds ACM ports with its own serial number next to the installer's.
        ports = {'/dev/ttyACM0': 'PIANODBG', '/dev/ttyACM1': 'PIANODBG', '/dev/ttyACM2': '28330443'}
        with unittest.mock.patch.object(transport.glob, 'glob', lambda p: sorted(ports) if 'ttyACM' in p else []), \
                unittest.mock.patch.object(transport, 'UDEV', Path('/nonexistent/udev')), \
                unittest.mock.patch.object(transport, 'usb_serial', lambda tty: ports['/dev/' + tty]):
            self.assertEqual(transport.installer_ports('28330443'), ['/dev/ttyACM2'])
            self.assertEqual(transport.installer_ports(None), sorted(ports))

    def test_installer_port_waits_for_udev(self):
        # 12-10: a freshly booted RAM installer's node was opened before udev had given it the plugdev group (EACCES).
        # With udevd running, a node counts once its /dev/serial/by-id link exists, which udev makes after the rules.
        links = {'/dev/serial/by-id/usb-Linux_USB_gadget_Piano_RAM_installer_28330443-if00': '/dev/ttyACM2'}
        found = {'/dev/ttyACM*': ['/dev/ttyACM2'], '/dev/serial/by-id/*': []}
        with tempfile.TemporaryDirectory() as tmp, \
                unittest.mock.patch.object(transport, 'UDEV', Path(tmp)), \
                unittest.mock.patch.object(transport.glob, 'glob', lambda p: found.get(p, [])), \
                unittest.mock.patch.object(transport.os.path, 'realpath', lambda p: links.get(p, p)), \
                unittest.mock.patch.object(transport, 'usb_serial', lambda tty: '28330443'):
            self.assertEqual(transport.installer_ports('28330443'), [])
            found['/dev/serial/by-id/*'] = sorted(links)
            self.assertEqual(transport.installer_ports('28330443'), ['/dev/ttyACM2'])

    def test_macos_installer_port_is_chosen_by_usb_device_serial(self):
        ram = '/dev/cu.usbmodemdecafbad1'
        other = '/dev/cu.usbmodemdecafbad11'
        serialless = '/dev/cu.usbmodemfeedface1'
        debug = [f'/dev/cu.usbmodemPIANODBG{i}' for i in (1, 3, 5)]
        ports = [*debug, ram, other, serialless]
        registry = plistlib.dumps([
            usb_device('PIANODBG', *debug),
            # A downstream device must override the upstream hub's serial, even when it has none.
            usb_device('feedface', children=(
                usb_device('decafbad', ram, kind='FixtureUSBHostDevice'),
                usb_device(None, serialless, kind='FixtureUSBHostDevice'),
            )),
            usb_device('decafbad1', other),
        ])
        with unittest.mock.patch.object(transport.glob, 'glob', lambda p: ports if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output', return_value=registry) as ioreg:
            self.assertEqual(transport.installer_ports(None), ports)
            ioreg.assert_not_called()
            self.assertEqual(transport.installer_ports('decafbad'), [ram])
            self.assertEqual(transport.installer_ports('decafbad1'), [other])
            self.assertEqual(transport.installer_ports('feedface'), [])
            self.assertEqual(transport.installer_ports('missing'), [])
            ioreg.reset_mock()
            self.assertEqual(transport.installer_ports(), ports)
            ioreg.assert_not_called()

    def test_macos_registry_errors_explain_the_port_override(self):
        with unittest.mock.patch.object(transport.glob, 'glob',
                                        lambda p: ['/dev/cu.usbmodemfixture1'] if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output') as ioreg:
            ioreg.return_value = b''
            self.assertEqual(transport.installer_ports('fixture'), [])
            for data in (b'not a plist', b'<?xml version="1.0"?><plist><array>', plistlib.dumps({})):
                with self.subTest(data=data):
                    ioreg.return_value = data
                    with self.assertRaisesRegex(RuntimeError, r'ioreg: invalid plist.*--port'):
                        transport.installer_ports('fixture')
            for error, detail in ((subprocess.CalledProcessError(1, 'ioreg', output=b'', stderr=b'access denied'),
                                   'access denied'), (OSError('launch failed'), 'launch failed')):
                with self.subTest(error=error):
                    ioreg.side_effect = error
                    with self.assertRaisesRegex(RuntimeError, f'ioreg: {detail}.*--port'):
                        transport.installer_ports('fixture')

    def test_macos_serial_waits_past_debug_ports_for_the_ram_installer(self):
        ram = '/dev/cu.usbmodemdecafbad1'
        debug = [f'/dev/cu.usbmodemPIANODBG{i}' for i in (1, 3, 5)]
        ports = iter([debug, [*debug, ram]])
        debug_device = usb_device('PIANODBG', *debug)
        registries = [plistlib.dumps([debug_device]), plistlib.dumps([debug_device, usb_device('decafbad', ram)])]
        with unittest.mock.patch.object(transport.glob, 'glob', lambda p: next(ports) if 'usbmodem' in p else []), \
                unittest.mock.patch.object(transport.subprocess, 'check_output', side_effect=registries), \
                unittest.mock.patch.object(transport.Path, 'exists', return_value=True), \
                unittest.mock.patch.object(transport.time, 'sleep') as sleep, \
                unittest.mock.patch.object(transport.os, 'open', return_value=42) as open_port, \
                unittest.mock.patch.object(transport.tty, 'setraw'), \
                unittest.mock.patch.object(transport.termios, 'tcgetattr', return_value=[0] * 7), \
                unittest.mock.patch.object(transport.termios, 'tcsetattr'):
            Serial(serial='decafbad')
            sleep.assert_called_once_with(1)
            open_port.assert_called_once_with(ram, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)

    def test_getvar_timeout_reaches_subprocess(self):
        with unittest.mock.patch.object(transport.subprocess, 'run') as run:
            run.return_value.stdout = 'current-slot: a'
            self.assertEqual(Fastboot('FIXTURE').variable('current-slot', timeout=0.25), 'a')
            self.assertEqual(run.call_args.kwargs['timeout'], 0.25)

    def test_fastboot_executable_records_exact_argv(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fake = root / 'fake-fastboot'
            log = root / 'commands.jsonl'
            fake.write_text('#!' + sys.executable + '\nimport sys,json\n'
                            'with open(' + repr(str(log)) + ', "a") as out: out.write(json.dumps(sys.argv[1:])+"\\n")\n'
                            'print("(bootloader) current-slot: a\\nOKAY")\n')
            fake.chmod(0o755)
            fb = Fastboot('FIXTURE', str(fake))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fb.variable('current-slot'), 'a')
                fb.flash('macos', root / 'disk image.sparse')
            commands = [json.loads(line) for line in log.read_text().splitlines()]
            self.assertEqual(commands, [['-s', 'FIXTURE', 'getvar', 'current-slot'],
                              ['-s', 'FIXTURE', '-S', '256M', 'flash', 'macos', str(root / 'disk image.sparse')]])

    def test_init_keeps_pid1_alive_across_tty_hangup(self):
        init_src = (REPO / 'boot/installer/init').read_text()
        gadget_start = init_src.index('g=/sys/kernel/config/usb_gadget/piano-installer')
        tail = init_src[gadget_start:]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fake_bin = root / 'bin'
            fake_bin.mkdir()
            gadget = root / 'config/usb_gadget/piano-installer'
            (gadget / 'functions').mkdir(parents=True)
            (root / 'udc/a600000.usb').mkdir(parents=True)
            cmdline = root / 'cmdline'
            cmdline.write_text('androidboot.serialno=FIXTURE\n')
            stty_log = root / 'stty.log'

            real_stty = shutil.which('stty')
            self.assertIsNotNone(real_stty)
            (fake_bin / 'stty').write_text(
                f'#!/bin/sh\nprintf "%s %s\\n" "$PPID" "$*" >>{shlex.quote(str(stty_log))}\n'
                f'exec {shlex.quote(real_stty)} "$@"\n'
            )
            (fake_bin / 'stty').chmod(0o755)
            server_text = (REPO / 'boot/installer/server').read_text()
            if sys.platform == 'darwin':
                server_text = server_text.replace('PATH=/bin ', 'PATH=/bin:/usr/bin ')
            fake_server = fake_bin / 'installer-server'
            fake_server.write_text(server_text)
            fake_server.chmod(0o755)

            m1, s1 = pty.openpty()
            m2, s2 = pty.openpty()
            tty_node = root / 'ttyGS0'
            os.symlink(os.ttyname(s1), tty_node)

            harness = (
                f'export PATH={shlex.quote(str(fake_bin))}:/usr/bin:/bin\n'
                'USB_VENDOR=0x1d6b\n'
                'USB_PRODUCT=0x0104\n'
                + tail.replace('/sys/kernel/config/usb_gadget/piano-installer', str(gadget))
                      .replace('/sys/class/udc/*', f'{root}/udc/*')
                      .replace('/proc/cmdline', str(cmdline))
                      .replace('/dev/ttyGS0', str(tty_node))
            )
            script = root / 'run-init.sh'
            script.write_text(harness)

            def read_until(fd, needle, timeout=5.0):
                buf = b''
                deadline = time.monotonic() + timeout
                while needle not in buf:
                    rem = deadline - time.monotonic()
                    if rem <= 0:
                        self.fail(f'timed out waiting for {needle!r}; got {buf!r}')
                    if not select.select([fd], [], [], rem)[0]:
                        self.fail(f'timed out waiting for {needle!r}; got {buf!r}')
                    chunk = os.read(fd, 4096)
                    if not chunk:
                        self.fail(f'unexpected EOF waiting for {needle!r}; got {buf!r}')
                    buf += chunk
                return buf

            proc = subprocess.Popen(['sh', str(script)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                os.write(m1, b'I1 echo first\n')
                first = read_until(m1, b'END I1 0')
                self.assertIn(b'BEGIN I1\nfirst\n', first)

                # Swap ttyGS0 to the second PTY, then hang up the first PTY (real EOF).
                tmp_link = root / 'ttyGS0.next'
                os.symlink(os.ttyname(s2), tmp_link)
                os.replace(tmp_link, tty_node)
                os.close(m1)
                m1 = None
                os.close(s1)
                s1 = None

                os.write(m2, b'I2 echo second\n')
                second = read_until(m2, b'END I2 0')
                self.assertIn(b'BEGIN I2\nsecond\n', second)
                self.assertIsNone(proc.poll(), 'init shell exited on server EOF instead of staying PID 1')
            finally:
                proc.terminate()
                try:
                    _, stderr = proc.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    _, stderr = proc.communicate()
                for fd in (m1, s1, m2, s2):
                    if fd is not None:
                        os.close(fd)

            self.assertEqual(proc.returncode, -signal.SIGTERM)
            self.assertEqual(stderr, '')
            self.assertEqual((gadget / 'UDC').read_text().strip(), 'a600000.usb')
            stty_entries = stty_log.read_text().splitlines()
            self.assertEqual(stty_entries, [f'{proc.pid} raw -echo', f'{proc.pid} raw -echo'])

    def test_serial_retries_on_spurious_blocking_io(self):
        ser = object.__new__(Serial)
        ser.fd = 99
        ser.partial = b''
        ser.lines = transport.deque()

        write_calls = []

        def fake_write(fd, view):
            write_calls.append(bytes(view))
            if len(write_calls) == 1:
                raise BlockingIOError(11, 'temporarily unavailable')
            return 2 if len(write_calls) == 2 else len(view)

        read_calls = 0

        def fake_read(fd, size):
            nonlocal read_calls
            read_calls += 1
            if read_calls == 1:
                raise BlockingIOError(11, 'temporarily unavailable')
            return b'ok\r\n'

        with unittest.mock.patch.object(transport.select, 'select', lambda r, w, e, t: (r, w, e)), \
                unittest.mock.patch.object(transport.os, 'write', fake_write), \
                unittest.mock.patch.object(transport.os, 'read', fake_read):
            ser.write(b'hello', time.monotonic() + 5)
            self.assertEqual(ser.line(time.monotonic() + 5), b'ok')

        self.assertEqual(write_calls, [b'hello', b'hello', b'llo'])
        self.assertEqual(read_calls, 2)

    def test_serial_blocking_io_respects_deadline(self):
        ser = object.__new__(Serial)
        ser.fd = 99
        ser.partial = b''
        ser.lines = transport.deque()

        def always_block(*_args):
            raise BlockingIOError(11, 'temporarily unavailable')

        with unittest.mock.patch.object(transport.select, 'select', lambda r, w, e, t: (r, w, e)), \
                unittest.mock.patch.object(transport.os, 'write', always_block), \
                unittest.mock.patch.object(transport.os, 'read', always_block):
            # Already-expired deadline must fail immediately without sleeping.
            with unittest.mock.patch.object(transport.time, 'sleep') as sleep:
                expired = time.monotonic() - 1
                with self.assertRaisesRegex(TimeoutError, '^Serial write timed out$'):
                    ser.write(b'hello', expired)
                with self.assertRaisesRegex(TimeoutError, '^Serial response timed out$'):
                    ser.line(expired)
                sleep.assert_not_called()

            # Repeated spurious readiness with a live deadline must yield boundedly and time out.
            sleeps = []
            real_sleep = time.sleep

            def record_sleep(duration):
                sleeps.append(duration)
                real_sleep(duration)

            with unittest.mock.patch.object(transport.time, 'sleep', record_sleep):
                start = time.monotonic()
                with self.assertRaisesRegex(TimeoutError, '^Serial write timed out$'):
                    ser.write(b'hello', time.monotonic() + 0.02)
                self.assertLess(time.monotonic() - start, 1.0)
                self.assertTrue(sleeps)
                self.assertTrue(all(0 < s <= 0.005 for s in sleeps), sleeps)

                sleeps.clear()
                start = time.monotonic()
                with self.assertRaisesRegex(TimeoutError, '^Serial response timed out$'):
                    ser.line(time.monotonic() + 0.02)
                self.assertLess(time.monotonic() - start, 1.0)
                self.assertTrue(sleeps)
                self.assertTrue(all(0 < s <= 0.005 for s in sleeps), sleeps)

    def _stream_serial(self, lines, *, initial_sequence=0):
        ser = object.__new__(Serial)
        ser.sequence = initial_sequence
        ser.written = []
        line_iter = iter(lines)
        ser.write = lambda data, deadline: ser.written.append(data)
        ser.line = lambda deadline: next(line_iter)
        return ser

    def test_download_streams_multimember_gzip_and_unaligned_base64(self):
        part1 = b'alpha-' * 2048
        part2 = os.urandom(32768)
        payload = part1 + part2
        gz = gzip.compress(part1, mtime=0) + gzip.compress(part2, mtime=0)
        b64 = base64.b64encode(gz)
        # Split into irregular modulo-4 lengths with extra ASCII whitespace and blank lines.
        chunks = [b'   ' + b64[:13] + b'  ', b'', b64[13:30], b'\t' + b64[30:97] + b' ', b64[97:]]
        lines = [b'noise before begin', b'BEGIN I1', *chunks, b'END I1 0']
        ser = self._stream_serial(lines)
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / 'downloaded.bin'
            with contextlib.redirect_stdout(io.StringIO()):
                ser.download('/dev/fake', out)
            self.assertEqual(ser.written, [b"I1 gzip -c </dev/fake | base64\n"])
            self.assertEqual(out.read_bytes(), payload)
            self.assertEqual([p.name for p in Path(directory).iterdir()], ['downloaded.bin'])

    def test_download_errors_clean_temp_and_preserve_existing_local(self):
        valid_gz = gzip.compress(b'hello streaming world', mtime=0)
        valid_b64 = base64.b64encode(valid_gz)
        cases = (
            ('corrupt_base64', [b'BEGIN I1', b'!!!invalid!!!', b'END I1 0']),
            ('truncated_gzip', [b'BEGIN I1', base64.b64encode(valid_gz[:-5]), b'END I1 0']),
            ('trailing_garbage_after_gzip', [b'BEGIN I1', base64.b64encode(valid_gz + b'\x1f'), b'END I1 0']),
            ('empty_stream', [b'BEGIN I1', b'END I1 0']),
            ('data_after_padding', [b'BEGIN I1', base64.b64encode(b'a'), b'AAAA', b'END I1 0']),
            ('remote_nonzero', [b'BEGIN I1', b'gzip: missing: No such file', b'END I1 1']),
            ('remote_nonzero_after_valid_b64', [b'BEGIN I1', valid_b64, b'END I1 2']),
        )
        for name, lines in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory() as directory:
                out = Path(directory) / 'existing.bin'
                out.write_bytes(b'preserve-me')
                ser = self._stream_serial(lines)
                with contextlib.redirect_stdout(io.StringIO()):
                    with self.assertRaisesRegex(RuntimeError, 'Download of /dev/fake failed'):
                        ser.download('/dev/fake', out)
                self.assertEqual(out.read_bytes(), b'preserve-me')
                self.assertEqual([p.name for p in Path(directory).iterdir()], ['existing.bin'])

        # Mid-stream remote error after >4 KiB of base64 must retain the tail error text.
        b64_noise = base64.b64encode(os.urandom(4096))
        noise_lines = [b64_noise[i:i + 76] for i in range(0, len(b64_noise), 76)]
        tail_lines = [b'BEGIN I1', *noise_lines, b'gzip: read error: Input/output error', b'END I1 1']
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / 'existing.bin'
            out.write_bytes(b'preserve-me')
            ser = self._stream_serial(tail_lines)
            with contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaisesRegex(RuntimeError, 'Input/output error'):
                    ser.download('/dev/fake', out)
            self.assertEqual(out.read_bytes(), b'preserve-me')
            self.assertEqual([p.name for p in Path(directory).iterdir()], ['existing.bin'])

        # A stray BEGIN line after start must not reset state or be ignored as framing.
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / 'existing.bin'
            out.write_bytes(b'preserve-me')
            ser = self._stream_serial([b'BEGIN I1', b'BEGIN I1', valid_b64, b'END I1 0'])
            with contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaisesRegex(RuntimeError, 'Download of /dev/fake failed'):
                    ser.download('/dev/fake', out)
            self.assertEqual(out.read_bytes(), b'preserve-me')
            self.assertEqual([p.name for p in Path(directory).iterdir()], ['existing.bin'])

        # Disconnect mid-stream also cleans up the temp file and leaves existing local untouched.
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / 'existing.bin'
            out.write_bytes(b'preserve-me')
            ser = object.__new__(Serial)
            ser.sequence = 0
            ser.write = lambda data, deadline: None
            sent = iter([b'BEGIN I1', valid_b64[:12]])

            def disconnected_line(deadline):
                try:
                    return next(sent)
                except StopIteration:
                    raise ConnectionError('USB unplugged')

            ser.line = disconnected_line
            with contextlib.redirect_stdout(io.StringIO()):
                with self.assertRaisesRegex(ConnectionError, 'USB unplugged'):
                    ser.download('/dev/fake', out)
            self.assertEqual(out.read_bytes(), b'preserve-me')
            self.assertEqual([p.name for p in Path(directory).iterdir()], ['existing.bin'])

    def test_download_streams_with_bounded_memory(self):
        # 6 MiB incompressible payload generated lazily through a streaming compressor and base64 encoder.
        block_size = 64 * 1024
        block_count = 96
        total_bytes = block_size * block_count

        def make_block(index):
            seed = hashlib.sha256(index.to_bytes(4, 'big')).digest()
            # Expand with distinct hashes per 32-byte chunk so gzip cannot compress the stream away.
            out = bytearray()
            for chunk_idx in range(block_size // 32):
                out.extend(hashlib.sha256(seed + chunk_idx.to_bytes(4, 'big')).digest())
            return bytes(out)

        def make_valid_lines():
            yield b'BEGIN I1'
            comp = zlib.compressobj(level=1, wbits=16 + zlib.MAX_WBITS)
            raw_rem = b''
            for i in range(block_count):
                data = raw_rem + comp.compress(make_block(i))
                full = len(data) - (len(data) % 3)
                raw_rem = data[full:]
                if full:
                    enc = base64.b64encode(data[:full])
                    for pos in range(0, len(enc), 76):
                        yield enc[pos:pos + 76]
            tail = raw_rem + comp.flush()
            if tail:
                enc = base64.b64encode(tail)
                for pos in range(0, len(enc), 76):
                    yield enc[pos:pos + 76]
            yield b'END I1 0'

        expected = hashlib.sha256()
        for i in range(block_count):
            expected.update(make_block(i))

        ser = self._stream_serial(make_valid_lines())
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory) / 'streamed.bin'
            with contextlib.redirect_stdout(io.StringIO()):
                tracemalloc.start()
                try:
                    ser.download('/dev/large', out)
                    _, peak = tracemalloc.get_traced_memory()
                finally:
                    tracemalloc.stop()
            self.assertEqual(out.stat().st_size, total_bytes)
            with out.open('rb') as stream:
                self.assertEqual(hashlib.file_digest(stream, 'sha256').hexdigest(), expected.hexdigest())
            self.assertLess(peak, 2 * 1024 * 1024, f'peak traced memory {peak} bytes is not bounded')

    def test_macos_serial_ports_tolerates_missing_inheritance_key(self):
        client = {'IOObjectInheritance': ['IOSerialBSDClient'], 'IOCalloutDevice': '/dev/cu.usbmodem123'}
        no_inherit = {'IOObjectClass': 'UnknownNode', 'IORegistryEntryChildren': [client]}
        roots = [
            {'IOObjectClass': 'RootNoInherit', 'IORegistryEntryChildren': []},
            usb_device('SERIAL-1', children=[no_inherit]),
        ]
        payload = plistlib.dumps(roots)
        with unittest.mock.patch.object(transport.subprocess, 'check_output', return_value=payload):
            self.assertEqual(transport.macos_serial_ports('SERIAL-1'), {'/dev/cu.usbmodem123'})


if __name__ == '__main__':
    unittest.main()
