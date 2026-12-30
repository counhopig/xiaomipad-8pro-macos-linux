#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")/.."
# Exercise actual unprivileged file ownership even when CI starts as root.
if [[ $UID == 0 ]]; then
    if [[ $(uname) == Linux ]]; then
        exec runuser -u nobody -- /bin/bash tests/test_agent_package.sh
    fi
    exec sudo -u nobody /bin/bash tests/test_agent_package.sh
fi
source ./jobs.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
uid=$UID
uuid=12345678-1234-1234-1234-123456789ABC
label=org.unixnu.piano-fingerprint
state=$work/package
legacy_agent=$work/global.plist
daemon=$work/daemon.plist
mkdir "$state" "$work/Owner Home"
die() { echo "$*" >&2; exit 1; }
dscl() { echo "NFSHomeDirectory: $work/Owner Home"; }
dsmemberutil() { echo "$uuid"; }
other=$((uid + 1))
absent=$((uid + 2))
ps() { printf '%s\n' "$uid" "$other" "$other" "$absent"; }
launchctl() {
    case $1 in
        print) [[ $2 != gui/$absent/* ]] || return 113 ;;
        *) echo "$*" >> "$work/log" ;;
    esac
}
sudo() {
    [[ $1 == -n && $2 == -H && $3 == -u && $4 == "#$uid" ]] || exit 1
    shift 4
    "$@"
}
if [[ $(uname) == Linux ]]; then
    stat() { command stat -c %a "$3"; }
    export -f stat
fi
owner_home
[[ $agent == "$work/Owner Home/Library/LaunchAgents/$label.lock-agent.plist" ]]
# A failed marker write must leave nothing published or bootstrapped.
chmod 500 "$state"
if install_agent . 2>/dev/null; then exit 1; fi
chmod 700 "$state"
[[ ! -e $agent && ! -e $state/agent-installed && ! -e $work/log ]]
remove_jobs
[[ ! -e $agent ]]
# A publication conflict must never let uninstall claim an unrelated plist.
mkdir -p "${agent%/*}"
# Even an identical upstream plist can predate this interrupted install.
cp "$label.lock-agent.plist" "$agent"
status=0
( owner_agent() { exit 130; }; install_agent . ) || status=$?
[[ $status == 130 && -f $state/agent-installed ]]
remove_jobs
cmp "$agent" "$label.lock-agent.plist"
[[ ! -e $state/agent-installed ]]
if install_agent . 2>/dev/null; then exit 1; fi
[[ -f $state/agent-installed ]]
remove_jobs
[[ ! -e $state/agent-installed ]]
cmp "$agent" "$label.lock-agent.plist"
# An empty legacy marker is not proof, even for an empty preexisting file.
: > "$state/agent-installed"
: > "$agent"
remove_jobs
[[ -f $agent && ! -e $state/agent-installed ]]
rm "$agent" "$work/log"
# Retrying after either failure can now install and remove normally.
install_agent .
cmp "$agent" "$state/agent-installed"
grep -Eq '^<!-- Piano installation [a-fA-F0-9-]{36} -->$' "$agent"
sed '2d' "$agent" | cmp - "$label.lock-agent.plist"
cp "$agent" "$work/previous.plist"
[[ -O $agent && $(stat -f %Lp "$agent") == 600 && ! -e $legacy_agent ]]
grep -Fxq "bootstrap gui/$uid $agent" "$work/log"
if owner_agent install < "$label.lock-agent.plist" 2>/dev/null; then exit 1; fi
touch "$legacy_agent" "$daemon"
remove_jobs
[[ ! -e $agent && ! -e $legacy_agent && ! -e $daemon && ! -e $state/agent-installed ]]
grep -Fxq "bootout gui/$uid/$label.lock-agent" "$work/log"
[[ $(grep -Fxc "bootout gui/$other/$label.lock-agent" "$work/log") == 1 ]]
! grep -Fq "bootout gui/$absent/" "$work/log" || exit 1
grep -Fxq "bootout system/$label" "$work/log"
# Replacing the job with another installation's copy must invalidate cleanup.
install_agent .
cp "$work/previous.plist" "$agent"
remove_jobs
cmp "$agent" "$work/previous.plist"
rm "$agent"
ln -s "$work/untouched" "$agent"
if owner_agent install < "$label.lock-agent.plist" 2>/dev/null; then exit 1; fi
[[ -L $agent && ! -e $work/untouched ]]
# Legacy installations did not record a per-account job.
touch "$legacy_agent"
remove_jobs
[[ ! -e $legacy_agent && -L $agent ]]
# Never operate on a replacement account even if it has the same numeric UID.
touch "$state/agent-installed"
dsmemberutil() { echo "00000000-0000-0000-0000-000000000000"; }
if (remove_jobs) 2>/dev/null; then exit 1; fi
[[ -f $state/agent-installed && -L $agent ]]
echo 'PASS test_agent_package'
