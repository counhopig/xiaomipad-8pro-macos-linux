# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Redacted evidence for a rejected stock-probe. Never authorizes installation."""
from collections import Counter
from contextlib import contextmanager
import os
from pathlib import Path
import stat
from struct import unpack_from
from subprocess import CalledProcessError
import tempfile

import lp_metadata as lp

# Issue 283 limits for the private RAM worker and its stdout report.
LIMIT = 16
MAX_FILE = 64 << 10
# AOSP fs_mgr/libsnapshot/android/snapshot/snapshot.proto and snapshot.cpp.
UPDATE = ('none', 'initiated', 'unverified', 'merging', 'merge-needs-reboot',
          'merge-completed', 'merge-failed', 'cancelled')
SNAPSHOT = ('none', 'created', 'merging', 'merge-completed')


def header(data):
    # AOSP libsnapshot/cow_format.h, packed CowHeader and CowHeaderV3.
    if len(data) < 78:
        return 'short_read'
    if not any(data):
        return 'zero'
    magic, major, minor, size, footer, op, merged = unpack_from('<Q5H8xQ', data)
    if magic != 0x436f77634f572121:
        return 'unknown_magic'
    fields = f' major={major} minor={minor} header_size={size} footer_size={footer} op_size={op}'
    if major not in (1, 2, 3) or minor:
        return 'unsupported' + fields
    if size < {1: 34, 2: 38, 3: 78}[major]:
        return 'truncated' + fields
    fields += f' num_merge_ops={merged}'
    if major == 3:
        count, maximum = unpack_from('<QQ', data, 54)
        fields += f' op_count={count} op_count_max={maximum}'
    return 'ok' + fields


def headers(stream, slot):
    # Reuse the worker's unbuffered O_RDONLY super descriptor. LP validates
    # nonempty sectors, capacity, ownership and both copies before any pread.
    try:
        sectors = lp.diagnostic_cow_sectors(stream, slot)
    except ValueError as error:
        status = {
            'Invalid or unsupported LP extent': 'invalid_extent',
            'Unowned or overlapping LP extents': 'extent_conflict',
            'LP primary and backup disagree': 'copy_mismatch',
            'LP geometry copies disagree': 'geometry_mismatch',
            'Short LP metadata read': 'short_read',
        }.get(str(error), 'invalid_metadata')
        return ['lp=' + status]
    except OSError:
        return ['lp=read_err']
    lines = [f'lp=ok cow_total={len(sectors)}']
    for sector in sectors[:LIMIT]:
        try:
            result = header(os.pread(stream.fileno(), 78, sector * lp.SECTOR))
        except OSError:
            result = 'read_err'
        lines.append('cow=' + result)
    return lines


def parse(data, snapshot):
    if not snapshot:
        for legacy in UPDATE:
            if data == legacy.encode():
                return legacy
    # SnapshotUpdateStatus.state is field 1, SnapshotStatus.state field 2.
    # Consume the entire wire message, skipping strings without decoding them.
    pos = 0

    def varint():
        nonlocal pos
        value = 0
        for shift in range(0, 64, 7):
            byte = data[pos]
            pos += 1
            value |= (byte & 127) << shift
            if byte < 128 and value < 1 << 64:
                return value
        raise ValueError

    state = None
    try:
        while pos < len(data):
            field, wire = divmod(varint(), 8)
            if not 0 < field < 1 << 29:
                return 'parse_err'
            if field == (2 if snapshot else 1):
                if wire or state is not None:
                    return 'parse_err'
                state = varint()
            elif wire == 0:
                varint()
            elif wire == 2:
                length = varint()
                pos += length
            elif wire in (1, 5):
                pos += 8 if wire == 1 else 4
            else:
                return 'parse_err'
        # Proto3 omits the default UpdateState::None on the wire.
        if state is None and not snapshot:
            state = 0
        if pos == len(data) and state is not None:
            return (SNAPSHOT if snapshot else UPDATE)[state]
    except (IndexError, ValueError):
        pass
    return 'parse_err'


@contextmanager
def opened(parent, name, directory=False):
    if parent is not None and (name in ('', '.', '..') or '/' in name):
        raise ValueError
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
    fd = os.open(name, flags | (os.O_DIRECTORY if directory else 0), dir_fd=parent)
    try:
        yield fd
    finally:
        os.close(fd)


def inspect_file(parent, name, snapshot=False, presence=False):
    try:
        with opened(parent, name) as fd:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode):
                return 'rejected'
            if info.st_size > MAX_FILE:
                return 'oversize'
            if presence:
                return 'present'
            data = os.read(fd, info.st_size)
            return parse(data, snapshot) if len(data) == info.st_size else 'short_read'
    except FileNotFoundError:
        return 'missing'
    except (OSError, ValueError):
        return 'rejected'


def inspect_ota(root):
    try:
        with opened(None, root, True) as base, opened(base, 'ota', True) as ota:
            state = inspect_file(ota, 'state')
            marker = inspect_file(ota, 'snapshot_state', presence=True)
            lines = [f'state={state} snapshot_state={marker}']
            counts = Counter()
            try:
                with opened(ota, 'snapshots', True) as folder, os.scandir(folder) as entries:
                    for index, entry in enumerate(entries):
                        if index == LIMIT:
                            lines.append('snapshots_capped=1')
                            break
                        counts[inspect_file(folder, entry.name, snapshot=True)] += 1
                lines.append(f'snapshots={sum(counts.values())}')
                lines.extend(f'snapshot_{key}={counts[key]}' for key in sorted(counts))
            except FileNotFoundError:
                lines.append('snapshots=missing')
            except OSError:
                lines.append('snapshots=rejected')
            return lines
    except FileNotFoundError:
        return ['ota=missing']
    except OSError:
        return ['ota=rejected']


def metadata(cfg, work, protected, command, mount):
    try:
        node = protected(cfg, 'metadata')
        with node.open('rb', buffering=0) as stream:
            page = stream.read(lp.PAGE)
        if len(page) != lp.PAGE:
            return ['fs=short_read']
        if page[1024:1028] == b'\x10\x20\xf5\xf2':
            return ['fs=f2fs_unsupported']
        try:
            kind = lp.filesystem(page)
        except ValueError:
            return ['fs=unsupported']
        if kind != 'ext4' or command('blkid', '-p', '-o', 'value', '-s', 'TYPE', node) != 'ext4':
            return ['fs=unsupported']
        # ext4 s_state must be VALID_FS only, with no INCOMPAT_RECOVER.
        if unpack_from('<H', page, 1082)[0] != 1 or unpack_from('<I', page, 1120)[0] & 4:
            return ['fs=dirty']
    except (ValueError, OSError, CalledProcessError):
        return ['fs=unavailable']
    try:
        root = Path(tempfile.mkdtemp(dir=work))
        try:
            with mount(node, root, 'ext4'):
                return ['fs=ext4 mount=ok', *inspect_ota(root)]
        finally:
            root.rmdir()
    except (OSError, CalledProcessError):
        return ['fs=ext4 mount=err']


def report(stream, slot, cfg, work, protected, command, mount):
    lines = ['snapshot_diag=ok', *headers(stream, slot), *metadata(cfg, work, protected, command, mount)]
    result = '\n'.join(lines)
    return result if len(result.encode('ascii')) < 4096 else 'snapshot_diag=oversize'
