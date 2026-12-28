# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage localized main-bundle resources for the Darwin AppKit fixture."""
from pathlib import Path
import plistlib
import shutil
import sys

MENU = Path(__file__).resolve().parents[1]
LANGUAGES = ('en', 'zh-Hans', 'zh-Hant')


def stage(app: Path):
    contents = app / 'Contents'
    (contents / 'MacOS').mkdir(parents=True, exist_ok=True)
    (contents / 'Info.plist').write_bytes(plistlib.dumps({
        'CFBundleIdentifier': 'org.piano.status.popover-test',
        'CFBundleExecutable': 'popover-test',
        'CFBundlePackageType': 'APPL',
        'CFBundleDevelopmentRegion': 'en',
        'CFBundleLocalizations': list(LANGUAGES),
        'LSUIElement': True,
    }))
    for lang in LANGUAGES:
        name = f'{lang}.lproj'
        directory = contents / 'Resources' / name
        directory.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(MENU / name / 'Localizable.strings', directory / 'Localizable.strings')


if __name__ == '__main__':
    stage(Path(sys.argv[1]))
