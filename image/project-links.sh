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
    su_applied=/private/var/db/piano-macos-update-jobs
    su_domain=com.apple.softwareupdated
    su_agent=com.apple.SoftwareUpdateNotificationManager
    keys='AutomaticDownload AutomaticallyInstallMacOSUpdates ConfigDataInstall CriticalUpdateInstall SplatEnabled'
    stale_keys='RecommendedUpdates LastUpdatesAvailable LastRecommendedUpdatesAvailable LastRecommendedMajorOSBundleIdentifier'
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
    su_valid_target() {
        case $1 in
        "system/$su_domain") return 0 ;;
        gui/*/"$su_agent")
            u=${1#gui/}; u=${u%/*}
            case $u in '' | *[!0-9]*) return 1 ;; esac
            [ "$u" -ge 501 ]
            ;;
        *) return 1 ;;
        esac
    }
    su_write_marker() {
        [ ! -L "$su_applied" ] || return 1
        [ -n "$1" ] || { [ ! -e "$su_applied" ] || /bin/rm -f "$su_applied"; return; }
        [ -f "$su_applied" ] && [ "$(/bin/cat "$su_applied" 2>/dev/null)" = "$1" ] && return 0
        tmp=$(/usr/bin/mktemp "$su_applied.XXXXXX") || return 1
        printf '%s\n' "$1" > "$tmp" && /bin/chmod 0644 "$tmp" && /bin/mv -f "$tmp" "$su_applied" && return 0
        /bin/rm -f "$tmp"
        return 1
    }
    su_plist_state() {
        f=$1 label=$2
        [ ! -L "$f" ] || return 2
        [ -e "$f" ] || return 3
        val=$(/usr/libexec/PlistBuddy -c "Print :$label" "$f" 2>&1) || {
            case $val in *"Does Not Exist"*) return 3 ;; *) return 2 ;; esac
        }
        case $val in true) return 0 ;; false) return 1 ;; *) return 2 ;; esac
    }
    su_plist_set() {
        f=$1 label=$2 rc=$3
        if [ "$rc" -eq 1 ]; then
            /usr/libexec/PlistBuddy -c "Set :$label true" "$f" >/dev/null 2>&1
        elif [ "$rc" -eq 3 ]; then
            /usr/libexec/PlistBuddy -c "Add :$label bool true" "$f" >/dev/null 2>&1
        else
            return 1
        fi
    }
    su_disable_target() {
        t=$1 domain=${1%/*} label=${1##*/}
        case $domain in
        gui/*)
            f=$db/disabled.${domain#gui/}.plist
            if /bin/launchctl print "$domain" >/dev/null 2>&1; then
                out=$(/bin/launchctl print-disabled "$domain" 2>/dev/null) || return 1
                case $out in *"\"$label\" => disabled"*) return 1 ;; esac
                /bin/launchctl disable "$t" >/dev/null 2>&1 || return 1
                rc=0; su_plist_state "$f" "$label" || rc=$?
                if [ "$rc" -eq 1 ] || [ "$rc" -eq 3 ]; then
                    su_plist_set "$f" "$label" "$rc" || say "could not persist $t" >&2
                fi
                return 0
            fi
            rc=0; su_plist_state "$f" "$label" || rc=$?
            su_plist_set "$f" "$label" "$rc"
            return
            ;;
        esac
        out=$(/bin/launchctl print-disabled "$domain" 2>/dev/null) || return 1
        case $out in *"\"$label\" => disabled"*) return 1 ;; esac
        /bin/launchctl disable "$t" >/dev/null 2>&1
    }
    su_enable_target() {
        t=$1 domain=${1%/*} label=${1##*/} changed=0
        case $domain in
        gui/*)
            f=$db/disabled.${domain#gui/}.plist
            rc=0; su_plist_state "$f" "$label" || rc=$?
            case $rc in
            0) /usr/libexec/PlistBuddy -c "Set :$label false" "$f" >/dev/null 2>&1 || return 1; changed=1 ;;
            2) return 1 ;;
            esac
            /bin/launchctl print "$domain" >/dev/null 2>&1 || { [ "$changed" -eq 0 ] || say "enabled $t"; return 0; }
            ;;
        esac
        out=$(/bin/launchctl print-disabled "$domain" 2>/dev/null) || return 1
        case $out in
        *"\"$label\" => disabled"*) /bin/launchctl enable "$t" >/dev/null 2>&1 || return 1; changed=1 ;;
        esac
        [ "$changed" -eq 0 ] || say "enabled $t"
    }
    manage_su_jobs() {
        if [ -e "$allow" ]; then
            [ -f "$su_applied" ] && [ ! -L "$su_applied" ] || return 0
            keep=
            set -f
            for target in $(/bin/cat "$su_applied" 2>/dev/null); do
                su_valid_target "$target" || continue
                su_enable_target "$target" || { say "could not enable $target" >&2; keep="${keep:+$keep }$target"; }
            done
            set +f
            su_write_marker "$keep" || say "could not update $su_applied" >&2
            return 0
        fi
        recorded= owned= seen=
        [ -f "$su_applied" ] && [ ! -L "$su_applied" ] && recorded=" $(/bin/cat "$su_applied" 2>/dev/null) "
        for target in "system/$su_domain" $(for uid in $uids; do printf 'gui/%s/%s\n' "$uid" "$su_agent"; done); do
            case " $seen " in *" $target "*) continue ;; esac
            seen="$seen $target"
            if su_disable_target "$target"; then
                say "disabled $target"
                owned="${owned:+$owned }$target"
            else
                case $recorded in *" $target "*) owned="${owned:+$owned }$target" ;; esac
            fi
            case " $owned " in
            *" $target "*)
                /bin/launchctl print "$target" >/dev/null 2>&1 &&
                    { /bin/launchctl bootout "$target" >/dev/null 2>&1 && say "removed $target" || :; }
                ;;
            esac
        done
        set -f
        for target in $recorded; do
            su_valid_target "$target" || continue
            case " $owned " in *" $target "*) ;; *) owned="${owned:+$owned }$target" ;; esac
        done
        set +f
        su_write_marker "$owned" || say "could not write $su_applied" >&2
    }
    clear_user_su_followup() (
        /usr/bin/ruby --disable-gems - /Users /usr/bin/sqlite3 /usr/libexec/PlistBuddy /usr/bin/plutil /bin/launchctl <<'RUBY'
require 'fiddle'
users_root, sqlite_bin, pb_bin, plutil_bin, launchctl_bin = ARGV
fchdir = Fiddle::Function.new(Fiddle::Handle::DEFAULT['fchdir'], [Fiddle::TYPE_INT], Fiddle::TYPE_INT)
SU_UID = 'com.apple.SoftwareUpdateServices.followup'
SU_CLIENT = 'com.apple.softwareupdate'
SU_PREF = 'com.apple.preferences.softwareupdate'
FOLLOWUP_PREF = 'com.apple.FollowUpSettings.FollowUpSettingsExtension'
IDENT = /\A[A-Za-z_][A-Za-z0-9_]*\z/
UID_COLS = %w[uuid unique_identifier unique_id uid identifier].freeze
SQL_TIMEOUT, USER_TIMEOUT, MAX_SQL_OUT, MAX_TABLES = 5.0, 8.0, 262_144, 256

def regular_owned?(name, owner_uid)
  st = File.lstat(name)
  st.file? && st.nlink == 1 && st.uid == owner_uid
rescue Errno::ENOENT
  nil
rescue SystemCallError
  false
end

def safe_db?(owner_uid)
  regular_owned?('items.db', owner_uid) == true &&
    %w[items.db-wal items.db-shm items.db-journal].none? { |s| regular_owned?(s, owner_uid) == false }
end

def step_into(name, owner_uid, fchdir)
  lst = File.lstat(name)
  return false unless lst.directory? && lst.uid == owner_uid
  File.open(name, File::RDONLY | File::NOFOLLOW | File::NONBLOCK) do |dir|
    st = dir.stat
    return false unless st.directory? && st.dev == lst.dev && st.ino == lst.ino && st.uid == owner_uid && fchdir.call(dir.fileno).zero?
  end
  true
rescue SystemCallError
  false
end

def reap_child(pid, deadline)
  loop do
    done, st = Process.waitpid2(pid, Process::WNOHANG)
    return st if done
    break if Process.clock_gettime(Process::CLOCK_MONOTONIC) >= deadline
    sleep 0.02
  end
  Process.kill('KILL', -pid) rescue nil
  Process.kill('KILL', pid) rescue nil
  limit = Process.clock_gettime(Process::CLOCK_MONOTONIC) + 1.0
  sleep 0.02 until (Process.waitpid2(pid, Process::WNOHANG) rescue true) || Process.clock_gettime(Process::CLOCK_MONOTONIC) >= limit
  nil
rescue Errno::ECHILD
  nil
end

def run_sql(sqlite_bin, sql, deadline)
  data, (in_r, in_w), (out_r, out_w), pid = sql.b, IO.pipe, IO.pipe, nil
  pid = Process.spawn(sqlite_bin, '-init', '/dev/null', '-batch', '-noheader', '-separator', '|', 'items.db',
                      in: in_r, out: out_w, err: File::NULL, pgroup: true)
  in_r.close; out_w.close
  pos, buf, wl, rl = 0, +''.b, (data.empty? ? (in_w.close; []) : [in_w]), [out_r]
  while !wl.empty? || !rl.empty?
    rem = deadline - Process.clock_gettime(Process::CLOCK_MONOTONIC)
    rd, wr = rem > 0 ? IO.select(rl, wl, nil, rem) : nil
    unless rd || wr
      warn 'project-links: sqlite3 timed out'
      return (reap_child(pid, 0); nil)
    end
    if wr && !wr.empty?
      begin
        pos += in_w.write_nonblock(data.byteslice(pos, 16_384))
        (in_w.close; wl = []) if pos >= data.bytesize
      rescue IO::WaitWritable
      rescue Errno::EPIPE, Errno::ECONNRESET
        in_w.close; wl = []
      end
    end
    if rd && !rd.empty?
      begin
        buf << out_r.read_nonblock(16_384)
        if buf.bytesize > MAX_SQL_OUT
          warn 'project-links: sqlite3 output limit exceeded'
          return (reap_child(pid, 0); nil)
        end
      rescue IO::WaitReadable
      rescue EOFError
        out_r.close; rl = []
      end
    end
  end
  st = reap_child(pid, deadline)
  st && st.success? ? buf : nil
rescue SystemCallError
  reap_child(pid, 0) if pid
  nil
ensure
  [in_r, in_w, out_r, out_w].each { |io| io.close if io && !io.closed? }
end

def clear_followup_db(sqlite_bin, owner_uid)
  return [0, -1] unless File.executable?(sqlite_bin) && safe_db?(owner_uid)
  deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + SQL_TIMEOUT
  hdr = ".bail on\nPRAGMA busy_timeout = 2000;\nPRAGMA trusted_schema = OFF;\n"
  info = run_sql(sqlite_bin, "#{hdr}PRAGMA query_only = ON;\nSELECT 'TBL', name FROM sqlite_master WHERE type = 'table' LIMIT #{MAX_TABLES + 1};\nSELECT 'BCOL';\nPRAGMA table_info(items);\nSELECT 'ECOL';\n", deadline)
  return [0, -1] unless info
  tables, cols, pk_cols, in_cols = [], {}, [], false
  info.each_line do |raw|
    line = raw.chomp
    next(in_cols = true) if line == 'BCOL'
    next(in_cols = false) if line == 'ECOL'
    if in_cols && (parts = line.split('|', -1)).length >= 6 && IDENT.match?(parts[1].to_s)
      cols[parts[1]] = parts[2].to_s
      pk_cols << parts[1] if parts[5].to_i > 0
    elsif line.start_with?('TBL|') && IDENT.match?(t = line.delete_prefix('TBL|'))
      tables << t
    end
  end
  return [0, -1] if tables.length > MAX_TABLES || !tables.include?('items') || !cols.key?('client_identifier')
  uid_cols = UID_COLS.select { |c| cols.key?(c) }
  uid_cols << 'id' if cols.key?('id') && cols['id'] !~ /\bINT(?:EGER)?\b/i
  return [0, -1] if uid_cols.empty?
  where = "client_identifier = '#{SU_CLIENT}' AND (" + uid_cols.map { |c| "\"#{c}\" = '#{SU_UID}'" }.join(' OR ') + ')'
  fk_sql = +"#{hdr}PRAGMA query_only = ON;\nSELECT 'CNT', count(*) FROM items WHERE #{where};\n"
  tables.each { |t| fk_sql << "SELECT 'BFK', '#{t}';\nPRAGMA foreign_key_list(\"#{t}\");\nSELECT 'EFK';\n" unless t.casecmp('items').zero? }
  meta = run_sql(sqlite_bin, fk_sql, deadline)
  return [0, -1] unless meta
  cnt, fks, fk_rows, cur = 0, [], Hash.new(0), nil
  meta.each_line do |raw|
    line = raw.chomp
    if line.start_with?('CNT|') then cnt = line.delete_prefix('CNT|').to_i
    elsif line.start_with?('BFK|') then cur = line.delete_prefix('BFK|')
    elsif line == 'EFK' then cur = nil
    elsif cur && (p = line.split('|', -1)).length >= 7 && p[2].to_s.casecmp('items').zero?
      fk_rows[[cur, p[0]]] += 1
      return [0, -1] if p[1].to_i > 0 || fk_rows[[cur, p[0]]] > 1
      next if %w[CASCADE SET\ NULL SET\ DEFAULT].include?(p[6].upcase)
      to_col = p[4].to_s.empty? && pk_cols.length == 1 ? pk_cols[0] : p[4].to_s
      return [0, -1] unless IDENT.match?(p[3].to_s) && IDENT.match?(to_col)
      fks << [cur, p[3], to_col]
    end
  end
  return [0, -1] unless cnt > 0 && safe_db?(owner_uid)
  del_sql = +"#{hdr}PRAGMA foreign_keys = ON;\nBEGIN IMMEDIATE;\n"
  fks.each { |t, from, to| del_sql << "DELETE FROM \"#{t}\" WHERE \"#{from}\" IN (SELECT \"#{to}\" FROM items WHERE #{where});\n" }
  del_sql << "DELETE FROM items WHERE #{where};\nSELECT 'RES', changes(), (SELECT count(*) FROM items);\nCOMMIT;\n"
  row = run_sql(sqlite_bin, del_sql, deadline)&.lines&.map(&:chomp)&.find { |l| l.start_with?('RES|') }
  return [0, -1] unless row
  _, d, r = row.split('|')
  [d.to_i, r.to_i]
end

def clear_pref_key(pb_bin, plist, key)
  system(pb_bin, '-c', "Print :AttentionPrefBundleIDs:#{key}", plist, out: File::NULL, err: File::NULL) &&
    system(pb_bin, '-c', "Delete :AttentionPrefBundleIDs:#{key}", plist, out: File::NULL, err: File::NULL)
end

exit 0 unless (File.lstat(users_root).directory? rescue false)
(Dir.children(users_root) rescue []).each do |entry|
  next if entry.start_with?('.') || entry == 'Shared'
  home_st = File.lstat(File.join(users_root, entry)) rescue next
  next unless home_st.directory? && (!Process.euid.zero? || home_st.uid >= 501)
  uid, gid = Process.euid.zero? ? [home_st.uid, home_st.gid] : [Process.euid, Process.egid]
  rd, wr = IO.pipe
  pid = fork do
    (Process.setpgid(0, 0) rescue nil)
    rd.close
    deleted, remaining, badge = 0, -1, false
    begin
      if Process.euid.zero?
        Process.groups = [gid]; Process::GID.change_privilege(gid); Process::UID.change_privilege(uid)
      end
      exit!(0) unless File.lstat(users_root).directory?
      Dir.chdir(users_root)
      if step_into(entry, uid, fchdir) && step_into('Library', uid, fchdir)
        lib = File.open('.', File::RDONLY | File::NOFOLLOW | File::NONBLOCK)
        deleted, remaining = clear_followup_db(sqlite_bin, uid) if step_into('CoreFollowUp', uid, fchdir)
        if fchdir.call(lib.fileno).zero? && File.executable?(pb_bin) && File.executable?(plutil_bin) &&
           step_into('Preferences', uid, fchdir) && regular_owned?('com.apple.systempreferences.plist', uid) == true &&
           system(plutil_bin, '-lint', 'com.apple.systempreferences.plist', out: File::NULL, err: File::NULL)
          orig_mode = File.lstat('com.apple.systempreferences.plist').mode & 0777
          badge |= clear_pref_key(pb_bin, 'com.apple.systempreferences.plist', SU_PREF)
          badge |= clear_pref_key(pb_bin, 'com.apple.systempreferences.plist', FOLLOWUP_PREF) if deleted > 0 && remaining == 0
          if badge && regular_owned?('com.apple.systempreferences.plist', uid) == true &&
             (File.lstat('com.apple.systempreferences.plist').mode & 0777) != orig_mode
            File.chmod(orig_mode, 'com.apple.systempreferences.plist')
          end
        end
        lib.close
      end
    rescue StandardError
    ensure
      (wr.write("#{deleted} #{badge ? 1 : 0}\n") rescue nil)
      wr.close
      exit!(0)
    end
  end
  (Process.setpgid(pid, pid) rescue nil)
  wr.close
  deadline, out = Process.clock_gettime(Process::CLOCK_MONOTONIC) + USER_TIMEOUT, +''
  while out.bytesize < 64 && (rem = deadline - Process.clock_gettime(Process::CLOCK_MONOTONIC)) > 0
    break unless IO.select([rd], nil, nil, rem)
    begin out << rd.read_nonblock(64); rescue IO::WaitReadable; rescue EOFError; break; end
  end
  rd.close
  unless reap_child(pid, deadline)
    warn "project-links: timed out cleaning Software Update FollowUp state for uid #{uid}"
    next
  end
  d_str, b_str = out.strip.split(' ')
  next unless d_str.to_i > 0 || b_str == '1'
  puts "project-links: cleared Software Update FollowUp state for uid #{uid}" if d_str.to_i > 0
  puts "project-links: cleared Software Update badge for uid #{uid}" if b_str == '1'
  if File.executable?(launchctl_bin) && system(launchctl_bin, 'print', "gui/#{uid}", out: File::NULL, err: File::NULL)
    system(launchctl_bin, 'kickstart', '-k', "gui/#{uid}/com.apple.followupd", out: File::NULL, err: File::NULL) if d_str.to_i > 0
    system(launchctl_bin, 'kickstart', '-k', "gui/#{uid}/com.apple.Dock.agent", out: File::NULL, err: File::NULL) if b_str == '1'
  end
end
RUBY
    )
    manage_policy || say "could not apply Software Update policy" >&2
    manage_su_jobs || say "could not apply Software Update job policy" >&2
    [ ! -e "$allow" ] || exit 0
    meta=/Library/Updates/ProductMetadata.plist
    updates_dir=${meta%/*}
    if [ ! -L "$updates_dir" ] && [ -d "$updates_dir" ] && [ ! -L "$meta" ] && [ -f "$meta" ]; then
        /bin/rm -f "$meta" && say "removed $meta" || say "could not remove $meta" >&2
    fi
    domain=/Library/Preferences/com.apple.SoftwareUpdate
    file=$domain.plist
    writable_preferences() {
        [ -d "${domain%/*}" ] && [ -w "${domain%/*}" ] && [ ! -L "$file" ] || return 1
        [ ! -e "$file" ] || { [ -w "$file" ] && valid_plist "$file"; }
    }
    if writable_preferences; then
        for key in $keys; do
            [ "$(/usr/bin/plutil -extract "$key" raw -expect bool -o - "$file" 2>/dev/null)" = false ] ||
                /usr/bin/defaults write "$domain" "$key" -bool false || say "could not disable $key" >&2
        done
        if [ -f "$file" ] && [ ! -L "$file" ] && [ -w "$file" ]; then
            for key in $stale_keys; do
                if /usr/libexec/PlistBuddy -c "Print :$key" "$file" >/dev/null 2>&1; then
                    /usr/libexec/PlistBuddy -c "Delete :$key" "$file" >/dev/null 2>&1 &&
                        say "cleared $key" || say "could not clear $key" >&2
                fi
            done
        fi
    else
        say "invalid or inaccessible Software Update preferences: $file" >&2
    fi
    clear_user_su_followup || say "could not clean Software Update FollowUp state" >&2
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
