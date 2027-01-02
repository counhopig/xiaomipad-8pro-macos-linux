# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise early clock parsing and inspect offline guest artifacts."""
import base64
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
from subprocess import check_output, run
from tempfile import TemporaryDirectory

guest = Path(__file__).resolve().parents[1] / "guest"
data_init = (guest / "init-switchroot").read_text().replace("@DATA_TARGET@", "var/lib/docker")
init = re.sub(r"(?ms)^# BEGIN DATA\n.*?^# END DATA\n", "", data_init)
legacy_init = re.sub(r"(?ms)^# BEGIN STRICT\n.*?^# END STRICT\n", "", init)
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
    for tool in ("tr", "readlink", "cat", "grep", "stat", "ls"):
        Path("tools", tool).symlink_to(shutil.which(tool))
    Path("tools/busybox").write_text('#!/bin/sh\necho "$$ $*" >>trace\n')
    Path("tools/busybox").chmod(0o755)
    strict = Path("piano,strict-blk-serial")
    script = data_init.replace("/" + strict.name, str(strict.resolve()))
    script = script.replace("/bin:/sbin:/usr/bin:/usr/sbin", "$PWD/tools")
    script = script.replace("/bin/busybox switch_root", "busybox switch_root")
    script = script.replace("-b ", "-f ").replace("[ -c ", "[ -e ")
    script = script.replace("0:0:755", f"{os.getuid()}:{os.getgid()}:755")
    script = re.sub(r"(?<![\w/])/(?=(dev|proc|sys|newroot|\$fs)\b)", tmp + "/", script)
    assert not re.search(r"\b(mkfs|mke2fs|wipefs|dd)\b", script)
    # Prevent shells from implicitly execing the last command.
    script += "\nexit 44\n"
    data_script = script
    script = re.sub(r"(?ms)^# BEGIN DATA\n.*?^# END DATA\n", "", script)
    mocks = """
echo "$$" >trace
record() { echo "$*" >>trace; [ "$*" != "$error" ]; }
mount() { record mount "$@"; }
tr() {
    if [ "$error" = "read marker" ] && [ -n "$strict" ]; then return 1; fi
    command tr "$@"
}
date() { record date "$@" || return 1; echo "$rtc"; }
sleep() {
    record sleep "$@"
    attempts=$((attempts + 1))
    [ "$attempts" -le 10 ] || exit 43
    if [ "$attempts" = 2 ] && [ -d pending ]; then /bin/mv pending sys/block/vdb; fi
}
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
            assert calls == expected + ["sleep 1"] * waits + handoff + [pid + " switch_root /newroot /sbin/init"], calls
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
    share_marker = Path("proc/device-tree/chosen/piano,share-ro")
    share_marker.parent.mkdir(parents=True)
    share = Path("newroot/mnt/share")
    mount_share = "mount -t 9p -o trans=virtio,version=9p2000.L,ro,msize=65536,nodev,nosuid host /newroot/mnt/share"
    share_row = f"host {tmp}/newroot/mnt/share 9p ro,nosuid,nodev,relatime 0 0\n"
    for value in (b"", b"0\0", b"2\0", b"1", b"1@", b"1\0\n", b"1\0\0", b"1\0x"):
        share_marker.write_bytes(value)
        boot()
    share_marker.write_bytes(b"1\0")

    def reject_share(reason):
        assert boot(reason)[:-2] == early + [set_time, handoff[0]]

    share.parent.mkdir()
    share.parent.chmod(0o755)
    reject_share("share path")
    share.mkdir()
    share.chmod(0o755)
    for directory in (share, share.parent):
        backup = directory.with_name("other")
        directory.rename(backup)
        directory.symlink_to("other")
        reject_share("share path")
        directory.unlink()
        backup.rename(directory)
        directory.chmod(0o777)
        reject_share("share permissions")
        directory.chmod(0o755)
    (share / ".hidden").touch()
    reject_share("share not empty")
    (share / ".hidden").unlink()
    assert boot("share missing")[-3] == mount_share
    for old, new, reason in (("host ", "other ", "share source"), (" 9p ", " ext4 ", "share source"),
                             ("ro,", "rw,", "share flags"), ("nodev,", "dev,", "share flags"),
                             ("nosuid,", "suid,", "share flags")):
        mounts.write_text(writable + "\n" + share_row.replace(old, new))
        assert boot(reason)[-3] == mount_share
    mounts.write_text(writable + "\n" + share_row)
    assert boot("mount share", error=mount_share)[-3] == mount_share
    handoff.insert(1, mount_share)
    boot()
    handoff.pop(1)
    share_marker.unlink()
    mounts.write_text(writable)
    marker = clock.with_name("piano,seed-ro")
    for value in (b"", b"1", b"0\0", b"1@", b"1\0\n", b"1\0\0", b"1\0x"):
        marker.write_bytes(value)
        assert boot("seed marker")[:-2] == early + [set_time]
    marker.write_bytes(b"1\0")
    assert boot("wait for disk pair", waits=10).count("sleep 1") == 10

    def device(name, serial, mode):
        folder = Path("sys/block", name)
        folder.mkdir(exist_ok=True)
        (folder / "serial").write_text(serial)
        (folder / "ro").write_text(mode + "\n")
        Path("dev", name).touch()

    project = Path("newroot/mnt/project")
    project.mkdir(parents=True)
    for directory in (project.parent, project):
        directory.chmod(0o755)
    legacy = handoff
    for root, seed in (("vda", "vdb"), ("vdb", "vda")):
        device(root, "piano-gh-linux", "0")
        device(seed, "piano-gh-seed", "1")
        table = (f"{tmp}/dev/{root} {tmp}/newroot ext4 rw,relatime 0 0\n"
                 f"{tmp}/dev/{seed} {tmp}/newroot/mnt/project ext4 ro,nosuid,nodev,noexec,relatime 0 0\n")
        mounts.write_text(table)
        handoff = [f"mount -t ext4 -o rw /dev/{root} /newroot",
                   f"mount -t ext4 -o ro,noload,nodev,nosuid,noexec /dev/{seed} /newroot/mnt/project",
                   *legacy[1:]]
        boot()

        share_marker.write_bytes(b"1\0")
        mounts.write_text(table + share_row)
        handoff.insert(2, mount_share)
        boot()
        handoff.pop(2)
        share_marker.unlink()
        mounts.write_text(table)

    def before_mount(reason):
        calls = boot(reason)
        assert calls[:-2] == early + [set_time], calls

    for serial, reason in (("piano-gh-linux", "duplicate root"), ("piano-gh-seed", "duplicate seed"),
                           ("piano-gh-seed2", "unknown disk")):
        device("vdc", serial, "1")
        before_mount(reason)
    shutil.rmtree("sys/block/vdc")
    Path("dev/vdc").unlink()
    for value in ("0", "", "10"):
        ro.write_text(value)
        before_mount("seed mode")
    ro.unlink()
    before_mount("seed mode")
    ro.write_text("1")
    device("vdb", "piano-gh-linux", "1")
    before_mount("read-only /dev/vdb")
    device("vdb", "piano-gh-linux", "0")
    disk.unlink()
    assert handoff[0] not in boot("wait for disk pair", waits=10)
    disk.touch()
    for directory in (project, project.parent):
        backup = directory.with_name("other")
        directory.rename(backup)
        directory.symlink_to("other")
        assert handoff[1] not in boot("project path")
        directory.unlink()
        backup.rename(directory)
    project.chmod(0o777)
    assert handoff[1] not in boot("project permissions")
    project.chmod(0o755)
    for name in (".hidden", "\n"):
        (project / name).touch()
        assert handoff[1] not in boot("project not empty")
        (project / name).unlink()
    for tool, failure in (("stat", "stat"), ("ls", "ls"), ("cat", "serial")):
        link = Path("tools", tool)
        link.unlink()
        assert handoff[1] not in boot(failure)
        link.symlink_to(shutil.which(tool))
    assert boot("mount project", error=handoff[1])[-3] == handoff[1]
    for old, new, failure in (("vda ", "vdb ", "project source"), ("rw,", "ro,", "writable root"),
                              ("project ext4", "project tmpfs", "project source"),
                              ("project ext4", "other ext4", "project missing")):
        mounts.write_text(table.replace(old, new))
        assert legacy[1] not in boot(failure)
    for flag in ("ro", "nosuid", "nodev", "noexec"):
        mounts.write_text(table.replace(flag + ",", "x" + flag + ","))
        assert legacy[1] not in boot("project flags")
    marker.unlink()
    # The strict archive declares the required disks even without a chosen property.
    mounts.write_text(table)
    for value in (b"", b"root", b"root@", b"root\0", b"root\n\n", b"root+seed\nx", b"seed\n"):
        strict.write_bytes(value)
        before_mount("strict serial marker")
    strict.unlink()
    strict.symlink_to("missing")
    before_mount("strict serial marker")
    strict.unlink()
    strict.mkdir()
    before_mount("strict serial marker")
    strict.rmdir()
    # Exercise the Docker data init before OpenRC can run, even with data first.
    old_script, script = script, data_script
    old_handoff = handoff
    docker_dir = Path("newroot/var/lib/docker")
    docker_dir.mkdir(parents=True)
    before_mount("strict serial marker")
    strict.write_bytes(b"root+seed\n")
    before_mount("strict serial marker")
    strict.write_bytes(b"root+seed+data\n")
    assert boot("wait for required disk serials", waits=10)[:-2] == early + [set_time] + ["sleep 1"] * 10
    for root, seed, data in (("vda", "vdb", "vdc"), ("vdc", "vdb", "vda")):
        device(root, "piano-gh-linux", "0")
        device(seed, "piano-gh-seed", "1")
        device(data, "piano-gh-data", "0")
        base_rows = (f"{tmp}/dev/{root} {tmp}/newroot ext4 rw,relatime 0 0\n"
                     f"{tmp}/dev/{seed} {tmp}/newroot/mnt/project ext4 ro,nosuid,nodev,noexec 0 0\n")
        row = f"{tmp}/dev/{data} {tmp}/newroot/var/lib/docker ext4 rw,relatime 0 0\n"
        mounts.write_text(base_rows + row)
        handoff = [f"mount -t ext4 -o rw /dev/{root} /newroot",
                   f"mount -t ext4 -o ro,noload,nodev,nosuid,noexec /dev/{seed} /newroot/mnt/project",
                   f"mount -t ext4 -o rw /dev/{data} /newroot/var/lib/docker", *legacy[1:]]
        boot()
    device("vdd", "piano-gh-data", "0")
    before_mount("duplicate data")
    shutil.rmtree("sys/block/vdd")
    Path("dev/vdd").unlink()
    device(data, "piano-gh-data", "1")
    before_mount("data mode /dev/vda")
    device(data, "piano-gh-data", "0")
    assert boot("mount data", error=handoff[2])[-3] == handoff[2]
    for bad, reason in (("", "data missing"), (row.replace(data, root), "data source"),
                        (row.replace("ext4", "tmpfs"), "data source"), (row.replace("rw,", "ro,"), "data flags")):
        mounts.write_text(base_rows + bad)
        assert legacy[1] not in boot(reason)
    strict.write_bytes(b"root+data\n")
    before_mount("unexpected seed")
    shutil.rmtree("sys/block/vdb")
    mounts.write_text(base_rows.splitlines(keepends=True)[0] + row)
    handoff.pop(1)
    boot()
    (docker_dir / "old").touch()
    assert legacy[1] not in boot("data not empty")
    script, handoff = old_script, old_handoff
    shutil.rmtree("sys/block/vdc")
    Path("dev/vdc").unlink()
    device("vdb", "piano-gh-linux", "0")
    device("vda", "piano-gh-seed", "1")
    mounts.write_text(table)
    strict.write_bytes(b"root+seed\n")
    # Simulate a failed marker read even when tests run as root.
    assert boot("strict serial marker", error="read marker")[:-2] == early + [set_time]
    boot()
    Path("sys/block/vdb").rename("pending")
    boot(waits=2)
    for serial, mode, reason in (("piano-gh-linux", "0", "duplicate root"),
                                 ("piano-gh-seed", "1", "duplicate seed"),
                                 ("other", "0", "unknown serial /dev/vdc"),
                                 ("piano-gh-linux\n\n", "0", "unknown serial /dev/vdc"),
                                 ("piano-gh-linux\0", "0", "unknown serial /dev/vdc")):
        device("vdc", serial, mode)
        before_mount(reason)
    shutil.rmtree("sys/block/vdc")
    Path("dev/vdc").unlink()
    ro.write_text("0")
    before_mount("seed mode /dev/vda")
    ro.write_text("1")
    device("vdb", "piano-gh-linux\n", "1")
    before_mount("root mode /dev/vdb")
    device("vdb", "piano-gh-linux\n", "0")
    for old, new, reason in (("vdb ", "vda ", "writable root"), ("vda ", "vdb ", "project source")):
        mounts.write_text(table.replace(old, new))
        assert legacy[1] not in boot(reason)
    mounts.write_text(table.splitlines()[0] + "\n")
    strict.write_bytes(b"root\n")
    before_mount("unexpected seed")
    Path("sys/block/vda").rename("saved")
    disk.unlink()
    strict.write_bytes(b"root+seed\n")
    assert boot("wait for required disk serials", waits=10)[:-2] == early + [set_time] + ["sleep 1"] * 10
    strict.write_bytes(b"root\n")
    handoff = [handoff[0], *legacy[1:]]
    boot()
    # Valid sysfs metadata alone must not authorize a mount.
    root_node = Path("dev/vdb")
    root_node.unlink()
    assert boot("wait for required disk serials", waits=10)[:-2] == early + [set_time] + ["sleep 1"] * 10
    root_node.touch()
    # With the seed saved away, vd* stays unmatched until the second sleep.
    Path("sys/block/vdb").rename("pending")
    assert not list(Path("sys/block").glob("vd*"))
    boot(waits=2)
    Path("sys/block/vdb/serial").unlink()
    assert handoff[0] not in boot("wait for required disk serials", waits=10)
    Path("saved").rename("sys/block/vda")
    disk.touch()
    strict.unlink()
    handoff = legacy
    mounts.write_text(writable)
    ro.write_text("0")
    boot()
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

    reject(["--data-disk"] * 2, b"use --busybox")
    reject(["--strict-blk-serial"] * 2, b"use --busybox")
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
    docker_key = ["--docker-ssh-pubkey", "docker.pub"]
    reject(tree + key + docker_key, b"requires --docker")
    opt_in = tree + key + docker_key + ["--docker"]
    reject(opt_in, b"readable Docker SSH public key")
    reject(opt_in + docker_key, b"--docker-ssh-pubkey")
    for bad in (b"", b"-----BEGIN OPENSSH PRIVATE KEY-----\n", public + b"\n" + public,
                public + b"\n\n", public + b"\r\n", b"restrict " + public,
                b'command="sh" ' + public, public + b' "', public + b" '", public + b" \0",
                public + b" \t", public + b" \x7f", public + b"=", public[:-1],
                b"ssh-ed25519 " + base64.b64encode(bytes(51))):
        Path("docker.pub").write_bytes(bad)
        reject(opt_in, b"public key")
    docker_public = b"ssh-ed25519 " + base64.b64encode(
        struct.pack(">I11sI32s", 11, b"ssh-ed25519", 32, bytes(reversed(range(32)))))
    Path("docker.pub").write_bytes(docker_public + b" mac@host\n")
    Path("bb").rename("absent")
    reject(tree + key, b"--busybox")
    Path("absent").rename("bb")
    reject(key, b"--rootfs-dir")
    for flags in (["--docker", "--docker"], ["--size-mib", "--docker"], ["--docker=yes"], ["--docker", "off"],
                  ["--docker", "--minirootfs", "bb"]):
        reject(tree + key + flags, b"--docker")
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
    env = dict(os.environ, PIANO_SEED_RO="0", PATH=f"{tools}:{os.environ['PATH']}", RECORD=tmp,
               FSCK=shutil.which("e2fsck"))
    env.pop("PIANO_SHARE_RO", None)
    env["SOURCE_DATE_EPOCH"] = "0"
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
    ram = Path("out/initramfs-switchroot.gz")
    default = ram.read_bytes()
    # Compressed fixture generated at a5514417 with SOURCE_DATE_EPOCH=0.
    assert hashlib.sha256(default).hexdigest() == "7fd5ca01555a82bc8f59dc74633a188481311f2cc55a10d2d729e38efe4dd11e"
    archive = gzip.decompress(default)
    assert archive.startswith(b"070701")
    names = check_output(["cpio", "-it"], input=archive).decode().splitlines()
    assert {"init", "bin/busybox", "bin/sh", "dev", "proc", "sys", "newroot"} <= set(names)
    assert "piano,strict-blk-serial" not in names
    single = check_output(["cpio", "-i", "--to-stdout", "init"], input=archive)
    # Original single-disk PID 1 at d9695e72.
    assert hashlib.sha256(single).hexdigest() == "f0c9d6fe0ec248e15dcf5b66f7fb6596d651c2109e25dc93164289970db8935c"
    disk = Path("out/alpine.ext4")
    assert disk.stat().st_size == 32 << 20
    run(["e2fsck", "-fn", disk], check=True)

    def inspect(command):
        return check_output(["debugfs", "-R", command, disk]).decode()

    assert "bin/stat" not in names and "bin/ls" not in names
    assert not inspect("stat /mnt/project")
    assert not inspect("stat /mnt/share")
    env["PIANO_SHARE_RO"] = "0"
    build()
    assert ram.read_bytes() == default and not inspect("stat /mnt/share")
    env["PIANO_SHARE_RO"] = "2"
    build(b"invalid PIANO_SHARE_RO")
    env["PIANO_SHARE_RO"] = "1"
    parent = Path("root/mnt")
    parent.symlink_to("sbin")
    build(b"linked /mnt")
    parent.unlink()
    parent.mkdir()
    parent.chmod(0o755)
    (parent / "share").symlink_to("../sbin")
    build(b"existing /mnt/share")
    (parent / "share").unlink()
    parent.rmdir()
    build()
    archive = gzip.decompress(ram.read_bytes())
    assert hashlib.sha256(ram.read_bytes()).hexdigest() == "bf2356eff974008bc5636a2ec63cceff5e68c0e9279d582e9c0c9d43a0d151f4"
    share_init = check_output(["cpio", "-i", "--to-stdout", "init"], input=archive)
    assert share_init == re.sub(r"(?ms)^# BEGIN SEED.*?^else # SINGLE DISK\n|^fi # END SEED\n", "", legacy_init).encode()
    assert {"bin/stat", "bin/ls"} <= set(check_output(["cpio", "-it"], input=archive).decode().splitlines())
    assert "Type: directory" in inspect("stat /mnt/share") and not inspect("stat /mnt/project")
    del env["PIANO_SHARE_RO"]
    env["PIANO_SEED_RO"] = "1"
    parent.symlink_to("sbin")
    build(b"linked /mnt")
    parent.unlink()
    parent.mkdir(mode=0o755)
    parent.chmod(0o755)
    (parent / "project").symlink_to("../sbin")
    build(b"existing /mnt/project")
    (parent / "project").unlink()
    parent.rmdir()
    build()
    archive = gzip.decompress(Path("out/initramfs-switchroot.gz").read_bytes())
    assert hashlib.sha256(ram.read_bytes()).hexdigest() == "ef30a343971bb4e3b0f51dcf6ce8a1d53e09b39d690232d6cea5ed6251965be4"
    seed_init = check_output(["cpio", "-i", "--to-stdout", "init"], input=archive)
    assert hashlib.sha256(seed_init).hexdigest() == "deae795d311587d921035cc58373d07d0967e8e7e84de64948938fb0cf604e93"
    assert not inspect("stat /mnt/share")
    env["PIANO_SHARE_RO"] = "1"
    build()
    archive = gzip.decompress(ram.read_bytes())
    assert hashlib.sha256(ram.read_bytes()).hexdigest() == "fa03bf52c5a9be22d563275d97557618fb345117d5c29d2c8e7233e528c2788b"
    assert check_output(["cpio", "-i", "--to-stdout", "init"], input=archive) == legacy_init.encode()
    del env["PIANO_SHARE_RO"]
    assert {"bin/stat", "bin/ls"} <= set(check_output(["cpio", "-it"], input=archive).decode().splitlines())
    for path in ("/mnt", "/mnt/project", "/mnt/share"):
        info = inspect("stat " + path).split()
        assert "directory" in info and "0755" in info and info[info.index("User:") + 1] == "0"
    cmd.append("--strict-blk-serial")
    for setting, layout in (("1", b"root+seed\n"), ("0", b"root\n")):
        env["PIANO_SEED_RO"] = setting
        build()
        archive = gzip.decompress(ram.read_bytes())
        assert check_output(["cpio", "-i", "--to-stdout", strict.name], input=archive) == layout
        packed = check_output(["cpio", "-i", "--to-stdout", "init"], input=archive)
        assert packed == re.sub(r"(?ms)^# BEGIN SHARE\n.*?^# END SHARE\n", "", init).encode()
        run(["sh", "-n"], input=packed, check=True)
        expected = {"1": "dd0e8f8da951dc7437b23f42b73ea8e2a29e494fcd736e4bfc3c8924def72fac",
                    "0": "48f505f9cb9f4a4d432db434ede9c572bff3171e2a6930447b63160873592a5f"}
        assert hashlib.sha256(ram.read_bytes()).hexdigest() == expected[setting]
    cmd.pop()
    cmd.append("--data-disk")
    env["PIANO_SEED_RO"] = "1"
    build()
    archive = gzip.decompress(ram.read_bytes())
    assert check_output(["cpio", "-i", "--to-stdout", strict.name], input=archive) == b"root+seed+data\n"
    assert b"target=/newroot/mnt/data" in check_output(["cpio", "-i", "--to-stdout", "init"], input=archive)
    assert "Type: directory" in inspect("stat /mnt/data")
    cmd.pop()
    del env["PIANO_SEED_RO"]
    build()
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

    def check_no_docker_ssh():
        assert "docker-ssh" not in inspect("cat /etc/passwd")
        assert not inspect("stat /home/docker-ssh")
        assert inspect("cat /etc/ssh/sshd_config") == config

    check_no_docker_ssh()
    helper = "/usr/local/bin/piano-docker-check"
    daemon = "/etc/docker/daemon.json"
    sysctls = "/etc/sysctl.d/90-piano-docker.conf"
    services = ("/etc/runlevels/boot/cgroups", "/etc/runlevels/default/docker")

    def check_default(rc_conf):
        for path in (daemon, helper, sysctls, *services):
            assert not inspect("stat " + path), path
        assert inspect("cat /etc/rc.conf") == rc_conf

    def check_services():
        for path in services:
            stat = inspect("stat " + path)
            assert "Type: symlink" in stat, stat
            assert f'Fast link dest: "/etc/init.d/{Path(path).name}"' in stat.splitlines(), stat

    check_default("")
    shutil.rmtree("out")

    pins = ("docker=28.3.3-r5 docker-cli=28.3.3-r5 docker-openrc=28.3.3-r5 "
            "containerd=2.1.5-r2 runc=1.3.7-r0 iptables=1.8.11-r1 nftables=1.1.3-r0").split()
    db = Path("root/lib/apk/db/installed")
    db.parent.mkdir(parents=True)
    records = "".join("P:" + pin.replace("=", "\nV:") + "\n\n" for pin in pins)
    services_dir = Path("root/etc/init.d")
    services_dir.mkdir(parents=True)
    (services_dir / "cgroups").touch(mode=0o755)
    build = prefix + cmd + tree + key + ["--size-mib", "64", "--docker"]

    def reject_build(message):
        result = run(build, capture_output=True)
        assert result.returncode and message in result.stderr, result.stderr
        shutil.rmtree("out")

    db.write_text(records.replace("1.3.7-r0", "1.3.7-r1"))
    reject_build(b"need runc=")
    db.write_text(records)
    reject_build(b"missing service default/docker")
    docker_service = services_dir / "docker"
    docker_service.touch(mode=0o644)
    reject_build(b"missing service default/docker")
    docker_service.chmod(0o755)
    Path("root/etc/rc.conf").write_text('rc_cgroup_mode="hybrid"')
    run(build, check=True)
    check_no_docker_ssh()
    assert json.loads(inspect("cat " + daemon)) == {
        "storage-driver": "overlay2", "exec-opts": ["native.cgroupdriver=cgroupfs"],
        "bip": "172.18.0.1/16", "hosts": ["unix:///var/run/docker.sock"]}
    assert inspect("cat /etc/rc.conf").splitlines() == [
        'rc_cgroup_mode="hybrid"', 'rc_cgroup_mode="unified"']
    assert inspect("cat " + sysctls).splitlines() == [
        "net.ipv4.ip_forward=1", "net.bridge.bridge-nf-call-iptables=1",
        "net.bridge.bridge-nf-call-ip6tables=1"]
    check_services()
    assert "0755" in inspect("stat " + helper).split()
    script = inspect("cat " + helper)
    run(["sh", "-n"], input=script, text=True, check=True)
    # Run the installed check against synthetic proc/sys trees and CLI output.
    fixture = Path("fixture")
    for name, value in {
        "proc/mounts": "cgroup2 fixture/sys/fs/cgroup cgroup2 rw 0 0",
        "proc/filesystems": "nodev overlay",
        "sys/fs/cgroup/cgroup.controllers": "cpu memory pids",
        "sys/fs/cgroup/cgroup.subtree_control": "cpu memory pids",
        "proc/sys/net/ipv4/ip_forward": "1",
        "proc/sys/net/bridge/bridge-nf-call-iptables": "1",
        "proc/sys/net/bridge/bridge-nf-call-ip6tables": "1",
    }.items():
        path = fixture / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_text(value + "\n")
    probe = script.replace("/proc/", "fixture/proc/").replace("/sys/fs/", "fixture/sys/fs/")
    mocks = r"""
