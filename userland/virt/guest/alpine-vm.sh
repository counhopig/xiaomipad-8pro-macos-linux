#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run in a disposable arm64 Linux builder as root with trusted, pristine inputs.
# Supply a preinstalled tree or a verified minirootfs and a matching signed
# aarch64 repository snapshot (tar.gz of {main,community}/aarch64/).
set -euo pipefail
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-0}
export LC_ALL=C
umask 022
die() { echo "alpine-vm: $*" >&2; exit 1; }
usage() {
    die 'use --busybox FILE --ssh-pubkey FILE --out NEW_DIR [--size-mib N]
    --rootfs-dir DIR or --minirootfs FILE --sha256 HEX --apk-cache FILE --apk-sha256 HEX'
}
tree= tarball= digest= cache= lock= bb= key= out= size=2048
while (($#)); do
    [[ -n ${2:-} ]] || usage
    case $1 in
        --rootfs-dir) tree=$2 ;;
        --minirootfs) tarball=$2 ;;
        --sha256) digest=$2 ;;
        --apk-cache) cache=$2 ;;
        --apk-sha256) lock=$2 ;;
        --busybox) bb=$2 ;;
        --ssh-pubkey) key=$2 ;;
        --out) out=$2 ;;
        --size-mib) size=$2 ;;
        *) usage ;;
    esac
    shift 2
done
[[ -f $bb && -f $key && -n $out ]] || usage
[[ $size =~ ^[1-9][0-9]{0,6}$ && $size -ge 32 ]] || die 'invalid size in MiB'
if [[ $tree ]]; then
    [[ -d $tree && -z $tarball$digest$cache$lock ]] || usage
else
    [[ -f $tarball && -f $cache && $digest && $lock ]] || usage
    [[ $(sha256sum <"$tarball") == "$digest  -" &&
       $(sha256sum <"$cache") == "$lock  -" ]] || die 'snapshot digest mismatch'
fi
# Accept one OpenSSH Ed25519 public key. Discard comments and reject extra lines.
public=$(python3 -B - "$key" <<'PY'
import base64, pathlib, sys
lines = pathlib.Path(sys.argv[1]).read_bytes().splitlines()
parts = lines[0].split() if len(lines) == 1 else []
if len(parts) < 2 or parts[0] != b'ssh-ed25519':
    sys.exit('expected one Ed25519 public key')
raw = base64.b64decode(parts[1], validate=True)
if len(raw) != 51 or raw[:19] != b'\0\0\0\x0bssh-ed25519\0\0\0 ':
    sys.exit('invalid public key')
print('ssh-ed25519', parts[1].decode('ascii'))
PY
)
elf=$(readelf -hl "$bb")
[[ $elf == *AArch64* && $elf != *INTERP* ]] || die 'need static arm64 BusyBox'
mkdir -- "$out"
out=$(realpath "$out")
sha256sum <"$bb" >"$out/busybox.sha256"
base=$(mktemp -d)
trap 'rm -rf "$base"' EXIT
r=$base/root
ram=$base/ram
mkdir -p "$ram"/{dev,proc,sys,newroot,bin} "$r"
install -m755 "$bb" "$ram/bin/busybox"
install -m755 "$(dirname "$0")/init-switchroot" "$ram/init"
for cmd in sh mount cat grep tr date readlink sleep sync poweroff switch_root; do
    ln -s busybox "$ram/bin/$cmd"
done
(cd "$ram" && find . -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} + &&
    find . | sort | cpio --reproducible --owner=0:0 -o -H newc) |
    gzip -n >"$out/initramfs-switchroot.gz"

if [[ $tree ]]; then
    cp -a "$tree/." "$r/"
else
    tar --numeric-owner --xattrs -xzf "$tarball" -C "$r"
    mkdir "$r/packages"
    tar -xzf "$cache" -C "$r/packages"
    printf '/packages/%s\n' main community >"$r/packages/repos"
    chroot "$r" /sbin/apk --no-network --repositories-file /packages/repos add \
        alpine-base openrc openssh openssh-server-common-openrc ca-certificates curl \
        chrony chrony-openrc python3 build-base iproute2 rsync
    rm -rf "$r/packages"
fi
cd "$r"
# Match the early guest policy without following absolute links on the host.
init=sbin/init
[[ ! -L sbin ]] || die 'linked /sbin/init parent'
if [[ -L $init ]]; then
    # Keep trailing newlines in a link target visible to the case match.
    case $(readlink -n "$init" && echo .) in
        /bin/busybox.|../bin/busybox.) init=bin/busybox ;;
        *) die 'unsupported /sbin/init link' ;;
    esac
fi
[[ ! -L ${init%/*} && ! -L $init && -f $init && -x $init ]] || die 'invalid /sbin/init'
mkdir -p dev proc sys run etc/{network,ssh,runlevels/{sysinit,boot,default,shutdown}}
rm -f etc/ssh/ssh_host_*
grep -rIlE -- '^-----BEGIN .*PRIVATE KEY-----' . >"$base/private" || [[ $? == 1 ]]
[[ ! -s $base/private ]] || die 'private key in rootfs'
for file in passwd group shadow; do
    touch "etc/$file"
    grep -q '^dev:' "etc/$file" && die 'dev already exists'
done
grep -q '^[^:]*:[^:]*:1000:' etc/{passwd,group} && die 'UID or GID 1000 in use'
echo 'dev:x:1000:1000:Developer:/home/dev:/bin/sh' >>etc/passwd
echo 'dev:x:1000:' >>etc/group
echo 'dev:*:::::::' >>etc/shadow
chmod 600 etc/shadow
mkdir -p home
mkdir home/dev
mkdir -m700 home/dev/.ssh
printf '%s\n' "$public" >home/dev/.ssh/authorized_keys
chmod 600 home/dev/.ssh/authorized_keys
chown -R 1000:1000 home/dev
cat >etc/ssh/sshd_config <<'CONFIG'
PermitRootLogin no
PasswordAuthentication no
KbdInteractiveAuthentication no
AuthenticationMethods publickey
AllowUsers dev
CONFIG
cat >etc/network/interfaces <<'CONFIG'
auto lo
iface lo inet loopback
auto eth0
iface eth0 inet dhcp
CONFIG
# Alpine's sshd service creates missing host keys on startup.
for service in sysinit/{devfs,dmesg,mdev,hwdrivers} boot/{bootmisc,hostname,localmount,sysctl,syslog} \
    default/{networking,chronyd,sshd} shutdown/{mount-ro,killprocs,savecache}; do
    ln -sfn "/etc/init.d/${service#*/}" "etc/runlevels/$service"
done
cat >etc/inittab <<'CONFIG'
::sysinit:/sbin/openrc sysinit
::sysinit:/sbin/openrc boot
::wait:/sbin/openrc default
::once:/usr/bin/ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub
hvc0::respawn:/sbin/getty -L 115200 hvc0 vt100
::shutdown:/sbin/openrc shutdown
CONFIG
{
    echo "SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH"
    echo "minirootfs=$digest apk-cache=$lock"
    if [[ -f lib/apk/db/installed ]]; then
        awk '/^P:/{p=$0} /^V:/{print p,$0}' lib/apk/db/installed
    fi
} >"$out/versions"
cd "$out"
truncate -s "${size}M" alpine.ext4
mkfs.ext4 -q -F -O has_journal,filetype,extent -d "$r" alpine.ext4
e2fsck -fn alpine.ext4
sha256sum alpine.ext4 initramfs-switchroot.gz >SHA256SUMS
