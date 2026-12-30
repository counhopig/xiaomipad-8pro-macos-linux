# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise the installer against synthetic files and simulated macOS services."""
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1]
UUID = '12345678-1234-1234-1234-123456789ABC'
TA = 'firmware/gfpia.mdt'
CAL = 'data/vendor_de/0/fpdata/gf_calibration.so'
VERSION = 'persist/data/fingerprint_version'


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def fixtures(root):
    image = bytearray(4096)
    struct.pack_into('<7s9xHHI8xQ12xHHH', image, 0, b'\x7fELF\2\1\1', 3, 183, 1, 64, 64, 56, 1)
    struct.pack_into('<IIQQQQQQ', image, 64, 1, 5, 128, 0, 0, 256, 256, 8)
    write(root / TA, image)
    names = ['1000', '1001'] + [f'1113-{m}-{i}' for m in ('asp', 'palm') for i in range(3)]
    names += ['1005', '1014']
    for i, name in enumerate(names):
        data = bytearray(([640, 360] + [512020] * 6 + [116, 624])[i])
        struct.pack_into('<I', data, 0x44, i)
        if i == 0:
            data[0x278] = 4
        if 2 <= i <= 7:
            struct.pack_into('<III', data, 0x7d008, (i - 2) % 3, 0x124ff4, 1111)
        if i == 9:
            struct.pack_into('25s', data, 0x70, b'/data/vendor_de/0/fpdata')
        write(root / f'init/payload-{name}.bin', data)
    for name in ('calibration', 'fdt_base', 'module_info_0', 'otp_info'):
        write(root / f'data/vendor_de/0/fpdata/gf_{name}.so', b'x')
    write(root / VERSION, bytes(4))


def sandbox(work):
    for name in ('install.sh', 'package.sh'):
        code = (SOURCE / name).read_text().replace('/private/', '$root/private/')
        code = code.replace(' /etc/pam.d/sudo ', ' $root/private/etc/pam.d/sudo ')
        code = code.replace('/Library/', '$root/Library/')
        code = code.replace('[[ $(uname) == Darwin && $EUID == 0 ]]', 'true')
        (work / name).write_text(code)
    for file in [SOURCE / 'validate-assets.pl', *SOURCE.glob('*.plist')]:
        shutil.copy(file, work)
    (work / 'jobs.sh').write_text((SOURCE / 'jobs.sh').read_text() + r"""
id() { echo 501; }
dscl() { echo "GeneratedUID: $uuid_mock"; }
dsmemberutil() { echo "$uuid_mock"; }
owner_home() { agent=$root/$label.lock-agent.plist; }
owner_agent() {
    if [[ $1 == install ]]; then
        cat > "$agent"
        if [[ $failure == agent ]]; then echo injected >&2; return 1; fi
    else
        cmp "$agent" - && rm "$agent"
    fi
}
uuidgen() { echo "$uuid_mock"; }
codesign() { :; }
chown() { :; }
sudo() { shift 4; "$@"; }
launchctl() {
    local job=$root/${2%%/*}.job
    case $1 in
        print)
            [[ -e $job ]] || return 113
            if [[ $failure == print* ]]; then return 5; fi ;;
        bootstrap)
            touch "$job"
            if [[ $failure == "$2" || $failure == print* ]]; then echo injected >&2; return 1; fi ;;
        bootout)
            if [[ $failure == print-bootout ]]; then return 5; fi
            rm "$job" ;;
    esac
}
install() {
    command install "$@"
    if [[ $failure == copy && $4 == */payload-1001.bin ]]; then echo injected >&2; return 1; fi
}
mv() {
    command mv "$@"
    if [[ $failure == pam && -n $tmp && $2 == "$tmp" ]]; then echo injected >&2; return 1; fi
}
""")
    # macOS stat is also used before jobs.sh is sourced.
    package = work / 'package.sh'
    package.write_text(package.read_text().replace('safe() {', r"""
stat() {
    case $2 in
        %u) if [[ $3 == /dev/console ]]; then echo 501; else echo 0; fi ;;
        %Lp) if [[ $3 == */fingerprint/owner ]]; then echo "$owner_mode";
             elif [[ $3 == */fingerprint/* && -d $3 ]]; then echo 700; else echo 755; fi ;;
        %l) echo 1 ;;
        %g) echo 0 ;;
    esac
}
safe() {"""))


def snapshot(root):
    return {p: (p.stat().st_mode, p.stat().st_mtime_ns, p.read_bytes() if p.is_file() else None)
            for p in root.rglob('*')}


