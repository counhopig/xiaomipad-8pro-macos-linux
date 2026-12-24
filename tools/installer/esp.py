# SPDX-License-Identifier: BSD-2-Clause-Patent
"""ESP mount, inspection, atomic write, and verified removal helpers over the RAM installer."""
from contextlib import contextmanager
import hashlib
import os
from pathlib import Path, PurePosixPath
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

    def fetch(self, rel, local):
        remote, _, _ = _remote_rel_path(self.mountpoint, rel)
        sha = self.channel.run(f'sha256sum {shlex.quote(remote)}').split()[0]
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
                _need(self.channel.run(f'sha256sum {q_staged}').split()[0] == want_sha, f'{rel} transfer mismatch')
            finally:
                tmp_path.unlink(missing_ok=True)

            def _commit():
                self.channel.run(f'mkdir -p {q_parent}')
                self.channel.run(
                    f'cp {q_staged} {q_remote_new} && sync && '
                    f'mv {q_remote_new} {q_remote} && sync'
                )
                _need(self.channel.run(f'sha256sum {q_remote}').split()[0] == want_sha,
                      f'{rel} update readback mismatch')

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

    def install_files(self, files):
        staged_entries = []
        for index, (local, target) in enumerate(files):
            remote, remote_parent, name = _remote_rel_path(self.mountpoint, target)
            staged_entries.append((local, target, remote, remote_parent, f'/run/stage-{index}-{name}'))
        uploaded = []
        try:
            for local, target, _, _, staged in staged_entries:
                self.channel.upload(local, staged)
                uploaded.append(staged)
                _need(self.channel.run(f'sha256sum {shlex.quote(staged)}').split()[0] == _sha256_file(local),
                      f'{target} transfer mismatch')
            with self.mount_rw():
                for local, target, remote, remote_parent, staged in staged_entries:
                    q_staged = shlex.quote(staged)
                    q_remote = shlex.quote(remote)
                    q_remote_new = shlex.quote(f'{remote}.NEW')
                    self.channel.run(f'mkdir -p {shlex.quote(remote_parent)}')
                    self.channel.run(
                        f'cp {q_staged} {q_remote_new} && sync && '
                        f'mv {q_remote_new} {q_remote} && sync'
                    )
                    _need(self.channel.run(f'sha256sum {q_remote}').split()[0] == _sha256_file(local),
                          f'{target} readback mismatch')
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
