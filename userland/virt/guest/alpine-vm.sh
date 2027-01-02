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
    die 'use --busybox FILE --ssh-pubkey FILE --out NEW_DIR [--size-mib N] [--strict-blk-serial] [--data-disk] [--docker [--docker-ssh-pubkey FILE]]
    --rootfs-dir DIR or --minirootfs FILE --sha256 HEX --apk-cache FILE --apk-sha256 HEX'
}
tree= tarball= digest= cache= lock= bb= key= out= size=2048
docker= docker_key= strict= data=
packages=()
while (($#)); do
    if [[ $1 == --data-disk ]]; then
        [[ -z $data ]] || usage
        data=+data
        shift
        continue
    fi
    if [[ $1 == --strict-blk-serial ]]; then
        [[ -z $strict ]] || usage
        strict=yes
        shift
        continue
    fi
    if [[ $1 == --docker ]]; then
        [[ -z $docker ]] || usage
        docker=yes
        # Alpine 3.22 aarch64 ships iptables-nft as the default in iptables.
        packages=(docker=28.3.3-r5 docker-cli=28.3.3-r5 docker-openrc=28.3.3-r5
                  containerd=2.1.5-r2 runc=1.3.7-r0 iptables=1.8.11-r1 nftables=1.1.3-r0)
        shift
        continue
    fi
    [[ -n ${2:-} && $2 != --docker && $2 != --strict-blk-serial && $2 != --data-disk ]] || usage
    case $1 in
        --rootfs-dir) tree=$2 ;;
        --minirootfs) tarball=$2 ;;
        --sha256) digest=$2 ;;
        --apk-cache) cache=$2 ;;
        --apk-sha256) lock=$2 ;;
        --busybox) bb=$2 ;;
        --ssh-pubkey) key=$2 ;;
        --docker-ssh-pubkey) [[ -z $docker_key ]] || usage; docker_key=$2 ;;
        --out) out=$2 ;;
        --size-mib) size=$2 ;;
        *) usage ;;
    esac
    shift 2
done
[[ ! $docker_key || $docker ]] || die '--docker-ssh-pubkey requires --docker'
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
read_public_key() {
    python3 -B - "$1" "$2" <<'PY'
import base64, pathlib, re, sys
data = pathlib.Path(sys.argv[1]).read_bytes()
if sys.argv[2] == 'docker-ssh' and (
        b'"' in data or b"'" in data or not re.fullmatch(
            rb"ssh-ed25519 [A-Za-z0-9+/]{68}(?: [ -~]*)?\n?", data)):
    sys.exit('invalid Docker SSH public key')
lines = data.splitlines()
parts = lines[0].split() if len(lines) == 1 else []
if len(parts) < 2 or parts[0] != b'ssh-ed25519':
    sys.exit('expected one Ed25519 public key')
raw = base64.b64decode(parts[1], validate=True)
if len(raw) != 51 or raw[:19] != b'\0\0\0\x0bssh-ed25519\0\0\0 ':
    sys.exit('invalid public key')
print('ssh-ed25519', parts[1].decode('ascii'))
PY
}
public=$(read_public_key "$key" dev)
if [[ $docker_key ]]; then
    [[ -f $docker_key && -r $docker_key ]] || die 'need readable Docker SSH public key'
    docker_public=$(read_public_key "$docker_key" docker-ssh)
fi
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
# Opt in when building the matching root and initramfs for the chosen marker.
if [[ $data ]]; then
    strict=yes
    target=mnt/data
    if [[ $docker ]]; then target=var/lib/docker; fi
    sed -i "s|@DATA_TARGET@|$target|" "$ram/init"
else
    sed -i '/^# BEGIN DATA$/,/^# END DATA$/d' "$ram/init"
fi
if [[ ! $strict ]]; then
    sed -i '/^# BEGIN STRICT$/,/^# END STRICT$/d' "$ram/init"
fi
extra=()
case ${PIANO_SEED_RO:-0} in
    0)
        if [[ $strict ]]; then
            echo "root$data" >"$ram/piano,strict-blk-serial"
        else
            # Keep the original single-disk init byte for byte.
            sed -i '/^# BEGIN SEED$/,/^else # SINGLE DISK$/d; /^fi # END SEED$/d' "$ram/init"
        fi ;;
    1)
        extra=(stat ls)
        if [[ $strict ]]; then echo "root+seed$data" >"$ram/piano,strict-blk-serial"; fi ;;
    *) die 'invalid PIANO_SEED_RO' ;;
esac
case ${PIANO_SHARE_RO:-0} in
    0) sed -i '/^# BEGIN SHARE$/,/^# END SHARE$/d' "$ram/init" ;;
    1) extra=(stat ls) ;;
    *) die 'invalid PIANO_SHARE_RO' ;;
esac
if [[ $data ]]; then extra=(stat ls); fi
for cmd in "${extra[@]}" sh mount cat grep tr date readlink sleep sync poweroff switch_root; do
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
        chrony chrony-openrc python3 build-base iproute2 rsync "${packages[@]}"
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
if [[ ${PIANO_SEED_RO:-0} == 1 || ${PIANO_SHARE_RO:-0} == 1 ]]; then
    [[ ! -L mnt ]] || die 'linked /mnt'
    mkdir -p mnt
    [[ $(stat -c '%u:%g:%a' mnt) == 0:0:755 ]] || die 'unsafe /mnt'
