# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate Data overlay entries from seed settings and the original preference files."""
import datetime
import hashlib
import os
from pathlib import Path
import plistlib
import re
import tomllib
import uuid

SOFTWARE_UPDATE = 'Library/Preferences/com.apple.SoftwareUpdate.plist'
MANAGED_UPDATE = 'Library/Managed Preferences/com.apple.SoftwareUpdate.plist'
UPDATE_KEYS = ('AutomaticDownload', 'AutomaticallyInstallMacOSUpdates', 'ConfigDataInstall',
               'CriticalUpdateInstall', 'SplatEnabled')
ALLOW_UPDATES = 'private/var/db/piano-allow-macos-updates'
LOGIN = 'Library/Preferences/com.apple.loginwindow.plist'
DISABLED_DIR = 'private/var/db/com.apple.xpc.launchd'
DISABLED = DISABLED_DIR + '/disabled.plist'
USERS = 'private/var/db/dslocal/nodes/Default/users'
STAFF = 'private/var/db/dslocal/nodes/Default/groups/staff.plist'
ADMIN = 'private/var/db/dslocal/nodes/Default/groups/admin.plist'
# The same relative path holds the system-wide and each account's global preferences.
GLOBAL = 'Library/Preferences/.GlobalPreferences.plist'
HITOOLBOX = 'Library/Preferences/com.apple.HIToolbox.plist'
TEMPLATE = 'Library/User Template'

# Jobs that do harm when they run on this tablet (the image applies the same list at every boot): system-domain labels,
# and labels after gui/ for each account's session.
JOBS = [line.split('#', 1)[0].strip() for line in Path(__file__).with_name('disabled-jobs').read_text().splitlines()]
DESKTOP_DISABLED = tuple(job for job in JOBS if job and not job.startswith('gui/'))
USER_DISABLED = tuple(job.removeprefix('gui/') for job in JOBS if job.startswith('gui/'))


# With Setup Assistant skipped, the recipe's language goes where the assistant writes it: AppleLanguages and
# AppleLocale in the system-wide domain (read by the login window) and in the account's.
LANGUAGE = 'zh-Hans'
LOCALES = {'zh-Hans': 'zh_CN', 'en': 'en_US'}
# Localized user templates that still carry pre-ISO folder names.
LEGACY_TEMPLATES = {'en': 'English', 'ja': 'Japanese', 'fr': 'French', 'de': 'German',
                    'es': 'Spanish', 'it': 'Italian', 'nl': 'Dutch'}
# Input method modes enabled beside the ABC layout, which stays selected.
INPUT_MODES = {'zh-Hans': ('com.apple.inputmethod.SCIM', 'com.apple.inputmethod.SCIM.ITABC')}
# The time zone Setup Assistant would set from the location, by the locale's region (recipe key time_zone overrides):
# unlocking Date & Time in System Settings needs Apple's credential manager, which this hardware lacks.
TIME_ZONES = {'CN': 'Asia/Shanghai'}
SYMLINK = 0o120755
# Short names a new account cannot take: every name without a leading underscore in the Data template's user records (a
# service account such as _www also answers to www), and Shared, which on the case-insensitive Data volume is the same
# home folder.
RESERVED = (
    'root daemon nobody shared amavisd appowner appserver atsserver calendar clamav cyrusimap devdocs eppc ftp jabber lp '
    'mailman mcxalr mysql postfix qtss sandbox securityagent spotlight sshd teamsserver tokend unknown windowserver www'
).split()
ABC = {'InputSourceKind': 'Keyboard Layout', 'KeyboardLayout ID': 252, 'KeyboardLayout Name': 'ABC'}


def skips_setup(settings):
    return settings.get('skip_setup', bool(settings.get('user')))


def localization(settings):
    """AppleLanguages, AppleLocale and the user template folders to try, for the recipe's language."""
    language = settings.get('language', LANGUAGE)
    locale = settings.get('locale', LOCALES.get(language, ''))
    parts = re.fullmatch(r'[a-z]{2,3}(?:[-_][A-Z][a-z]{3})?_([A-Z]{2})', locale)
    if not re.fullmatch(r'[a-z]{2,3}(?:-[A-Z][a-z]{3})?', language) or not parts:
        raise ValueError(f'set language and locale, as in zh-Hans and zh_CN (got {language!r}, {locale!r})')
    base, region = language.split('-')[0], parts[1]
    languages = [f'{language}-{region}'] + ([] if base == 'en' else [f'en-{region}'])
    templates = [f'{locale}.lproj', f'{base}.lproj', f'{LEGACY_TEMPLATES.get(base, base)}.lproj']
    return languages, locale, list(dict.fromkeys(templates))


