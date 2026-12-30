#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
agent_helper=$(dirname "${BASH_SOURCE[0]}")/agent-package.sh
owner_home() {
    local user
    user=$(id -un "$uid") || die "Owner no longer exists."
    [[ $(dsmemberutil getuuid -u "$uid" | tr a-z A-Z) == "$uuid" ]] || die 'Owner UUID changed.'
    home=$(dscl . -read "/Users/$user" NFSHomeDirectory) || die "Owner home unavailable."
    [[ $home == "NFSHomeDirectory: /"* ]] || die 'Missing local home.'
    home=${home#NFSHomeDirectory: }
    agent=$home/Library/LaunchAgents/$label.lock-agent.plist
}
owner_agent() {
    # Pass trusted code as an argument so the account needs no access to staging.
    local script
    script=$(cat "$agent_helper") || return 1
    sudo -n -H -u "#$uid" /bin/bash -c "$script" \
        piano-agent "$1" "$uid" "$home" "$label.lock-agent.plist"
}
install_agent() {
    # Keep the exact bytes we intend to publish, including a fresh XML comment.
    # An interrupted install cannot claim even an otherwise identical older job.
    local marker=$state/agent-installed token
    [[ ! -e $marker && ! -L $marker ]] || return 1
    token=$(uuidgen) || return 1
    [[ $token =~ ^[a-fA-F0-9-]{36}$ ]] || return 1
    if ! awk -v id="$token" '{ print } NR == 1 { print "<!-- Piano installation " id " -->" }' \
            "$1/${agent##*/}" > "$marker"; then
        rm -f "$marker"
        return 1
    fi
    # The helper can fail after linking the plist. Rollback needs the exact bytes.
    owner_agent install < "$marker" || return 1
    sudo -n -H -u "#$uid" launchctl bootstrap "gui/$uid" "$agent"
}
remove_agent() {
    local marker=$state/agent-installed
    owner_home
    # Old empty markers and incomplete writes prove no ownership.
    if ! grep -Eq '^<!-- Piano installation [a-fA-F0-9-]{36} -->$' "$marker"; then
        echo "No installation identifier. Preserving any existing LaunchAgent." >&2
        return 0
    fi
    owner_agent remove < "$marker"
}
job_absent() {
    # launchctl print returns 113 for a missing service. Other errors are ambiguous.
    local status=0
    launchctl print "$1" >/dev/null 2>&1 || status=$?
    [[ $status == 113 ]]
}
stop_job() {
    job_absent "$1" || launchctl bootout "$1"
}
remove_jobs() {
    local candidate domains failed=0
    # Remove auto-load sources before enumerating even fast-user-switched sessions.
    rm -f "$legacy_agent"
    if [[ -f $state/agent-installed ]]; then
        if (remove_agent); then
            rm "$state/agent-installed"
        else
            failed=1
        fi
    fi
    domains=$( { echo "$uid"; ps -axo uid=; } | awk 'NF == 1 && $1 ~ /^[0-9]+$/ {print $1}' | sort -un)
    for candidate in $domains; do
        # Process owners include accounts without an Aqua domain.
        launchctl print "gui/$candidate" >/dev/null 2>&1 || case $? in
            3|125) continue ;; # No such process or unsupported GUI domain.
        esac
        stop_job "gui/$candidate/$label.lock-agent" || failed=1
    done
    stop_job "system/$label" || die "Could not unload the system job. Rerun uninstall."
    rm -f "$daemon"
    (( failed == 0 )) || die "Could not fully remove the Aqua job. Check the owner and rerun uninstall."
}
