# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise early clock parsing and inspect offline guest artifacts."""
import base64
import gzip
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
from subprocess import check_output, run
from tempfile import TemporaryDirectory

guest = Path(__file__).resolve().parents[1] / "guest"
init = (guest / "init-switchroot").read_text()
parser = init.split("mount -t devtmpfs")[0] + 'read_utc && echo "$utc"'
for value in (b"1704067200", b"1900000000", b"4102444800"):
    for suffix in (b"", b"\0"):
        assert check_output(["sh", "-c", parser], input=value + suffix) == value + b"\n"
for value in (b"", b"1704067199", b"4102444801", b"1900000000\n", b"+1900000000",
              b"19000\x0000000", b"1900000000\0\0", b"1900000000@", b"19e0000000", b"19+0000000", b"9" * 64):
    result = run(["sh", "-c", parser], input=value, capture_output=True)
    assert result.returncode and not result.stderr, (value, result.stderr)

# Run the actual handoff with device predicates backed by ordinary files.
# Only harmless utilities and a recording switch_root exist on the test PATH.
with TemporaryDirectory() as tmp:
    os.chdir(tmp)
    for directory in ("tools", "dev", "sys/block/vda", "proc", "newroot/sbin", "newroot/bin"):
        Path(directory).mkdir(parents=True)
    for tool in ("tr", "readlink", "cat", "grep"):
        Path("tools", tool).symlink_to(shutil.which(tool))
    Path("tools/busybox").write_text('#!/bin/sh\necho "$$ $*" >>trace\n')
    Path("tools/busybox").chmod(0o755)
    script = init.replace("/bin:/sbin:/usr/bin:/usr/sbin", "$PWD/tools")
    script = script.replace("/bin/busybox switch_root", "busybox switch_root")
    script = script.replace("-b /dev/vda", "-f /dev/vda").replace("-c ", "-e ")
    script = re.sub(r"(?<![\w/])/(?=(dev|proc|sys|newroot|\$fs)\b)", tmp + "/", script)
    assert not re.search(r"\b(mkfs|mke2fs|wipefs|dd)\b", script)
    # Prevent shells from implicitly execing the last command.
    script += "\nexit 44\n"
    mocks = """
echo "$$" >trace
record() { echo "$*" >>trace; [ "$*" != "$error" ]; }
mount() { record mount "$@"; }
date() { record date "$@" || return 1; echo "$rtc"; }
sleep() { record sleep "$@"; attempts=$((attempts + 1)); [ "$attempts" -le 10 ] || exit 43; }
sync() { record sync; }
poweroff() { record poweroff "$@"; exit 42; }
"""
    clock = Path("sys/firmware/devicetree/base/chosen/piano,utc-seconds")
    clock.parent.mkdir(parents=True)
    clock.write_bytes(b"1900000000\0")
    console = Path("dev/console")
    console.touch()
    disk = Path("dev/vda")
    disk.touch()
    ro = Path("sys/block/vda/ro")
    ro.write_text("0")
    mounts = Path("proc/mounts")
    mounts.write_text(f"{tmp}/dev/vda {tmp}/newroot ext4 rw,relatime")
    target = Path("newroot/sbin/init")
    target.touch(mode=0o755)
    early = ["mount -t devtmpfs devtmpfs /dev", "mount -t proc proc /proc",
             "mount -t sysfs sysfs /sys"]
    handoff = ["mount -t ext4 -o rw /dev/vda /newroot"] + [
        f"mount -o move /{fs} /newroot/{fs}" for fs in ("proc", "sys", "dev")]
    set_time = "date -u -s @1900000000"

    def boot(failure="", *, error="", rtc="1800000000", warning="", waits=0):
        if console.is_file():
            console.write_text("")
        result = run(["/bin/sh", "-c", mocks + script], capture_output=True, timeout=3,
                     env=dict(error=error.replace(" /", " " + tmp + "/"), rtc=rtc))
        pid, *calls = Path("trace").read_text().replace(tmp, "").splitlines()
        log = result.stderr.decode() + (console.read_text() if console.is_file() else "")
        assert warning in log, log
        if failure:
            assert result.returncode == 42 and failure + " failed" in log.replace(tmp, ""), (error, calls, log)
            assert calls[-2:] == ["sync", "poweroff -f"], calls
            assert calls.count("sleep 1") == waits
        else:
            assert result.returncode == 0, log
            expected = early + ["date +%s" if warning or not clock.exists() else set_time]
            assert calls == expected + handoff + [pid + " switch_root /newroot /sbin/init"], calls
        return calls

    boot()
    for value in (b"19+0000000", b"4102444801", b"1900000000\0\0"):
        clock.write_bytes(value)
        boot(warning="invalid DT UTC")
    boot(rtc="0", warning="RTC out of range")
    clock.unlink()
    boot()
    clock.write_bytes(b"1900000000")
    console.unlink()
    console.mkdir()
    boot("console")
    console.rmdir()
    console.touch()
    for command, reason in zip(early + [set_time] + handoff,
                               ["devtmpfs", "proc", "sysfs", "date", "mount ext4",
                                "move proc", "move sys", "move dev"], strict=True):
        assert boot(reason, error=command)[-3] == command
    disk.unlink()
    boot("wait /dev/vda", waits=10)
    disk.touch()
    ro.write_text("1")
    assert handoff[0] not in boot("read-only /dev/vda")
    ro.write_text("0")
    writable = mounts.read_text()
    mounts.write_text(writable.replace("rw,", "ro,"))
    boot("writable root")
    mounts.write_text(writable)
    for fs in ("proc", "sys", "dev"):
        dest = Path("newroot", fs)
        dest.symlink_to("bin")
        boot("move " + fs)
        dest.unlink()
    target.chmod(0o644)
    boot("/sbin/init")
    target.unlink()
    target.mkdir()
    boot("/sbin/init")
    target.rmdir()
    busybox = Path("newroot/bin/busybox")
    target.symlink_to("/bin/busybox")
    boot("/sbin/init")
    busybox.touch(mode=0o755)
    boot()
    target.unlink()
    target.symlink_to("../bin/busybox")
    boot()
    target.unlink()
    target.symlink_to("../bin/busybox\n")
    boot("/sbin/init")
    target.unlink()
    target.symlink_to("../bin/busybox")
    busybox.rename("newroot/bin/other")
    busybox.symlink_to("other")
    boot("/sbin/init")
    # A linked parent could redirect init to a supported BusyBox link.
    target.parent.rename("newroot/other")
    target.parent.symlink_to("other")
    busybox.unlink()
    busybox.touch(mode=0o755)
    boot("/sbin/init")