fi
if [[ ${PIANO_SEED_RO:-0} == 1 ]]; then
    mkdir -m755 mnt/project || die 'existing /mnt/project'
fi
if [[ ${PIANO_SHARE_RO:-0} == 1 ]]; then
    mkdir -m755 mnt/share || die 'existing /mnt/share'
fi
if [[ $data ]]; then
    [[ $(realpath -m "$target") == "$r/$target" ]] || die "linked /$target"
    mkdir -p "$target"
    [[ $(stat -c '%u:%g' "$target") == 0:0 ]] || die "unsafe /$target"
    entries=$(ls -A "$target" && echo .) || die "cannot inspect /$target"
    [[ $entries == . ]] || die "nonempty /$target"
fi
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
if [[ $docker ]]; then
    # Check both prepared trees and fresh installs against the same APK pins.
    [[ -f lib/apk/db/installed ]] || die 'missing Docker package database'
    installed=$(awk '/^P:/{p=substr($0,3)} /^V:/{print p "=" substr($0,3)}' lib/apk/db/installed)
    for pin in "${packages[@]}"; do
        grep -Fxq "$pin" <<<"$installed" || die "need $pin"
    done
    for service in boot/cgroups default/docker; do
        [[ -x etc/init.d/${service#*/} ]] || die "missing service $service"
        ln -sfn "/etc/init.d/${service#*/}" "etc/runlevels/$service"
    done
    if [[ $docker_key ]]; then
        # Docker socket access grants guest root. Use the package's group as primary.
        [[ -f usr/bin/docker && -x usr/bin/docker ]] || die 'need /usr/bin/docker'
        gid=$(awk -F: '$1 == "docker" {print $3}' etc/group)
        [[ $gid =~ ^[1-9][0-9]*$ ]] || die 'need docker group'
        grep -q '^docker-ssh:' etc/{passwd,shadow,group} && die 'docker-ssh already exists'
        grep -q '^[^:]*:[^:]*:1001:' etc/passwd && die 'UID 1001 in use'
        echo "docker-ssh:x:1001:$gid:Docker SSH:/home/docker-ssh:/bin/sh" >>etc/passwd
        echo 'docker-ssh:*:::::::' >>etc/shadow
        mkdir home/docker-ssh
        mkdir -m700 home/docker-ssh/.ssh
        printf 'restrict,command="/usr/bin/docker system dial-stdio" %s\n' "$docker_public" \
            >home/docker-ssh/.ssh/authorized_keys
        chmod 600 home/docker-ssh/.ssh/authorized_keys
        chown -R "1001:$gid" home/docker-ssh
        cat >>etc/ssh/sshd_config <<'CONFIG'
AllowUsers docker-ssh
Match User docker-ssh
    ForceCommand /usr/bin/docker system dial-stdio
    DisableForwarding yes
    PermitTTY no
    PermitUserRC no
CONFIG
    fi
    mkdir -p etc/{docker,sysctl.d} usr/local/bin
    printf '\nrc_cgroup_mode="unified"\n' >>etc/rc.conf
    cat >etc/sysctl.d/90-piano-docker.conf <<'CONFIG'
net.ipv4.ip_forward=1
net.bridge.bridge-nf-call-iptables=1
net.bridge.bridge-nf-call-ip6tables=1
CONFIG
    # The data initramfs mounts /var/lib/docker before OpenRC. Only guest admins use Docker.
    # gh-nat --forward 2222:22 --forward 8080:8080 listens on host loopback.
    # Publish with docker run -p 10.0.2.15:8080:80 IMAGE inside the VM.
    cat >etc/docker/daemon.json <<'CONFIG'
{
  "storage-driver": "overlay2",
  "exec-opts": ["native.cgroupdriver=cgroupfs"],
  "bip": "172.18.0.1/16",
  "hosts": ["unix:///var/run/docker.sock"]
}
CONFIG
    cat >usr/local/bin/piano-docker-check <<'CHECK'
#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu
fail() { echo "piano-docker-check: $*" >&2; exit 1; }
cg=/sys/fs/cgroup
grep -q " $cg cgroup2 " /proc/mounts || fail cgroup2
for controller in cpu memory pids; do
    for file in cgroup.controllers cgroup.subtree_control; do
        grep -qw "$controller" "$cg/$file" || fail "$controller in $file"
    done
done
grep -qw overlay /proc/filesystems || fail overlay
for setting in ipv4/ip_forward bridge/bridge-nf-call-iptables bridge/bridge-nf-call-ip6tables; do
    [ "$(cat "/proc/sys/net/$setting")" = 1 ] || fail "$setting"
done
frontend=$(iptables -V) || fail iptables
case $frontend in *'(nf_tables)'*) ;; *) fail "$frontend" ;; esac
echo "$frontend"
info=$(docker -H unix:///var/run/docker.sock info --format \
    '{{.ServerVersion}} {{.Driver}} {{.CgroupDriver}} {{.CgroupVersion}} {{json .SecurityOptions}}') ||
    fail 'docker info (see /var/log/docker.log)'
echo "$info"
case $info in *' overlay2 cgroupfs 2 '*name=seccomp*) ;; *) fail 'unexpected Docker configuration' ;; esac
CHECK
    chmod 755 usr/local/bin/piano-docker-check
fi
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
