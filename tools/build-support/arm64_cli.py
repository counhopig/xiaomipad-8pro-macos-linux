# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Experimental offline native arm64 bundle CLI orchestrator and sandbox worker."""
import argparse, ctypes, os, platform, re, runpy, shutil, stat, subprocess, sys, tempfile
from pathlib import Path

BWRAP, PYTHON = '/usr/bin/bwrap', '/usr/bin/python3'
LAYOUT, APPLE_BUILD = 'android-macos', '26C62'
SHA256_RE = re.compile(r'[0-9a-f]{64}')
AT_FDCWD, RENAME_NOREPLACE = -100, 1
SANDBOX_ENV = {
    'PATH': '/usr/bin:/bin', 'HOME': '/tmp', 'TMPDIR': '/tmp',
    'LANG': 'C.UTF-8', 'LC_ALL': 'C.UTF-8', 'BOARD': 'piano', 'PYTHONDONTWRITEBYTECODE': '1',
}
REQUIRED_PROGS = ('git', 'find', 'cpio', 'tar', 'zstd', 'dd', 'mformat', 'mmd', 'mcopy')
REQUIRED_LIBS = ('zstd', 'lzfse')
FORBIDDEN_SECRETS = ('mipps_keys_local.h', 'inputs/mipps_keys_local.h', 'drivers/soc/power/mipps_keys_local.h')


def _need(ok, message):
    if not ok:
        raise ValueError(message)


def _is_url(value):
    return '://' in value or value.startswith(('http:', 'https:', 'file:'))


def _check_source(path, *, is_dir, label):
    p = Path(path)
    try:
        st = os.lstat(p)
    except OSError as exc:
        raise ValueError(f'missing {label}: {p}') from exc
    _need(not stat.S_ISLNK(st.st_mode), f'{label} must not be a symlink: {p}')
    if is_dir:
        _need(stat.S_ISDIR(st.st_mode), f'{label} must be a directory: {p}')
    else:
        _need(stat.S_ISREG(st.st_mode), f'{label} must be a regular file: {p}')
    return p.resolve()


def _overlaps(a, b):
    return a == b or a.is_relative_to(b) or b.is_relative_to(a)


def _rename_noreplace(src, dst):
    libc = ctypes.CDLL(None, use_errno=True)
    libc.renameat2.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_uint]
    libc.renameat2.restype = ctypes.c_int
    if libc.renameat2(AT_FDCWD, os.fsencode(src), AT_FDCWD, os.fsencode(dst), RENAME_NOREPLACE) != 0:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err), str(src), None, str(dst))


