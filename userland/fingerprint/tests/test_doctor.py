# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise doctor with synthetic v1 frames and check the complete wire transcript."""
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile

cli = Path(sys.argv[1]).resolve()
work = tempfile.TemporaryDirectory()
module = Path(work.name) / "pam_piano_fp.so"
ping = struct.pack("=5I64s", 1, 1, 0, 0, 0, b"")
summary = struct.pack("=5I64s", 1, 18, 0, 0, 0, b"")


def frame(kind=1, code=0, gid=0, fid=0, count=0, flags=0, version=1, name=b"", message=b""):
    return struct.pack("=7I64s192s", version, kind, code, gid, fid, count, flags, name, message)


def check(replies, output, requests=ping + summary, rc=4):
    env = os.environ.copy()
    env.pop("NO_BROKER", None)
    if not requests:
        env["NO_BROKER"] = "1"
    peer, client = socket.socketpair()
    with peer, client:
        peer.sendall(replies)
        peer.shutdown(socket.SHUT_WR)
        result = subprocess.run([cli, "doctor"], stdin=client, cwd=module.parent, env=env,
                                capture_output=True, timeout=5)
        client.close()
        with peer.makefile("rb") as stream:
            actual = stream.read()
    assert actual == requests, actual
    # Exact equality also excludes names, numeric IDs, broker messages and raw frames.
    assert result.stderr == b"", result.stderr
    assert result.stdout == (output + "\n").encode(), result.stdout
    assert result.returncode == rc, result.returncode


pong = frame(message=b"private ping")
finger = frame(2, fid=873619, name=b"Private finger")
one = pong + finger
ready = one + frame(count=1, flags=9, message=b"private result")
check(b"", "state=unreachable", b"")
check(b"", "state=unreachable", ping)
check(frame(code=2, message=b"private owner"), "state=unavailable", ping)
check(frame(version=2), "state=unavailable", ping)
check(finger, "state=unavailable", ping)
check(frame(message=b"x" * 192), "state=unavailable", ping)
for bad in (b"", frame(code=2), frame(code=8), frame(version=2), frame(kind=99),
            frame()[:-1], frame(3) + frame(), frame(4) + frame(), frame(count=1, flags=9),
            frame(3, fid=873619, name=b"Private") + frame(count=1, flags=9),
            finger + frame(), finger + finger + frame(count=2, flags=9),
            frame(2, name=b"Private finger") + frame(count=1, flags=9),
            finger + frame(count=1, flags=25), frame(message=b"x" * 192)):
    check(pong + bad, "state=unavailable")
check(ready, "state=unavailable count=1 sudo=1 lock=0 pam=1 module=0")
module.touch()
check(ready, "state=unavailable count=1 sudo=1 lock=0 pam=1 module=0")
target = module.with_suffix(".fixture")
module.unlink()
target.write_bytes(b"fixture")
module.symlink_to(target)
check(ready, "state=unavailable count=1 sudo=1 lock=0 pam=1 module=0")
module.unlink()
target.rename(module)

# Ping allows PAM installed and lock ready. Only lock requested sets lock=1.
check(frame(flags=12) + finger + frame(count=1, flags=13),
      "state=ready-for-live-test count=1 sudo=1 lock=0 pam=1 module=1", rc=0)
for bad in (frame(gid=1), frame(fid=1), frame(count=1), frame(flags=1)):
    check(bad, "state=unavailable", ping)
for bad in (frame(gid=1, count=1, flags=9), frame(fid=1, count=1, flags=9)):
    check(one + bad, "state=unavailable")
for fields in ({"code": 2}, {"gid": 1}, {"name": b""}, {"flags": 1}, {"count": 1}):
    fields.setdefault("name", b"Private finger")
    record = frame(2, fid=873619, **fields)
    check(pong + record + frame(count=1, flags=9), "state=unavailable")

check(pong + frame(flags=9), "state=disabled count=0 sudo=1 lock=0 pam=1 module=1", rc=0)
check(one + frame(count=1, flags=8), "state=disabled count=1 sudo=0 lock=0 pam=1 module=1", rc=0)
check(one + frame(count=1, flags=1), "state=unavailable count=1 sudo=1 lock=0 pam=0 module=1")
check(ready, "state=ready-for-live-test count=1 sudo=1 lock=0 pam=1 module=1", rc=0)
check(one + frame(2, fid=123456, name=b"Another") + frame(count=2, flags=15),
      "state=ready-for-live-test count=2 sudo=1 lock=1 pam=1 module=1", rc=0)
for n in (10, 11):
    records = b"".join(frame(2, fid=i + 100, name=b"Private") for i in range(n))
    replies = pong + records + frame(count=n, flags=9)
    if n == 10:
        check(replies, "state=ready-for-live-test count=10 sudo=1 lock=0 pam=1 module=1", rc=0)
    else:
        check(replies, "state=unavailable")
work.cleanup()
print("doctor metadata and IPC checks passed")
