# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mark slot A as started successfully in the GPT that holds boot_a. fastboot flash clears the mark, a partition
written directly keeps whatever it had, and only Android sets it: without it ABL starts slot A 7 times and then stops in
fastboot.

On piano, boot_a lives on LUN4 (/dev/sde, partition 13, 96 entries = 3 entry sectors + 1 header sector per copy).
In both copies of the table this module changes only the eight A/B bits of boot_a's entry and the two CRCs over them,
or nothing at all.

It supports both direct local block-device access (`Disk` with O_RDWR | O_DIRECT and fsync) and host-driven execution
over the RAM installer's shell channel (`RemoteDisk` + `mark_remote` + `request`), because piano's minimal busybox
installer initramfs does not ship Python."""
from collections import namedtuple
from contextlib import closing
from dataclasses import dataclass
import base64
import binascii
import hashlib
import mmap
import os
import re
import shlex
import struct
import sys
import zlib

from esp import Esp
from layout import CFG, need

BOOT_DISK = CFG.get('boot_disk', '/dev/sde')
BOOT_ENTRIES = CFG.get('boot_entries', 96)
EXPECTED_SECTOR = 4096
MIN_ENTRIES = 1
MAX_ENTRIES = 128
SAVED = 'EFI/piano-installer/backup/boot-lun-gpt'
# While this file exists, the installer stops without restarting the tablet.
HOLD = '/run/installer-hold'
# Staging paths inside /run (tmpfs); /tmp is not guaranteed mounted in the minimal RAM installer.
STAGE_B64 = '/run/boot-slot-sector.b64'
STAGE_BIN = '/run/boot-slot-sector.bin'
STAGE_READ = '/run/boot-slot-read.bin'
STAGE_ERR = '/run/boot-slot.err'
# UEFI 2.10, tables 5.5 and 5.6.
HEADER = struct.Struct('<8sIIIIQQQQ16sQIII')
Header = namedtuple('Header', 'signature revision size crc reserved lba other first last guid entries count entry_size '
                              'entries_crc')
ENTRY = struct.Struct('<16s16sQQQ72s')
Entry = namedtuple('Entry', 'kind guid first last attributes name')
# Byte 6 of the attributes, ABL's A/B bits (edk2 QcomModulePkg, PartitionTableUpdate.h): priority 48-49, active 50,
# retries left 51-53, successful 54, unbootable 55. MARKED is what fastboot flash leaves, 0x3F, and successful.
SLOT = 48 + 6
MARKED = 0x7F
ACTIVE = 1 << 50
UNBOOTABLE = 1 << 55
WARNING = '''WARNING boot_a is not marked as started successfully: {}.
The installation is complete and the tablet starts as usual, but without the mark the bootloader starts slot A only 7 times.
If the tablet later stops in fastboot, run: fastboot --set-active=a && fastboot reboot
没能把 boot_a 标记为“启动成功”。安装已完成，平板照常启动，但没有这个标记时引导程序只启动 A 槽 7 次。
以后如果停在 fastboot，运行：fastboot --set-active=a && fastboot reboot'''
DAMAGED = ('Do not restart or power off the tablet: {}. The other copy of the partition table is complete. Report this in an '
           'issue. 不要重启或关机：分区表有一份没能恢复，另一份完整，请提 Issue。')


class Damaged(Exception):
    """A copy of the table does not read back as it was before."""


class Disk:
    """Whole sectors of a local block device. O_DIRECT takes both directions past the page cache, which BLKFLSBUF does not
    promise: it leaves pages in use. fsync then has the device write out its own cache."""

    def __init__(self, path, sector):
        self.sector = sector
        self.fd = os.open(path, os.O_RDWR | os.O_DIRECT)

    def close(self):
        os.close(self.fd)

    def read(self, lba, count):
        # O_DIRECT needs an aligned buffer; an anonymous mapping starts on a page.
        with mmap.mmap(-1, count * self.sector) as buffer:
            need(os.preadv(self.fd, [buffer], lba * self.sector) == len(buffer), f'short read at sector {lba}')
            return buffer[:]

    def write(self, lba, data):
        with mmap.mmap(-1, len(data)) as buffer:
            buffer[:] = data
            need(os.pwrite(self.fd, buffer, lba * self.sector) == len(data), f'short write at sector {lba}')

    def flush(self):
        os.fsync(self.fd)


class RemoteDisk:
    """Whole sectors of a block device accessed over the RAM installer's shell channel.

    Transfers are strictly ASCII base64 staged in /run (tmpfs) with explicit exit-status, byte-length, and SHA-256
    verification before touching the block device; raw binary is never piped into dd. iflag=direct and oflag=direct
    are probed independently and used when accepted by dd, falling back to conv=notrunc,fsync plus blockdev --flushbufs."""

    def __init__(self, channel, path, sector):
        self.channel = channel
        self.path = path
        self.sector = sector
        q_path = shlex.quote(path)
        self.was_read_only = channel.run(f'blockdev --getro {q_path}', quiet=True).strip() == '1'
        self.use_direct_read = self._probe_direct_read()
        self.use_direct_write = self._probe_direct_write()
        self.rw_enabled = False

    def _probe_direct_read(self):
        q_path = shlex.quote(self.path)
        probe = self.channel.run(
            f'if dd if={q_path} of=/dev/null bs={self.sector} count=1 iflag=direct 2>/dev/null; '
            'then echo direct; else echo buffered; fi',
            quiet=True,
        ).strip()
        return probe == 'direct'

    def _probe_direct_write(self):
        # Probe flag support safely without writing to the block device; falls back to buffered+fsync if rejected.
        probe = self.channel.run(
            f'if dd if=/dev/null of=/dev/null bs={self.sector} count=0 oflag=direct 2>/dev/null; '
            'then echo direct; else echo buffered; fi',
            quiet=True,
        ).strip()
        return probe == 'direct'

    def _ensure_rw(self):
        if self.was_read_only and not self.rw_enabled:
            self.channel.run(f'blockdev --setrw {shlex.quote(self.path)}', quiet=True)
            self.rw_enabled = True

    def close(self):
        if self.was_read_only and self.rw_enabled:
            try:
                self.channel.run(f'blockdev --setro {shlex.quote(self.path)}', quiet=True)
            finally:
                self.rw_enabled = False

    def read(self, lba, count):
        need(count > 0 and lba >= 0, f'invalid read range at sector {lba}')
        want = count * self.sector
        q_path = shlex.quote(self.path)
        q_bin = shlex.quote(STAGE_READ)
        q_err = shlex.quote(STAGE_ERR)
        direct = 'iflag=direct' if self.use_direct_read else ''
        prefix = '' if self.use_direct_read else f'blockdev --flushbufs {q_path} && '
        script = (
            f'(umask 077; trap "rm -f {q_bin} {q_err}" EXIT; '
            f'rm -f {q_bin} {q_err}; '
            f'{prefix}dd if={q_path} of={q_bin} bs={self.sector} skip={lba} count={count} {direct} 2>{q_err} '
            f'|| {{ cat {q_err} >&2; exit 1; }}; '
            f'got=$(stat -c %s {q_bin}); '
            f'[ "$got" = "{want}" ] || {{ printf "short read: %s != {want}\\n" "$got" >&2; exit 1; }}; '
            f'base64 {q_bin})'
        )
        encoded = self.channel.run(script, quiet=True)
        try:
            data = base64.b64decode(encoded)
        except (binascii.Error, ValueError) as exc:
            raise ValueError(f'corrupt base64 read at sector {lba}: {exc}') from exc
        need(len(data) == want, f'short read at sector {lba}')
        return data

    def write(self, lba, data):
        need(len(data) > 0 and len(data) % self.sector == 0, f'unaligned write at sector {lba}')
        self._ensure_rw()
        count = len(data) // self.sector
        want_len = len(data)
        want_sha = hashlib.sha256(data).hexdigest()
        b64 = base64.b64encode(data)
        q_path = shlex.quote(self.path)
        q_b64 = shlex.quote(STAGE_B64)
        q_bin = shlex.quote(STAGE_BIN)
        q_err = shlex.quote(STAGE_ERR)
        direct = 'oflag=direct' if self.use_direct_write else ''
        # Stage pure ASCII base64, decode under umask 077, and verify length + SHA-256 before writing the device.
        script = (
            f"printf 'READY\\n'; "
            f'(umask 077; trap "rm -f {q_b64} {q_bin} {q_err}" EXIT; '
            f'rm -f {q_b64} {q_bin} {q_err}; '
            f'head -c {len(b64)} > {q_b64} || exit 1; '
            f'got_b64=$(stat -c %s {q_b64}); '
            f'[ "$got_b64" = "{len(b64)}" ] || {{ printf "staged base64 length mismatch: %s != {len(b64)}\\n" "$got_b64" >&2; exit 1; }}; '
            f'base64 -d < {q_b64} > {q_bin} 2>{q_err} || {{ cat {q_err} >&2; exit 1; }}; '
            f'got_len=$(stat -c %s {q_bin}); '
            f'[ "$got_len" = "{want_len}" ] || {{ printf "staged length mismatch: %s != {want_len}\\n" "$got_len" >&2; exit 1; }}; '
            f"got_sha=$(sha256sum {q_bin} | awk '{{print $1}}'); "
            f'[ "$got_sha" = "{want_sha}" ] || {{ printf "staged sha256 mismatch: %s != {want_sha}\\n" "$got_sha" >&2; exit 1; }}; '
            f'dd if={q_bin} of={q_path} bs={self.sector} seek={lba} count={count} {direct} conv=notrunc,fsync 2>{q_err} '
            f'|| {{ cat {q_err} >&2; exit 1; }})'
        )
        self.channel.run(script, data=b64, quiet=True)

    def flush(self):
        q_path = shlex.quote(self.path)
        if self.use_direct_write:
            self.channel.run('sync', quiet=True)
        else:
            self.channel.run(f'sync && blockdev --flushbufs {q_path}', quiet=True)


@dataclass(frozen=True)
class Copy:
    """One of the two copies of the table: the sector of its header and the sectors of its entries."""
    header: bytes
    entries: bytes

    @property
    def fields(self):
        return Header._make(HEADER.unpack_from(self.header))

    def runs(self):
        return (self.fields.entries, self.entries), (self.fields.lba, self.header)

    def find(self, name):
        """(number, entry) of the only partition called NAME."""
        size = self.fields.entry_size
        entries = [Entry._make(ENTRY.unpack_from(self.entries, i * size)) for i in range(self.fields.count)]
        found = [(number, e) for number, e in enumerate(entries, 1)
                 if e.name.decode('utf-16-le', 'replace').split('\0')[0] == name]
        need(len(found) == 1, f'the GPT has {len(found)} partitions named {name}')
        return found[0]

    def slot_offset(self, number):
        return (number - 1) * self.fields.entry_size + SLOT

    def with_slot(self, number, value):
        entries = bytearray(self.entries)
        entries[self.slot_offset(number)] = value
        header = bytearray(self.header)
        struct.pack_into('<I', header, 88, zlib.crc32(entries[:self.fields.count * self.fields.entry_size]))
        struct.pack_into('<I', header, 16, header_crc(header, self.fields.size))
        return Copy(bytes(header), bytes(entries))

    def others(self, number):
        """Every byte but the two CRCs and partition NUMBER's slot byte."""
        at = self.slot_offset(number)
        return (self.header[:16], self.header[20:88], self.header[92:], self.entries[:at], self.entries[at + 1:])