def validate_args(args, port_repo):
    _need(sys.platform == 'linux' and platform.machine() == 'aarch64',
          f'experimental offline arm64 bundle requires aarch64 Linux (got {sys.platform} {platform.machine()})')
    _need(sys.version_info >= (3, 12), f'Python 3.12+ required (got {platform.python_version()})')
    uid, gid = os.getuid(), os.getgid()
    _need(uid > 0 and gid > 0 and os.geteuid() == uid and os.getegid() == gid,
          'experimental offline arm64 bundle must be run as a non-root user')
    _need(args.target == 'bundle', 'experimental offline arm64 flags require target bundle')
    _need(args.board == 'piano', 'experimental offline arm64 bundle requires --board piano')
    _need(args.layout == LAYOUT, f'experimental offline arm64 bundle requires --layout {LAYOUT}')
    for flag, bad in (
        ('--fingerprint-helpers', args.fingerprint_helpers), ('--dist', args.dist is not None),
        ('--prebuilt-sums', args.prebuilt_sums is not None), ('--from-source', args.from_source),
        ('--development', args.development), ('--boot-arg', bool(args.boot_arg)),
        ('--esp', args.esp), ('--persistent-data', args.persistent_data),
        ('--cryptex-in-system', args.cryptex_in_system), ('--data-seed', args.data_seed is not None),
        ('--project-image', args.project_image is not None), ('--root-image', args.root_image is not None),
        ('--trust-cache', args.trust_cache is not None), ('--recipe', args.recipe is not None),
        ('--disk-size-mib', args.disk_size_mib is not None), ('--disk-gib', args.disk_gib is not None),
        ('--linux-gib', args.linux_gib is not None), ('--esp-files', args.esp_files is not None),
        ('--dry-run', args.dry_run),
    ):
        _need(not bad, f'{flag} is not supported with experimental offline arm64 bundle')
    _need(isinstance(args.prebuilt, str) and bool(args.prebuilt) and not _is_url(args.prebuilt),
          '--prebuilt must be a local directory (URLs are not allowed)')
    _need(isinstance(args.arm64_release, str) and bool(args.arm64_release) and not _is_url(args.arm64_release),
          '--arm64-release must be a local clean release git directory')
    _need(isinstance(args.sums_sha256, str) and bool(SHA256_RE.fullmatch(args.sums_sha256)),
          '--sums-sha256 must be an independent 64-char lowercase hex SHA-256')
    _need(isinstance(args.manifest_sha256, str) and bool(SHA256_RE.fullmatch(args.manifest_sha256)),
          '--manifest-sha256 must be an independent 64-char lowercase hex SHA-256')
    _need(type(args.disk_sectors) is int and args.disk_sectors > 0, '--disk-sectors must be a positive integer')
    _need(type(args.android_gib) is int and args.android_gib > 0, '--android-gib must be a positive integer')
    port = _check_source(port_repo, is_dir=True, label='port checkout')
    release = _check_source(args.arm64_release, is_dir=True, label='--arm64-release')
    _check_source(release / '.git', is_dir=True, label='--arm64-release/.git')
    _need(not _overlaps(port, release), '--arm64-release must be separate from the port checkout')
    dist = _check_source(args.prebuilt, is_dir=True, label='--prebuilt')
    inputs_raw = Path(args.inputs)
    inputs = _check_source(inputs_raw, is_dir=True, label='--inputs')
    fw_src = args.firmware_root if args.firmware_root is not None else inputs_raw / 'piano-firmware'
    fw_root = _check_source(fw_src, is_dir=True, label='firmware root')
    kit = _check_source(inputs_raw / 'kit', is_dir=True, label='inputs/kit')
    _check_source(inputs_raw / 'apple', is_dir=True, label='inputs/apple')
    apple_build = _check_source(inputs_raw / 'apple' / APPLE_BUILD, is_dir=True, label=f'inputs/apple/{APPLE_BUILD}')
    inst_img = _check_source(inputs_raw / 'installer.img', is_dir=False, label='inputs/installer.img')
    inst_manifest = _check_source(inputs_raw / 'installer-manifest.json', is_dir=False, label='inputs/installer-manifest.json')
    out_raw = Path(args.output)
    _need(not out_raw.is_symlink(), f'--output must not be a symlink: {out_raw}')
    out = out_raw.resolve()
    for label, other in (('--inputs', inputs), ('port checkout', port), ('--arm64-release', release),
                         ('firmware root', fw_root), ('--prebuilt', dist)):
        _need(not _overlaps(out, other), f'--output must not overlap {label}: {out}')
    if out.exists():
        st = os.lstat(out)
        _need(stat.S_ISDIR(st.st_mode), f'--output must be a directory: {out}')
        _need(not any(out.iterdir()), f'--output directory must be empty: {out}')
    return dict(
        port=port, release=release, dist=dist, fw_root=fw_root, kit=kit, apple_build=apple_build,
        inst_img=inst_img, inst_manifest=inst_manifest, out=out, sums_sha256=args.sums_sha256,
        manifest_sha256=args.manifest_sha256, disk_sectors=args.disk_sectors, android_gib=args.android_gib,
        caller_uid=uid, caller_gid=gid,
    )


def build_bwrap_cmd(cfg, scratch):
    cmd = [
        BWRAP, '--unshare-all', '--unshare-user', '--uid', '0', '--gid', '0',
        '--cap-drop', 'ALL', '--new-session', '--die-with-parent', '--clearenv',
        '--dev', '/dev', '--proc', '/proc', '--tmpfs', '/tmp',
        '--ro-bind', '/usr', '/usr', '--symlink', 'usr/bin', '/bin', '--symlink', 'usr/lib', '/lib',
        '--ro-bind', '/etc/ld.so.cache', '/etc/ld.so.cache',
        '--ro-bind-try', '/etc/passwd', '/etc/passwd', '--ro-bind-try', '/etc/group', '/etc/group',
        '--ro-bind', str(cfg['port']), '/port', '--ro-bind', str(cfg['release']), '/project',
        '--ro-bind', str(cfg['dist']), '/input/dist',
        '--ro-bind', str(cfg['fw_root']), '/input/piano-firmware',
        '--ro-bind', str(cfg['kit']), '/input/kit',
        '--ro-bind', str(cfg['apple_build']), f'/input/apple/{APPLE_BUILD}',
        '--ro-bind', str(cfg['inst_img']), '/input/installer.img',
        '--ro-bind', str(cfg['inst_manifest']), '/input/installer-manifest.json',
        '--bind', str(scratch), '/work', '--symlink', '/work/build', '/build', '--chdir', '/port',
    ]
    for k, v in SANDBOX_ENV.items():
        cmd += ['--setenv', k, v]
    return cmd + [
        '--', PYTHON, '-I', '-B', '/port/tools/build-support/arm64_cli.py', '--worker',
        '--sums-sha256', cfg['sums_sha256'], '--manifest-sha256', cfg['manifest_sha256'],
        '--disk-sectors', str(cfg['disk_sectors']), '--android-gib', str(cfg['android_gib']),
        '--caller-uid', str(cfg['caller_uid']), '--caller-gid', str(cfg['caller_gid']),
    ]


