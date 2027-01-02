#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Shared Data directories (/usr/local/bin, /Applications, ...) hold only links to the project image, which a new boot bundle
# replaces as a whole; keep them to the image's list (OLD<tab>NEW, paths without the leading slash). On the running system, the
# jobs that do harm on this tablet (the image's disabled-jobs) stay disabled in launchd's overrides, which only a new install
# seeds: a job that is loaded but cannot start keeps its clients waiting on its services instead of failing their lookups. The
# list as last applied is kept on the Data volume, so that a job a later image no longer lists is enabled again. And
# bluetoothd's scan enhancements stay on: with them off (as 0.11.0 seeded) Classic inquiry and pairing fail. Screen Sharing's
# High Performance mode needs an HEVC 4:4:4 encoder and the video encoder does Main and Main 10 only; with
# preventHighPerformanceConnections set, screensharingd leaves High Performance out of what it offers viewers, which then
# connect in Standard mode.
set -u
list=${1:-/opt/piano/share/relocated}
root=${2:-}
jobs=/opt/piano/share/disabled-jobs
applied=/private/var/db/piano-disabled-jobs
tab=$(printf '\t')
rotate_log() (
    # launchd keeps both streams open for append. Preserve the live inode.
    log=/private/var/log/piano-project-links.log
    # Leave both logs intact if the legacy staging name is a symlink.
    [ ! -L "$log.new" ] && [ ! -L "$log" ] && [ -f "$log" ] || exit 0
    [ ! -L "$log.1" ] && [ ! -d "$log.1" ] || exit 0
    [ "$(/usr/bin/wc -c < "$log")" -ge 1048576 ] || exit 0
    tmp=$(/usr/bin/mktemp "$log.XXXXXXXX") || exit 1
    trap '/bin/rm -f "$tmp"' EXIT
    /usr/bin/tail -c 1048576 "$log" > "$tmp" &&
        [ "$(/usr/bin/wc -c < "$tmp")" -eq 1048576 ] &&
        /bin/mv -f "$tmp" "$log.1" &&
        [ ! -L "$log" ] && [ -f "$log" ] && true > "$log"
)
[ -n "$root" ] || rotate_log || :

# Isolate failed writes from subsequent shell redirections on macOS sh, even under set -e.
say() { /usr/bin/printf 'project-links: %s\n' "$*" || :; }

