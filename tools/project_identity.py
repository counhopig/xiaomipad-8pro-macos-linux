# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Project version and attribution shared by the boot and image builders."""
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tomllib

ROOT = Path(__file__).resolve().parents[1]
OWNER = 'counhopig'
NAME = 'xiaomipad-8pro-macos-linux'
# The UniXNU/DarwinBoot revision of boot/darwin/DarwinBoot (see NOTICE); it names the loader in the firmware identity.
DARWINBOOT = '8544957e04bdc43e2aac9243764ac16979f15c42'
URL = f'https://github.com/{OWNER}/{NAME}'
# README of the installed identity directory, in both documentation languages.
README = {
    'README': f"""小米平板 8 Pro 原生 macOS
项目：{URL} ，移植：counhopig，上游：yzddmr6、lenzhang。

本目录的 VERSION 记录项目版本、提交号和 UTC 构建日期；NOTICE、LICENSE、LICENSES 和 components 是项目与各组件的声明和许可。

本目录和项目的应用、工具都在启动载荷 BOOT.BIN 的只读项目映像里，随升级一起更换，Data 卷里你的数据不动。本目录的版本不能代替对当前载入内核的检查：在终端运行 `ioreg -p IODeviceTree -n chosen -r -l` 看 system-firmware-version，或运行 `uname -v`。

升级：从项目地址取得新版本，按其中 docs/INSTALL.md 的“升级”一节运行 tools/install update。
""",
    'README.en': f"""Native macOS on the Xiaomi Pad 8 Pro
Project: {URL} ; port by counhopig, based on work by yzddmr6 and lenzhang.

Here, VERSION records the project version, commit and UTC build date. NOTICE, LICENSE, LICENSES and components hold the notices and licenses of the project and its components.

This directory and the project's apps and tools live in the read-only project image inside the boot payload BOOT.BIN and are replaced by upgrades; your data on the Data volume is left alone. This directory's version does not replace checking the loaded kernel: run `ioreg -p IODeviceTree -n chosen -r -l` in Terminal for system-firmware-version, or `uname -v`.

To upgrade, get the new release from the project URL and run tools/install update as the Upgrade section of its docs/INSTALL.en.md describes.
""",
}


def version():
    return (ROOT / 'VERSION').read_text().strip()


def version_parts(v):
    """Validate the project spelling within XNU's OSKextParseVersionString bounds."""
    component = r'(?:0|[1-9][0-9]{0,3})'
    pattern = rf'({component}\.{component}\.{component})' r'(?:-(dev|alpha|beta|rc)([1-9][0-9]{0,2}))?'
    match = re.fullmatch(pattern, v) if isinstance(v, str) else None
    if not match:
        raise ValueError(f'Invalid project version: {v!r}')
    number = int(match[3] or 0)
    if number > 255:
        raise ValueError(f'Invalid project version stage: {v!r}')
    return match[1], match[2], number


def bundle_version(v=None):
    """Use XNU stage suffixes only for bundle versions and their dependencies."""
    core, stage, number = version_parts(version() if v is None else v)
    if stage is None:
        return core
    suffix = {'dev': 'd', 'alpha': 'a', 'beta': 'b', 'rc': 'fc'}[stage]
    return f'{core}{suffix}{number}'


def revision():
    # The builder passes the revision into its containers, which cannot read a worktree's git directory.
    override = os.environ.get('PROJECT_REVISION', '').strip()
    if override:
        return override
    try:
        identity = json.loads((ROOT.parent / 'release-identity.json').read_bytes())
    except (FileNotFoundError, ValueError):
        identity = None
    commit = identity.get('commit') if isinstance(identity, dict) else None
    if isinstance(commit, str) and re.fullmatch('[0-9a-fA-F]{12,40}', commit):
        return commit[:12].lower()
    return subprocess.check_output(
        ['git', '-C', ROOT, 'rev-parse', '--short=12', 'HEAD'], text=True).strip()


def firmware():
    uefi = tomllib.loads((ROOT / 'pins/firmware.lock.toml').read_text())
    loader = f"DarwinBoot {DARWINBOOT[:12]} / UEFI {uefi['tree'][0]['commit'][:12]}"
    values = {'system-firmware-version': f'{NAME} {version()} ({revision()})',
              'firmware-version': loader}
    if any(len(v.encode()) >= 128 for v in values.values()):
        raise ValueError('Firmware identity exceeds the XNU 128-byte buffer')
    return values


def bundle(info, descriptor):
    # An explicit empty string denotes an original project component.
    authors = descriptor['copyright']
    if not isinstance(authors, str):
        raise ValueError('Bundle copyright must be a string')
    release = version()
    info['CFBundleVersion'] = bundle_version(release)
    info['CFBundleShortVersionString'] = release
    prefix = f'{authors}; ' if authors else ''
    info['NSHumanReadableCopyright'] = prefix + f'Copyright © 2026 counhopig; upstream yzddmr6 & lenzhang · github.com/{OWNER}/{NAME}'
    return info


def kext_entries(entries, descriptors):
    compatible = bundle_version()
    for entry in entries:
        identifier = entry.get('CFBundleIdentifier')
        if identifier in descriptors:
            bundle(entry, descriptors[identifier])
            if 'OSBundleCompatibleVersion' in entry:
                entry['OSBundleCompatibleVersion'] = compatible
        for dependency in entry.get('OSBundleLibraries', {}):
            if dependency in descriptors:
                entry['OSBundleLibraries'][dependency] = compatible


def stage(directory):
    # directory holds only the identity: start empty, so a file removed from the repository leaves the image too.
    shutil.rmtree(directory, ignore_errors=True)
    target = directory / 'Library/Application Support' / NAME
    target.mkdir(parents=True, exist_ok=True)
    date = datetime.fromtimestamp(int(os.environ['SOURCE_DATE_EPOCH']), timezone.utc) if 'SOURCE_DATE_EPOCH' in os.environ else datetime.now(timezone.utc)
    (target / 'VERSION').write_text(f'{version()}\ncommit={revision()}\nbuilt={date.date().isoformat()}\n')
    shutil.copyfile(ROOT / 'NOTICE', target / 'NOTICE')
    shutil.copyfile(ROOT / 'LICENSE', target / 'LICENSE')
    for source in (ROOT / 'LICENSES').glob('*.txt'):
        (target / 'LICENSES').mkdir(exist_ok=True)
        shutil.copyfile(source, target / 'LICENSES' / source.name)
    # Preserve the full component notices and original license texts as well.
    for source in sorted((ROOT / 'drivers').rglob('*')):
        if source.is_file() and source.name in ('LICENSE', 'NOTICE', 'NOTICE.md'):
            dest = target / 'components' / source.relative_to(ROOT)
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, dest)
    for name, text in README.items():
        (target / name).write_text(text)
    return target
