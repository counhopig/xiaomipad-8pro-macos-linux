#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Shared by install.sh and uninstall.sh. Require a trusted, local staging tree.
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 077
die() { echo "$*" >&2; exit 1; }
[[ $(uname) == Darwin && $EUID == 0 ]] || die 'Run as root on macOS.'
base=/private/var/piano/fingerprint
label=org.unixnu.piano-fingerprint
daemon=/Library/LaunchDaemons/$label.plist
legacy_agent=/Library/LaunchAgents/$label.lock-agent.plist
line="auth sufficient $base/bin/pam_piano_fp.so"
products=(piano_fpd piano-fp-cli piano_lock_agent pam_piano_fp.so)
state=$base/package
tmp=
trap 'if [[ -n $tmp ]]; then rm -f "$tmp"; fi' EXIT
safe() {
    local mode
    [[ ! -L $1 && $(stat -f %u "$1") == 0 ]] || die "Unsafe owner or link at $1"
    mode=$(stat -f %Lp "$1")
    (( (8#$mode & 022) == 0 )) || die "Unsafe permissions at $1"
}
directory() {
    if [[ ! -e $1 && ! -L $1 ]]; then mkdir -m "$2" "$1"; fi
    safe "$1"
    [[ -d $1 ]] || die "Expected directory at $1"
    if [[ $2 == 700 ]]; then
        [[ $(stat -f %Lp "$1") == 700 ]] || die "Private directory must be mode 0700: $1"
    fi
}
regular() {
    safe "$1"
    [[ -f $1 && $(stat -f %l "$1") == 1 ]] || die "Unsafe file at $1"
}
safe /private/var
safe /private/etc/pam.d
safe /Library/LaunchAgents
safe /Library/LaunchDaemons

source "$(dirname "$0")/jobs.sh"
