# SPDX-License-Identifier: BSD-2-Clause-Patent
"""POSIX USB ACM transport; Python standard library only, Linux and macOS."""
import base64
import binascii
from collections import deque
import glob
import grp
import gzip
import shutil
import os
from pathlib import Path
import plistlib
import select
import shlex
import struct
import subprocess
import sys
import tempfile
import termios
import time
import tty
from xml.parsers.expat import ExpatError
import zlib


RULE = '70-piano-macos-installer.rules'
RULE_DIRS = ('/etc/udev/rules.d', '/usr/lib/udev/rules.d', '/lib/udev/rules.d')
RULE_HELP = (f'  sudo install -m 644 tools/installer/{RULE} /etc/udev/rules.d/\n'
             '  sudo udevadm control --reload')
ACCESS_HELP = 'This user cannot open the installer USB serial port. Install the udev rule once, then retry:\n' + RULE_HELP
MODEM_HELP = ('ModemManager is running and would type AT commands into the installer shell. Install the current\n'
              'udev rule, which keeps it away from the tablet, then retry:\n' + RULE_HELP)
# Raw bytes per upload command. Each command starts a few processes on the tablet, about a second in all
# for a 200 MB payload at this size, and one piece still crosses a slow link well within the reply timeout.
CHUNK = 4 << 20
BLKSTREAM_MAGIC = b'PBLK'
BLKSTREAM_OP_WRITE = 1
BLKSTREAM_OP_FILL_ZERO = 2
BLKSTREAM_OP_FLUSH = 3
BLKSTREAM_OP_DONE = 4
BLKSTREAM_MAX_WRITE_BLOCKS = 1024
BLKSTREAM_MAX_ZERO_BLOCKS = 65536
SPARSE_MAGIC = 0xED26FF3A
SPARSE_RAW = 0xCAC1
SPARSE_FILL = 0xCAC2
SPARSE_DONT_CARE = 0xCAC3
SPARSE_CRC32 = 0xCAC4


def quote(value):
    return shlex.quote(str(value))


def preflight():
    """Stop before booting the tablet when the serial port would be refused or disturbed on Linux."""
    if sys.platform != 'linux':
        return
    rules = [Path(d, RULE) for d in RULE_DIRS if Path(d, RULE).exists()]
    if modem_manager_running():
        if not any('ID_MM_DEVICE_IGNORE' in r.read_text() for r in rules):
            raise PermissionError(MODEM_HELP)
    if os.geteuid() == 0 or rules:
        return
    try:
        dialout = grp.getgrnam('dialout').gr_gid
    except KeyError:
        return
    if dialout not in os.getgroups():
        raise PermissionError(ACCESS_HELP)


def modem_manager_running():
    """True when a ModemManager process exists (it probes every new ACM port)."""
    for status in Path('/proc').glob('[0-9]*/comm'):
        try:
            if status.read_text().strip() == 'ModemManager':
                return True
        except OSError:
            continue
    return False


def usb_serial(tty):
    """USB serial number of the device behind a Linux tty, or None."""
    try:
        return Path('/sys/class/tty', tty, 'device', '..', 'serial').read_text().strip()
    except OSError:
        return None


def macos_serial_ports(serial):
    """Callouts whose nearest USB device reports the requested serial number."""
    hint = 'Select the installer serial port with --port'
    # Include USB subclasses when walking through hubs to the device owning each callout.
    command = ['/usr/sbin/ioreg', '-alir', '-c', 'IOUSBHostDevice']
    try:
        output = subprocess.check_output(command, stderr=subprocess.PIPE)
    except (OSError, subprocess.CalledProcessError) as error:
        detail = str(error)
        if isinstance(error, subprocess.CalledProcessError) and error.stderr:
            detail = error.stderr.decode(errors='replace').strip() or detail
        raise RuntimeError(f'ioreg: {detail}. {hint}') from None
    try:
        roots = plistlib.loads(output) if output else []
        if not isinstance(roots, list):
            raise plistlib.InvalidFileException('expected a list of USB devices')
    except (ExpatError, ValueError) as error:
        raise RuntimeError(f'ioreg: invalid plist ({error}). {hint}') from None

    ports = set()
    pending = [(root, None) for root in roots]
    while pending:
        entry, owner_serial = pending.pop()
        if 'IOUSBHostDevice' in entry.get('IOObjectInheritance', ()):
            owner_serial = entry.get('USB Serial Number')
        if owner_serial == serial and 'IOCalloutDevice' in entry:
            ports.add(entry['IOCalloutDevice'])
        pending.extend((child, owner_serial) for child in entry.get('IORegistryEntryChildren', ()))
    return ports