def run_from_build_args(args, port_repo):
    cfg = validate_args(args, port_repo)
    if not os.access(BWRAP, os.X_OK):
        raise RuntimeError(f'{BWRAP} not found or not executable (install bubblewrap)')
    preflight = runpy.run_path(str(cfg['port'] / 'tools/build-support/preflight.py'))
    space, where = preflight['free_gib'](cfg['out'])
    needed = preflight['FRESH_OUTPUT_GIB']
    if space < needed:
        raise RuntimeError(f'{where} has {space:.0f} GiB free; arm64 bundle needs at least {needed} GiB')
    cfg['out'].mkdir(parents=True, exist_ok=True)
    target = cfg['out'] / f'bundle-{LAYOUT}'
    with tempfile.TemporaryDirectory(prefix='.arm64-work-', dir=cfg['out']) as tmp:
        scratch = Path(tmp)
        try:
            subprocess.run(build_bwrap_cmd(cfg, scratch), env=dict(SANDBOX_ENV), stdin=subprocess.DEVNULL, check=True)
        except subprocess.CalledProcessError as exc:
            raise RuntimeError(f'sandbox worker exited with status {exc.returncode}') from None
        except OSError as exc:
            raise RuntimeError(f'failed to run {BWRAP}: {exc}') from None
        bundle_src = scratch / 'bundle'
        if not bundle_src.is_dir() or bundle_src.is_symlink():
            raise RuntimeError('sandbox worker succeeded without producing /work/bundle')
        try:
            _rename_noreplace(bundle_src, target)
        except OSError as exc:
            raise RuntimeError(f'cannot publish {target} without clobbering: {exc}') from None
    return target


def _verify_sandbox(caller_uid, caller_gid):
    _need(sys.platform == 'linux' and platform.machine() == 'aarch64', 'native Linux arm64 required')
    _need(sys.version_info >= (3, 12), 'Python 3.12+ required')
    _need(type(caller_uid) is int and caller_uid > 0 and type(caller_gid) is int and caller_gid > 0,
          'caller uid/gid must be positive integers')
    _need((os.getuid(), os.getgid(), os.geteuid(), os.getegid()) == (0, 0, 0, 0),
          'sandbox worker requires mapped uid/gid 0')
    for name, expected in (('uid_map', caller_uid), ('gid_map', caller_gid)):
        lines = [ln.split() for ln in Path(f'/proc/self/{name}').read_text(encoding='ascii').splitlines() if ln.strip()]
        _need(lines == [['0', str(expected), '1']], f'unexpected /proc/self/{name}: {lines!r}')
    status = dict(
        (k.strip(), v.strip()) for ln in Path('/proc/self/status').read_text(encoding='ascii').splitlines()
        if ':' in ln for k, v in (ln.split(':', 1),)
    )
    _need(status.get('NoNewPrivs') == '1', f"sandbox requires NoNewPrivs=1, got {status.get('NoNewPrivs')!r}")
    for cap in ('CapInh', 'CapPrm', 'CapEff', 'CapBnd', 'CapAmb'):
        val = status.get(cap)
        _need(val is not None and bool(re.fullmatch(r'0+', val)), f'sandbox requires zero {cap}, got {val!r}')


def _sandbox_preflight():
    preflight = runpy.run_path('/port/tools/build-support/preflight.py')
    problems = [f'missing program: {p}' for p in REQUIRED_PROGS if not shutil.which(p)]
    problems += [f'missing library: lib{lib}.so.1' for lib in REQUIRED_LIBS if not preflight['library'](lib)]
    if any(os.path.lexists(root / rel) for root in (Path('/port'), Path('/project')) for rel in FORBIDDEN_SECRETS) \
            or os.path.lexists('/input/mipps_keys_local.h'):
        problems.append('forbidden secret key header present in sandbox inputs')
    if problems:
        raise RuntimeError('sandbox preflight failed: ' + '; '.join(problems))


def _worker_main(argv=None):
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument('--worker', action='store_true', required=True)
    parser.add_argument('--sums-sha256', required=True)
    parser.add_argument('--manifest-sha256', required=True)
    parser.add_argument('--disk-sectors', type=int, required=True)
    parser.add_argument('--android-gib', type=int, required=True)
    parser.add_argument('--caller-uid', type=int, required=True)
    parser.add_argument('--caller-gid', type=int, required=True)
    args = parser.parse_args(argv)
    _verify_sandbox(args.caller_uid, args.caller_gid)
    _sandbox_preflight()
    arm64_bundle = runpy.run_path('/port/tools/build-support/arm64_bundle.py')
    arm64_bundle['assemble_from_apple'](
        sums_sha256=args.sums_sha256, manifest_sha256=args.manifest_sha256,
        disk_sectors=args.disk_sectors, android_gib=args.android_gib, mapped_root=True,
    )


if __name__ == '__main__':
    try:
        _worker_main()
    except (ValueError, RuntimeError) as error:
        sys.exit(f'arm64 worker failed: {error}')
