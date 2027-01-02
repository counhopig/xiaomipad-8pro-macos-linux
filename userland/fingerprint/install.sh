#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu
source "$(dirname "$0")/package.sh"
[[ $# == 4 ]] || die 'Usage: install.sh USER BUILD_DIR ASSETS_DIR none|sudo'
account=$1
build=$2
assets=$3
uid=$(id -u "$account")
uuid=$(dscl . -read "/Users/$account" GeneratedUID | awk '{print toupper($2)}')
[[ $uid -ge 500 && $uid == "$(stat -f %u /dev/console)" &&
   $uuid =~ ^[A-F0-9-]{36}$ && $uuid == "$(dsmemberutil getuuid -u "$uid" | tr a-z A-Z)" ]] ||
    die 'Expected the current local console account.'
owner_home
path=/private/etc/pam.d/sudo_local
case $4 in
    none) ;;
    sudo)
        grep -Eq '^[[:space:]]*auth[[:space:]]+include[[:space:]]+sudo_local([[:space:]]|$)' /etc/pam.d/sudo ||
            die 'sudo does not include sudo_local.'
        if [[ -e $path || -L $path ]]; then
            regular "$path"
            if grep -Fq pam_piano_fp.so "$path"; then die "Existing PAM entry in $path"; fi
        fi ;;
    *) die 'Unknown PAM selection.' ;;
esac
store=$base/qtee-storage
dirs=(/private/var/piano "$base" "$base/firmware" "$base/init" "$store"
      "$store"/{data,data/vendor_de,data/vendor_de/0,data/vendor_de/0/fpdata,persist,persist/data})
modes=()
for dir in "${dirs[@]}"; do
    mode=700
    if [[ $dir == /private/var/piano || $dir == "$base" ]]; then mode=755; fi
    modes+=("$mode")
    if [[ -e $dir || -L $dir ]]; then directory "$dir" "$mode"; fi
done
for target in "$state" "$daemon" "$legacy_agent" "$base/bin"; do
    [[ ! -e $target && ! -L $target ]] || die "Already present, check before installing: $target"
done
for job in "system/$label" "gui/$uid/$label.lock-agent"; do
    job_absent "$job" || die "Job already loaded or unavailable: $job"
done
for name in "${products[@]}"; do
    codesign --verify --strict "$build/$name"
done
if [[ -e $base/owner || -L $base/owner ]]; then
    regular "$base/owner"
    [[ $(stat -f %Lp "$base/owner") == 600 ]] || die 'Owner file must be mode 0600.'
    [[ $(cat "$base/owner") == "$uid $uuid" ]] || die 'Different existing owner.'
else
    [[ ! -e $base/metadata.v1 && ! -e $store ]] || die 'Unidentified existing data.'
fi
# The validator emits only fixed relative names after all checks succeed.
manifest=$(/usr/bin/perl "$(dirname "$0")/validate-assets.pl" "$assets")
files=($manifest)
targets=()
existing=0
for file in "${files[@]}"; do
    target=$store/$file
    case $file in firmware/*|init/*) target=$base/$file ;; esac
    targets+=("$target")
    if [[ -e $target || -L $target ]]; then
        regular "$target"
        cmp -s "$assets/$file" "$target" || die "Stale asset: $file"
        existing=$((existing + 1))
    fi
done
(( ${#files[@]} == 16 && (existing == 0 || existing == 16) )) || die 'Incomplete asset set.'

created=()
written=()
backup=
publish=
owned=
binaries=
started=
rollback() {
    trap - EXIT
    trap '' HUP INT TERM
    set +e
    if [[ -n $publish ]]; then
        if [[ -n $backup ]]; then
            mv -f "$backup" "$path" || die "Restore $backup to $path before uninstalling."
        else
            rm -f "$path" || die "Remove $path before uninstalling."
        fi
    fi
    if [[ -n $tmp ]]; then rm -f "$tmp"; fi
    if [[ -n $backup ]]; then rm -f "$backup"; fi
    if [[ -f $state/agent-installed && -n $owned ]]; then
        (remove_agent) || die 'Check the owner and rerun uninstall.'
        stop_job "gui/$uid/$label.lock-agent" || die 'Rerun uninstall.'
    fi
    if [[ -n $started ]]; then stop_job "system/$label" || die 'Rerun uninstall.'; fi
    if [[ -n $binaries ]]; then rm -rf "$base/bin"; fi
    if [[ -n $owned ]]; then rm -rf "$state"; fi
    for file in ${written[@]+"${written[@]}"}; do rm -f "$file"; done
    for dir in ${created[@]+"${created[@]}"}; do rmdir "$dir"; done
}
trap rollback EXIT
trap 'exit 1' HUP INT TERM
for i in "${!dirs[@]}"; do
    dir=${dirs[i]}
    if [[ ! -e $dir ]]; then
        mkdir -m "${modes[i]}" "$dir"
        created=("$dir" ${created[@]+"${created[@]}"})
    fi
    if [[ $dir == "$base" ]]; then
        mkdir -m 700 "$state"
        owned=1
    fi
done
if [[ ! -e $base/owner ]]; then
    written+=("$base/owner")
    printf '%s %s\n' "$uid" "$uuid" > "$base/owner"
fi
if (( !existing )); then
    for i in "${!files[@]}"; do
        written+=("${targets[i]}")
        install -m 600 "$assets/${files[i]}" "${targets[i]}"
    done
fi
mkdir -m 755 "$base/bin"
binaries=1
for name in "${products[@]}"; do install -m 755 "$build/$name" "$base/bin/$name"; done
install -m 644 "$base/owner" "$base/bin/agent-owner"
written+=("$daemon")
install -m 644 "$(dirname "$0")/${daemon##*/}" "$daemon"
started=1
launchctl bootstrap system "$daemon"
install_agent "$(dirname "$0")"
if [[ $4 == sudo ]]; then
    tmp=$(mktemp /private/etc/pam.d/.piano.XXXXXX)
    printf '%s\n' "$line" > "$tmp"
    if [[ -e $path ]]; then
        backup=$(mktemp /private/etc/pam.d/.piano.XXXXXX)
        cp -p "$path" "$backup"
        cat "$backup" >> "$tmp"
        chmod "$(stat -f %Lp "$path")" "$tmp"
        chown "0:$(stat -f %g "$path")" "$tmp"
    else
        touch "$state/created"
        chmod 644 "$tmp"
    fi
    touch "$state/sudo_local"
    publish=1
    mv -f "$tmp" "$path"
    tmp=
fi
trap - EXIT HUP INT TERM
if [[ -n $backup ]]; then rm -f "$backup"; fi