UDEV = Path('/run/udev/control')  # present while udevd runs: ports are offered once udev is done with them


def installer_ports(serial=None):
    """Ports the RAM installer of tablet `serial` may be on. Its gadget reports the tablet serial number
    (boot/installer/init), which leaves out other ACM devices, such as the macOS debug gadget that
    the trial boot brings up on the same tablet."""
    linux = [p for p in glob.glob('/dev/ttyACM*') if serial is None or usb_serial(Path(p).name) == serial]
    if linux and UDEV.exists():
        # udev makes a node's /dev/serial/by-id link after its rules have set the node's group and mode
        # (70-piano-macos-installer.rules); before that the node is root's alone and opening it fails.
        done = {os.path.realpath(link) for link in glob.glob('/dev/serial/by-id/*')}
        linux = [p for p in linux if p in done]
    macos = glob.glob('/dev/cu.usbmodem*')
    if macos and serial is not None:
        matches = macos_serial_ports(serial)
        macos = [p for p in macos if p in matches]
    return linux + macos


class Serial:
    def __init__(self, path=None, timeout=120, serial=None):
        deadline = time.monotonic() + timeout
        while True:
            paths = [path] if path else installer_ports(serial)
            paths = [p for p in paths if Path(p).exists()]
            if len(paths) > 1:
                raise ValueError('Multiple serial devices; select one with --port')
            if paths:
                break
            if time.monotonic() >= deadline:
                raise TimeoutError('Installer USB serial did not appear')
            time.sleep(1)
        try:
            self.fd = os.open(paths[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except PermissionError:
            raise PermissionError(ACCESS_HELP) from None
        tty.setraw(self.fd)
        settings = termios.tcgetattr(self.fd)
        settings[4] = settings[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, settings)
        self.partial = b''
        self.lines = deque()
        self.sequence = 0

    def close(self):
        os.close(self.fd)

    def write(self, data, deadline):
        view = memoryview(data)
        while view:
            if not select.select([], [self.fd], [], max(0, deadline - time.monotonic()))[1]:
                raise TimeoutError('Serial write timed out')
            try:
                written = os.write(self.fd, view)
            except BlockingIOError:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('Serial write timed out')
                time.sleep(min(0.005, remaining))
                continue
            view = view[written:]

    def line(self, deadline):
        while not self.lines:
            if not select.select([self.fd], [], [], max(0, deadline - time.monotonic()))[0]:
                raise TimeoutError('Serial response timed out')
            try:
                chunk = os.read(self.fd, 1 << 20)
            except BlockingIOError:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('Serial response timed out')
                time.sleep(min(0.005, remaining))
                continue
            if not chunk:
                raise ConnectionError('Installer serial disconnected')
            *complete, self.partial = (self.partial + chunk).split(b'\n')
            self.lines.extend(complete)
        return self.lines.popleft().rstrip(b'\r')

    def run(self, command, timeout=180, label=None, data=None, quiet=False):
        """Run one shell command on the tablet. With data, the command prints READY and then reads the data from
        its standard input: nothing follows the command line until the shell has passed it on, as a shell may
        read ahead of the line it was asked for."""
        self.sequence += 1
        token = f'I{self.sequence}'
        if not quiet:
            print('SERIAL ' + (label or command), flush=True)
        deadline = time.monotonic() + timeout
        self.write((token + ' ' + command + '\n').encode(), deadline)
        output = bytearray()
        started = False
        while True:
            line = self.line(deadline)
            if line == f'BEGIN {token}'.encode():
                started = True
                continue
            if not started:
                continue
            if data is not None and line == b'READY':
                self.write(data, deadline)
                data = None
                continue
            if line.startswith(f'END {token} '.encode()):
                if int(line.split()[-1]):
                    raise RuntimeError(output.decode(errors='replace'))
                # Replies are text, but some carry logs, such as the last boot's console, with stray bytes.
                return output.decode(errors='replace').strip()
            output += line + b'\n'

    def download(self, remote, local):
        """Copy a tablet file or partition to the host, streaming gzip+base64 directly to disk."""
        local_path = Path(local)
        self.sequence += 1
        token = f'I{self.sequence}'
        command = f'gzip -c <{quote(remote)} | base64'
        print(f'SERIAL download {remote} -> {local_path}', flush=True)
        deadline = time.monotonic() + 600
        self.write((token + ' ' + command + '\n').encode(), deadline)

        max_err_bytes = 4096
        err_buf = bytearray()
        b64_rem = b''
        saw_b64_pad = False
        saw_member = False
        member_open = False
        decode_error = None
        decomp = zlib.decompressobj(wbits=16 + zlib.MAX_WBITS)
        tmp_path = None
        started = False

        def feed_raw(out, raw):
            nonlocal decomp, saw_member, member_open
            data = raw
            while data:
                if not member_open:
                    member_open = True
                chunk = decomp.decompress(data)
                if chunk:
                    out.write(chunk)
                if decomp.eof:
                    tail = decomp.unused_data
                    saw_member = True
                    member_open = False
                    decomp = zlib.decompressobj(wbits=16 + zlib.MAX_WBITS)
                    data = tail
                    continue
                break

        try:
            with tempfile.NamedTemporaryFile(
                mode='wb', dir=local_path.parent, prefix='.download-', delete=False
            ) as out:
                tmp_path = Path(out.name)
                while True:
                    line = self.line(deadline)
                    if not started:
                        if line == f'BEGIN {token}'.encode():
                            started = True
                        continue
                    if line.startswith(f'END {token} '.encode()):
                        rc = int(line.split()[-1])
                        if rc:
                            detail = err_buf.decode(errors='replace').strip() or f'exit status {rc}'
                            raise RuntimeError(f'Download of {remote} failed: {detail}')
                        if decode_error is not None:
                            raise RuntimeError(f'Download of {remote} failed: {decode_error}')
                        try:
                            if b64_rem:
                                raw = base64.b64decode(b64_rem, validate=True)
                                b64_rem = b''
                                feed_raw(out, raw)
                            tail = decomp.flush()
                            if tail:
                                out.write(tail)
                            if member_open or decomp.unused_data or not saw_member:
                                raise zlib.error('truncated or incomplete gzip stream')
                        except (binascii.Error, EOFError, OSError, zlib.error) as error:
                            raise RuntimeError(f'Download of {remote} failed: {error}') from None
                        out.flush()
                        os.fsync(out.fileno())
                        break
                    err_buf += line + b'\n'
                    if len(err_buf) > max_err_bytes:
                        del err_buf[:-max_err_bytes]
                    if decode_error is not None:
                        continue
                    stripped = b''.join(line.split())
                    if not stripped:
                        continue
                    if saw_b64_pad:
                        decode_error = binascii.Error('unexpected data after base64 padding')
                        continue
                    combined = b64_rem + stripped
                    full = len(combined) - (len(combined) % 4)
                    b64_rem = combined[full:]
                    if not full:
                        continue
                    encoded_block = combined[:full]
                    if b'=' in encoded_block:
                        saw_b64_pad = True
                    try:
                        raw = base64.b64decode(encoded_block, validate=True)
                        feed_raw(out, raw)
                    except (binascii.Error, EOFError, OSError, zlib.error) as error:
                        decode_error = error
            os.replace(tmp_path, local_path)
            tmp_path = None
        finally:
            if tmp_path is not None:
                tmp_path.unlink(missing_ok=True)

    def upload(self, local, remote):
        """Stream a host file to the tablet in CHUNK pieces, each compressed and base64 encoded. One command per
        piece reads exactly the text sent after its READY (head -c), so there is one exchange per piece, not per
        line. The text has no spaces: should a reader stop early, what the shell reads of the rest as a command
        line has no command in it. The caller checks the whole file's digest on the tablet."""
        size = Path(local).stat().st_size
        print(f'SERIAL upload {local} -> {remote} ({size} bytes)', flush=True)
        self.run(f': > {quote(remote)}', quiet=True)
        sent = shown = 0
        with Path(local).open('rb') as stream:
            while chunk := stream.read(CHUNK):
                text = base64.b64encode(gzip.compress(chunk, compresslevel=1, mtime=0)) + b'\n'
                self.run(f"printf 'READY\\n'; head -c {len(text)} | base64 -d | gunzip -c >> {quote(remote)}",
                         data=text, quiet=True)
                sent += len(chunk)
                if sent * 10 // size > shown:
                    shown = sent * 10 // size
                    print(f'SERIAL upload {sent * 100 // size}% ({sent} of {size} bytes)', flush=True)

    # Matches Serial.run's 180 s per-command timeout in this module for one 4 MiB frame exchange.
    def stream_sparse(self, device, sparse_path, partition_bytes, *, label=None, frame_timeout=180,
                      cmd='blkstream', heartbeat=None):
        """Stream an Android sparse image directly to DEVICE via the tablet's raw blkstream receiver.
        Validates the sparse file locally before starting blkstream, verifies each 4 MiB WRITE frame by CRC-32
        on the tablet before pwrite64, and flushes real storage on DONE."""
        path = Path(sparse_path)
        file_size = path.stat().st_size
        with path.open('rb') as stream:
            hdr = stream.read(28)
            if len(hdr) != 28:
                raise ValueError(f'{path}: truncated sparse header')
            magic, major, minor, file_hdr_sz, chunk_hdr_sz, blk_sz, total_blks, total_chunks, _ = (
                struct.unpack('<IHHHHIIII', hdr)
            )
            if magic != SPARSE_MAGIC or (major, minor) != (1, 0) or file_hdr_sz < 28 or chunk_hdr_sz < 12 or blk_sz != 4096:
                raise ValueError(f'{path}: unsupported sparse header')
            if total_blks * 4096 != partition_bytes:
                raise ValueError(f'{path}: sparse logical size {total_blks * 4096} differs from partition {partition_bytes}')
            stream.seek(file_hdr_sz)
            block_pos = 0
            total_write_blocks = 0
            for _ in range(total_chunks):
                ch = stream.read(12)
                if len(ch) != 12:
                    raise ValueError(f'{path}: truncated sparse chunk header')
                kind, _, chunk_sz, total_sz = struct.unpack('<HHII', ch)
                if total_sz < chunk_hdr_sz:
                    raise ValueError(f'{path}: invalid sparse chunk total_sz')
                payload_sz = total_sz - chunk_hdr_sz
                if kind == SPARSE_RAW:
                    if payload_sz != chunk_sz * 4096:
                        raise ValueError(f'{path}: RAW chunk size mismatch')
                    total_write_blocks += chunk_sz
                elif kind == SPARSE_FILL:
                    if payload_sz != 4:
                        raise ValueError(f'{path}: FILL chunk size mismatch')
                    total_write_blocks += chunk_sz
                elif kind == SPARSE_DONT_CARE:
                    if payload_sz != 0:
                        raise ValueError(f'{path}: DONT_CARE chunk has payload')
                elif kind == SPARSE_CRC32:
                    if chunk_sz != 0 or payload_sz != 4:
                        raise ValueError(f'{path}: CRC32 chunk size mismatch')
                else:
                    raise ValueError(f'{path}: unsupported sparse chunk type {kind:#x}')
                next_pos = stream.tell() + (chunk_hdr_sz - 12) + payload_sz
                if next_pos > file_size:
                    raise ValueError(f'{path}: truncated sparse chunk payload')
                stream.seek(next_pos)
                block_pos += chunk_sz
            if block_pos != total_blks:
                raise ValueError(f'{path}: sparse chunks cover {block_pos} blocks, expected {total_blks}')

            self.sequence += 1
            token = f'I{self.sequence}'
            command = f'{cmd} {quote(device)} {partition_bytes}'
            if heartbeat is not None:
                command += ' ' + quote(heartbeat)
            print('SERIAL ' + (label or command), flush=True)
            deadline = time.monotonic() + frame_timeout
            self.write((token + ' ' + command + '\n').encode(), deadline)
            started = False
            boot_out = bytearray()
            while True:
                line = self.line(deadline)
                if not started:
                    if line == f'BEGIN {token}'.encode():
                        started = True
                    continue
                if line == b'READY':
                    break
                if line.startswith(f'END {token} '.encode()):
                    msg = boot_out.decode(errors='replace').strip()
                    raise RuntimeError(msg or f'blkstream exited before READY ({line.decode(errors="replace")})')
                boot_out += line + b'\n'

            def send_frame(op, start_block, block_count, payload=b''):
                crc = (zlib.crc32(payload) & 0xFFFFFFFF) if op == BLKSTREAM_OP_WRITE else 0
                frame_hdr = struct.pack('<4sIQII', BLKSTREAM_MAGIC, op, start_block, block_count, crc)
                frame_deadline = time.monotonic() + frame_timeout
                self.write(frame_hdr, frame_deadline)
                if payload:
                    self.write(payload, frame_deadline)
                reply = self.line(frame_deadline)
                if reply == b'OK':
                    return
                errors = [reply.decode(errors='replace')]
                drain_deadline = time.monotonic() + 10
                while not reply.startswith(f'END {token} '.encode()):
                    try:
                        reply = self.line(drain_deadline)
                    except (TimeoutError, ConnectionError):
                        break
                    if not reply.startswith(f'END {token} '.encode()):
                        errors.append(reply.decode(errors='replace'))
                raise RuntimeError('blkstream failed: ' + '; '.join(e for e in errors if e))

            stream.seek(file_hdr_sz)
            block_pos = 0
            done_blocks = 0
            shown = 0
            for _ in range(total_chunks):
                kind, _, chunk_sz, total_sz = struct.unpack('<HHII', stream.read(12))
                if chunk_hdr_sz > 12:
                    stream.seek(chunk_hdr_sz - 12, os.SEEK_CUR)
                if kind == SPARSE_RAW:
                    rem = chunk_sz
                    while rem > 0:
                        step = min(rem, BLKSTREAM_MAX_WRITE_BLOCKS)
                        data = stream.read(step * 4096)
                        if len(data) != step * 4096:
                            raise ValueError(f'{path}: short read in RAW chunk')
                        send_frame(BLKSTREAM_OP_WRITE, block_pos, step, data)
                        block_pos += step
                        done_blocks += step
                        rem -= step
                        if total_write_blocks and done_blocks * 10 // total_write_blocks > shown:
                            shown = done_blocks * 10 // total_write_blocks
                            print(f'SERIAL stream {done_blocks * 100 // total_write_blocks}% '
                                  f'({done_blocks * 4096} of {total_write_blocks * 4096} bytes)', flush=True)
                elif kind == SPARSE_FILL:
                    pattern = stream.read(4)
                    if pattern == b'\x00\x00\x00\x00':
                        rem = chunk_sz
                        while rem > 0:
                            step = min(rem, BLKSTREAM_MAX_ZERO_BLOCKS)
                            send_frame(BLKSTREAM_OP_FILL_ZERO, block_pos, step)
                            block_pos += step
                            done_blocks += step
                            rem -= step
                            if total_write_blocks and done_blocks * 10 // total_write_blocks > shown:
                                shown = done_blocks * 10 // total_write_blocks
                                print(f'SERIAL stream {done_blocks * 100 // total_write_blocks}% '
                                      f'({done_blocks * 4096} of {total_write_blocks * 4096} bytes)', flush=True)
                    else:
                        page = pattern * 1024
                        rem = chunk_sz
                        while rem > 0:
                            step = min(rem, BLKSTREAM_MAX_WRITE_BLOCKS)
                            send_frame(BLKSTREAM_OP_WRITE, block_pos, step, page * step)
                            block_pos += step
                            done_blocks += step
                            rem -= step
                            if total_write_blocks and done_blocks * 10 // total_write_blocks > shown:
                                shown = done_blocks * 10 // total_write_blocks
                                print(f'SERIAL stream {done_blocks * 100 // total_write_blocks}% '
                                      f'({done_blocks * 4096} of {total_write_blocks * 4096} bytes)', flush=True)
                elif kind == SPARSE_DONT_CARE:
                    block_pos += chunk_sz
                elif kind == SPARSE_CRC32:
                    stream.seek(4, os.SEEK_CUR)

            send_frame(BLKSTREAM_OP_DONE, 0, 0)
            end_deadline = time.monotonic() + frame_timeout
            tail = bytearray()
            while True:
                line = self.line(end_deadline)
                if line.startswith(f'END {token} '.encode()):
                    if int(line.split()[-1]):
                        raise RuntimeError(tail.decode(errors='replace').strip() or 'blkstream exited non-zero')
                    return
                tail += line + b'\n'

    def reboot_bootloader(self):
        # ACK before reboot; do not require a reply over a disappearing USB link.
        self.run('sync; (sleep 1; reboot-bootloader) >/dev/null 2>&1 &')


FASTBOOT_TIMEOUT = 120


class Fastboot:
    def __init__(self, serial, executable='fastboot'):
        self.base = [executable, '-s', serial]

    def run(self, *args, timeout=None):
        if timeout is None:
            timeout = 1800 if 'flash' in args else FASTBOOT_TIMEOUT
        command = [*self.base, *map(str, args)]
        print('HOST ' + shlex.join(command), flush=True)
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=timeout)
        # Print before raising: the bootloader's reason for a refusal is only in this output.
        print(result.stdout.strip(), flush=True)
        result.check_returncode()
        return result.stdout

    def variable(self, name, *, timeout=FASTBOOT_TIMEOUT):
        import re
        out = self.run('getvar', name, timeout=timeout)
        match = re.search(r'(?:^|\s)' + re.escape(name) + r':\s*(\S+)', out)
        if not match:
            raise RuntimeError('Missing fastboot variable ' + name)
        return match[1]

    def flash(self, name, path):
        self.run('-S', '256M', 'flash', name, path)


class LocalSerial:
    """The installer's own shell, for the installer running on the tablet: the commands the host sends over USB run
    here, and a transfer is a copy. ROOT prefixes the paths this side opens itself (tests give a scratch tree)."""

    def __init__(self, root='/'):
        self.root = Path(root)

    def path(self, name):
        return self.root / str(name).lstrip('/')

    def close(self):
        pass

    def run(self, command, timeout=600, label=None, data=None, quiet=False):
        if not quiet:
            print('LOCAL ' + (label or command), flush=True)
        result = subprocess.run(['sh', '-c', command], input=data, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=timeout)
        output = result.stdout
        if data is not None:
            output = output.removeprefix(b'READY\n')
        text = output.decode(errors='replace')
        if result.returncode:
            raise RuntimeError(text)
        return text.strip()

    def download(self, remote, local):
        print(f'LOCAL copy {remote} -> {local}', flush=True)
        with self.path(remote).open('rb') as src, Path(local).open('xb') as dst:
            shutil.copyfileobj(src, dst, 4 << 20)
            dst.flush()
            os.fsync(dst.fileno())

    def upload(self, local, remote):
        print(f'LOCAL copy {local} -> {remote}', flush=True)
        shutil.copyfile(local, self.path(remote))

    def reboot_bootloader(self):
        """Nothing to restart: the installer on the tablet writes every partition itself."""
        self.run('sync', quiet=True)
