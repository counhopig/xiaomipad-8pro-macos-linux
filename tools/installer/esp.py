# SPDX-License-Identifier: BSD-2-Clause-Patent
"""ESP mount, inspection, atomic write, and verified removal helpers over the RAM installer."""
from contextlib import contextmanager
import hashlib
import os
from pathlib import Path, PurePosixPath
import tempfile


def _sha256_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def _need(condition, message):
    if not condition:
        raise ValueError(message)


class Esp:
    def __init__(self, channel, device, disk, mountpoint='/run/esp'):
        self.channel = channel
        self.device = device
        self.disk = disk
        self.mountpoint = mountpoint

    def _umount(self):
        self.channel.run(f'umount {self.mountpoint}')

    @contextmanager
    def mount_ro(self):
        self.channel.run(f'mkdir -p {self.mountpoint} && mount -t vfat -o ro {self.device} {self.mountpoint}')
        try:
            yield self
        finally:
            self._umount()

    @contextmanager
    def mount_rw(self):
        read_only = self.channel.run(f'blockdev --getro {self.disk}')
        _need(read_only in ('0', '1'), f'Cannot determine read-only state of {self.disk}')
        try:
            if read_only == '1':
                self.channel.run(f'blockdev --setrw {self.disk}')
            self.channel.run(f'mkdir -p {self.mountpoint} && mount -t vfat -o rw {self.device} {self.mountpoint}')
            try:
                yield self
            finally:
                self._umount()
        finally:
            if read_only == '1':
                self.channel.run(f'blockdev --setro {self.disk}')

    def exists(self, rel):
        return self.channel.run(f'if [ -f {self.mountpoint}/{rel} ]; then echo present; fi') == 'present'

    def fetch(self, rel, local):
        sha = self.channel.run(f'sha256sum {self.mountpoint}/{rel}').split()[0]
        self.channel.download(f'{self.mountpoint}/{rel}', local)
        _need(_sha256_file(local) == sha, f'{rel} backup transfer mismatch')
        return Path(local)

    def write_bytes(self, rel, data, *, mount=True):
        name = PurePosixPath(rel).name
        staged = f'/run/{name}.NEW'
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
                _need(self.channel.run(f'sha256sum {staged}').split()[0] == want_sha, f'{rel} transfer mismatch')
            finally:
                tmp_path.unlink(missing_ok=True)

            def _commit():
                parent = PurePosixPath(rel).parent.as_posix()
                self.channel.run(f'mkdir -p {self.mountpoint}/{parent}')
                self.channel.run(
                    f'cp {staged} {self.mountpoint}/{rel}.NEW && sync && '
                    f'mv {self.mountpoint}/{rel}.NEW {self.mountpoint}/{rel} && sync'
                )
                _need(self.channel.run(f'sha256sum {self.mountpoint}/{rel}').split()[0] == want_sha,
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
                    self.channel.run(f'rm -f {staged}')
                else:
                    try:
                        self.channel.run(f'rm -f {staged}')
                    except Exception:
                        pass

    def install_files(self, files):
        staged_entries = [
            (local, target, f'/run/stage-{index}-{PurePosixPath(target).name}')
            for index, (local, target) in enumerate(files)
        ]
        uploaded = []
        try:
            for local, target, staged in staged_entries:
                self.channel.upload(local, staged)
                uploaded.append(staged)
                _need(self.channel.run(f'sha256sum {staged}').split()[0] == _sha256_file(local),
                      f'{target} transfer mismatch')
            with self.mount_rw():
                for local, target, staged in staged_entries:
                    parent = PurePosixPath(target).parent.as_posix()
                    self.channel.run(f'mkdir -p {self.mountpoint}/{parent}')
                    self.channel.run(
                        f'cp {staged} {self.mountpoint}/{target}.NEW && sync && '
                        f'mv {self.mountpoint}/{target}.NEW {self.mountpoint}/{target} && sync'
                    )
                    _need(self.channel.run(f'sha256sum {self.mountpoint}/{target}').split()[0] == _sha256_file(local),
                          f'{target} readback mismatch')
        finally:
            if uploaded:
                try:
                    self.channel.run('rm -f ' + ' '.join(uploaded))
                except Exception:
                    pass

    def remove(self, rels, *, mount=True, verify=False):
        def _do_remove():
            for rel in rels:
                self.channel.run(f'rm -f {self.mountpoint}/{rel} && sync')
                if verify:
                    _need(not self.exists(rel), f'Failed to remove {self.mountpoint}/{rel}')

        if mount:
            with self.mount_rw():
                _do_remove()
        else:
            _do_remove()
