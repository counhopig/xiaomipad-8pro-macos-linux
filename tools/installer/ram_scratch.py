# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Private installer staging trees. Ownership never follows a replacement path."""
from contextlib import ExitStack, suppress
import errno
import os
from pathlib import Path
import tempfile
import weakref

DIRECTORY = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW


class Scratch:
    def __init__(self, prefix, parent=None):
        handles = ExitStack()
        self.close = weakref.finalize(self, handles.close)
        pins = self.pins = {}
        handles.callback(pins.clear)

        def pin(path, parent=None):
            pins[path] = os.open(path if parent is None else path.name, DIRECTORY, dir_fd=parent)
            handles.callback(os.close, pins[path])

        class StagingPath(type(Path())):
            def mkdir(path, *args, **kwargs):
                super().mkdir(*args, **kwargs)
                # Keep the first inode alive even if the name is later reused.
                if (path not in pins and path.parent in pins
                        and os.path.samestat(os.fstat(pins[path.parent]), path.parent.lstat())):
                    pin(path, pins[path.parent])

        self.path = StagingPath(tempfile.mkdtemp(prefix=prefix, dir=parent))
        pin(self.path.parent)
        pin(self.path, pins[self.path.parent])
        self.parent, self.fd = pins[self.path.parent], pins[self.path]

    def owned(self):
        with suppress(FileNotFoundError):
            return self.close.alive and os.path.samestat(os.fstat(self.fd), self.path.lstat())
        return False

    def _remove(self, parent, path, fd):
        def matches():
            return os.path.samestat(os.fstat(fd), os.stat(path.name, dir_fd=parent, follow_symlinks=False))

        if not matches() or os.fstat(fd).st_dev != os.fstat(self.fd).st_dev:
            return
        with os.scandir(fd) as entries:
            for entry in entries:
                child = path / entry.name
                if child in self.pins:
                    self._remove(fd, child, self.pins[child])
                    continue
                if not entry.is_dir(follow_symlinks=False):
                    os.unlink(entry.name, dir_fd=fd)
                    continue
                sub = os.open(entry.name, DIRECTORY, dir_fd=fd)
                try:
                    if os.fstat(sub).st_ino == entry.inode():
                        self._remove(fd, child, sub)
                finally:
                    os.close(sub)
        if matches():
            os.rmdir(path.name, dir_fd=parent)

    def cleanup(self):
        try:
            if self.owned():
                self._remove(self.parent, self.path, self.fd)
        except OSError as error:
            if error.errno not in (errno.ENOENT, errno.ENOTEMPTY, errno.ENOTDIR, errno.ELOOP):
                raise
        finally:
            self.close()

    def __enter__(self):
        return self.path

    def __exit__(self, *exc):
        self.cleanup()