iptables() { printf '%s\n' "$@" >iptables.args; echo "$frontend_mock"; return "$iptables_rc"; }
docker() { printf '%s\n' "$@" >docker.args; echo "$info_mock"; return "$docker_rc"; }
"""
    info = '28.3.3 overlay2 cgroupfs 2 ["name=seccomp,profile=builtin"]'

    def check_probe(error=None, frontend="(nf_tables)", output=info, iptables_rc="0", docker_rc="0"):
        result = run(["sh", "-c", mocks + probe], capture_output=True, text=True,
                     env=dict(os.environ, frontend_mock=frontend, info_mock=output,
                              iptables_rc=iptables_rc, docker_rc=docker_rc))
        if error is None:
            assert result.returncode == 0, result.stderr
        else:
            assert result.returncode == 1 and result.stderr.strip() == (
                "piano-docker-check: " + error), (error, result)

    check_probe()
    assert Path("iptables.args").read_text().splitlines() == ["-V"]
    assert Path("docker.args").read_text().splitlines() == [
        "-H", "unix:///var/run/docker.sock", "info", "--format",
        "{{.ServerVersion}} {{.Driver}} {{.CgroupDriver}} {{.CgroupVersion}} {{json .SecurityOptions}}"]
    check_probe("iptables", iptables_rc="1")
    check_probe("docker info (see /var/log/docker.log)", docker_rc="1")
    check_probe("(legacy)", frontend="(legacy)")
    for field, invalid in (("overlay2", "vfs"), ("seccomp", "none")):
        check_probe("unexpected Docker configuration", output=info.replace(field, invalid))

    def reject_fixture(name, value, error):
        path = fixture / name
        original = path.read_text()
        try:
            path.write_text(value + "\n")
            check_probe(error)
        finally:
            path.write_text(original)

    reject_fixture("proc/mounts", "cgroup2 fixture/sys/fs/cgroup cgroup rw 0 0", "cgroup2")
    reject_fixture("proc/filesystems", "nodev tmpfs", "overlay")
    controllers = ("cpu", "memory", "pids")
    for file in ("cgroup.controllers", "cgroup.subtree_control"):
        for missing in controllers:
            remaining = " ".join(c for c in controllers if c != missing)
            reject_fixture("sys/fs/cgroup/" + file, remaining, f"{missing} in {file}")
    for setting in ("ipv4/ip_forward", "bridge/bridge-nf-call-iptables", "bridge/bridge-nf-call-ip6tables"):
        reject_fixture("proc/sys/net/" + setting, "0", setting)
    assert inspect("cat " + ssh + "/authorized_keys").strip() == public.decode()
    shutil.rmtree("out")

    Path("root/var/lib/docker").mkdir(parents=True)
    run(build + ["--data-disk"], check=True, env=env)
    archive = gzip.decompress(ram.read_bytes())
    assert check_output(["cpio", "-i", "--to-stdout", strict.name], input=archive) == b"root+data\n"
    packed = check_output(["cpio", "-i", "--to-stdout", "init"], input=archive)
    assert packed == re.sub(r"(?ms)^# BEGIN SHARE\n.*?^# END SHARE\n", "", data_init).encode()
    assert "Type: directory" in inspect("stat /var/lib/docker")
    check_services()
    shutil.rmtree("out")

    build += docker_key
    reject_build(b"need /usr/bin/docker")
    cli = Path("root/usr/bin/docker")
    cli.parent.mkdir(parents=True, exist_ok=True)
    cli.touch(mode=0o755)
    reject_build(b"need docker group")
    Path("root/etc/group").write_text("docker:x:101:\n")
    run(build, check=True)
    assert inspect("cat /etc/group").splitlines() == ["docker:x:101:", "dev:x:1000:"]
    passwd = inspect("cat /etc/passwd").splitlines()
    assert "dev:x:1000:1000:Developer:/home/dev:/bin/sh" in passwd
    assert "docker-ssh:x:1001:101:Docker SSH:/home/docker-ssh:/bin/sh" in passwd
    assert "docker-ssh:*:::::::" in inspect("cat /etc/shadow").splitlines()
    assert inspect("cat " + ssh + "/authorized_keys").strip() == public.decode()
    directory = "/home/docker-ssh/.ssh"
    forced = "/usr/bin/docker system dial-stdio"
    assert inspect("cat " + directory + "/authorized_keys") == (
        f'restrict,command="{forced}" {docker_public.decode()}\n')
    for path, mode in ((directory, "0700"), (directory + "/authorized_keys", "0600")):
        info = inspect("stat " + path).split()
        assert mode in info and info[info.index("User:") + 1] == "1001"
        assert info[info.index("Group:") + 1] == "101"
    assert inspect("cat /etc/ssh/sshd_config") == config + (
        f"AllowUsers docker-ssh\nMatch User docker-ssh\n    ForceCommand {forced}\n"
        "    DisableForwarding yes\n    PermitTTY no\n    PermitUserRC no\n")
    assert json.loads(inspect("cat " + daemon))["hosts"] == ["unix:///var/run/docker.sock"]
    shutil.rmtree("out")

    # Capture offline APK arguments without executing arm64 binaries.
    run(["tar", "-czf", "snapshot", "-C", "root", "."], check=True)
    digest = hashlib.sha256(Path("snapshot").read_bytes()).hexdigest()
    Path("chroot").write_text('#!/bin/sh\nprintf "%s\\n" "$@" >args\n')
    Path("chroot").chmod(0o755)
    base_args = ("/sbin/apk --no-network --repositories-file /packages/repos add "
                 "alpine-base openrc openssh openssh-server-common-openrc ca-certificates curl "
                 "chrony chrony-openrc python3 build-base iproute2 rsync").split()
    for flags in ([], ["--docker"]):
        run(prefix + cmd + flags + key + [
            "--minirootfs", "snapshot", "--sha256", digest, "--apk-cache", "snapshot",
            "--apk-sha256", digest, "--size-mib", "64"], check=True,
            env=dict(os.environ, PATH=tmp + os.pathsep + os.environ["PATH"]))
        args = Path("args").read_text().splitlines()
        assert args[1:] == base_args + (pins if flags else []), args
        Path("args").unlink()
        if flags:
            check_services()
        else:
            check_default('rc_cgroup_mode="hybrid"')
        shutil.rmtree("out")