def test(work, recovery=False):
    root = work / 'root'
    assets = work / 'assets'
    base = root / 'private/var/piano/fingerprint'
    pam = root / 'private/etc/pam.d/sudo_local'
    for d in ('private/var', 'Library/LaunchAgents', 'Library/LaunchDaemons'):
        (root / d).mkdir(parents=True)
    write(pam.with_name('sudo'), b'auth include sudo_local\n')
    write(pam.with_name('screensaver_new'), b'unchanged')
    for name in ('piano_fpd', 'piano-fp-cli', 'piano_lock_agent', 'pam_piano_fp.so'):
        write(work / name, b'test')
    fixtures(assets)
    sandbox(work)

    def run(failure='', mode='sudo', success=False):
        before = snapshot(root)
        owner = base / 'owner'
        mode_bits = format(owner.stat().st_mode & 0o7777, 'o') if owner.exists() else ''
        result = subprocess.run(['bash', work / 'install.sh', 'test', work, assets, mode],
                                env=dict(root=str(root), uuid_mock=UUID, failure=failure, owner_mode=mode_bits),
                                capture_output=True, text=True)
        assert (result.returncode == 0) == success, result
        if success:
            return
        after = snapshot(root)
        if failure:
            assert 'injected' in result.stderr, result
            if failure == 'print-bootout':
                assert 'Rerun uninstall' in result.stderr
                assert (root / 'system.job').exists() and (base / 'bin/piano_fpd').exists()
                assert (base / 'package').is_dir() and owner.is_file() and not pam.exists()
                return
            before, after = [{k: (v[0], v[2]) for k, v in s.items()} for s in (before, after)]
        assert before == after, result

    if recovery:
        run('print-bootout')
        return

    check = subprocess.check_output(['perl', SOURCE / 'validate-assets.pl', assets], text=True)
    assert len(set(check.splitlines())) == 16
    run(mode='lock')
    run(mode='both')
    for name, offset in [(TA, i) for i in (0, 4, 5, 6, 16, 18, 20, 32, 52, 54, 56, 64, 73, 97, 103)] + [
            ('init/payload-1000.bin', 0x278), ('init/payload-1001.bin', 0x44),
            ('init/payload-1113-palm-2.bin', 0x7d008), ('init/payload-1113-asp-0.bin', 0x7d00c),
            ('init/payload-1113-asp-1.bin', 0x7d010), ('init/payload-1014.bin', 0x6c),
            ('init/payload-1014.bin', 0x70), ('init/payload-1014.bin', 0x88)]:
        path = assets / name
        original = path.read_bytes()
        data = bytearray(original)
        data[offset] ^= 255
        path.write_bytes(data)
        run()
        path.write_bytes(original)
    for name in (CAL, VERSION, 'init/payload-1005.bin', TA):
        path = assets / name
        original = path.read_bytes()
        path.unlink()
        run()
        path.write_bytes(original[:120] if name == TA else original[:-1])
        run()
        path.write_bytes(original)
    image = assets / TA
    original = image.read_bytes()
    with image.open('ab') as stream:
        stream.truncate(64 * 1024 * 1024 + 1)
    run()
    image.write_bytes(original)
    for failure in ('copy', 'system', 'gui/501', 'pam', 'agent', 'print'):
        run(failure)
    write(pam, b'auth required example.so\n')
    run('pam')
    write(base / 'owner', f'501 {UUID}\n'.encode())
    (base / 'owner').chmod(0o644)
    run()
    (base / 'owner').chmod(0o600)
    shutil.copytree(assets / 'init', base / 'init')
    run()
    for sub in ('firmware', 'data', 'persist'):
        dest = base if sub == 'firmware' else base / 'qtee-storage'
        shutil.copytree(assets / sub, dest / sub)
    for path in (base / TA, base / 'qtee-storage' / CAL, base / 'qtee-storage' / VERSION):
        original = path.read_bytes()
        path.write_bytes(original + b'x')
        run()
        path.write_bytes(original)
    (assets / VERSION).unlink()
    run()
    write(assets / VERSION, bytes(4))
    run('pam')
    run(success=True)
    assert pam.read_bytes().endswith(b'\nauth required example.so\n')
    assert pam.with_name('screensaver_new').read_bytes() == b'unchanged'


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        test(Path(directory))
        recovery = Path(directory) / 'recovery'
        recovery.mkdir()
        test(recovery, recovery=True)
    print('PASS test_install')