while IFS="$tab" read -r old new; do
    [ -n "$old" ] && [ -n "$new" ] || continue
    entry=$root/$old
    if [ -L "$entry" ]; then
        target=$(/usr/bin/readlink "$entry") || continue
        [ "$target" != "/$new" ] || continue
        case $target in /opt/piano/* | /opt/erhai/*) ;; *) continue ;; esac
        /bin/rm -f "$entry" || continue
    elif [ -e "$entry" ]; then
        continue
    fi
    /bin/mkdir -p "$root/$(/usr/bin/dirname "$old")" && /bin/ln -s "/$new" "$entry" &&
        say "/$old -> /$new"
done < "$list"
# A link to a program that a newer image no longer has.
for entry in "$root"/usr/local/bin/* "$root"/Applications/* "$root/Library/Input Methods"/*; do
    [ -L "$entry" ] || continue
    target=$(/usr/bin/readlink "$entry") || continue
    case $target in
    /opt/piano/* | /opt/erhai/*)
        [ -e "$root$target" ] || { /bin/rm -f "$entry" && say "removed $entry"; } ;;
    esac
done
rc=/private/etc/rc.server
if [ -z "$root" ] && [ -f "$rc" ] && [ ! -L "$rc" ]; then
    # Compare the whole seed, including trailing newlines. An administrator can extend the same startup script.
    seed_header() {
        printf '%s\n' '#!/bin/sh' '# SPDX-License-Identifier: BSD-2-Clause-Patent' 'set -eu' || return 1
    }
    # These strings only identify unmodified scripts on an older Data volume. Never run the old installer.
    legacy_seed() {
        seed_header || return 1
        case $3 in
        install | guarded)
            printf '%s\n' 'src=/private/var/ngpu/install/NativeAdrenoMetal.bundle' 'dst=/Library/GPUBundles/NativeAdrenoMetal.bundle'
            if [ "$3" = install ]; then
                printf '%s\n' '/usr/bin/ditto "$src" "$dst"'
            else
                printf '%s\n' 'if [ -d "$src" ] && [ ! -f "$dst/Contents/MacOS/NativeAdrenoMetal" ]; then' \
                    '    /usr/bin/ditto "$src" "$dst"' 'fi'
            fi
            ;;
        esac
        printf 'exec /bin/sh %s --watch%s </dev/null >/dev/console 2>&1\n' "$1" "$2"
    }
    matches() { legacy_seed "$@" | /usr/bin/cmp -s - "$rc"; }
    current_seed() {
        seed_header || return 1
        printf '%s\n' 'exec /bin/sh /opt/piano/libexec/piano-state.sh --watch </dev/null >/dev/console 2>&1'
    }
    piano=/opt/piano/libexec/piano-state.sh
    reporter=/opt/erhai/libexec/erhai-state.sh
    script=/Library/Scripts/erhai-state.sh
    if matches "$reporter" '' watch || matches "$reporter" ' --start-gpu' gpu ||
        matches "$reporter" ' --start-gpu' guarded || matches "$script" ' --start-gpu' guarded ||
        matches "$script" ' --start-gpu' install || matches "$piano" ' --start-gpu' gpu ||
        matches "$piano" ' --start-gpu' guarded || matches "$piano" ' --start-gpu' install; then
        if tmp=$(/usr/bin/mktemp "$rc.XXXXXX"); then
            if current_seed > "$tmp" && /bin/chmod 0755 "$tmp" && /bin/mv -f "$tmp" "$rc"; then
                say "migrated $rc"
            else
                /bin/rm -f "$tmp"
            fi
        fi
    fi
fi
[ -z "$root" ] || exit 0
# Enforce disabled-jobs and hardware defaults before the one-time-per-build Data template sync so harmful daemons cannot
# race with login while the template copies. The list's labels without its comments; gui/ ones apply to every account's session.
listed=" $(/usr/bin/sed -e 's/#.*//' "$jobs" | /usr/bin/tr -s '[:space:]' ' ') "
uids=
for home in /Users/*; do
    uid=$(/usr/bin/stat -f %u "$home" 2>/dev/null) && [ "$uid" -ge 501 ] && uids="$uids $uid"
done
targets() {
    case $1 in
    gui/*) for uid in $uids; do printf 'gui/%s/%s\n' "$uid" "${1#gui/}"; done ;;
    *) printf 'system/%s\n' "$1" ;;
    esac
}
# An account's session reads its overrides from disabled.<uid>.plist when launchd creates the session, and launchctl can only
# change the overrides of a session that exists. So a gui/ entry is written into that file (as a new install's seed writes
# it), and given to launchd as well when the session is already up.
db=/private/var/db/com.apple.xpc.launchd
override() {
    target=$1 state=$2 domain=${1%/*} label=${1##*/}
    case $(/bin/launchctl print-disabled "$domain" 2>/dev/null) in
    *"\"$label\" => $state"*) return 1 ;;
    esac
    case $domain in
    gui/*)
        file=$db/disabled.${domain#gui/}.plist
        value=true; [ "$state" = disabled ] || value=false
        case $(/usr/libexec/PlistBuddy -c "Print :$label" "$file" 2>/dev/null) in
        "$value") /bin/launchctl print "$domain" >/dev/null 2>&1 || return 1 ;;
        true | false) /usr/libexec/PlistBuddy -c "Set :$label $value" "$file" ;;
        *) /usr/libexec/PlistBuddy -c "Add :$label bool $value" "$file" >/dev/null ;;
        esac
        /bin/launchctl print "$domain" >/dev/null 2>&1 || return 0
        ;;
    esac
    /bin/launchctl "${state%d}" "$target"
}
# Only jobs that this list disabled: launchd's overrides also hold the user's choices (Remote Login, Screen Sharing, ...).
[ -f "$applied" ] && for job in $(/bin/cat "$applied"); do
    case $listed in *" $job "*) continue ;; esac
    for target in $(targets "$job"); do
        override "$target" enabled && say "enabled $target"
    done
done
for job in $listed; do
    for target in $(targets "$job"); do
        override "$target" disabled && say "disabled $target"
        state=$(/bin/launchctl print "$target" 2>/dev/null) || continue
        # Stopping a running watchdogd panics the kernel, so let it go at the next boot;
        # other harmful jobs (mobileactivationd, modelcatalogd, ...) are booted out right away.
        case $target in
        system/com.apple.watchdogd)
            case $state in
            *"state = running"*) continue ;;
            esac
            ;;
        esac
        /bin/launchctl bootout "$target" && say "removed $target"
    done
done
echo $listed > "$applied.new" && /bin/mv -f "$applied.new" "$applied"
# ManagedClient clears managed preferences at boot. Publish before setting
# uchg since Darwin can reject renaming an immutable file (26C62 Ruby 2.6).
managed_policy() (
    /usr/bin/ruby --disable-gems - "$@" <<'RUBY'
require 'fiddle'
path, action, *keys = ARGV
legacy = nil
if keys.empty?
  policy = '<plist version="1.0"><dict><key>SkipSetupItems</key><array><string>All</string></array></dict></plist>' + "\n"
else
  # Match seed_settings.py including key order and the blank line. This
  # distinguishes ordinary XML serializers without relying on XML comments.
  entries = keys.map { |key| "\t<key>#{key}</key>\n\t<false/>\n" }.join
  policy = <<~XML
    <?xml version="1.0" encoding="UTF-8"?>
    <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
    <plist version="1.0">
    <dict>

    #{entries}</dict>
    </plist>
  XML
  # ESP-only upgrades can retain the exact RC2 seed on Data.
  legacy = '<plist version="1.0"><dict><!-- piano -->' + entries.delete("\t\n") + "</dict></plist>\n"
end
# Darwin sys/stdio.h and sys/stat.h
RENAME_EXCL = 0x04
UF_IMMUTABLE = 0x02
int = Fiddle::TYPE_INT
ptr = Fiddle::TYPE_VOIDP
publish = Fiddle::Function.new(Fiddle::Handle::DEFAULT['renamex_np'], [ptr, ptr, int], int)
lock = Fiddle::Function.new(Fiddle::Handle::DEFAULT['fchflags'], [int, int], int)

# Darwin sys/attr.h: ATTR_BIT_MAP_COUNT, ATTR_CMN_FLAGS. Read flags on
# the same descriptor so toggling uchg preserves unrelated flags.
signature = [int, ptr, ptr, Fiddle::TYPE_SIZE_T, Fiddle::TYPE_LONG]
getattr = Fiddle::Function.new(Fiddle::Handle::DEFAULT['fgetattrlist'], signature, int)

def verified(file, original, policy)
  st = file.stat
  return false unless st.file? && st.dev == original.dev && st.ino == original.ino
  file.rewind
  return false unless file.read(policy.bytesize + 1) == policy
  st = file.stat
  st.uid == 0 && st.nlink == 1 && (st.mode & 07777) == 0644 && st.size == policy.bytesize
end

loop do
  begin
    original = File.lstat(path)
    exit unless original.file?
  rescue Errno::ENOENT
    exit if action == 'remove'
    # Publish without replacing a concurrent policy or leaving a second hard
    # link behind on interruption. A failed fchflags can be retried next boot.
    staged = "#{path}.#{$$}.#{rand(1 << 64)}"
    File.open(staged, File::WRONLY | File::CREAT | File::EXCL | File::NOFOLLOW, 0644) do |tmp|
      begin
        tmp.chown(0, 0)
        tmp.chmod(0644)
        raise IOError unless tmp.write(policy) == policy.bytesize
        tmp.fsync
        original = tmp.stat
        unless publish.call(staged, path, RENAME_EXCL).zero?
          raise SystemCallError.new('renamex_np', Fiddle.last_error)
        end
      ensure
        File.unlink(staged) if File.identical?(tmp, staged)
      end
    end
  end

  File.open(path, File::RDONLY | File::NOFOLLOW | File::NONBLOCK) do |file|
    expected = [policy, legacy].compact.find { |candidate| verified(file, original, candidate) }
    exit unless expected
    attrs = [5, 0, 0x00040000, 0, 0, 0, 0].pack('S2L5')
    result = [0, 0].pack('L2')
    unless getattr.call(file.fileno, attrs, result, result.bytesize, 0).zero?
      raise SystemCallError.new('fgetattrlist', Fiddle.last_error)
    end
    size, flags = result.unpack('L2')
    raise IOError unless size == result.bytesize
    remove = action == 'remove' || expected == legacy
    wanted = remove ? flags & ~UF_IMMUTABLE : flags | UF_IMMUTABLE
    exit unless verified(file, original, expected)
    unless wanted == flags || lock.call(file.fileno, wanted).zero?
      raise SystemCallError.new('fchflags', Fiddle.last_error)
    end
    # An in-place writer could change the same inode before uchg took effect.
    if !remove && wanted != flags
      begin
        raise IOError, 'policy changed during lock' unless verified(file, original, policy)
      rescue StandardError
        unless lock.call(file.fileno, flags).zero?
          raise SystemCallError.new('fchflags rollback', Fiddle.last_error)
        end
        raise
      end
    end
    exit unless remove

    # Recheck after moving into a private directory. Restore a raced
    # replacement exclusively, retaining its path if another writer wins.
    stage = "#{File.dirname(path)}/.piano.#{$$}.#{rand(1 << 64)}"
    Dir.mkdir(stage, 0700)
    saved = "#{stage}/policy"
    begin
      File.rename(path, saved)
      moved = File.lstat(saved)
      if moved.dev == original.dev && moved.ino == original.ino && verified(file, original, expected)
        File.unlink(saved)
      else
        raise "policy retained at #{saved}" unless publish.call(saved, path, RENAME_EXCL).zero?
        exit
      end
    ensure
      Dir.rmdir(stage) unless File.exist?(saved) || File.symlink?(saved)
    end
    exit if action == 'remove'
    # Only a successfully removed legacy seed needs a new publication.
    legacy = nil
  end
end
RUBY
)
install_setup_pages() (
    pages='/Library/Managed Preferences/com.apple.SetupAssistant.managed.plist'
    /bin/mkdir -p "${pages%/*}" && managed_policy "$pages" install
)
[ ! -e /private/var/db/.AppleSetupDone ] || install_setup_pages ||
    say "could not retain Setup Assistant preferences" >&2

# ESP-only updates keep Data, including older seed_settings.py defaults. Apple OTA cannot boot our pinned kernel.
disable_macos_updates() (
    allow=/private/var/db/piano-allow-macos-updates
    managed='/Library/Managed Preferences/com.apple.SoftwareUpdate.plist'
    keys='AutomaticDownload AutomaticallyInstallMacOSUpdates ConfigDataInstall CriticalUpdateInstall SplatEnabled'
    valid_plist() {
        [ -f "$1" ] && /usr/bin/plutil -lint "$1" >/dev/null
    }
    manage_policy() (
        dir=${managed%/*}
        [ ! -L "$dir" ] && [ ! -L "$managed" ] || exit 1
        [ ! -e "$managed" ] || valid_plist "$managed" || exit 1
        action=install
        if [ -e "$allow" ]; then
            [ -e "$managed" ] || exit 0
            action=remove
        else
            /bin/mkdir -p "$dir" || exit 1
        fi
        # 26C62 removes AutomaticCheckEnabled from ordinary defaults.
        managed_policy "$managed" "$action" AutomaticCheckEnabled $keys
    )
    manage_policy || say "could not apply Software Update policy" >&2
    [ ! -e "$allow" ] || exit 0
    domain=/Library/Preferences/com.apple.SoftwareUpdate
    file=$domain.plist
    writable_preferences() {
        [ -d "${domain%/*}" ] && [ -w "${domain%/*}" ] && [ ! -L "$file" ] || return 1
        [ ! -e "$file" ] || { [ -w "$file" ] && valid_plist "$file"; }
    }
    writable_preferences || {
        say "invalid or inaccessible Software Update preferences: $file" >&2
        exit 0
    }
    for key in $keys; do
        [ "$(/usr/bin/plutil -extract "$key" raw -expect bool -o - "$file" 2>/dev/null)" = false ] ||
            /usr/bin/defaults write "$domain" "$key" -bool false || say "could not disable $key" >&2
    done
)
disable_macos_updates

# Use a successful parse of the entire dictionary. A failed defaults lookup
# can report a missing key even when the file was inaccessible or malformed.
airdrop_missing() {
    if [ ! -e "$1" ]; then
        # A failed shell test alone cannot distinguish ENOENT from EACCES/EIO.
        /usr/bin/perl -e 'exit(!lstat($ARGV[0]) && $!{ENOENT} ? 0 : 1)' "$1"
        return
    fi
    [ -f "$1" ] && [ ! -L "$1" ] && [ -r "$1" ] || return 1
    xml=$(/usr/bin/plutil -convert xml1 -o - -- "$1" 2>&1) || return 1
    missing=$(printf '%s\n' "$xml" | /usr/bin/xmllint --nonet --xpath 'count(/plist/dict[not(key="PINPairingAirDrop")])' - 2>&1) ||
        return 1
    [ "$missing" = 1 ]
}
airdrop=/Library/Preferences/com.apple.Sharing
if airdrop_missing "$airdrop.plist"; then
    /usr/bin/defaults write "$airdrop" PINPairingAirDrop -bool false &&
        say "$airdrop PINPairingAirDrop"
fi
bt=/Library/Preferences/com.apple.MobileBluetooth.debug
/usr/bin/defaults read "$bt" ScanEnhancements 2>/dev/null | /usr/bin/grep -q DisableScanEnhancements &&
    /usr/bin/defaults delete "$bt" ScanEnhancements && say "$bt ScanEnhancements removed"
ss=/Library/Preferences/com.apple.ScreenSharingServer
/usr/bin/defaults read "$ss" hostSettings 2>/dev/null | /usr/bin/grep -q 'preventHighPerformanceConnections = 1;' ||
    { /usr/bin/defaults write "$ss" hostSettings -dict-add preventHighPerformanceConnections -bool true &&
        say "$ss preventHighPerformanceConnections"; }
# AVConference mirroring selects 4:4:4, which the encoder cannot supply. Select the
# 4:2:0 path and request a standard H.264 session to avoid the Apple-only HEVC encoder.
airplay=/Library/Preferences/com.apple.airplay
[ "$(/usr/bin/defaults read "$airplay" senderSupports4k60444 2>/dev/null)" = 0 ] ||
    { /usr/bin/defaults write "$airplay" senderSupports4k60444 -int 0 && say "$airplay senderSupports4k60444"; }
[ "$(/usr/bin/defaults read "$airplay" AVConferenceBasedScreenMirroring 2>/dev/null)" = 0 ] ||
    { /usr/bin/defaults write "$airplay" AVConferenceBasedScreenMirroring -int 0 &&
        say "$airplay AVConferenceBasedScreenMirroring"; }
coremedia=/Library/Preferences/com.apple.coremedia
[ "$(/usr/bin/defaults read "$coremedia" wirelessdisplay_encoder_codec_type 2>/dev/null)" = avc1 ] ||
    { /usr/bin/defaults write "$coremedia" wirelessdisplay_encoder_codec_type -string avc1 &&
        say "$coremedia wirelessdisplay_encoder_codec_type"; }
# Apple's template of the Data volume, which the System volume carries: an installation fills a new Data volume from it
# (image/data-template.sh), and an update that replaced the System volume brings its own. Once for each system build, the
# Data volume follows it. What System Integrity Protection keeps for Apple's installers alone (a template path that
# rootless.conf gives no owner, less the paths in it that it gives a service or leaves open) becomes the template's: new
# entries added, changed ones replaced, those the template no longer has removed. Everywhere else only what the Data volume has
# no entry for is copied in, and every firmlink gets its target; what is there stays.
build=$(/usr/bin/sw_vers -buildVersion)
stamp=/private/var/db/piano-data-template
data=/System/Volumes/Data
template=/System/Library/Templates/Data
nl='
'
if [ -n "$build" ] && [ "$(/bin/cat "$stamp" 2>/dev/null)" != "$build" ]; then
    # Stage additions on Data so a short copy cannot leave an entry that the next boot skips.
    set -e
    work=$(/usr/bin/mktemp -d "$stamp.XXXXXX")
    trap '/bin/rm -rf "$work"' EXIT
    apple= others=
    while IFS= read -r line; do
        path=${line##*"$tab"}
        case $line in '#'*) continue ;; esac
        case $path in "$template"/*) ;; *) continue ;; esac
        if [ -z "${line%%"$tab"*}" ]; then apple=$apple${path#"$template"/}$nl; else others=$others${path#"$template"/}$nl; fi
    done < /System/Library/Sandbox/rootless.conf
    # Whether a template path is one that rootless.conf leaves to a service or open; whether such a path is below it.
    claimed() { printf '%s' "$others" | { while IFS= read -r other; do [ "$other" = "$1" ] && exit 0; done; exit 1; }; }
    holds() { printf '%s' "$others" | { while IFS= read -r other; do case $other in "$1"/*) exit 0 ;; esac; done; exit 1; }; }
    mirror() (
        if holds "$1"; then
            for dir in "$template/$1" "$data/$1"; do
                if [ -d "$dir" ]; then (cd "$dir" && /bin/ls -A); fi
            done > "$work/list"
            /usr/bin/sort -u "$work/list" > "$work/children"
            # Each recursive call needs its own open list.
            {
                /bin/rm "$work/children"
                while IFS= read -r child; do
                    if ! claimed "$1/$child"; then mirror "$1/$child"; fi
                done
            } < "$work/children"
            exit 0
        fi
        if [ ! -e "$template/$1" ] && [ ! -L "$template/$1" ]; then
            /bin/rm -rf "$data/$1"
            say "removed /$1"
            exit 0
        fi
        if [ -d "$data/$1" ] && [ ! -L "$data/$1" ] && [ -d "$template/$1" ] && [ ! -L "$template/$1" ]; then
            (cd "$data/$1" && /usr/bin/find . -depth -print) > "$work/list"
            while IFS= read -r entry; do
                if [ ! -e "$template/$1/$entry" ] && [ ! -L "$template/$1/$entry" ]; then
                    /bin/rm -rf "$data/$1/$entry"
                    say "removed /$1/${entry#./}"
                fi
            done < "$work/list"
        else
            /bin/rm -rf "$data/$1"
        fi
        if [ -L "$template/$1" ]; then
            target=$(/usr/bin/readlink "$template/$1")
            /bin/ln -s "$target" "$data/$1"
        else
            /usr/bin/ditto "$template/$1" "$data/$1"
        fi
        say "/$1 follows the system"
    )
    printf '%s' "$apple" > "$work/list-apple"
    while IFS= read -r path; do
        if [ -e "$template/$path" ] || [ -L "$template/$path" ]; then mirror "$path"; fi
    done < "$work/list-apple"
    (cd "$template" && /usr/bin/find . -print) > "$work/list"
    /bin/mkdir "$work/add"
    while IFS= read -r path; do
        if [ ! -e "$data/$path" ] && [ ! -L "$data/$path" ]; then
            # Move into the parent so a concurrently created directory cannot become the destination directory.
            staged=$work/add/${path##*/}
            /bin/cp -Rp "$template/$path" "$staged"
            /bin/mv -n "$staged" "$data/${path%/*}/"
            if [ -e "$staged" ] || [ -L "$staged" ]; then
                say "move skipped for ${path#.}" >&2
                exit 1
            fi
            say "added ${path#.}"
        fi
    done < "$work/list"
    while IFS="$tab" read -r source target; do
        if [ -n "$target" ] && [ ! -e "$data/$target" ]; then
            /bin/mkdir -p "$data/$target"
            say "added /$target"
        fi
    done < /usr/share/firmlinks
    printf '%s\n' "$build" > "$work/build"
    /bin/mv -f "$work/build" "$stamp"
fi
