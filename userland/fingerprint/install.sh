#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
source "$(dirname "$0")/package.sh"
[[ $# == 4 ]] || die 'Usage: install.sh USER BUILD_DIR ASSETS_DIR none|sudo|lock|both'
account=$1
build=$2
assets=$3
uid=$(id -u "$account")
uuid=$(dscl . -read "/Users/$account" GeneratedUID | awk '{print toupper($2)}')
[[ $uid -ge 500 && $uid == "$(stat -f %u /dev/console)" &&
   $uuid =~ ^[A-F0-9-]{36}$ && $uuid == "$(dsmemberutil getuuid -u "$uid" | tr a-z A-Z)" ]] ||
    die 'Expected the current local console account.'
owner_home
services=()
case $4 in
    none) ;;
    sudo|both) services+=(sudo_local)
        grep -Eq '^[[:space:]]*auth[[:space:]]+include[[:space:]]+sudo_local([[:space:]]|$)' /etc/pam.d/sudo ||
            die 'sudo does not include sudo_local.' ;;
    lock) ;;
    *) die 'Unknown PAM selection.' ;;
esac
if [[ $4 == lock || $4 == both ]]; then
    [[ -f /etc/pam.d/screensaver || -f /etc/pam.d/screensaver_new ]] || die 'No lock PAM stack.'
    for name in screensaver screensaver_new; do
        if [[ -f /etc/pam.d/$name ]]; then services+=("$name"); fi
    done
fi
directory /private/var/piano 755
directory "$base" 755
for target in "$state" "$daemon" "$legacy_agent" "$base/bin"; do
    [[ ! -e $target && ! -L $target ]] || die "Already present, check before installing: $target"
done
for name in "${products[@]}"; do
    codesign --verify --strict "$build/$name"
done
if [[ -e $base/owner || -L $base/owner ]]; then
    regular "$base/owner"
    [[ $(cat "$base/owner") == "$uid $uuid" ]] || die 'Different existing owner.'
else
    [[ ! -e $base/metadata.v1 && ! -e $base/qtee-storage ]] || die 'Unidentified existing data.'
    printf '%s %s\n' "$uid" "$uuid" > "$base/owner"
fi
store=$base/qtee-storage
[[ $(stat -f %z "$assets/persist/data/fingerprint_version") == 4 ]] || die "Invalid fingerprint_version size."
for sub in firmware init qtee-storage; do directory "$base/$sub" 700; done
for sub in data data/vendor_de data/vendor_de/0 data/vendor_de/0/fpdata persist persist/data; do
    directory "$store/$sub" 700
done
for file in firmware/gfpia.mdt init/payload-{1000,1001,1005,1014}.bin init/payload-1113-{asp,palm}-{0,1,2}.bin \
            data/vendor_de/0/fpdata/{gf_calibration,gf_fdt_base,gf_module_info_0,gf_otp_info}.so persist/data/fingerprint_version; do
    target=$store/$file
    case $file in firmware/*|init/*) target=$base/$file ;; esac
    if [[ -e $target || -L $target ]]; then
        regular "$target"
    else
        [[ -s $assets/$file && -f $assets/$file && ! -L $assets/$file ]] || die "Missing $file"
        install -m 600 "$assets/$file" "$target"
    fi
done
directory "$state" 700
directory "$base/bin" 755
for name in "${products[@]}"; do install -m 755 "$build/$name" "$base/bin/$name"; done
# The agent can read the public account identity without access to private metadata.
install -m 644 "$base/owner" "$base/bin/agent-owner"
install -m 644 "$(dirname "$0")/${daemon##*/}" "$daemon"
launchctl bootstrap system "$daemon"
install_agent "$(dirname "$0")"
for name in ${services[@]+"${services[@]}"}; do
    path=/private/etc/pam.d/$name
    tmp=$(mktemp /private/etc/pam.d/.piano.XXXXXX)
    printf '%s\n' "$line" > "$tmp"
    if [[ -e $path || -L $path ]]; then
        regular "$path"
        if grep -Fq pam_piano_fp.so "$path"; then die "Existing PAM entry in $path"; fi
        cat "$path" >> "$tmp"
        chmod "$(stat -f %Lp "$path")" "$tmp"
        chown "0:$(stat -f %g "$path")" "$tmp"
    else
        [[ $name == sudo_local ]] || die "Missing $path"
        touch "$state/created"
        chmod 644 "$tmp"
    fi
    touch "$state/$name"
    mv -f "$tmp" "$path"
    tmp=
done