def header_crc(header, size):
    return zlib.crc32(header[:16] + bytes(4) + header[20:size])


def read_copy(disk, lba):
    """The copy whose header is at LBA, with geometry bounds and both CRCs checked."""
    need(disk.sector == EXPECTED_SECTOR, f'unexpected sector size {disk.sector}; expected {EXPECTED_SECTOR}')
    header = disk.read(lba, 1)
    h = Header._make(HEADER.unpack_from(header))
    need(h.signature == b'EFI PART' and HEADER.size <= h.size <= disk.sector and h.crc == header_crc(header, h.size) and
         h.lba == lba and h.entry_size >= ENTRY.size and h.entry_size % 8 == 0,
         f'the GPT header at sector {lba} is damaged')
    need(MIN_ENTRIES <= h.count <= MAX_ENTRIES, f'unexpected GPT entry count {h.count}')
    need(h.entries >= 2 and h.first <= h.last, f'the GPT bounds at sector {lba} are damaged')
    size = h.count * h.entry_size
    ent_sectors = -(-size // disk.sector)
    if lba == 1:
        need(h.entries + ent_sectors <= h.first, f'the GPT entries at sector {h.entries} overlap usable space')
    else:
        need(h.entries > h.last and h.entries + ent_sectors - 1 < h.lba,
             f'the GPT entries at sector {h.entries} overlap usable space or header')
    entries = disk.read(h.entries, ent_sectors)
    need(h.entries_crc == zlib.crc32(entries[:size]), f'the GPT entries at sector {h.entries} are damaged')
    return Copy(header, entries)


def write_copy(disk, copy, number):
    """Write the two sectors of COPY that partition NUMBER's slot byte and the CRCs are in."""
    at = copy.slot_offset(number) // disk.sector
    disk.write(copy.fields.entries + at, copy.entries[at * disk.sector:(at + 1) * disk.sector])
    disk.write(copy.fields.lba, copy.header)
    disk.flush()


def put_back(disk, copies, number):
    for copy in copies:
        try:
            write_copy(disk, copy, number)
            same = read_copy(disk, copy.fields.lba) == copy
        except (OSError, ValueError, RuntimeError):
            same = False
        if not same:
            raise Damaged(f'the partition table copy at sector {copy.fields.lba} could not be put back')


def mark(disk, boot_a, keep, expected_entries=None):
    """Mark BOOT_A, (number, first sector, last sector) as the kernel has it, in both copies of DISK's table, after
    KEEP(copies) has saved them. Returns whether anything was written. A ValueError leaves the table as it was."""
    primary = read_copy(disk, 1)
    backup = read_copy(disk, primary.fields.other)
    need(backup.fields.other == 1, 'the two GPT headers do not point at each other')
    if expected_entries is not None:
        need(primary.fields.count == expected_entries and backup.fields.count == expected_entries,
             f'unexpected GPT entry count (primary {primary.fields.count}, backup {backup.fields.count}, '
             f'expected {expected_entries})')
    need(backup.entries == primary.entries, 'the two copies of the GPT differ')
    sectors = [lba + i for copy in (backup, primary) for lba, data in copy.runs() for i in range(len(data) // disk.sector)]
    need(len(set(sectors)) == len(sectors), 'the two copies of the GPT overlap')
    number, entry = primary.find('boot_a')
    need((number, entry.first, entry.last) == boot_a, 'boot_a is elsewhere in the GPT than the kernel has it')
    need(entry.attributes & ACTIVE and not primary.find('boot_b')[1].attributes & ACTIVE, 'slot A is not the active one')
    need(not (entry.attributes & UNBOOTABLE), 'slot A is marked unbootable')
    if primary.entries[primary.slot_offset(number)] == MARKED:
        return False
    keep((backup, primary))
    undo = []
    try:
        # One copy at a time, each read back before the other is touched; the first again once both are written.
        for copy, write in ((backup, True), (primary, True), (backup, False)):
            # The copy in doubt goes back first, while the other one is complete.
            undo = [copy] + [c for c in undo if c is not copy]
            if write:
                write_copy(disk, copy.with_slot(number, MARKED), number)
            now = read_copy(disk, copy.fields.lba)
            need(now.entries[now.slot_offset(number)] == MARKED and now.others(number) == copy.others(number),
                 f'the GPT copy at sector {copy.fields.lba} reads back differently')
    except Exception as error:
        put_back(disk, undo, number)
        raise ValueError(f'{error}; the partition table was put back as it was') from error
    return True


def keep_on_esp(channel, esp_device, copies):
    """Save the original sectors of COPIES on the ESP, each run named after its first sector, verified by SHA-256."""
    esp = Esp(channel, esp_device, CFG['disk'])
    with esp.mount_rw():
        for lba, data in (run for copy in copies for run in copy.runs()):
            esp.write_bytes(f'{SAVED}/sector-{lba}.bin', data, mount=False)


def _parse_boot_a_info(text):
    """Parse sysfs metadata emitted by mark_remote() into (disk_path, sector_size, (partn, first, last))."""
    info = {}
    for line in text.splitlines():
        if '=' in line:
            key, val = line.split('=', 1)
            info[key.strip()] = val.strip()
    need('DEVNAME' in info and 'PARTN' in info and 'START' in info and 'SIZE' in info and 'SECTOR' in info,
         'incomplete boot_a sysfs metadata')
    disk_name = re.sub(r'\d+$', '', info['DEVNAME'])
    if not disk_name:
        raise ValueError(f'unexpected boot_a device name: {info["DEVNAME"]!r}')
    sector = int(info['SECTOR'])
    need(sector >= 512 and sector % 512 == 0, f'unexpected logical sector size {sector}')
    # sysfs counts in 512-byte units whatever the disk's sector size.
    first = int(info['START']) * 512 // sector
    count = int(info['SIZE']) * 512 // sector
    return '/dev/' + disk_name, sector, (int(info['PARTN']), first, first + count - 1)


def mark_remote(channel, esp_device, expected_disk=BOOT_DISK, expected_entries=BOOT_ENTRIES):
    """Run mark() against the tablet's boot_a GPT over the RAM installer channel."""
    raw = channel.run(
        'dev=$(readlink -f /dev/disk/by-partlabel/boot_a) && '
        'part=${dev##*/} && '
        'disk=$(printf "%s" "$part" | sed "s/[0-9]*$//") && '
        'cat "/sys/class/block/$part/uevent" && '
        'printf "START=%s\\nSIZE=%s\\nSECTOR=%s\\n" '
        '"$(cat "/sys/class/block/$part/start")" '
        '"$(cat "/sys/class/block/$part/size")" '
        '"$(cat "/sys/class/block/$disk/queue/logical_block_size")"',
        quiet=True,
    )
    disk_path, sector, boot_a = _parse_boot_a_info(raw)
    need(disk_path == expected_disk, f'boot_a is on {disk_path}, expected {expected_disk}')
    need(sector == EXPECTED_SECTOR, f'unexpected logical sector size {sector}; expected {EXPECTED_SECTOR}')
    with closing(RemoteDisk(channel, disk_path, sector)) as disk:
        return mark(disk, boot_a, lambda copies: keep_on_esp(channel, esp_device, copies),
                    expected_entries=expected_entries)


def request(channel, esp_device, expected_disk=BOOT_DISK, expected_entries=BOOT_ENTRIES):
    """Mark boot_a as started successfully over CHANNEL. Returns whether boot_a is marked.
    Raises RuntimeError if the partition table is damaged (holding the tablet running without reboot)."""
    q_hold = shlex.quote(HOLD)
    held = channel.run(f'if [ -f {q_hold} ]; then cat {q_hold}; fi', quiet=True)
    if held:
        raise RuntimeError(held)
    try:
        written = mark_remote(channel, esp_device, expected_disk=expected_disk, expected_entries=expected_entries)
        report = (
            'boot_a marked as started successfully in both copies of the GPT; the sectors before are on the ESP in ' + SAVED
            if written else 'boot_a is already marked as started successfully; the GPT was not written'
        )
        print(report, flush=True)
        return True
    except Damaged as error:
        message = DAMAGED.format(error)
        payload = base64.b64encode(message.encode('utf-8'))
        try:
            channel.run(
                f"printf 'READY\\n'; (umask 077; head -c {len(payload)} | base64 -d > {q_hold})",
                data=payload,
                quiet=True,
            )
        except Exception:
            pass
        raise RuntimeError(message) from error
    except Exception as error:
        print(WARNING.format(error), flush=True)
        return False