def user_templates(settings):
    """Localized user template folders for the seeded home, first present wins; English.lproj after them."""
    return localization(settings)[2] if skips_setup(settings) else []


def input_sources(language):
    if language not in INPUT_MODES:
        return None
    bundle, mode = INPUT_MODES[language]
    enabled = [ABC, {'Bundle ID': bundle, 'InputSourceKind': 'Keyboard Input Method'},
               {'Bundle ID': bundle, 'Input Mode': mode, 'InputSourceKind': 'Input Mode'}]
    return {'AppleEnabledInputSources': enabled, 'AppleSelectedInputSources': [ABC],
            'AppleCurrentKeyboardLayoutInputSourceID': 'com.apple.keylayout.ABC'}


def launchd_overrides(previous, jobs=DESKTOP_DISABLED):
    original = plistlib.loads(previous) if previous is not None else {}
    disabled = original.copy()
    disabled.update(dict.fromkeys(jobs, True))
    if disabled == original:
        return previous
    return plistlib.dumps(disabled, fmt=plistlib.FMT_BINARY)


def update_preferences(path, originals, recipe=None):
    """Overlay a recipe on the template before applying ordinary update defaults."""
    disable = path == SOFTWARE_UPDATE and ALLOW_UPDATES not in originals
    if not disable and path not in originals:
        return recipe
    values = plistlib.loads(originals[path]) if path in originals else {}
    if recipe is not None:
        values.update(plistlib.loads(recipe))
    if disable:
        values.update(dict.fromkeys(UPDATE_KEYS, False))
    return plistlib.dumps(values, fmt=plistlib.FMT_BINARY)


