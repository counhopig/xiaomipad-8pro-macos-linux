#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run only as the configured account. Never write into a user's home as root.
set -euo pipefail
umask 077
operation=$1
uid=$2
home=$3
name=$4
[[ $UID == "$uid" && $EUID == "$uid" && $uid -ge 500 && $home == /* ]]
for dir in "$home" "$home/Library" "$home/Library/LaunchAgents"; do
    [[ ! -L $dir ]]
    if [[ ! -e $dir ]]; then
        if [[ $operation == remove ]]; then exit 0; fi
        [[ $dir != "$home" ]]
        mkdir -m 700 "$dir"
    fi
    [[ -d $dir && -O $dir ]]
    mode=$(stat -f %Lp "$dir")
    (( (8#$mode & 022) == 0 ))
done
path=$dir/$name
case $operation in
    install)
        # Publish only the complete file, without replacing an existing job.
        tmp=$(mktemp "$dir/.piano.XXXXXX")
        trap 'rm -f "$tmp"' EXIT
        cat > "$tmp"
        chmod 600 "$tmp"
        [[ ! -e $path && ! -L $path ]]
        ln "$tmp" "$path"
        ;;
    remove)
        if [[ -e $path || -L $path ]]; then
            [[ -f $path && ! -L $path && -O $path ]]
            # The root-owned marker arrives on stdin. Never remove a different job.
            if cmp -s "$path" -; then
                rm "$path"
            else
                result=$?
                [[ $result == 1 ]] || exit "$result"
                echo "Preserving unrelated or changed LaunchAgent: $path" >&2
            fi
        fi
        ;;
    *) exit 1 ;;
esac
