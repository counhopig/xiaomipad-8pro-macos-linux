#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu
source "$(dirname "$0")/package.sh"
safe /private/var/piano
safe "$base"
safe "$state"
regular "$base/owner"
read -r uid uuid < "$base/owner"
[[ $uid =~ ^[0-9]+$ ]] || die 'Invalid owner.'
for name in sudo_local screensaver screensaver_new; do
    [[ -f $state/$name ]] || continue
    path=/private/etc/pam.d/$name
    if [[ -e $path || -L $path ]]; then
        regular "$path"
        if [[ $(head -n 1 "$path") == "$line" ]]; then
            tmp=$(mktemp /private/etc/pam.d/.piano.XXXXXX)
            tail -n +2 "$path" > "$tmp"
            if [[ $name == sudo_local && -f $state/created && ! -s $tmp ]]; then
                rm "$tmp" "$path"
            else
                chmod "$(stat -f %Lp "$path")" "$tmp"
                chown "0:$(stat -f %g "$path")" "$tmp"
                mv -f "$tmp" "$path"
            fi
            tmp=
        elif grep -Fq pam_piano_fp.so "$path"; then
            die "PAM entry moved. Remove only the piano entry in $path and rerun."
        fi
    fi
    rm "$state/$name"
done
remove_jobs
if [[ -d $base/bin ]]; then
    safe "$base/bin"
    rm -f "$base/bin/agent-owner"
    for name in "${products[@]}"; do rm -f "$base/bin/$name"; done
    rmdir "$base/bin"
fi
rm -f "$state/created"
rmdir "$state"
echo "Private inputs, owner and enrollment state retained in $base."