def files(settings, originals, recipe_paths=()):
    """Yield (path, bytes, mode, uid, gid) for an optional local desktop account."""
    def updated(path, additions, mode=0o644, uid=0, gid=0):
        values = plistlib.loads(originals[path]) if path in originals else {}
        values.update(additions)
        return path, plistlib.dumps(values, fmt=plistlib.FMT_BINARY), mode, uid, gid

    previous = originals.get(DISABLED)
    disabled = launchd_overrides(previous)
    if disabled != previous:
        yield DISABLED, disabled, 0o644, 0, 0
    if skips_setup(settings):
        yield 'private/var/db/.AppleSetupDone', b'', 0o644, 0, 0
        languages, locale, templates = localization(settings)
        yield updated(GLOBAL, {'AppleLanguages': languages, 'AppleLocale': locale})
        zone = settings.get('time_zone', TIME_ZONES.get(locale.rsplit('_', 1)[-1]))
        if zone:
            if not re.fullmatch(r'[A-Za-z_]+(?:/[A-Za-z0-9_+-]+)*', zone):
                raise ValueError(f'invalid time zone {zone!r}')
            yield 'private/etc/localtime', ('/var/db/timezone/zoneinfo/' + zone).encode(), SYMLINK, 0, 0
        board = tomllib.loads((Path(__file__).resolve().parents[1] / 'boards' / os.environ.get('BOARD', 'piano') / 'board.toml').read_text())
        yield updated('Library/Preferences/com.apple.keyboardtype.plist',
                      {'keyboardtype': dict(board['desktop']['keyboard_types'])})
    # macOS updates need Apple's personalised boot, which this hardware cannot take. Keep in sync with project-links.sh.
    if ALLOW_UPDATES not in originals:
        if SOFTWARE_UPDATE not in recipe_paths:
            yield SOFTWARE_UPDATE, update_preferences(SOFTWARE_UPDATE, originals), 0o644, 0, 0
        # 26C62 removes AutomaticCheckEnabled from ordinary preferences. Exact XML identifies our policy at opt-out.
        if MANAGED_UPDATE not in originals and MANAGED_UPDATE not in recipe_paths:
            # Keep key order and a distinctive blank line. A byte-identical copy is indistinguishable.
            values = dict.fromkeys(('AutomaticCheckEnabled', *UPDATE_KEYS), False)
            policy = plistlib.dumps(values, sort_keys=False).replace(b'<dict>\n', b'<dict>\n\n', 1)
            yield MANAGED_UPDATE, policy, 0o644, 0, 0
    name = settings.get('user')
    if not name:
        if settings.get('auto_login') or settings.get('accessibility_keyboard'):
            raise ValueError('desktop options require a user')
        return
    if not re.fullmatch(r'[a-z][a-z0-9_]{0,30}', name):
        raise ValueError('invalid local account name')
    if name.lower() in RESERVED:
        raise ValueError(f'reserved local account name: {name}')
    password = settings['password'].encode()
    if not password or b'\0' in password:
        raise ValueError('supply a nonempty account password')
    uid = 501
    accounts = [plistlib.loads(data) for path, data in originals.items() if path.startswith(USERS + '/')]
    if any(name in a.get('name', []) or str(uid) in a.get('uid', []) for a in accounts):
        raise ValueError(f'user name {name} or UID {uid} already present in Data template')
    home = 'Users/' + name
    salt = os.urandom(32)
    rounds = 100000
    verifier = hashlib.pbkdf2_hmac('sha512', password, salt, rounds, 128)
    shadow = plistlib.dumps({'SALTED-SHA512-PBKDF2': dict(entropy=verifier, iterations=rounds, salt=salt)},
                            fmt=plistlib.FMT_BINARY)
    # Omit ;DisabledTags;SecureToken so opendirectoryd (PlistFile.bundle) can grant a software SecureToken
    # via KeyStoreStandIn (aks_fv_*) on authentication, as for accounts created in System Settings.
    record = dict(name=[name], realname=[name], uid=[str(uid)], gid=['20'], home=['/' + home],
                  shell=['/bin/zsh'], generateduid=[str(uuid.uuid4()).upper()], passwd=['********'],
                  authentication_authority=[';ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2>'],
                  ShadowHashData=[shadow])
    yield updated(f'{USERS}/{name}.plist', record, 0o600)
    # The only account is an administrator, as the first account Setup Assistant creates on a Mac.
    for group in (STAFF, ADMIN):
        if group in originals:
            members = plistlib.loads(originals[group])
            for key, member in (('users', name), ('groupmembers', record['generateduid'][0])):
                if member not in members.setdefault(key, []):
                    members[key].append(member)
            yield updated(group, members, 0o600)
    if skips_setup(settings):
        yield home + '/.skipbuddy', b'', 0o600, uid, 20
        languages, locale, templates = localization(settings)
        # The home starts from the first localized template present (data-template.sh): keep its values.
        copied = next((originals[p] for p in (f'{TEMPLATE}/{t}/{GLOBAL}' for t in templates + ['English.lproj'])
                       if p in originals), None)
        values = plistlib.loads(copied) if copied else {}
        values.update(AppleLanguages=languages, AppleLocale=locale)
        yield f'{home}/{GLOBAL}', plistlib.dumps(values, fmt=plistlib.FMT_BINARY), 0o600, uid, 20
        sources = input_sources(settings.get('language', LANGUAGE))
        if sources:
            yield f'{home}/{HITOOLBOX}', plistlib.dumps(sources, fmt=plistlib.FMT_BINARY), 0o600, uid, 20
    login = {}
    if settings.get('auto_login'):
        login['autoLoginUser'] = name
        built = datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None, microsecond=0)
        yield 'private/var/db/piano-build-utc', built.strftime('%m%d%H%M%Y.%S\n').encode(), 0o644, 0, 0
        key = bytes.fromhex('7d895223d2bcddeaa3b91f')
        padded = password + b'\0'
        padded += bytes(-len(padded) % 12)
        encoded = bytes(b ^ key[i % len(key)] for i, b in enumerate(padded))
        yield 'private/etc/kcpassword', encoded, 0o600, 0, 0
    if settings.get('accessibility_keyboard'):
        # AssistiveControlType 2 is the keyboard, as the System Settings switch writes it; the login window reads the
        # same keys from loginwindow's accessibilitySettings.
        keyboard = {'virtualKeyboardOnOff': True, 'AssistiveControlType': 2}
        login['accessibilitySettings'] = keyboard
        yield updated(home + '/Library/Preferences/com.apple.universalaccess.plist',
                      {**keyboard, 'virtualKeyboardEnabledByAccessibility': True}, uid=uid, gid=20)
    if USER_DISABLED:
        yield f'{DISABLED_DIR}/disabled.{uid}.plist', launchd_overrides(None, USER_DISABLED), 0o644, 0, 0
    if login:
        yield updated(LOGIN, login)
