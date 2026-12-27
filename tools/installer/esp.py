# SPDX-License-Identifier: BSD-2-Clause-Patent
"""ESP mount, inspection, atomic write, and verified removal helpers over the RAM installer."""
from contextlib import contextmanager
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import shlex
import sys
import tempfile


def _sha256_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _need(condition, message):
    if not condition:
        raise ValueError(message)


_FORBIDDEN_CHARS = ('\x00', '\n', '\r')


def _check_no_control_chars(value, label):
    _need(not any(ch in value for ch in _FORBIDDEN_CHARS), f'Invalid {label}: {value!r}')


def _remote_rel_path(mountpoint, rel):
    _check_no_control_chars(mountpoint, 'ESP mountpoint')
    _check_no_control_chars(rel, 'relative ESP path')
    raw_parts = rel.split('/')
    rel_path = PurePosixPath(rel)
    _need(
        bool(rel)
        and not rel_path.is_absolute()
        and not any(seg in ('', '.', '..') for seg in raw_parts),
        f'Invalid relative ESP path: {rel!r}',
    )
    parent = rel_path.parent.as_posix()
    remote = f'{mountpoint}/{rel}'
    remote_parent = mountpoint if parent == '.' else f'{mountpoint}/{parent}'
    return remote, remote_parent, rel_path.name


class Esp:
    def __init__(self, channel, device, disk, mountpoint='/run/esp'):
        _check_no_control_chars(device, 'ESP device')
        _check_no_control_chars(disk, 'ESP disk')
        _check_no_control_chars(mountpoint, 'ESP mountpoint')
        self.channel = channel
        self.device = device
        self.disk = disk
        self.mountpoint = mountpoint

    def _umount(self):
        self.channel.run(f'umount {shlex.quote(self.mountpoint)}')

    @contextmanager
    def mount_ro(self):
        q_mp = shlex.quote(self.mountpoint)
        q_dev = shlex.quote(self.device)
        self.channel.run(f'mkdir -p {q_mp} && mount -t vfat -o ro {q_dev} {q_mp}')
        try:
            yield self
        finally:
            self._umount()

    @contextmanager
    def mount_rw(self):
        q_disk = shlex.quote(self.disk)
        q_dev = shlex.quote(self.device)
        q_mp = shlex.quote(self.mountpoint)
        read_only = self.channel.run(f'blockdev --getro {q_disk}')
        _need(read_only in ('0', '1'), f'Cannot determine read-only state of {self.disk}')
        try:
            if read_only == '1':
                self.channel.run(f'blockdev --setrw {q_disk}')
            self.channel.run(f'mkdir -p {q_mp} && mount -t vfat -o rw {q_dev} {q_mp}')
            try:
                yield self
            finally:
                self._umount()
        finally:
            if read_only == '1':
                self.channel.run(f'blockdev --setro {q_disk}')

    def exists(self, rel):
        remote, _, _ = _remote_rel_path(self.mountpoint, rel)
        return self.channel.run(f'if [ -f {shlex.quote(remote)} ]; then echo present; fi') == 'present'

    def _checksum(self, path):
        tokens = self.channel.run(f'sha256sum {shlex.quote(path)}').split()
        _need(tokens and re.fullmatch('[0-9a-f]{64}', tokens[0]), 'Invalid ESP checksum response')
        return tokens[0]

    def fetch(self, rel, local):
        remote, _, _ = _remote_rel_path(self.mountpoint, rel)
        sha = self._checksum(remote)
        self.channel.download(remote, local)
        _need(_sha256_file(local) == sha, f'{rel} backup transfer mismatch')
        return Path(local)

    def write_bytes(self, rel, data, *, mount=True):
        remote, remote_parent, name = _remote_rel_path(self.mountpoint, rel)
        remote_new = f'{remote}.NEW'
        staged = f'/run/{name}.NEW'
        q_staged = shlex.quote(staged)
        q_remote = shlex.quote(remote)
        q_remote_new = shlex.quote(remote_new)
        q_parent = shlex.quote(remote_parent)
        with tempfile.NamedTemporaryFile(delete=False) as tmp:
            tmp_path = Path(tmp.name)
            tmp.write(data)
            tmp.flush()
            os.fsync(tmp.fileno())
        uploaded = False
        ok = False
        try:
            try:
                want_sha = _sha256_file(tmp_path)
                self.channel.upload(tmp_path, staged)
                uploaded = True
                _need(self._checksum(staged) == want_sha, f'{rel} transfer mismatch')
            finally:
                tmp_path.unlink(missing_ok=True)

            def _commit():
                self.channel.run(f'mkdir -p {q_parent}')
                self.channel.run(
                    f'cp {q_staged} {q_remote_new} && sync && '
                    f'mv {q_remote_new} {q_remote} && sync'
                )
                _need(self._checksum(remote) == want_sha, f'{rel} update readback mismatch')

            if mount:
                with self.mount_rw():
                    _commit()
            else:
                _commit()
            ok = True
        finally:
            if uploaded:
                if ok:
                    self.channel.run(f'rm -f {q_staged}')
                else:
                    try:
                        self.channel.run(f'rm -f {q_staged}')
                    except Exception as exc:
                        print(f'warning: failed to clean up staged ESP file {staged}: {exc}', file=sys.stderr)

    def install_files(self, files, *, preserve=None, digests=None):
        """Check the entire batch before the first rename. Keep a requested previous file
        across interrupted attempts until the last member has been committed and verified."""
        entries = []
        uploaded = []
        try:
            for index, (local, target) in enumerate(files):
                _, _, name = _remote_rel_path(self.mountpoint, target)
                staged = f'/run/stage-{index}-{name}'
                expected = digests[target] if digests and target in digests else _sha256_file(local)
                self.channel.upload(local, staged)
                uploaded.append(staged)
                _need(self._checksum(staged) == expected, f'{target} transfer mismatch')
                entries.append((staged, target, expected))
            with self.mount_rw():
                if preserve:
                    rel, original = preserve
                    previous = rel + '.PREV'
                    if not self.exists(previous):
                        old, _, _ = _remote_rel_path(self.mountpoint, rel)
                        entries.insert(0, (old, previous, original))
                pending = []
                for source, target, expected in entries:
                    remote, parent, _ = _remote_rel_path(self.mountpoint, target)
                    self.channel.run(f'mkdir -p {shlex.quote(parent)}')
                    self.channel.run(f'cp {shlex.quote(source)} {shlex.quote(remote + ".NEW")} && sync')
                    _need(self._checksum(remote + '.NEW') == expected,
                          f'{target} temporary file readback mismatch')
                    pending.append((remote, target, expected))
                for remote, target, expected in pending:
                    self.channel.run(f'mv {shlex.quote(remote + ".NEW")} {shlex.quote(remote)} && sync')
                    _need(self._checksum(remote) == expected, f'{target} readback mismatch')
                if preserve:
                    self.remove([previous], mount=False)
        finally:
            if uploaded:
                try:
                    self.channel.run('rm -f ' + ' '.join(shlex.quote(p) for p in uploaded))
                except Exception as exc:
                    print(f'warning: failed to clean up staged ESP file(s): {exc}', file=sys.stderr)

    def remove(self, rels, *, mount=True, verify=False):
        def _do_remove():
            for rel in rels:
                remote, _, _ = _remote_rel_path(self.mountpoint, rel)
                self.channel.run(f'rm -f {shlex.quote(remote)} && sync')
                if verify:
                    _need(not self.exists(rel), f'Failed to remove {remote}')

        if mount:
            with self.mount_rw():
                _do_remove()
        else:
            _do_remove()