with TemporaryDirectory() as tmp:
    os.chdir(tmp)
    Path("root/sbin").mkdir(parents=True)
    Path("root/sbin/init").touch(mode=0o755)
    # Minimal ELF64 AArch64 header. No target code runs on the host.
    Path("bb").write_bytes(struct.pack("<16sHHIQQQIHHHHHH", b"\x7fELF\2\1\1",
                                       2, 183, 1, 0, 0, 0, 0, 64, 56, 0, 64, 0, 0))
    cmd = [guest / "alpine-vm.sh", "--out", "out", "--busybox", "bb"]
    tree = ["--rootfs-dir", "root"]
    key = ["--ssh-pubkey", "pub"]
    public = b"ssh-ed25519 " + base64.b64encode(
        struct.pack(">I11sI32s", 11, b"ssh-ed25519", 32, bytes(range(32))))

    def reject(args, message):
        result = run(cmd + args, capture_output=True)
        assert result.returncode and message in result.stderr, result.stderr
        assert not Path("out").exists()

    reject(tree, b"--ssh-pubkey")
    reject(tree + key, b"--ssh-pubkey")
    Path("pub").write_bytes(b"-----BEGIN OPENSSH PRIVATE KEY-----\n")
    reject(tree + key, b"public key")
    Path("pub").write_bytes(public + b"\nsecond line")
    reject(tree + key, b"public key")
    for blob in (b"short", bytes(51)):
        Path("pub").write_bytes(b"ssh-ed25519 " + base64.b64encode(blob))
        reject(tree + key, b"invalid public key")
    # Probe the upper limit without allocating a multi-terabyte image.
    reject(tree + key + ["--size-mib", "9999999"], b"invalid public key")
    Path("pub").write_bytes(public + b" operator\n")
    Path("bb").rename("absent")
    reject(tree + key, b"--busybox")
    Path("absent").rename("bb")
    reject(key, b"--rootfs-dir")
    reject(key + ["--minirootfs", "bb", "--sha256", "bad",
                  "--apk-cache", "bb", "--apk-sha256", "bad"], b"digest")
    for size in ("0", "-5", "1G", "20", "31", "10000000", "1+1", "9" * 100):
        reject(tree + key + ["--size-mib", size], b"size")

    if not all(shutil.which(tool) for tool in ("mkfs.ext4", "e2fsck")):
        print("Skipping disk generation without e2fsprogs")
        raise SystemExit
    prefix = ["fakeroot"] if os.geteuid() else []
    tools = Path("tools").absolute()
    tools.mkdir()
    env = dict(os.environ, PATH=f"{tools}:{os.environ['PATH']}", RECORD=tmp,
               FSCK=shutil.which("e2fsck"))
    (tools / "e2fsck").write_text("""#!/bin/sh
echo "$*" >>"$RECORD/fsck"
[ -z "$FAIL_CHECK" ] || exit 4
exec "$FSCK" "$@"
""")
    (tools / "e2fsck").chmod(0o755)

    def build(message=None, source=tree, fail_check=False):
        shutil.rmtree("out", ignore_errors=True)
        Path("fsck").unlink(missing_ok=True)
        result = run(prefix + cmd + source + key + ["--size-mib", "32"],
                     env=dict(env, FAIL_CHECK="1" if fail_check else ""), capture_output=True)
        manifest = Path("out/SHA256SUMS")
        if message is not None:
            assert result.returncode and message in result.stderr, result.stderr
            assert not manifest.exists() and not Path("fsck").exists()
            return
        assert Path("fsck").read_text().splitlines() == ["-fn alpine.ext4"]
        if fail_check:
            assert result.returncode and not manifest.exists()
        else:
            assert result.returncode == 0 and manifest.exists(), result.stderr

    target = Path("root/sbin/init")
    target.parent.rename("root/other")
    target.parent.symlink_to("other")
    build(b"/sbin/init")
    target.parent.unlink()
    Path("root/other").rename(target.parent)
    target.chmod(0o644)
    build(b"/sbin/init")
    target.unlink()
    build(b"/sbin/init")
    target.mkdir()
    build(b"/sbin/init")
    target.rmdir()
    target.symlink_to("/bin/busybox")
    build(b"/sbin/init")
    Path("root/bin").mkdir()
    busybox = Path("root/bin/busybox")
    busybox.touch(mode=0o644)
    build(b"/sbin/init")
    busybox.chmod(0o755)
    build()
    target.unlink()
    target.symlink_to("../bin/busybox")
    build()
    busybox.rename("root/bin/other")
    busybox.symlink_to("other")
    build(b"/sbin/init")
    busybox.unlink()
    Path("root/bin/other").rename(busybox)
    for link in ("../bin/busybox\n", "../bin/./busybox", "../../bb"):
        target.unlink()
        target.symlink_to(link)
        build(b"/sbin/init")
    target.unlink()
    target.touch(mode=0o755)
    marker = Path("root/secret")
    marker.write_text("-----BEGIN OPENSSH PRIVATE KEY-----\n")
    build(b"private key in rootfs")
    marker.unlink()
    build(fail_check=True)

    # Extract real archives but record the offline apk request instead of
    # executing foreign code. Check the second digest independently.
    (tools / "chroot").write_text("""#!/bin/sh
set -eu
cd "$1"
shift
test -f packages/main/aarch64/APKINDEX.tar.gz
test -x sbin/init
cat packages/repos >"$RECORD/repos"
echo "$*" >"$RECORD/apk"
""")
    (tools / "chroot").chmod(0o755)
    Path("cache/main/aarch64").mkdir(parents=True)
    Path("cache/main/aarch64/APKINDEX.tar.gz").touch()
    source = []
    for directory, option, digest in (("root", "--minirootfs", "--sha256"),
                                      ("cache", "--apk-cache", "--apk-sha256")):
        name = directory + ".tgz"
        run(["tar", "-czf", name, "-C", directory, "."], check=True)
        source.extend([option, name, digest, hashlib.sha256(Path(name).read_bytes()).hexdigest()])
    shutil.rmtree("out")
    reject(key + source[:-1] + ["bad"], b"digest")
    build(source=source)
    assert Path("repos").read_text().splitlines() == ["/packages/main", "/packages/community"]
    apk = Path("apk").read_text().split()
    assert apk[:5] == ["/sbin/apk", "--no-network", "--repositories-file", "/packages/repos", "add"]
    assert {"alpine-base", "openssh", "openrc", "chrony"} <= set(apk[5:])
    build()
    archive = gzip.decompress(Path("out/initramfs-switchroot.gz").read_bytes())
    assert archive.startswith(b"070701")
    names = check_output(["cpio", "-it"], input=archive).decode().splitlines()
    assert {"init", "bin/busybox", "bin/sh", "dev", "proc", "sys", "newroot"} <= set(names)
    assert check_output(["cpio", "-i", "--to-stdout", "init"], input=archive) == init.encode()
    disk = Path("out/alpine.ext4")
    assert disk.stat().st_size == 32 << 20
    run(["e2fsck", "-fn", disk], check=True)

    def inspect(command):
        return check_output(["debugfs", "-R", command, disk]).decode()

    features = inspect("stats").split("Filesystem features:")[1].splitlines()[0]
    assert {"extent", "has_journal", "filetype"} <= set(features.split())
    ssh = "/home/dev/.ssh"
    assert inspect("cat " + ssh + "/authorized_keys").strip() == public.decode()
    for path, mode in ((ssh, "0700"), (ssh + "/authorized_keys", "0600")):
        info = inspect("stat " + path).split()
        assert mode in info and info[info.index("User:") + 1] == "1000"
        assert info[info.index("Group:") + 1] == "1000"
    config = inspect("cat /etc/ssh/sshd_config")
    assert [line.split() for line in config.splitlines()] == [
        ["PermitRootLogin", "no"], ["PasswordAuthentication", "no"],
        ["KbdInteractiveAuthentication", "no"], ["AuthenticationMethods", "publickey"],
        ["AllowUsers", "dev"]]
    assert "iface eth0 inet dhcp" in inspect("cat /etc/network/interfaces")
    for name in ("networking", "chronyd", "sshd"):
        assert "/etc/init.d/" + name in inspect("stat /etc/runlevels/default/" + name)
