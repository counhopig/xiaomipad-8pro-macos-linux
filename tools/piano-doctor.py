#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host, input, backup, and read-only device preflight for Xiaomi Pad 8 Pro (piano).

Validates the feat/turnipmetal workflow (TurnipMetal,
--persistent-data --esp --reset-after 0). Never modifies repository files,
device storage, or backups, and never reads or collects secret files.
"""
from __future__ import annotations

import argparse
import ctypes
import ctypes.util
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import runpy
import shlex
import shutil
import subprocess
import sys
import tomllib
import zipfile

REPO = Path(__file__).resolve().parents[1]
SCHEMA_VERSION = 1
GIB = 1 << 30
MAX_LOG_BYTES = 2 * 1024 * 1024
MAX_COLLECT_FILES = 50
MIN_RECOMMENDED_CPUS = 8
MIN_RECOMMENDED_RAM_GIB = 15.0  # Allow slight firmware reservation below 16 GiB.

# Defaults match tools/build-support/preflight.py; refreshed from preflight.py when present.
FRESH_OUTPUT_GIB = 75
BUNDLE_OUTPUT_GIB = 25
BUILD_PROGRAMS = [
    ('git', 'git', 'pinned source checkouts'),
    ('patch', 'patch', 'source patch series'),
    ('dpkg-deb', 'dpkg', 'pinned Ubuntu packages'),
    ('tar', 'tar', 'source archives and the APFS helper VM'),
    ('cpio', 'cpio', 'the APFS helper VM'),
    ('make', 'make', 'APFS tools and module'),
    ('cc', 'gcc', 'APFS tools (mkapfs, apfsck)'),
    ('gcc-13', 'gcc-13', 'APFS module for the pinned helper kernel'),
    ('file', 'file', 'APFS helper VM'),
    ('qemu-system-x86_64', 'qemu-system-x86', 'APFS helper VM'),
    ('mformat', 'mtools', 'install bundle ESP image'),
    ('mmd', 'mtools', 'install bundle ESP image'),
    ('mcopy', 'mtools', 'install bundle ESP image'),
]

try:
    _PREFLIGHT = runpy.run_path(str(REPO / 'tools/build-support/preflight.py'))
    FRESH_OUTPUT_GIB = int(_PREFLIGHT.get('FRESH_OUTPUT_GIB', FRESH_OUTPUT_GIB))
    BUNDLE_OUTPUT_GIB = int(_PREFLIGHT.get('BUNDLE_OUTPUT_GIB', BUNDLE_OUTPUT_GIB))
    BUILD_PROGRAMS = list(_PREFLIGHT.get('PROGRAMS', BUILD_PROGRAMS))
except (OSError, KeyError, ValueError):
    pass

DISK_PRESETS = {256: 60817408, 512: 124552192}
MIN_ANDROID_GIB = 16
STOCK_USERDATA_SKUS = {}
try:
    _BOARD = tomllib.loads((REPO / 'boards/piano/board.toml').read_text(encoding='utf-8'))
    _INST = _BOARD.get('installer', {})
    if 'disk_sectors' in _INST:
        DISK_PRESETS[512] = int(_INST['disk_sectors'])
    if 'android_gib' in _INST:
        MIN_ANDROID_GIB = int(_INST['android_gib'])
    # tools/installer/layout.py validates stock userdata through the last usable LBA
    # (sectors - 6), inclusive. A resized partition only describes Android's allocation.
    STOCK_USERDATA_SKUS = {
        (sectors - 6 - _INST['userdata_first_lba'] + 1) * _INST['sector_bytes']: sku
        for sku, sectors in DISK_PRESETS.items()
    }
except (OSError, KeyError, ValueError):
    pass

SECRET_NAME_RE = re.compile(
    r'(^\.env($|\.)'
    r'|mipps'
    r'|secret'
    r'|token'
    r'|cred'
    r'|password'
    r'|passwd'
    r'|private[_-]?key'
    r'|(^|[_.-])keys?([_.-]|$)'
    r'|\.(pem|p12|pfx|der|jks|keystore)$'
    r'|^id_(rsa|ed25519|ecdsa)'
    r'|^authorized_keys$)',
    re.IGNORECASE,
)

ALLOW_LOG_EXTS = frozenset({'.log', '.txt', '.json'})

REDACT_PATTERNS = [
    (
        re.compile(
            r'-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----.*?-----END [A-Z0-9 ]*PRIVATE KEY-----',
            re.DOTALL,
        ),
        '[REDACTED PRIVATE KEY BLOCK]',
    ),
    (re.compile(r'\bAKIA[0-9A-Z]{16}\b'), '[REDACTED-AWS-KEY]'),
    (re.compile(r'\b(?:gh[pousr]_|github_pat_|sk-)[A-Za-z0-9_-]{16,}\b'), '[REDACTED-TOKEN]'),
    (re.compile(r'(?i)(Bearer\s+)[A-Za-z0-9._~+/=-]{8,}'), r'\1[REDACTED]'),
    (
        re.compile(
            r'(?i)(["\']?(?:(?:api|auth|private)[_-]?key|(?:access|auth|refresh|session)?[_-]?token|client[_-]?secret|secret|password|passwd)["\']?\s*[:=]\s*["\']?)([^\s"\',;}]+)'
        ),
        r'\1[REDACTED]',
    ),
    (re.compile(r'(?i)(serialno\s*=\s*)([^\s,;\'"]+)'), r'\1[REDACTED]'),
    (re.compile(r'(?i)(\[ro\.(?:boot\.)?serialno\]\s*:\s*\[)([^\]]+)(\])'), r'\1[REDACTED]\3'),
    (
        re.compile(
            r'(?i)(["\']?(?:device[_-]?serial|usb[_-]?serial|serialno|serial)["\']?\s*[:=]\s*["\']?)([^\s"\',;}\]]+)'
        ),
        r'\1[REDACTED]',
    ),
    (re.compile(r'((?:fastboot|adb)\s+-s\s+)([A-Za-z0-9._:-]+)'), r'\1[REDACTED]'),
]

RECOMMENDED_APPLE_INPUTS = [
    ('iPhoneOS26.5.sdk/SDKSettings.json', 'Xcode 26.5 iPhoneOS SDK (via tools/apple-sdk)'),
    ('MacOSX26.1.sdk/SDKSettings.json', 'Xcode 26.1 macOS SDK (via tools/apple-sdk)'),
    ('Kernel_Debug_Kit_26.5.2_build_25F84.dmg', 'KDK 26.5.2 (build 25F84)'),
]
REQUIRED_FIRMWARE = [
    ('piano-firmware/Sm8750Video/vpu35_4v.mbn', 'Iris VPU 3.5 video firmware (pins/vendor-firmware.lock.toml)'),
    ('piano-firmware/Adreno830/gen80000_gmu.bin', 'Adreno 830 GMU firmware'),
    ('piano-firmware/Adreno830/gen80000_sqe.fw', 'Adreno 830 SQE firmware'),
    ('piano-firmware/Adreno830/gen80000_aqe.fw', 'Adreno 830 AQE firmware'),
    ('piano-firmware/Adreno830/gen80000_zap.mbn', 'Adreno 830 ZAP firmware'),
    ('piano-firmware/WCN7860/amss20.bin', 'WCN7860 Wi-Fi firmware'),
    ('piano-firmware/WCN7860/phy_ucode20.elf', 'WCN7860 PHY microcode'),
    ('piano-firmware/WCN7860/aux_ucode20.elf', 'WCN7860 AUX microcode'),
    ('piano-firmware/WCN7860/bdwlan.elf', 'WCN7860 board data'),
    ('piano-firmware/WCN7860/regdb.bin', 'WCN7860 regulatory database'),
    ('piano-firmware/WCN7860/qdss_trace_config_v2.cfg', 'WCN7860 trace config'),
]
OPTIONAL_FIRMWARE = [
    ('piano-firmware/novatek_nt36532_piano_fw_boe.bin', 'NT36532E BOE touch firmware'),
    ('piano-firmware/novatek_nt36532_piano_fw_csot.bin', 'NT36532E CSOT touch firmware'),
    ('piano-firmware/MCU_Upgrade.bin', 'WN8030 keyboard cover firmware'),
    ('piano-firmware/fs19xx.fsm', 'FS19xx speaker amplifier preset'),
]


def is_secret_name(name: str) -> bool:
    """Return True if a filename matches a secret or key material pattern."""
    base = Path(name).name
    return bool(SECRET_NAME_RE.search(base))


def redact_text(text: str, extra_secrets: tuple[str, ...] = ()) -> str:
    """Scrub private keys, tokens, credentials, and device serial numbers from text."""
    out = text
    for pattern, repl in REDACT_PATTERNS:
        out = pattern.sub(repl, out)
    for secret in extra_secrets:
        if secret and len(secret) >= 4:
            out = out.replace(secret, '[REDACTED]')
    return out


def make_check(
    check_id: str,
    status: str,
    code: str,
    summary: str,
    *,
    action: str = '',
    do_not: str = '',
    detected: dict | None = None,
) -> dict:
    return {
        'id': check_id,
        'status': status,
        'code': code,
        'summary': summary,
        'action': action,
        'do_not': do_not,
        'detected': detected or {},
    }


# Local probe cap; shorter than tools/installer/transport.py FASTBOOT_TIMEOUT for quick preflight checks.
PROBE_TIMEOUT_SECONDS = 10


def _default_run_cmd(cmd: list[str], timeout: int = PROBE_TIMEOUT_SECONDS) -> subprocess.CompletedProcess:
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=False)
    except subprocess.TimeoutExpired as exc:
        return subprocess.CompletedProcess(args=cmd, returncode=124, stdout='', stderr=f'TimeoutExpired: {exc}')
    except OSError as exc:
        return subprocess.CompletedProcess(args=cmd, returncode=127, stdout='', stderr=f'OSError: {exc}')


def _default_library_exists(name: str) -> bool:
    try:
        ctypes.CDLL(ctypes.util.find_library(name) or f'lib{name}.so.1')
        return True
    except OSError:
        return False


def _default_free_gib(path: Path) -> tuple[float, Path]:
    cur = Path(path).resolve()
    while not cur.exists() and cur != cur.parent:
        cur = cur.parent
    st = os.statvfs(cur)
    return (st.f_bavail * st.f_frsize) / GIB, cur


def _read_text_safe(path: Path) -> str:
    try:
        return path.read_text(encoding='utf-8', errors='replace')
    except OSError:
        return ''


def _detect_wsl2(proc_version: str) -> bool:
    low = proc_version.lower()
    return 'microsoft' in low or 'wsl' in low


def _parse_meminfo_gib(meminfo: str) -> float | None:
    match = re.search(r'^MemTotal:\s+(\d+)\s+kB', meminfo, re.MULTILINE)
    if not match:
        return None
    return int(match.group(1)) / (1024 * 1024)


def _is_tmpfs_path(path: Path, mounts_text: str) -> tuple[bool, str]:
    resolved = path.resolve()
    if resolved == Path('/tmp') or Path('/tmp') in resolved.parents:
        return True, '/tmp'
    best_mount = ''
    best_fstype = ''
    for line in mounts_text.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        mount_point = parts[1].replace('\\040', ' ')
        fstype = parts[2]
        mp = Path(mount_point)
        if (resolved == mp or mp in resolved.parents) and len(mount_point) > len(best_mount):
            best_mount = mount_point
            best_fstype = fstype
    if best_fstype == 'tmpfs':
        return True, f'{best_mount} (tmpfs)'
    return False, ''


def map_storage_sku(size_bytes: int) -> int | None:
    """Map the whole UFS disk size reported by ADB to the 256 or 512 GB SKU."""
    gib = size_bytes / GIB
    if 150 <= gib <= 300:
        return 256
    if gib > 300:
        return 512
    return None


def recommended_split(disk_gib: int | None) -> tuple[int | None, float | None]:
    """Return (recommended_android_gib, approx_macos_gib) aligned with layout.py."""
    if disk_gib == 256:
        return MIN_ANDROID_GIB, 201.13
    if disk_gib == 512:
        return MIN_ANDROID_GIB, 444.26
    return None, None


def _load_apple_inputs() -> list[tuple[str, str]]:
    lock_path = REPO / 'pins/kernel-build.lock.toml'
    if not lock_path.is_file():
        return RECOMMENDED_APPLE_INPUTS
    try:
        pin = tomllib.loads(lock_path.read_text(encoding='utf-8'))
        return [
            (f"{pin['sdk']['directory']}/SDKSettings.json", 'Xcode 26.5 iPhoneOS SDK (via tools/apple-sdk)'),
            (f"{pin['mac_sdk']['directory']}/SDKSettings.json", 'Xcode 26.1 macOS SDK (via tools/apple-sdk)'),
            (pin['kdk']['filename'], 'KDK 26.5.2 (build 25F84)'),
        ]
    except (OSError, KeyError, ValueError):
        return RECOMMENDED_APPLE_INPUTS


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def _parse_fastboot_devices(stdout: str) -> list[str]:
    serials = []
    for line in stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[1].lower() == 'fastboot':
            serials.append(parts[0])
    return serials


def _parse_adb_devices(stdout: str) -> list[str]:
    serials = []
    for line in stdout.splitlines():
        line = line.strip()
        if not line or line.startswith('List of devices'):
            continue
        parts = line.split()
        if len(parts) >= 2 and parts[1] == 'device':
            serials.append(parts[0])
    return serials


def _parse_fastboot_getvar(output: str, key: str) -> str | None:
    pattern = re.compile(rf'^{re.escape(key)}:\s*(.*)$', re.MULTILINE)
    match = pattern.search(output)
    if match:
        return match.group(1).strip()
    return None


def _check_host(
    checks: list[dict],
    detected: dict,
    *,
    run_cmd,
    which,
    library_exists,
    kvm_accessible,
    proc_version: str,
    meminfo: str,
    sys_platform: str,
    machine: str,
    py_version: tuple[int, int, int],
    cpu_count: int,
    no_device: bool,
) -> bool:
    is_wsl2 = _detect_wsl2(proc_version)
    detected['is_wsl2'] = is_wsl2

    if sys_platform != 'linux' or machine != 'x86_64':
        checks.append(
            make_check(
                'host.os',
                'fail',
                'ERR-HOST-ARCH',
                f'Unsupported host {sys_platform}/{machine}; x86_64 Linux is required to build.',
                action='Switch to an x86_64 Linux host (or WSL2 on Windows 11 with Docker and usbipd).',
                do_not='Do not invoke tools/build on macOS or non-x86_64 hosts.',
                detected={'platform': sys_platform, 'machine': machine},
            )
        )
    else:
        checks.append(
            make_check(
                'host.os',
                'ok',
                'OK-HOST-OS',
                f'x86_64 Linux detected ({py_version[0]}.{py_version[1]}.{py_version[2]}).',
                detected={'platform': sys_platform, 'machine': machine},
            )
        )

    if py_version < (3, 12, 0):
        checks.append(
            make_check(
                'host.python',
                'fail',
                'ERR-HOST-PYTHON',
                f'Python 3.12+ is required (found {py_version[0]}.{py_version[1]}.{py_version[2]}).',
                action='Install Python 3.12 or newer and rerun piano-doctor.py.',
                do_not='Do not bypass preflight version checks.',
            )
        )
    else:
        checks.append(
            make_check(
                'host.python',
                'ok',
                'OK-HOST-PYTHON',
                f'Python {py_version[0]}.{py_version[1]}.{py_version[2]} meets minimum (>= 3.12).',
            )
        )

    if is_wsl2:
        checks.append(
            make_check(
                'host.wsl2',
                'ok',
                'OK-WSL-ENV',
                'WSL2 detected; USB flashing/inspection requires usbipd passthrough from Windows.',
                action='Ensure usbipd-win is installed on Windows 11; re-attach the tablet after Fastboot reboots.',
                do_not='Do not assume USB devices persist across WSL2 or bootloader reboots.',
                detected={'is_wsl2': True},
            )
        )
    else:
        checks.append(
            make_check(
                'host.wsl2',
                'ok',
                'OK-HOST-NATIVE',
                'Native Linux environment detected.',
                detected={'is_wsl2': False},
            )
        )

    ram_gib = _parse_meminfo_gib(meminfo)
    low_res = []
    if cpu_count < MIN_RECOMMENDED_CPUS:
        low_res.append(f'{cpu_count} CPUs (recommended >= {MIN_RECOMMENDED_CPUS})')
    if ram_gib is not None and ram_gib < MIN_RECOMMENDED_RAM_GIB:
        low_res.append(f'{ram_gib:.1f} GiB RAM (recommended >= 16 GiB)')
    res_info = {'cpus': cpu_count, 'ram_gib': round(ram_gib, 1) if ram_gib is not None else None}
    if low_res:
        checks.append(
            make_check(
                'host.resources',
                'warn',
                'WARN-HOST-RES',
                'Host resources below recommendation: ' + ', '.join(low_res) + '.',
                action='Set PIANO_BUILD_JOBS to host CPU count or fewer and close heavy apps during builds.',
                do_not='Do not pass container CPU quotas exceeding host CPU count.',
                detected=res_info,
            )
        )
    else:
        ram_str = f'{ram_gib:.1f} GiB RAM' if ram_gib is not None else 'RAM unknown'
        checks.append(
            make_check(
                'host.resources',
                'ok',
                'OK-HOST-RES',
                f'Host resources OK: {cpu_count} CPUs, {ram_str}.',
                detected=res_info,
            )
        )

    missing_tools = []
    for name, pkg, _use in BUILD_PROGRAMS:
        if not which(name):
            missing_tools.append(f'{name} ({pkg})')
    tar_path = which('tar')
    if tar_path:
        tar_res = run_cmd([tar_path, '--version'])
        if tar_res.returncode != 0 or 'GNU tar' not in tar_res.stdout:
            missing_tools.append('GNU tar (tar)')
    busybox = which('busybox')
    if not busybox or not which('file'):
        missing_tools.append('busybox-static (busybox-static)')
    else:
        bb_res = run_cmd(['file', '-L', busybox])
        if bb_res.returncode != 0 or 'statically linked' not in bb_res.stdout:
            missing_tools.append('busybox-static (statically linked busybox)')
    if not library_exists('elf'):
        missing_tools.append('libelf.so.1 (libelf1t64/libelf1)')
    if missing_tools:
        checks.append(
            make_check(
                'host.tools',
                'fail',
                'ERR-HOST-TOOLS',
                'Missing required build tools: ' + ', '.join(missing_tools) + '.',
                action='Install the missing Debian/Ubuntu packages listed above (see docs/BUILD.md).',
                do_not='Do not start tools/build bundle while required host tools are missing.',
                detected={'missing': missing_tools},
            )
        )
    else:
        checks.append(
            make_check(
                'host.tools',
                'ok',
                'OK-HOST-TOOLS',
                'All required build tools and libelf are available.',
            )
        )

    if not kvm_accessible():
        checks.append(
            make_check(
                'host.kvm',
                'fail',
                'ERR-HOST-KVM',
                '/dev/kvm is missing or not readable/writable by the current user.',
                action='Enable hardware virtualization and add the current user to the kvm group.',
                do_not='Do not try to run the APFS helper VM without /dev/kvm access.',
            )
        )
    else:
        checks.append(
            make_check('host.kvm', 'ok', 'OK-HOST-KVM', '/dev/kvm is accessible.')
        )

    docker_bin = which('docker')
    if not docker_bin:
        checks.append(
            make_check(
                'host.docker',
                'fail',
                'ERR-HOST-DOCKER',
                'docker CLI not found.',
                action='Install Docker Engine, add the current user to the docker group, and re-login.',
                do_not='Do not run tools/build without a working Docker daemon.',
            )
        )
    else:
        info = run_cmd([docker_bin, 'info', '--format', '{{.DockerRootDir}}'])
        if info.returncode != 0:
            reason = (info.stderr.strip().splitlines() or ['daemon unreachable'])[-1]
            checks.append(
                make_check(
                    'host.docker',
                    'fail',
                    'ERR-HOST-DOCKER',
                    f'Docker daemon is not usable: {reason}',
                    action='Start the Docker service and verify the current user is in the docker group.',
                    do_not='Do not run tools/build with sudo workarounds against an unconfigured daemon.',
                )
            )
        else:
            checks.append(
                make_check(
                    'host.docker',
                    'ok',
                    'OK-HOST-DOCKER',
                    'Docker CLI and daemon are reachable.',
                    detected={'docker_root': info.stdout.strip()},
                )
            )

    fastboot_bin = which('fastboot')
    adb_bin = which('adb')
    missing_usb = [n for n, p in (('fastboot', fastboot_bin), ('adb', adb_bin)) if not p]
    if missing_usb:
        status = 'warn' if no_device else 'fail'
        code = 'WARN-HOST-USBTOOLS' if no_device else 'ERR-HOST-USBTOOLS'
        checks.append(
            make_check(
                'host.usb_tools',
                status,
                code,
                'Missing USB tools: ' + ', '.join(missing_usb) + '.',
                action='Install android-sdk-platform-tools (fastboot and adb).',
                do_not='Do not attempt flashing or device checks without fastboot and adb.',
                detected={'missing': missing_usb},
            )
        )
    else:
        checks.append(
            make_check(
                'host.usb_tools',
                'ok',
                'OK-HOST-USBTOOLS',
                'fastboot and adb binaries are available.',
            )
        )

    return is_wsl2


def _check_output(
    checks: list[dict],
    output_dir: Path | None,
    *,
    free_gib,
    mounts_text: str,
) -> None:
    if output_dir is None:
        space, where = free_gib(Path.cwd())
        if space < FRESH_OUTPUT_GIB:
            checks.append(
                make_check(
                    'host.disk',
                    'warn',
                    'WARN-DISK-SPACE',
                    f'{where} has {space:.1f} GiB free (fresh build needs ~{FRESH_OUTPUT_GIB} GiB; rebuilt bundle ~{BUNDLE_OUTPUT_GIB} GiB).',
                    action='Pass --output pointing to a local filesystem with at least 75 GiB free.',
                    do_not='Do not store build outputs inside the git repository or on a full disk.',
                    detected={'path': str(where), 'free_gib': round(space, 1), 'required_gib': FRESH_OUTPUT_GIB},
                )
            )
        else:
            checks.append(
                make_check(
                    'host.disk',
                    'ok',
                    'OK-DISK-SPACE',
                    f'{where} has {space:.1f} GiB free.',
                    detected={'path': str(where), 'free_gib': round(space, 1)},
                )
            )
        return

    resolved = output_dir.resolve()
    if resolved == REPO or REPO in resolved.parents:
        checks.append(
            make_check(
                'output.path',
                'fail',
                'ERR-OUTPUT-IN-REPO',
                f'Build output directory {resolved} is inside the repository.',
                action='Choose an --output directory outside the git repository.',
                do_not='Do not write build artifacts, Apple files, or firmware inside the repository.',
            )
        )
    is_tmp, reason = _is_tmpfs_path(resolved, mounts_text)
    if is_tmp:
        checks.append(
            make_check(
                'output.tmpfs',
                'warn',
                'WARN-OUTPUT-TMPFS',
                f'Build output {resolved} is on {reason}; large builds may exhaust RAM/tmpfs.',
                action='Move --output to a persistent local disk filesystem supporting sparse files.',
                do_not='Do not place full 75 GiB desktop builds on tmpfs.',
                detected={'path': str(resolved), 'mount': reason},
            )
        )
    else:
        checks.append(
            make_check(
                'output.tmpfs',
                'ok',
                'OK-OUTPUT-PATH',
                f'Build output {resolved} is on a non-tmpfs path.',
                detected={'path': str(resolved)},
            )
        )

    has_disk = (resolved / 'desktop/volumes/disk.img').is_file()
    needed = BUNDLE_OUTPUT_GIB if has_disk else FRESH_OUTPUT_GIB
    space, where = free_gib(resolved)
    if space < needed:
        checks.append(
            make_check(
                'output.disk',
                'fail',
                'ERR-DISK-SPACE',
                f'{where} has {space:.1f} GiB free; this build needs about {needed} GiB.',
                action=f'Free disk space or choose an --output filesystem with at least {needed} GiB free.',
                do_not='Do not start tools/build bundle with insufficient free space.',
                detected={'path': str(where), 'free_gib': round(space, 1), 'required_gib': needed},
            )
        )
    else:
        checks.append(
            make_check(
                'output.disk',
                'ok',
                'OK-DISK-SPACE',
                f'{where} has {space:.1f} GiB free (>= {needed} GiB required).',
                detected={'path': str(where), 'free_gib': round(space, 1), 'required_gib': needed},
            )
        )


def _check_inputs(checks: list[dict], inputs_dir: Path) -> None:
    resolved = inputs_dir.resolve()
    if not resolved.is_dir():
        checks.append(
            make_check(
                'inputs.dir',
                'fail',
                'ERR-INPUT-DIR',
                f'Inputs directory does not exist: {resolved}',
                action='Create an external --inputs directory containing Apple SDKs, KDK, and piano-firmware/.',
                do_not='Do not store proprietary inputs inside the git repository.',
            )
        )
        return

    # Metadata-only check: NEVER open, read, or hash any input file here (protects secret files).
    missing_apple = []
    for rel, desc in _load_apple_inputs():
        if is_secret_name(rel):
            continue
        candidate = resolved / rel
        if not candidate.is_file() or candidate.stat().st_size <= 0:
            missing_apple.append(f'{rel} ({desc})')
    if missing_apple:
        checks.append(
            make_check(
                'inputs.apple',
                'fail',
                'ERR-INPUT-APPLE',
                'Missing required Apple build inputs: ' + ', '.join(missing_apple) + '.',
                action='Stage the pinned Xcode SDKs and KDK in --inputs (see docs/BUILD.md).',
                do_not='Do not substitute mismatched Xcode/KDK versions or commit Apple files.',
                detected={'missing': missing_apple},
            )
        )
    else:
        checks.append(
            make_check(
                'inputs.apple',
                'ok',
                'OK-INPUT-APPLE',
                'Required Apple SDK and KDK files exist and are non-empty.',
            )
        )

    missing_req_fw = []
    for rel, desc in REQUIRED_FIRMWARE:
        if is_secret_name(rel):
            continue
        # Match the desktop and Wi-Fi builders' search order without opening firmware.
        vendor = REPO / 'firmware/vendor/piano' / Path(rel).relative_to('piano-firmware')
        candidate = vendor if vendor.is_file() else resolved / rel
        if not candidate.is_file() or candidate.stat().st_size <= 0:
            missing_req_fw.append(f'{rel} ({desc})')
    if missing_req_fw:
        checks.append(
            make_check(
                'inputs.firmware_required',
                'fail',
                'ERR-INPUT-FIRMWARE',
                'Missing required local firmware: ' + ', '.join(missing_req_fw) + '.',
                action='Supply the missing stock firmware under --inputs/piano-firmware/ (see docs/HOW-TO-START.md).',
                do_not='Do not commit proprietary firmware or bypass pin checks.',
                detected={'missing': missing_req_fw},
            )
        )
    else:
        checks.append(
            make_check(
                'inputs.firmware_required',
                'ok',
                'OK-INPUT-FIRMWARE',
                'Required video, GPU and Wi-Fi firmware files exist and are non-empty.',
            )
        )

    missing_opt_fw = []
    for rel, desc in OPTIONAL_FIRMWARE:
        if is_secret_name(rel):
            continue
        candidate = resolved / rel
        if not candidate.is_file() or candidate.stat().st_size <= 0:
            missing_opt_fw.append(rel)
    if missing_opt_fw:
        checks.append(
            make_check(
                'inputs.firmware_optional',
                'warn',
                'WARN-INPUT-FIRMWARE',
                f'{len(missing_opt_fw)} optional/board firmware file(s) missing under piano-firmware/.',
                action='Check optional touch, keyboard and audio files for this board.',
                do_not='Do not read or print local key header files.',
                detected={'missing': missing_opt_fw},
            )
        )
    else:
        checks.append(
            make_check(
                'inputs.firmware_optional',
                'ok',
                'OK-INPUT-FIRMWARE-ALL',
                'All expected piano-firmware/ files exist and are non-empty.',
            )
        )


def _check_work_dir(checks: list[dict], work_dir: Path) -> None:
    resolved = work_dir.resolve()
    backup_json = resolved / 'backup/backup.json'
    if not backup_json.is_file():
        checks.append(
            make_check(
                'work.backup',
                'warn',
                'WARN-BACKUP-MISSING',
                f'No backup/backup.json found under {resolved}.',
                action='Save and verify stock GPT, boot_a, init_boot_a, and vendor_boot_a backups before any UFS write.',
                do_not='Do not flash persistent boot_a or modify GPT without verified stock backups.',
            )
        )
        return

    try:
        meta = json.loads(backup_json.read_text(encoding='utf-8'))
    except (OSError, ValueError) as exc:
        checks.append(
            make_check(
                'work.backup',
                'fail',
                'ERR-BACKUP-INVALID',
                f'Cannot parse {backup_json}: {exc}',
                action='Do not proceed with flashing; inspect or regenerate a verified stock backup.',
                do_not='Do not manually edit backup.json to pass checks.',
            )
        )
        return

    if not isinstance(meta, dict):
        checks.append(
            make_check(
                'work.backup',
                'fail',
                'ERR-BACKUP-INVALID',
                f'{backup_json} must be a JSON object (got {type(meta).__name__}).',
                action='Do not proceed with flashing; restore or regenerate a valid stock backup manifest.',
                do_not='Do not manually edit backup.json to pass checks.',
            )
        )
        return

    sha_re = re.compile(r'^[0-9a-fA-F]{64}$')
    errors = []
    gpt_sha = meta.get('gpt_sha256')
    gpt_file = resolved / 'backup/gpt.bin'
    if not isinstance(gpt_sha, str) or not sha_re.fullmatch(gpt_sha):
        errors.append('backup.json missing valid gpt_sha256')
    elif not gpt_file.is_file():
        errors.append('missing backup/gpt.bin')
    elif _sha256_file(gpt_file) != gpt_sha.lower():
        errors.append('backup/gpt.bin SHA-256 mismatch')

    android_meta = meta.get('android')
    if not isinstance(android_meta, dict):
        errors.append('backup.json missing android entry map')
        android_meta = {}
    for part in ('boot_a', 'init_boot_a', 'vendor_boot_a'):
        img = resolved / 'backup/android' / f'{part}.img'
        if is_secret_name(img.name):
            continue
        entry = android_meta.get(part)
        if not isinstance(entry, dict):
            errors.append(f'backup.json missing android.{part} metadata')
            continue
        expected_bytes = entry.get('bytes')
        expected_sha = entry.get('sha256')
        if not isinstance(expected_bytes, int) or isinstance(expected_bytes, bool) or expected_bytes <= 0:
            errors.append(f'backup.json invalid android.{part}.bytes')
            continue
        if not isinstance(expected_sha, str) or not sha_re.fullmatch(expected_sha):
            errors.append(f'backup.json invalid android.{part}.sha256')
            continue
        if not img.is_file():
            errors.append(f'missing backup/android/{part}.img')
            continue
        if img.stat().st_size != expected_bytes:
            errors.append(f'backup/android/{part}.img size mismatch')
        elif _sha256_file(img) != expected_sha.lower():
            errors.append(f'backup/android/{part}.img SHA-256 mismatch')

    if errors:
        checks.append(
            make_check(
                'work.backup',
                'fail',
                'ERR-BACKUP-INVALID',
                'Stock backup verification failed: ' + '; '.join(errors) + '.',
                action='Restore or re-capture complete stock backups before any persistent operation.',
                do_not='Do not flash boot_a or run restore-android with an unverified backup.',
                detected={'errors': errors},
            )
        )
    else:
        checks.append(
            make_check(
                'work.backup',
                'ok',
                'OK-BACKUP-VERIFIED',
                'Stock GPT and Android boot triplet backups match backup.json SHA-256 digests.',
            )
        )


def _check_device(
    checks: list[dict],
    detected: dict,
    *,
    run_cmd,
    which,
    is_wsl2: bool,
) -> list[str]:
    found_serials: list[str] = []
    fb_bin = which('fastboot')
    adb_bin = which('adb')
    probe_errors = []
    fb_devices = []
    if fb_bin:
        fb_res = run_cmd([fb_bin, 'devices'])
        if fb_res.returncode != 0:
            probe_errors.append(f'fastboot devices failed (rc={fb_res.returncode})')
        else:
            fb_devices = _parse_fastboot_devices(fb_res.stdout)
    adb_devices = []
    if adb_bin:
        adb_res = run_cmd([adb_bin, 'devices'])
        if adb_res.returncode != 0:
            probe_errors.append(f'adb devices failed (rc={adb_res.returncode})')
        else:
            adb_devices = _parse_adb_devices(adb_res.stdout)
    if probe_errors:
        checks.append(
            make_check(
                'device.probe',
                'fail',
                'ERR-DEV-PROBE',
                'Device probe command failed: ' + '; '.join(probe_errors) + '.',
                action='Check USB cable, permissions/udev rules, or WSL2 usbipd attachment and retry.',
                do_not='Do not assume no device is attached when fastboot/adb errored or timed out.',
                detected={'errors': probe_errors},
            )
        )
        return found_serials
    found_serials.extend(fb_devices)
    found_serials.extend(adb_devices)

    total = len(fb_devices) + len(adb_devices)
    if total == 0:
        if is_wsl2:
            checks.append(
                make_check(
                    'device.connection',
                    'warn',
                    'WARN-WSL-USB',
                    'No Fastboot or ADB device visible inside WSL2.',
                    action=(
                        'In an elevated Windows PowerShell run: '
                        'usbipd list; usbipd bind --busid <BUSID>; usbipd attach --wsl --busid <BUSID>. '
                        'Re-attach after Fastboot/maintenance reboots.'
                    ),
                    do_not='Do not assume the tablet is bricked until usbipd passthrough is verified.',
                    detected={'is_wsl2': True, 'transport': None},
                )
            )
        else:
            checks.append(
                make_check(
                    'device.connection',
                    'warn',
                    'WARN-DEV-NONE',
                    'No Fastboot or ADB device detected.',
                    action='Connect the Xiaomi Pad 8 Pro in bootloader Fastboot (or Android with USB debugging), or pass --no-device.',
                    do_not='Do not run tools/install without a verified single connected piano device.',
                    detected={'transport': None},
                )
            )
        return found_serials

    if total > 1:
        checks.append(
            make_check(
                'device.connection',
                'fail',
                'ERR-DEV-MULTIPLE',
                f'Multiple devices detected ({len(fb_devices)} fastboot, {len(adb_devices)} adb).',
                action='Disconnect extra Android/Fastboot devices so only the target piano tablet is attached.',
                do_not='Do not guess which device serial to target.',
            )
        )
        return found_serials

    if fb_devices:
        serial = fb_devices[0]
        detected['transport'] = 'fastboot'
        vars_wanted = [
            'product',
            'unlocked',
            'is-userspace',
            'current-slot',
            'slot-successful:a',
            'slot-unbootable:a',
            'slot-retry-count:a',
            'partition-size:userdata',
        ]
        vals = {}
        getvar_errors = {}
        for key in vars_wanted:
            res = run_cmd([fb_bin, '-s', serial, 'getvar', key])
            if res.returncode != 0:
                vals[key] = None
                getvar_errors[key] = f'rc={res.returncode}'
                continue
            merged = (res.stdout or '') + '\n' + (res.stderr or '')
            vals[key] = _parse_fastboot_getvar(merged, key)

        product = vals.get('product')
        unlocked_raw = (vals.get('unlocked') or '').lower()
        unlocked = True if unlocked_raw in ('yes', 'true') else (False if unlocked_raw in ('no', 'false') else None)
        slot = vals.get('current-slot')
        is_userspace = (vals.get('is-userspace') or '').lower()
        slot_ok = (vals.get('slot-successful:a') or '').lower()
        slot_unbootable = (vals.get('slot-unbootable:a') or '').lower()
        slot_retries = (vals.get('slot-retry-count:a') or '').strip()
        userdata_raw = vals.get('partition-size:userdata') or ''

        detected['product'] = product
        detected['unlocked'] = unlocked
        detected['slot'] = slot

        if product != 'piano':
            checks.append(
                make_check(
                    'device.model',
                    'fail',
                    'ERR-DEV-MODEL',
                    f'Unexpected or unreadable device product {product!r}; only Xiaomi Pad 8 Pro (piano) is supported.',
                    action='Disconnect this device and attach a Xiaomi Pad 8 Pro (piano) in bootloader Fastboot.',
                    do_not='Do not bypass product checks or flash piano images onto another model.',
                    detected={'product': product, 'getvar_error': getvar_errors.get('product')},
                )
            )
            return found_serials

        checks.append(
            make_check('device.model', 'ok', 'OK-DEV-MODEL', 'Connected Fastboot device reports product=piano.', detected={'product': product})
        )

        if is_userspace == 'yes':
            checks.append(
                make_check(
                    'device.mode',
                    'fail',
                    'ERR-DEV-FASTBOOTD',
                    'Device is in userspace fastbootd, not bootloader Fastboot.',
                    action='Run `fastboot reboot bootloader` before running installer commands.',
                    do_not='Do not run tools/install from fastbootd.',
                )
            )
        elif is_userspace != 'no':
            checks.append(
                make_check(
                    'device.mode',
                    'fail',
                    'ERR-DEV-MODE',
                    f'Could not confirm bootloader Fastboot mode (is-userspace={vals.get("is-userspace")!r}).',
                    action='Reconnect USB in bootloader Fastboot (`fastboot reboot bootloader`) and rerun piano-doctor.py.',
                    do_not='Do not continue when fastboot getvar is-userspace is missing or failed.',
                    detected={'is_userspace': vals.get('is-userspace'), 'getvar_error': getvar_errors.get('is-userspace')},
                )
            )
        else:
            checks.append(make_check('device.mode', 'ok', 'OK-DEV-MODE', 'Bootloader Fastboot mode confirmed.'))

        if unlocked is not True:
            checks.append(
                make_check(
                    'device.bootloader',
                    'fail',
                    'ERR-DEV-LOCKED',
                    f'Bootloader is locked or unreadable (unlocked={vals.get("unlocked")!r}).',
                    action='Confirm the bootloader is unlocked via Xiaomi official process and fastboot responds cleanly.',
                    do_not='Do not attempt RAM boot or flashing on a locked or unreadable bootloader.',
                    detected={'unlocked': unlocked, 'getvar_error': getvar_errors.get('unlocked')},
                )
            )
        else:
            checks.append(make_check('device.bootloader', 'ok', 'OK-DEV-UNLOCKED', 'Bootloader is unlocked.'))

        if slot != 'a':
            checks.append(
                make_check(
                    'device.slot',
                    'fail',
                    'ERR-DEV-SLOT',
                    f'Active slot is {slot!r}; slot a is required.',
                    action='Stop and confirm Android A boots cleanly before changing slots.',
                    do_not='Do not blindly run `fastboot --set-active=a` after an OTA.',
                    detected={'slot': slot, 'getvar_error': getvar_errors.get('current-slot')},
                )
            )
        elif slot_unbootable != 'no':
            checks.append(
                make_check(
                    'device.slot',
                    'fail',
                    'ERR-DEV-SLOT-UNBOOTABLE',
                    f'Slot A is unbootable or unreadable (slot-unbootable:a={vals.get("slot-unbootable:a")!r}).',
                    action='Stop and inspect slot state and Android version consistency before continuing.',
                    do_not='Do not modify slot flags to force installation.',
                    detected={
                        'slot': slot,
                        'slot_unbootable_a': vals.get('slot-unbootable:a'),
                        'getvar_error': getvar_errors.get('slot-unbootable:a'),
                    },
                )
            )
        elif slot_ok not in ('yes', 'no') or not re.fullmatch(r'[0-7]', slot_retries):
            checks.append(
                make_check(
                    'device.slot',
                    'fail',
                    'ERR-DEV-SLOT-STATE',
                    f'Invalid or unreadable slot A flags (slot-successful:a={vals.get("slot-successful:a")!r}, slot-retry-count:a={vals.get("slot-retry-count:a")!r}).',
                    action='Reconnect in bootloader Fastboot and verify slot A health variables.',
                    do_not='Do not ignore missing or invalid slot A health flags.',
                    detected={
                        'slot': slot,
                        'slot_successful_a': vals.get('slot-successful:a'),
                        'slot_retry_count_a': vals.get('slot-retry-count:a'),
                    },
                )
            )
        elif slot_ok == 'no' and slot_retries == '0':
            checks.append(
                make_check(
                    'device.slot',
                    'fail',
                    'ERR-DEV-SLOT-RETRIES',
                    'Slot A is unconfirmed and has no retries left (slot-successful:a=no, slot-retry-count:a=0).',
                    action='Stop and inspect Android A boot health before running any installer command.',
                    do_not='Do not force persistent boot or ignore exhausted slot A retries.',
                    detected={'slot': slot, 'slot_successful_a': slot_ok, 'slot_retry_count_a': slot_retries},
                )
            )
        elif slot_ok == 'no':
            checks.append(
                make_check(
                    'device.slot',
                    'warn',
                    'WARN-DEV-SLOT-UNCONFIRMED',
                    f'Slot A is active but slot-successful:a=no (retries left: {slot_retries}).',
                    action='Boot Android A once and confirm it finishes booting cleanly before repeated restarts.',
                    do_not='Do not ignore unconfirmed slot flags on a dual-boot tablet.',
                    detected={'slot': slot, 'slot_successful_a': slot_ok, 'slot_retry_count_a': slot_retries},
                )
            )
        else:
            checks.append(make_check('device.slot', 'ok', 'OK-DEV-SLOT', 'Active slot is a and healthy.', detected={'slot': slot}))

        disk_gib = None
        if userdata_raw:
            try:
                ud_bytes = int(userdata_raw, 16)
                disk_gib = STOCK_USERDATA_SKUS.get(ud_bytes)
                detected['userdata_gib'] = round(ud_bytes / GIB, 2)
            except ValueError:
                pass
        if disk_gib is not None:
            detected['disk_gib'] = disk_gib
            detected['disk_sectors'] = DISK_PRESETS[disk_gib]
            rec_android, rec_macos = recommended_split(disk_gib)
            detected['recommended_android_gib'] = rec_android
            detected['recommended_macos_gib'] = rec_macos
            checks.append(
                make_check(
                    'device.storage',
                    'ok',
                    'OK-DEV-STORAGE',
                    f'Detected {disk_gib} GB UFS SKU (recommended split: --android-gib {rec_android}, macos ~{rec_macos} GiB).',
                    detected={'disk_gib': disk_gib, 'recommended_android_gib': rec_android, 'recommended_macos_gib': rec_macos},
                )
            )
        else:
            checks.append(
                make_check(
                    'device.storage',
                    'warn',
                    'WARN-DEV-STORAGE',
                    'Fastboot did not report a known stock userdata length. Verify the disk geometry before building.',
                    action='Build the RAM installer with tools/installer-build, then use tools/install inspect '
                           '--installer-image to read the 4096-byte sector count before building a bundle.',
                    do_not='Do not pass --disk-gib 512 on a 256 GB tablet.',
                )
            )
        return found_serials

    # ADB path (read-only getprop / blockdev)
    serial = adb_devices[0]
    detected['transport'] = 'adb'
    product = run_cmd([adb_bin, '-s', serial, 'shell', 'getprop', 'ro.product.device']).stdout.strip()
    slot_suffix = run_cmd([adb_bin, '-s', serial, 'shell', 'getprop', 'ro.boot.slot_suffix']).stdout.strip()
    boot_done = run_cmd([adb_bin, '-s', serial, 'shell', 'getprop', 'sys.boot_completed']).stdout.strip()
    build_inc = run_cmd([adb_bin, '-s', serial, 'shell', 'getprop', 'ro.build.version.incremental']).stdout.strip()
    slot = slot_suffix.lstrip('_') if slot_suffix else None
    detected['product'] = product or None
    detected['slot'] = slot
    detected['android_build'] = build_inc or None

    if product != 'piano':
        checks.append(
            make_check(
                'device.model',
                'fail',
                'ERR-DEV-MODEL',
                f'Unexpected ADB device ro.product.device={product!r}; only piano is supported.',
                action='Disconnect this device and attach a Xiaomi Pad 8 Pro (piano).',
                do_not='Do not continue with a non-piano device.',
                detected={'product': product},
            )
        )
        return found_serials
    checks.append(make_check('device.model', 'ok', 'OK-DEV-MODEL', 'Connected ADB device reports ro.product.device=piano.', detected={'product': product}))

    if slot != 'a':
        checks.append(
            make_check(
                'device.slot',
                'fail',
                'ERR-DEV-SLOT',
                f'Active Android slot suffix is {slot_suffix!r}; slot _a is required.',
                action='Verify Android A state and backup versions before switching slots.',
                do_not='Do not blindly switch slots after an OTA.',
                detected={'slot': slot},
            )
        )
    elif boot_done != '1':
        checks.append(
            make_check(
                'device.slot',
                'warn',
                'WARN-DEV-BOOT',
                f'Android A has not reported sys.boot_completed=1 (got {boot_done!r}).',
                action='Wait for Android A to finish booting completely before entering Fastboot.',
                do_not='Do not assume Android A is healthy until sys.boot_completed=1.',
                detected={'slot': slot, 'boot_completed': boot_done},
            )
        )
    else:
        checks.append(
            make_check(
                'device.slot',
                'ok',
                'OK-DEV-SLOT',
                f'Android A booted cleanly (build {build_inc or "unknown"}).',
                detected={'slot': slot, 'android_build': build_inc},
            )
        )

    blk_res = run_cmd([adb_bin, '-s', serial, 'shell', 'blockdev', '--getsize64', '/dev/block/sda'])
    disk_gib = None
    if blk_res.returncode == 0 and blk_res.stdout.strip().isdigit():
        disk_gib = map_storage_sku(int(blk_res.stdout.strip()))
    if disk_gib is not None:
        detected['disk_gib'] = disk_gib
        detected['disk_sectors'] = DISK_PRESETS[disk_gib]
        rec_android, rec_macos = recommended_split(disk_gib)
        detected['recommended_android_gib'] = rec_android
        detected['recommended_macos_gib'] = rec_macos
        checks.append(
            make_check(
                'device.storage',
                'ok',
                'OK-DEV-STORAGE',
                f'Detected {disk_gib} GB UFS SKU (recommended split: --android-gib {rec_android}, macos ~{rec_macos} GiB).',
                detected={'disk_gib': disk_gib, 'recommended_android_gib': rec_android, 'recommended_macos_gib': rec_macos},
            )
        )
    else:
        checks.append(
            make_check(
                'device.storage',
                'warn',
                'WARN-DEV-STORAGE',
                'Could not read /dev/block/sda size over ADB (non-root shell).',
                action='Reboot into bootloader Fastboot and rerun piano-doctor.py to detect 256/512 GB SKU.',
                do_not='Do not guess --disk-gib 512 on a 256 GB tablet.',
            )
        )
    return found_serials


def compute_next_command(
    overall_status: str,
    detected: dict,
    *,
    inputs_dir: Path | None,
    output_dir: Path | None,
    work_dir: Path | None,
) -> str:
    if overall_status == 'fail':
        cmd = 'python3 tools/piano-doctor.py --collect-logs piano-doctor-logs.zip'
        if work_dir is not None:
            cmd += f' --work-dir {shlex.quote(str(work_dir))}'
        return cmd
    disk_gib = detected.get('disk_gib')
    inputs = str(inputs_dir or '/path/to/inputs')
    output = output_dir or Path('/path/to/out-piano')
    if disk_gib in (256, 512):
        return shlex.join([
            'python3', 'tools/build', 'bundle', '--inputs', inputs, '--output', str(output),
            '--layout', 'android-macos', '--disk-gib', str(disk_gib), '--android-gib', str(MIN_ANDROID_GIB),
        ])
    # A resized userdata partition tells us nothing about total capacity. No bundle exists yet.
    ram = output / 'ram-installer'
    build = shlex.join(['python3', 'tools/installer-build', '--inputs', inputs, '--output', str(ram)])
    inspect = shlex.join([
        'python3', 'tools/install', 'inspect', '--serial', 'YOUR_FASTBOOT_SERIAL',
        '--installer-image', str(ram / 'installer.img'), '--work', str(work_dir or '/path/to/install-piano'),
    ])
    return build + ' && ' + inspect


def run_doctor(
    *,
    inputs_dir: Path | None = None,
    output_dir: Path | None = None,
    work_dir: Path | None = None,
    no_device: bool = False,
    run_cmd=_default_run_cmd,
    which=shutil.which,
    library_exists=_default_library_exists,
    free_gib=_default_free_gib,
    kvm_accessible=lambda: os.access('/dev/kvm', os.R_OK | os.W_OK),
    proc_version: str | None = None,
    meminfo: str | None = None,
    mounts_text: str | None = None,
    sys_platform: str | None = None,
    machine: str | None = None,
    py_version: tuple[int, int, int] | None = None,
    cpu_count: int | None = None,
) -> tuple[dict, list[str]]:
    checks: list[dict] = []
    detected: dict = {
        'is_wsl2': False,
        'disk_gib': None,
        'disk_sectors': None,
        'slot': None,
        'product': None,
        'unlocked': None,
        'transport': None,
        'recommended_android_gib': None,
        'recommended_macos_gib': None,
    }
    if proc_version is None:
        proc_version = _read_text_safe(Path('/proc/version'))
    if meminfo is None:
        meminfo = _read_text_safe(Path('/proc/meminfo'))
    if mounts_text is None:
        mounts_text = _read_text_safe(Path('/proc/mounts'))
    if sys_platform is None:
        sys_platform = sys.platform
    if machine is None:
        machine = platform.machine()
    if py_version is None:
        py_version = tuple(sys.version_info[:3])
    if cpu_count is None:
        cpu_count = os.cpu_count() or 1

    is_wsl2 = _check_host(
        checks,
        detected,
        run_cmd=run_cmd,
        which=which,
        library_exists=library_exists,
        kvm_accessible=kvm_accessible,
        proc_version=proc_version,
        meminfo=meminfo,
        sys_platform=sys_platform,
        machine=machine,
        py_version=py_version,
        cpu_count=cpu_count,
        no_device=no_device,
    )
    _check_output(checks, output_dir, free_gib=free_gib, mounts_text=mounts_text)
    if inputs_dir is not None:
        _check_inputs(checks, inputs_dir)
    if work_dir is not None:
        _check_work_dir(checks, work_dir)

    serials: list[str] = []
    if not no_device:
        serials = _check_device(checks, detected, run_cmd=run_cmd, which=which, is_wsl2=is_wsl2)

    statuses = {c['status'] for c in checks}
    overall = 'fail' if 'fail' in statuses else ('warn' if 'warn' in statuses else 'ok')
    report = {
        'schema_version': SCHEMA_VERSION,
        'profile': 'feat/turnipmetal',
        'overall_status': overall,
        'detected': detected,
        'checks': checks,
        'next_command': compute_next_command(
            overall, detected, inputs_dir=inputs_dir, output_dir=output_dir, work_dir=work_dir
        ),
    }
    return report, serials


def _repo_meta(run_cmd) -> str:
    version = _read_text_safe(REPO / 'VERSION').strip() or 'unknown'
    head = run_cmd(['git', '-C', str(REPO), 'rev-parse', 'HEAD'])
    status = run_cmd(['git', '-C', str(REPO), 'status', '--short'])
    lines = [
        f'version={version}',
        f'head={head.stdout.strip() if head.returncode == 0 else "unknown"}',
        'status:',
        (status.stdout.rstrip() if status.returncode == 0 else 'unavailable'),
    ]
    return '\n'.join(lines) + '\n'


def collect_logs(
    bundle_path: Path,
    report: dict,
    *,
    work_dir: Path | None = None,
    extra_secrets: tuple[str, ...] = (),
    run_cmd=_default_run_cmd,
) -> list[str]:
    """Create a read-only redacted diagnostic zip bundle."""
    bundle_path = bundle_path.resolve()
    bundle_path.parent.mkdir(parents=True, exist_ok=True)
    included = ['doctor.json', 'repo-meta.txt']
    report_text = redact_text(json.dumps(report, indent=2, sort_keys=True) + '\n', extra_secrets)
    meta_text = redact_text(_repo_meta(run_cmd), extra_secrets)

    with zipfile.ZipFile(bundle_path, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr('doctor.json', report_text)
        zf.writestr('repo-meta.txt', meta_text)

        if work_dir is not None and work_dir.resolve().is_dir():
            root = work_dir.resolve()
            collected = 0
            for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
                # Avoid walking into binary backup images or identity dirs.
                dirnames[:] = sorted(d for d in dirnames if d not in ('backup', 'identity', '.git'))
                for fname in sorted(filenames):
                    if collected >= MAX_COLLECT_FILES:
                        break
                    fpath = Path(dirpath) / fname
                    if fpath.is_symlink() or not fpath.is_file():
                        continue
                    if is_secret_name(fname):
                        continue
                    low = fname.lower()
                    allow = (
                        fpath.suffix.lower() in ALLOW_LOG_EXTS
                        or low.startswith('gpt')
                        or low.startswith('pstore')
                    )
                    if not allow:
                        continue
                    try:
                        with fpath.open('rb') as stream:
                            raw = stream.read(MAX_LOG_BYTES)
                    except OSError:
                        continue
                    if b'\x00' in raw[:4096]:
                        continue
                    rel = fpath.relative_to(root).as_posix()
                    text = redact_text(raw.decode('utf-8', errors='replace'), extra_secrets)
                    zf.writestr(f'work-logs/{rel}', text)
                    included.append(f'work-logs/{rel}')
                    collected += 1
    return included


def format_human(report: dict) -> str:
    tag_map = {'ok': '[OK]', 'warn': '[WARN]', 'fail': '[FAIL]'}
    lines = [
        f"piano-doctor ({report['profile']}) — status: {report['overall_status'].upper()}",
        '',
    ]
    for chk in report['checks']:
        tag = tag_map.get(chk['status'], '[INFO]')
        lines.append(f"{tag:6} [{chk['code']}] {chk['summary']}")
        if chk['status'] != 'ok' and chk.get('action'):
            lines.append(f"       ACTION: {chk['action']}")
        if chk['status'] != 'ok' and chk.get('do_not'):
            lines.append(f"       DO NOT: {chk['do_not']}")
    lines.append('')
    lines.append(f"NEXT COMMAND: {report['next_command']}")
    return '\n'.join(lines)


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument('--inputs', type=Path, help='Local external inputs directory to check (metadata-only)')
    p.add_argument('--output', type=Path, help='Build output directory to check free space and tmpfs risk')
    p.add_argument('--work-dir', type=Path, help='Installer work directory (backup verification & log collection)')
    p.add_argument('--no-device', action='store_true', help='Skip live fastboot/adb device probing')
    p.add_argument('--json', action='store_true', help='Emit machine-readable JSON report (schema_version: 1)')
    p.add_argument('--collect-logs', type=Path, metavar='PATH.ZIP', help='Write a redacted diagnostic zip bundle')
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    report, serials = run_doctor(
        inputs_dir=args.inputs,
        output_dir=args.output,
        work_dir=args.work_dir,
        no_device=args.no_device,
    )
    if args.collect_logs is not None:
        included = collect_logs(
            args.collect_logs,
            report,
            work_dir=args.work_dir,
            extra_secrets=tuple(serials),
        )
        if not args.json:
            print(f'Collected {len(included)} redacted diagnostic file(s) -> {args.collect_logs}', file=sys.stderr)
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(format_human(report))
    return 2 if report['overall_status'] == 'fail' else 0


if __name__ == '__main__':
    raise SystemExit(main())
