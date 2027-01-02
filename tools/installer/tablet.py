# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Xiaomi Pad 8 Pro local transactions. Host and touch use the same GPT, boot, ESP and update checks."""
import argparse
from contextlib import contextmanager, nullcontext
from dataclasses import asdict, replace
import errno
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import socket
import ssl
import subprocess
import urllib.error
import urllib.request
import uuid

import esp_firmware
import identity
import isc_volumes
import main
import owner_inputs
import sensors
import stock_device
import system_disk
from layout import (CFG, ESP_NAME, GIB, LAYOUT_SYSTEMS, MACOS_NAME, MIB, NVRAM_NAME, PROTECTED_COUNT,
                    SECTOR, commands, need, parse, plan, stock, validate)
from ram_scratch import Scratch
from transaction import UPDATE_TXN, parse_update_txn
from transport import LocalSerial

REPO = main.REPO
DIR = 'EFI/DARWIN/setup'
STATE = DIR + '/state.json'
BACKUP = 'EFI/piano-installer/backup'
STAGED = DIR + '/update'
UPDATE_FILES = dict(payload='BOOT.BIN', version='VERSION', uni_xnu_efi='UniXNU.efi',
                    stage0='stage0.bin', uefi_esp='uefi-esp.img')
UPDATE_TARGET = STAGED + '/target.json'
SELF_IMAGE = Path('/bin/installer-self-image')
SELF_IMAGE_TIMEOUT = 180  # Commit 3500c371 bounds each publish or confirmation helper invocation.
PENDING = DIR + '/pending-installer.json'
CLEANUP = DIR + '/confirmed-installer.json'
RELEASE_MANIFEST = 'installer-manifest.json'
ENVIRONMENT_FILES = {'installer.img', 'Image', 'initramfs.img', 'piano.dtb', 'cmdline'}
ASSETS = 'https://github.com/counhopig/xiaomipad-8pro-macos-linux/releases/download'
ESP_MOUNT = '/run/setup-esp'
BOOT = 'EFI/DARWIN/BOOT.BIN'
VERSION = 'EFI/DARWIN/VERSION'
LIVE = '/dev/disk/by-partlabel/'
LAYOUTS = ('android-macos', 'android-linux-macos')
LEAST_GIB = {'android': CFG['android_gib'], 'linux': CFG['linux_root_gib'] + 8, 'macos': CFG['macos_gib']}
MIN_BATTERY = 30
MODES = ('update', 'reinstall-macos', 'install', 'restore-android', 'update-installer')
RELEASES_API = 'https://api.github.com/repos/counhopig/xiaomipad-8pro-macos-linux/releases'
# Linux sends a SYN at 0, 1, 3 and 7 s (initial RTO 1 s, RFC 6298 2.1, doubled each time): four tries.
RELEASE_TIMEOUT = 15
# Language, locale and time zone of each region the installer offers; the Wi-Fi country code is the locale's region.
REGIONS = {
    'zh_CN': ('zh-Hans', 'zh_CN', 'Asia/Shanghai'),
    'zh_TW': ('zh-Hant', 'zh_TW', 'Asia/Taipei'),
    'en_US': ('en', 'en_US', 'America/New_York'),
    'en_GB': ('en', 'en_GB', 'Europe/London'),
    'ja_JP': ('ja', 'ja_JP', 'Asia/Tokyo'),
    'ko_KR': ('ko', 'ko_KR', 'Asia/Seoul'),
}
ASSEMBLY = REPO / 'tools/build-support/tablet.py'
RELEASE = Path('/opt/installer/release.json')
DESKTOP = runpy.run_path(str(REPO / 'tools/build-support/desktop.py'))
version_parts = runpy.run_path(str(REPO / 'tools/project_identity.py'))['version_parts']


def recipe(region, user=DESKTOP['DEFAULT_USER'], password=DESKTOP['DEFAULT_PASSWORD']):
    """The recipe (docs/BUILD.md, custom account and files) for REGION and the account, the default one unless given."""
    language, locale, zone = REGIONS[region]
    return (f'[settings]\nuser = {json.dumps(user)}\npassword = {json.dumps(password, ensure_ascii=False)}\n'
            'auto_login = true\nskip_setup = true\n'
            f'language = "{language}"\nlocale = "{locale}"\ntime_zone = "{zone}"\n')


def parse_version(text):
    """Order an installed candidate below its final release and above older releases."""
    try:
        core, stage, number = version_parts(text)
    except ValueError:
        return None
    return (*map(int, core.split('.')), ('dev', 'alpha', 'beta', 'rc', None).index(stage), number)


class ReleaseUnavailable(urllib.error.URLError):
    pass


def open_release(request, timeout):
    # Only connection failures before urlopen returns qualify. Body reads and local I/O stay strict.
    try:
        return urllib.request.urlopen(request, timeout=timeout)
    except urllib.error.HTTPError:
        raise
    except OSError as error:
        cause = error.reason if isinstance(error, urllib.error.URLError) else error
        if isinstance(cause, ssl.SSLError):
            raise
        if (isinstance(cause, (socket.gaierror, TimeoutError, ConnectionRefusedError, ConnectionResetError))
                or isinstance(cause, OSError) and cause.errno in (errno.ENETUNREACH, errno.EHOSTUNREACH)):
            raise ReleaseUnavailable(cause) from error
        raise


def release_bytes(url, limit):
    request = urllib.request.Request(url, headers={'User-Agent': 'xiaomipad-8pro-macos-linux'})
    with open_release(request, timeout=RELEASE_TIMEOUT) as response:
        need(response.url.startswith('https://'), 'Insecure release redirect')
        raw = response.read(limit + 1)
    need(0 < len(raw) <= limit, 'Invalid release metadata length')
    return raw


def release_files(raw, pin, version):
    """Validate the exact release record before any write. The helper rechecks the same bytes."""
    def unique(pairs):
        result = dict(pairs)
        need(len(result) == len(pairs), 'Duplicate installer manifest key')
        return result

    need(isinstance(raw, bytes) and 0 < len(raw) <= MIB and hashlib.sha256(raw).hexdigest() == pin,
         'Installer manifest digest differs')
    doc = json.loads(raw, object_pairs_hook=unique)
    need(isinstance(doc, dict) and type(doc.get('format')) is int and doc['format'] == 1
         and doc.get('board') == 'piano' and doc.get('version') == version and parse_version(version),
         'Wrong installer release')
    files = doc.get('files')
    need(isinstance(files, dict) and set(files) == ENVIRONMENT_FILES, 'Incomplete installer release')
    for entry in files.values():
        need(isinstance(entry, dict) and type(entry.get('size')) is int and 0 < entry['size'] <= 96 * MIB
             and isinstance(entry.get('sha256'), str) and re.fullmatch('[0-9a-f]{64}', entry['sha256']),
             'Invalid installer file record')
    return files


def latest_release(releases_url=RELEASES_API, *, version=None, manifest=None):
    """Pin both assets to GitHub's HTTPS release metadata, independently of the downloaded manifest."""
    if version is not None:
        need(parse_version(version), 'Invalid installer version')
    url = f'{releases_url}/tags/v{version}' if version else releases_url
    entries = json.loads(release_bytes(url, 4 * MIB))
    if version:
        entries = [entries]
    best = None
    for entry in entries if isinstance(entries, list) else ():
        if not isinstance(entry, dict) or entry.get('draft'):
            continue
        tag = entry.get('tag_name') or ''
        if not isinstance(tag, str) or not tag.startswith('v'):
            continue
        # Fresh installs fetch their own exact tag. Update discovery offers only stable releases.
        if version is None and (entry.get('prerelease') or '-' in tag):
            continue
        parsed = parse_version(tag[1:])
        if not parsed or (version and tag != 'v' + version):
            continue
        assets = entry.get('assets') or []
        by_name = {a.get('name'): a for a in assets if isinstance(a, dict)}
        names = ('PREBUILT-SHA256SUMS', 'installer.img', RELEASE_MANIFEST)
        base = f'{ASSETS}/{tag}/'
        if len(by_name) != len(assets) or any(by_name.get(n, {}).get('browser_download_url') != base + n for n in names):
            continue
        digests = [by_name[n].get('digest') for n in names[1:]]
        if not all(isinstance(d, str) and re.fullmatch('sha256:[0-9a-f]{64}', d) for d in digests):
            continue
        if best is None or parsed > best[0]:
            best = parsed, dict(version=tag[1:], tag=tag, sums_url=base + names[0], image_url=base + names[1],
                                manifest_url=base + names[2], sha256=digests[0][7:], manifest_sha256=digests[1][7:])
    if best is None:
        return None
    release = best[1]
    release['manifest'] = manifest if manifest is not None else release_bytes(release['manifest_url'], MIB)
    files = release_files(release['manifest'], release['manifest_sha256'], release['version'])
    need(files['installer.img']['sha256'] == release['sha256'], 'Release image and manifest disagree')
    return release


def require_helper():
    need(SELF_IMAGE.is_file() and os.access(SELF_IMAGE, os.X_OK)
         and callable(getattr(main.menu_config, 'installer_directory', None)),
         'Installer menu support is unavailable. Use host tools/install.')


def attribute(path):
    """A sysfs attribute's text, '' where it cannot be read: qcom_battmgr's reads fail with EAGAIN while the ADSP is
    down, which Python's buffered reader turns into a TypeError."""
    try:
        fd = os.open(path, os.O_RDONLY)
        try:
            return os.read(fd, 4096).decode().strip()
        finally:
            os.close(fd)
    except OSError:
        return ''


class Events:
    """What the setup server shows; the transactions call it as they go."""

    def step(self, name):
        pass

    def installer_deferred(self):
        print('Skipped the boot-menu installer. On a PC use fastboot boot installer.img.')

    def transferred(self, name, done, total):
        pass


def shares(table, layout):
    labels = {'android': ('userdata',), 'linux': ('linux_rootfs', 'linux_data'), 'macos': (MACOS_NAME,)}
    return {system: sum(table.part(p).size for p in parts) // GIB
            for system, parts in labels.items() if system in LAYOUT_SYSTEMS[layout]}


def boot_identity(cmdline):
    """Validate ABL's words, including contradictory or repeated identity hints."""
    args = {}
    for word in cmdline.split():
        key, sep, value = word.partition('=')
        if sep and (key.startswith('androidboot.') or key == 'hwid.project'):
            need(key not in args or key not in ('androidboot.serialno', 'androidboot.flash.locked',
                 'androidboot.verifiedbootstate', 'androidboot.vbmeta.device_state', 'androidboot.slot_suffix',
                 'androidboot.slot', 'hwid.project'),
                 'Duplicate bootloader identity')
            args[key] = value.strip('"')
    serial = args.get('androidboot.serialno', '')
    need(re.fullmatch('[A-Za-z0-9_-]{4,64}', serial) and args.get('hwid.project') == '9', 'Wrong tablet identity')
    locked, state = args.get('androidboot.flash.locked'), args.get('androidboot.verifiedbootstate')
    need((locked == '0' or state == 'orange') and locked in (None, '0') and state in (None, 'orange')
         and args.get('androidboot.vbmeta.device_state', 'unlocked') == 'unlocked', 'Cannot verify unlocked bootloader')
    need(all(args.get(k, 'a') in ('a', '_a') for k in ('androidboot.slot', 'androidboot.slot_suffix')), 'Wrong active slot')
    return serial


class LocalFastboot:
    """Only the queries used by the common installer. No general flash or erase command."""

    def __init__(self, shell):
        self.shell = shell

    def variable(self, name):
        if name == 'current-slot':
            return stock_device.active_slot(CFG, self.shell.path('/run/abl-bootargs').read_text())
        device = stock_device.source('boot_a', CFG['boot_disk'])
        index = int((Path('/sys/class/block') / device.name / 'partition').read_text())
        info = self.shell.run(f"sgdisk --info={index} {CFG['boot_disk']}", quiet=True)
        flags = int(re.search(r'Attribute flags:\s*([0-9a-fA-F]+)', info)[1], 16)
        need(flags & (1 << 50), 'Inactive slot A')
        return {'slot-unbootable:a': 'yes' if flags & (1 << 55) else 'no',
                'slot-successful:a': 'yes' if flags & (1 << 54) else 'no',
                'slot-retry-count:a': str((flags >> 51) & 7)}[name]

    def run(self, *args):
        need(args == ('reboot',), 'Unsupported local fastboot operation')
        self.shell.run('sync')  # Only the UI may schedule a restart.


def geometry(table):
    return hashlib.sha256(json.dumps(asdict(table), sort_keys=True).encode()).hexdigest()


def new_table(table, layout, sizes):
    need(layout in LAYOUTS and set(sizes) <= set(LAYOUT_SYSTEMS[layout])
         and all(type(n) is int and n > 0 for n in sizes.values()), 'Invalid layout or sizes')
    new = plan(table, layout, 0, android_gib=sizes.get('android'), linux_gib=sizes.get('linux'))
    new.parts[:] = [p if p.guid else replace(p, guid=str(uuid.uuid4()).upper()) for p in new.parts]
    validate(new)
    return new


def put(root, rel, source):
    """Replace a single file, with a flushed and re-read temporary on the same volume."""
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + '.NEW')
    tmp.unlink(missing_ok=True)
    with tmp.open('xb') as stream:
        if isinstance(source, bytes):
            stream.write(source)
            expected = hashlib.sha256(source).hexdigest()
        else:
            with source.open('rb') as data:
                shutil.copyfileobj(data, stream, MIB)
            expected = main.digest(source)
        stream.flush()
        os.fsync(stream.fileno())
    need(main.digest(tmp) == expected, 'Staged ESP file differs')
    tmp.replace(path)
    os.sync()
    need(main.digest(path) == expected, 'ESP readback failed')


def validate_resume(state, table, serial, backup):
    need(isinstance(state, dict) and state.get('schema') == 1 and state.get('serial') == serial
         and state.get('table') == geometry(table) and state.get('backup') == main.digest(backup / 'backup.json')
         and state.get('mode') in ('install', 'reinstall-macos') and state.get('layout') in LAYOUTS
         and state.get('region') in REGIONS and state.get('phase') in ('prepared', 'assembling', 'boot')
         and state.get('version') == (REPO / 'VERSION').read_text().strip(), 'Unrecognized saved installation')
    if state['phase'] == 'prepared':
        need(state['mode'] == 'install', 'Only an initial installation may erase Android')
    need(('linux' in LAYOUT_SYSTEMS[state['layout']]) == (validate(table) == 'linux-macos'), 'Wrong resume layout')


class UpdateDownloads:
    """One private RAM cache for the setup server's serial update attempts."""

    folder = None

    def directory(self, key):
        if self.folder is None or self.key != key or not self.folder.owned():
            self.clear()
            self.folder = Scratch('piano-update-')
            self.key = key
        return self.folder.path

    def clear(self):
        if self.folder is not None:
            self.folder.cleanup()
            self.folder = None


class TabletInstaller(main.Installer):
    def __init__(self, mode, layout=None, region=None, shell=None, fastboot=None, work=None, events=None,
                 assembly=None, account=None, target_release=None, sizes=None, update_downloads=None):
        need(mode in MODES, 'Unknown installer mode')
        shell = shell or LocalSerial()
        self.sizes = sizes or {}
        self.region = region or 'zh_CN'
        self.account = account or {}
        self.events, self.assembly_module = events or Events(), assembly
        self.target_release = target_release
        self.model = {'name': 'Xiaomi Pad 8 Pro'}
        self.mode, self.saved = mode, {}
        self.resuming_update = False
        self.environment_deferred = False
        self.environment = self.boot_target = self.target_sha = None
        self.update_downloads = update_downloads
        self._parent = Path(work) if work is not None else None
        self._scratch = Scratch('setup-') if work is None else None
        args = argparse.Namespace(action=mode, layout=layout, serial=None, android_backup=None, next_boot=None,
                                  work=self._scratch.path if self._scratch else self._parent, bundle=None,
                                  execute=False, erase_android=False, reinstall_system=False)
        try:
            super().__init__(args, fastboot=fastboot or LocalFastboot(shell), serial=shell)
            self.work = self._scratch.path if self._scratch else self.work
        except BaseException:
            self.cleanup()
            raise

    def cleanup(self):
        if self._scratch is not None:
            # A failed unmount must never turn RAM cleanup into a recursive disk write.
            need(not os.path.ismount(self._scratch.path / 'downloads'), 'Scratch filesystem still mounted')
            self._scratch.cleanup()
            self._scratch = None

    def path(self, name):
        return self.channel.path(name)

    def assembly(self):
        return self.assembly_module or runpy.run_path(str(ASSEMBLY))

    def connect(self, timeout=120):
        words = self.path('/run/abl-bootargs').read_text()
        self.args.serial = boot_identity(words)
        need(self.fb.variable('current-slot') == 'a', 'Only slot A is supported')
        self.check_slot_a()
        self.wait_ram_session(timeout)
        with stock_device.protected(CFG, 'misc').open('rb', buffering=0) as stream:
            stream.seek(32 << 10)
            stock_device.check_merge(stream.read(64))
        self.model['serial'] = self.args.serial

    def power(self):
        gauges, charging = [], False
        for entry in self.path('/sys/class/power_supply').glob('*'):
            if attribute(entry / 'type') != 'Battery':
                continue
            compatible = attribute(entry / 'device/of_node/compatible').rstrip('\0')
            if compatible != 'ti,bq27z561':
                continue
            percent = attribute(entry / 'capacity')
            if not percent.isdigit() or not 0 <= int(percent) <= 100:
                return None, False
            gauges.append(int(percent))
            charging |= attribute(entry / 'status') in ('Charging', 'Full')
        return (min(gauges) if len(gauges) == 2 else None), charging

    def check_power(self):
        battery, _ = self.power()
        need(battery is not None and battery >= MIN_BATTERY, 'Both battery gauges must report at least 30%')

    def device(self, name):
        p = self.table.part(name)
        node = CFG['disk'] + str(p.number)
        need(self.channel.run('blockdev --getsize64 ' + node, quiet=True) == str(p.size), 'Partition size changed')
        return node

    @contextmanager
    def esp(self, write=False):
        need(not write or self.apply, 'Unconfirmed ESP write')
        esp = main.Esp(self.channel, self.device(ESP_NAME), CFG['disk'], ESP_MOUNT)
        with esp.mount_rw() if write else esp.mount_ro():
            yield self.path(ESP_MOUNT)

    def installed_layout(self):
        return 'android-' + self.existing if self.existing.endswith('macos') else None

    def read_esp(self):
        if self.existing == 'stock':
            # The GPT says nothing about the contents of the separate boot LUN.
            hook = runpy.run_path(str(main.HOOK_TOOL))
            capacity = hook['load_board_config'](self.board_toml, self.gop_toml)['boot_bytes']
            boot = stock_device.source('boot_a', CFG['boot_disk'], size=capacity)
            data = boot.read_bytes()
            if hook['inspect_hooked_boot'](data) is not None:
                return {'android_backup_required': True}
            need(len(data) == capacity and hook['read_android_v4'](data)['avb']
                 and b'piano.installer=1' not in data[:4096] and b'piano.boot=mainline' not in data[:4096],
                 'Expected original Android boot_a. Use host tools/install.')
            return {}
        if not self.installed_layout():
            return {}
        with self.esp() as root:
            result = {}
            for key, name in (('state', STATE), ('version', VERSION)):
                if (root / name).is_file():
                    need((root / name).stat().st_size <= MIB, 'Oversized installer metadata')
                    result[key] = json.loads((root / name).read_text())
            if 'state' in result:
                validate_resume(result['state'], self.table, self.args.serial, root / BACKUP)
                self.saved = result['state']
            result['backup'] = (root / BACKUP / 'backup.json').is_file()
            result['txn'] = (root / UPDATE_TXN).exists()
            return result

    def modes(self, esp):
        if self.existing == 'stock':
            return [] if esp.get('android_backup_required') else ['install']
        if not self.installed_layout():
            return []
        if self.saved:
            return [self.saved['mode']]
        if esp.get('txn'):
            return ['update']
        choices = ['update']
        if esp.get('backup'):
            choices.extend(('reinstall-macos', 'restore-android'))
        choices.append('update-installer')
        return choices

    def bootstrap(self):
        with self.esp() if self.installed_layout() else nullcontext() as root:
            return owner_inputs.bootstrap(root, self.args.serial)

    def owner(self, root):
        owner_inputs.verify(owner_inputs.FIRMWARE)
        calibration = owner_inputs.calibration
        calibration.validate(owner_inputs.stock.read_file(owner_inputs.OWNER, 'electrodes', 2048), calibration.device()[1])
        self.pack, self.pack_digest = owner_inputs.sensors_for(root, self.args.serial)
        need(sensors.validate(self.pack.read_bytes()) == self.pack_digest, 'Invalid owner sensor pack')
        if root and (root / sensors.PACK).is_file():
            need(sensors.validate((root / sensors.PACK).read_bytes()) == self.pack_digest,
                 'Installed sensor pack differs. Use host recovery.')

    def sensor_pack(self):
        target = self.work / 'sensors' / Path(sensors.PACK).name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(self.pack, target)
        need(sensors.validate(target.read_bytes()) == self.pack_digest, 'Sensor pack changed')
        return self.pack_digest

    def read_macos(self, blocks):
        return isc_volumes.read_blocks(self.disk, blocks)

    def boot_inputs(self):
        for name in main.TRIPLET:
            node = stock_device.source(name, CFG['boot_disk'])
            need(node == self.path(LIVE + name).resolve(), 'Unexpected boot device')
        info = self.boot_info()
        # The ESP rollback loader accepts only complete images up to 256 MiB.
        need(all(0 < entry['bytes'] <= 256 * MIB for entry in info.values()), 'Unexpected boot partition size')
        return info

    def load_backup(self, root):
        backup = self.work / 'backup'
        backup.mkdir()
        for name in ('backup.json', 'table.txt', 'gpt.bin', *('android/' + p + '.img' for p in main.TRIPLET)):
            source = root / BACKUP / name
            need(source.is_file() and 0 < source.stat().st_size <= 256 * MIB, 'Missing Android backup')
            dest = backup / name
            dest.parent.mkdir(exist_ok=True)
            shutil.copyfile(source, dest)
        return self.verify_backup(backup)

    def verify_backup(self, backup):
        _, record, original = main.validate_restore_backup(
            backup_dir=backup, serial=self.args.serial, table=self.table, protected_count=PROTECTED_COUNT,
            triplet=main.TRIPLET, parse_table=parse, validate_table=validate)
        need(validate(original) == 'stock' and original.guid == self.table.guid
             and record['android_source'] == 'current-stock-layout' and record['android'] == record['current'],
             'Not a stock backup')
        for name in ('init_boot_a', 'vendor_boot_a'):
            need(record['android'][name] == self.current[name], 'Android slot A has changed since backup')
        original_boot = backup / 'android/boot_a.img'
        need(original_boot.stat().st_size == self.current['boot_a']['bytes'], 'Wrong boot size')
        self.check_android(original_boot, self.path(LIVE + 'boot_a'))
        return backup

    @staticmethod
    def check_android(original, candidate):
        """Preserve the Android kernel, ramdisk and ABL version, including v4 images with a zero header version."""
        hook = runpy.run_path(str(main.HOOK_TOOL))
        data = original.read_bytes()
        need(hook['inspect_hooked_boot'](data) is None, 'Backup is not original Android')
        stock_image = hook['read_android_v4'](data)
        live_image = hook['read_android_v4'](candidate.read_bytes())
        for key in ('kernel', 'ramdisk', 'os_version'):
            need(stock_image[key] == live_image[key], 'Different Android boot. Use host recovery.')
        for key in ('rollback_index', 'rollback_index_location', 'flags', 'props'):
            need(stock_image['avb'] and live_image['avb'] and stock_image['avb'][key] == live_image['avb'][key],
                 'Android AVB metadata differs')
        props = stock_image['avb']['props']
        version = props.get('com.android.build.boot.os_version')
        patch = props.get('com.android.build.boot.security_patch')
        if version is not None or patch is not None or not stock_image['os_version']:
            need(re.fullmatch(r'[0-9]+(?:\.[0-9]+){0,2}', version or '')
                 and re.fullmatch(r'[0-9]{4}-[0-9]{2}-[0-9]{2}', patch or ''), 'Invalid Android AVB boot version')

    @staticmethod
    def check_auxiliary(android):
        """Check the two untouched A-slot partitions against their own AVB hash descriptors and v4 headers."""
        hook = runpy.run_path(str(main.HOOK_TOOL))
        for name in ('init_boot', 'vendor_boot'):
            data = (android / (name + '_a.img')).read_bytes()
            avb = hook['parse_avb_footer'](data, expected_partition=name)
            need(avb and avb['original_size'] >= hook['PAGE'], f'Missing {name} AVB payload')
            body = data[:avb['original_size']]
            if name == 'init_boot':
                image = hook['read_android_v4'](body)
                need(not image['kernel'] and image['ramdisk'], 'Invalid init_boot_a')
            else:
                # AOSP bootimg.h vendor_boot_img_hdr_v4 starts with magic, version and page size.
                need(body[:8] == b'VNDRBOOT' and hook['u32'](body, 8) == 4 and hook['u32'](body, 12) == hook['PAGE'],
                     'Invalid vendor_boot_a')

    def prepare(self):
        """Preflight is entirely read-only, including owner collection and the rollback set."""
        self.check_power()
        self.check_memory()
        esp = self.read_esp()
        self.resuming_update = self.mode == 'update' and esp.get('txn', False)
        need(not esp.get('android_backup_required'), 'Use host tools/install --android-backup with original slot A.')
        need(self.mode in self.modes(esp), 'Mode unavailable for this layout or transaction')
        if self.saved:
            need(self.saved['layout'] == self.args.layout and self.saved['region'] == self.region,
                 'Resume requires the saved layout and region')
        need(self.region in REGIONS, 'Unknown region')
        free = int(re.search(r'MemAvailable:\s+(\d+)', self.path('/proc/meminfo').read_text())[1]) << 10
        need(free >= 3 * GIB, 'Insufficient free RAM')
        self.current = self.boot_inputs()
        self.target = self.table
        if self.mode == 'install' and not self.saved:
            self.target = new_table(self.table, self.args.layout, self.sizes)
        else:
            need(self.args.layout in (None, self.installed_layout()), 'Wrong installed layout')
            self.args.layout = self.installed_layout()
        with self.esp() if self.installed_layout() else nullcontext() as root:
            self.owner(root)
            if root:
                minimum = {'restore-android': 0, 'update-installer': 128, 'reinstall-macos': 256}.get(self.mode, 320)
                if self.resuming_update:
                    minimum = 4  # staged bytes already occupy the ESP
                need(shutil.disk_usage(root).free >= minimum * MIB, 'Insufficient free ESP space')
                if self.mode in ('restore-android', 'reinstall-macos') or self.saved:
                    self.load_backup(root)
                if self.saved:
                    self.check_resume(root)
                if not self.saved and self.mode != 'restore-android':
                    identity.unpack((root / identity.FILE).read_bytes())
                    systems = main.menu_config.parse_unixnu_toml((root / main.MENU).read_text())['systems']
                    need(set(systems) == set(LAYOUT_SYSTEMS[self.args.layout]), 'Unexpected installed menu')
            if self.mode == 'update-installer':
                require_helper()
                need(self.target_release, 'No verified release image')
                return
            if self.mode == 'restore-android':
                return
            assembly = self.assembly()
            assembly['preflight']()
            size = self.target.part(MACOS_NAME).size
            pages = system_disk.store_pages(size)
            assembly['workspace_of'](size, pages)
            if self.mode == 'update':
                self.disk = self.path(self.device(MACOS_NAME))
                self.installed = assembly['check_scan'](root, pages * SECTOR)
                self.scan = json.loads((root / assembly['SCAN'] / 'disk.json').read_text())
                with system_disk.SystemUpdate(self.read_macos, pages) as system:
                    self.checkpoint = isc_volumes.check_live(system, self.scan)

    def read_boot_copy(self):
        expected = self.current['boot_a']
        path = self.work / 'live-boot.img'
        self.channel.download(LIVE + 'boot_a', path)
        need(path.stat().st_size == expected['bytes'] and main.digest(path) == expected['sha256'],
             'Incomplete boot_a readback. Use host tools/install.')
        return path

    def preflight_hook(self):
        """Only an original, backed-up stock slot may acquire a first hook locally."""
        self.live_boot = self.read_boot_copy()
        whole, hooked = self.inspect_boot(self.live_boot)
        need(whole, 'Damaged boot_a. Use host tools/install.')
        first = self.mode == 'install' and hooked is None
        if self.mode == 'install' and not self.saved:
            need(self.existing == 'stock' and first, 'Use host tools/install --android-backup with original slot A.')
            total = sum(entry['bytes'] for entry in self.current.values())
            need(total + 560 * MIB < self.target.part(ESP_NAME).size, 'No room for recovery files')
            backup = self.verify_backup(self.backup(self.current))
            self.backup_record = (backup / 'backup.json').read_bytes()
        android = self.work / 'backup/android'
        if first:
            need(main.digest(android / 'boot_a.img') == self.current['boot_a']['sha256'],
                 'Slot A no longer matches original Android')
            self.check_auxiliary(android)

        work = self.work / 'selected'
        assets = self.assembly()['boot_assets'](work, self.sums, self.events.transferred)
        self.prebuilt_source = work / 'prebuilt'
        self.bundle = work
        self.selected_hook = {role: dict(name=str(path.relative_to(work)), bytes=path.stat().st_size,
                                         sha256=main.digest(path)) for role, path in assets.items()}
        self.manifest = dict(layout=self.args.layout, files=self.selected_hook)
        self.verify_files(('stage0', 'uefi_esp'))
        if first:
            target = self.compose_boot_target(self.current['boot_a']['bytes'])
            self.check_android(android / 'boot_a.img', target)
            self.target_sha = main.digest(target)
            self.boot_target = target
        self.require_hook(self.boot_target or self.live_boot)
        if self.saved and self.mode == 'install':
            need(self.saved.get('hook') == (self.target_sha or self.current['boot_a']['sha256']),
                 'Boot target changed since installation started. Use host tools/install.')

    def require_hook(self, path):
        trial = 'Missing or changed boot firmware. Use host tools/install for the target UEFI trial.'
        try:
            matching = self.keeps_boot(path)
        except ValueError as exc:
            raise ValueError(trial) from exc
        need(matching, trial)

    def check_resume(self, root):
        # Never repeat the Android erase if the installation advanced beyond
        # the saved phase, even if an old state record was put back on the ESP.
        identity.unpack((root / identity.FILE).read_bytes())
        need(not (root / UPDATE_TXN).exists(), 'Conflicting update transaction')
        if self.saved['phase'] == 'prepared':
            need(not any((root / name).exists() for name in (main.MENU, BOOT, VERSION)),
                 'Stale erase request. Use host recovery.')
            backup = json.loads((self.work / 'backup/backup.json').read_text())
            need(backup['android'] == self.current, 'Slot A changed since the initial backup')

    def ready_to_write(self):
        self.check_power()
        need(self.apply and self.fb.variable('current-slot') == 'a', 'Unconfirmed operation or wrong slot')
        self.check_slot_a()
        need(parse(self.channel.run('installer-device inspect', quiet=True)) == self.table, 'GPT changed')
        need(self.boot_inputs() == self.current, 'Boot partitions changed')

    def write_boot(self, image, *, original=None):
        """Write one full partition, then flush and read it back. Even a short write requires immediate rollback."""
        self.ready_to_write()
        current = self.current['boot_a']
        if self.mode == 'restore-android':
            need(image == self.work / 'backup/android/boot_a.img', 'Unexpected restore image')
            original = self.read_boot_copy()
            expected = main.digest(image)
        else:
            need(self.mode == 'install' and image == self.boot_target and original is not None
                 and main.digest(image) == self.target_sha, 'Boot firmware changes require host tools/install')
            expected = self.target_sha
        need(image.stat().st_size == original.stat().st_size == current['bytes']
             and main.digest(original) == current['sha256'], 'Invalid boot image or rollback copy')
        if expected == current['sha256']:
            return
        device = stock_device.source('boot_a', CFG['boot_disk'])

        def flash(source, sha):
            with source.open('rb') as src, device.open('r+b', buffering=0) as dst:
                while data := src.read(MIB):
                    need(dst.write(data) == len(data), 'Short boot write')
                os.fsync(dst.fileno())
            self.channel.run(f'blockdev --flushbufs {device}')
            need(main.digest(device) == sha, 'Boot readback failed')

        try:
            self.channel.run(f'blockdev --setrw {device}')
            try:
                flash(image, expected)
            except Exception:
                try:
                    flash(original, current['sha256'])
                except Exception as error:
                    # Prevent init's inactivity timer from restarting with a possibly torn boot_a.
                    message = 'Boot rollback failed. Keep power connected and use USB recovery.'
                    self.path(main.boot_slot.HOLD).write_text(message)
                    raise ValueError(message) from error
                raise ValueError('Slot A write failed. Previous boot restored and verified. Use USB recovery.')
        finally:
            self.channel.run(f'blockdev --setro {device}')

    def erase(self, name):
        need(self.apply and name in ('userdata', 'metadata', 'linux_rootfs', 'linux_data', NVRAM_NAME),
             'Unexpected erase request')
        node = self.device(name)
        self.channel.run(f'blockdev --setrw {node}')
        self.assembly()['zero'](node, 0, self.table.part(name).size)

    def state_record(self, phase):
        return dict(schema=1, serial=self.args.serial, table=geometry(self.table), phase=phase, mode=self.mode,
                    hook=self.target_sha or self.saved.get('hook'),
                    region=self.region, layout=self.args.layout, version=(REPO / 'VERSION').read_text().strip(),
                    backup=main.digest(self.work / 'backup/backup.json'))

    def save_phase(self, phase):
        with self.esp(True) as root:
            put(root, STATE, json.dumps(self.state_record(phase), sort_keys=True).encode())

    def publish_backup(self, root):
        """On the fresh ESP, backup.json alone makes restore available to read_esp()."""
        backup = self.work / 'backup'
        record = json.loads(self.backup_record)
        payloads = {'table.txt': record['table_sha256'], 'gpt.bin': record['gpt_sha256']}
        for name in main.TRIPLET:
            payloads[f'android/{name}.img'] = record['android'][name]['sha256']
        for name in payloads:
            put(root, f'{BACKUP}/{name}', backup / name)
        for name, expected in payloads.items():
            need(main.digest(root / BACKUP / name) == expected, 'ESP backup differs from trusted record')
        put(root, BACKUP + '/backup.json', self.backup_record)
        self.verify_backup(root / BACKUP)

    def partition(self):
        if self.mode == 'install' and not self.saved:
            self.events.step('partition')
            self.write_table(self.table, self.target, commands(self.table, self.target))
            self.table = self.target
            self.existing = validate(self.table)
            node = self.device(ESP_NAME)
            self.channel.run(f'blockdev --setrw {node} && mkfs.fat -S 4096 -F 32 {node}')
            with self.esp(True) as root:
                self.publish_backup(root)
                put(root, identity.FILE, self.identity_file())
                put(root, STATE, json.dumps(self.state_record('prepared'), sort_keys=True).encode())
        if self.mode == 'install' and self.saved.get('phase', 'prepared') == 'prepared':
            for name in ('metadata', 'userdata', NVRAM_NAME, 'linux_rootfs', 'linux_data'):
                if any(part.name == name for part in self.table.parts):
                    self.erase(name)
        self.save_phase('assembling')

    def local_bundle(self, result):
        """Use the host transaction's exact file and owner-firmware identities."""
        version = result['version']
        self.verified.clear()
        self.bundle = self.work / 'bundle'
        self.bundle.mkdir()
        files = {}

        def add(role, source, name):
            path = self.bundle / name
            shutil.copyfile(source, path)
            files[role] = dict(name=name, bytes=path.stat().st_size, sha256=main.digest(path))
            return files[role]

        for role, source in result['files'].items():
            if role != 'version':
                add(role, source, source.name)
        stage = self.work / 'cache'
        esp_firmware.CACHE['stage_esp'](owner_inputs.FIRMWARE, stage)
        esp_firmware.add_to_bundle(stage, version, add, required=True)
        version_file = self.work / 'version.json'
        version_file.write_text(json.dumps(version, sort_keys=True) + '\n')
        add('version', version_file, 'VERSION')
        self.manifest = dict(version, files=files, layout=self.args.layout, store_bytes=self.table.part(MACOS_NAME).size)
        self.verify_files(files)
        self.update_firmware = esp_firmware.read_bundle(self)

    def update_files(self):
        # Fixed destinations only. An ESP manifest may never supply a path.
        files = UPDATE_FILES.copy()
        if 'linux' in LAYOUT_SYSTEMS[self.args.layout]:
            files['ext4_dxe'] = 'Ext4Dxe.efi'
        return files

    def update_binding(self):
        return dict(schema=1, table=geometry(self.table), serial=self.args.serial, layout=self.args.layout,
                    checkpoint=list(self.checkpoint), boot=self.current, sensors=self.pack_digest,
                    version=(REPO / 'VERSION').read_text().strip())

    def read_target(self, root, *, resume):
        def metadata(name):
            path = root / name
            need(path.is_file() and 0 < path.stat().st_size <= MIB, 'Missing or oversized update record')
            return path.read_text()

        saved = json.loads(metadata(UPDATE_TARGET))
        need(isinstance(saved, dict) and saved.get('binding') == self.update_binding(),
             'Update device, checkpoint or owner inputs changed. Use host recovery.')
        manifest = saved.get('manifest')
        need(isinstance(manifest, dict) and isinstance(manifest.get('files'), dict)
             and manifest.get('layout') == self.args.layout
             and manifest.get('store_bytes') == self.table.part(MACOS_NAME).size, 'Invalid update target')
        if resume:
            txn = parse_update_txn(metadata(UPDATE_TXN), manifest)
            need(txn and not txn['replace'] and txn['state'] in ('PREPARED', 'ESP_COMMITTED'),
                 'This transaction requires host tools/install')
        else:
            need(not (root / UPDATE_TXN).exists() and manifest == self.manifest, 'Update target changed')
        paths = {}
        for role, name in self.update_files().items():
            entry = manifest['files'].get(role)
            path = root / STAGED / name
            need(isinstance(entry, dict) and entry.get('name') == name and path.is_file()
                 and 0 < path.stat().st_size == entry.get('bytes') <= 320 * MIB
                 and main.digest(path) == entry.get('sha256'), f'Invalid persisted update file: {name}')
            paths[role] = path
        version = json.loads(metadata(STAGED + '/VERSION'))
        need(isinstance(version, dict) and version.get('version') == saved['binding']['version']
             and all(version.get(k) == self.installed[k] for k in
                     ('disk_bytes', 'root_code_sha256', 'system_sha256', 'macos', 'scan')),
             'Persisted update is for another system')
        if resume:
            # Reattach the independently verified owner cache. The stored
            # manifest must match the rebuilt file set, including VERSION.
            self.local_bundle(dict(files=paths, version=version))
            need(self.manifest == manifest, 'Persisted update manifest differs')

    def check_update_space(self, root, *, target=None):
        # Mirror main._update_with_system's forward order. The tablet keeps
        # the installed system and only resumes non-replacement transactions.
        managed = [
            ('payload', BOOT, 'EFI/DARWIN/BOOT.PREV.BIN'),
            ('version', VERSION, None),
            ('uni_xnu_efi', 'EFI/UniXNU/UniXNU.efi', 'EFI/UniXNU/UniXNU.prev.efi'),
        ]
        roles = self.update_files()
        if 'ext4_dxe' in roles:
            managed.append(('ext4_dxe', 'EFI/UniXNU/Ext4Dxe.efi', None))
        fs = os.statvfs(root)
        cluster = max(4096, fs.f_frsize or fs.f_bsize)

        def allocated(length):
            return (length + cluster - 1) // cluster * cluster

        sizes = {role: allocated(self.file(role).stat().st_size) for role in roles}
        used = peak = 0

        def size(rel):
            path = root / rel
            return allocated(path.stat().st_size) if path.is_file() else 0

        def replace_file(rel, incoming):
            nonlocal used, peak
            # put unlinks and cp truncates a stale temporary only at
            # this step. The destination survives until the rename.
            used += incoming - size(rel + '.NEW')
            peak = max(peak, used)
            used -= size(rel)

        if target is not None:
            # put creates setup/update before writing the first staged file.
            used += cluster * sum(not (root / rel).is_dir() for rel in (DIR, STAGED))
            peak = used
            for role, name in roles.items():
                replace_file(STAGED + '/' + name, sizes[role])
            replace_file(UPDATE_TARGET, allocated(len(target)))
            # Both tablet transaction states have fixed paths and hashes and fit in one cluster.
            used += cluster
            peak = max(peak, used)
        else:
            # A PREPARED resume rewrites the transaction before any rotation
            # can free space. The existing record survives until rename.
            peak = cluster

        # publish keeps the old generation. Never rely on reclaiming a
        # stale update.new or update.old, even on an interrupted update.
        base = root / esp_firmware.BASE
        current_tree = base / 'current'
        pending = any(not (current_tree / rel).is_file() or main.digest(current_tree / rel) != sha
                      for rel, _, sha in self.update_firmware)
        firmware_bytes = 0
        if pending:
            directories = {parent for rel, _, _ in self.update_firmware for parent in Path(rel).parents}
            firmware_bytes = cluster * (len(directories) + int(not base.is_dir()))
            firmware_bytes += sum(allocated(path.stat().st_size) for _, path, _ in self.update_firmware)
            used += firmware_bytes
            peak = max(peak, used)

        if target is not None and not any(size(prev) for _, _, prev in managed if prev):
            # Preserve the original first-update budget alongside the new records.
            peak = max(peak, sum(sizes.values()) + allocated(len(target)) + cluster + firmware_bytes
                       + sum(sizes[role] for role, _, _ in managed)
                       + sum(size(rel) for _, rel, prev in managed if prev))

        for role, rel, prev in managed:
            current = size(rel)
            # Never count space released by a rotation that main skips.
            if current and current == sizes[role] and main.digest(root / rel) == self.manifest['files'][role]['sha256']:
                continue
            if prev and (root / rel).is_file():
                replace_file(prev, current)
                if role == 'payload':
                    replace_file(main.BOOT_PREV_ID, cluster)
            replace_file(rel, sizes[role])
        # ESP_COMMITTED needs UPDATE.TXN.NEW after publication, even on
        # a resume where firmware and all managed files already match.
        peak = max(peak, used + cluster)
        need(shutil.disk_usage(root).free >= peak + 32 * MIB, 'Insufficient ESP space for resumable update')

    def stage_target(self):
        """Only publish PREPARED after a remount and full readback of this exact mkapfs result."""
        roles = self.update_files()
        with self.esp(True) as root:
            need(not (root / UPDATE_TXN).exists(), 'Unexpected update transaction')
            metadata = dict(binding=self.update_binding(), manifest=self.manifest)
            target = json.dumps(metadata, sort_keys=True).encode()
            self.check_update_space(root, target=target)
            for role, name in roles.items():
                put(root, STAGED + '/' + name, self.file(role))
            put(root, UPDATE_TARGET, target)
        with self.esp() as root:
            self.read_target(root, resume=False)

    def update(self):
        if self.resuming_update:
            with self.esp() as root:
                self.read_target(root, resume=True)
                self.check_update_space(root)
        else:
            self.events.step('download')
            with self.esp() as root:
                result = self.assembly()['update'](root, self.args.layout, self.work / 'downloads',
                                                   self.events.transferred, out=self.work / 'result', sums=self.sums,
                                                   cache=self.update_downloads)
            self.local_bundle(result)
        self.events.step('boot')
        self.ready_to_write()
        with self.installed_system() as system:
            need(isc_volumes.check_live(system, self.scan) == self.checkpoint, 'APFS checkpoint changed')
            self.require_hook(self.path(LIVE + 'boot_a'))
            if not self.resuming_update:
                self.stage_target()
                self.ready_to_write()
            self._update_with_system(system, self.installed, LAYOUT_SYSTEMS[self.args.layout])
        with self.esp(True) as root:
            need(not (root / UPDATE_TXN).exists(), 'Incomplete update')
            owner_inputs.publish(root, self.args.serial, self.pack_digest)
            for name in ('target.json', *self.update_files().values()):
                (root / STAGED / name).unlink(missing_ok=True)
            os.sync()

    def install(self):
        self.preflight_hook()
        require_helper()
        provision = True
        if self.installed_layout() and not self.boot_target:
            with self.esp() as root:
                menu = root / main.MENU
                provision = not menu.is_file() or not main.menu_config.installer_directory(menu.read_text())
        if provision:
            fresh = self.mode == 'install' and not self.saved
            self.environment_deferred = fresh and self.assembly()['embedded_sums'](self.sums)
            if not self.environment_deferred:
                version = (REPO / 'VERSION').read_text().strip()
                try:
                    release = latest_release(version=version)
                    self.environment = self.fetch_environment(release, 'check')
                except ReleaseUnavailable:
                    if not fresh:
                        raise
                    self.environment_deferred = True
            if self.environment_deferred:
                self.events.installer_deferred()
        self.ready_to_write()
        self.channel.run('blockdev --setrw ' + CFG['disk'])
        self.partition()
        assembly = self.assembly()
        self.events.step('download')
        account = self.work / 'account.toml'
        with self.create_file(account.name) as stream:
            stream.write(recipe(self.region, **self.account).encode())
        try:
            result = assembly['assemble'](self.path(self.device(MACOS_NAME)), self.args.layout, account,
                                          self.work / 'downloads', self.events.transferred,
                                          out=self.work / 'result', sums=self.sums, prebuilt_source=self.prebuilt_source,
                                          fingerprint=owner_inputs.fingerprint)
        finally:
            if self._scratch.owned():
                os.unlink(account.name, dir_fd=self._scratch.fd)
        self.events.step('boot')
        self.local_bundle(result)
        need(all(self.manifest['files'][role]['sha256'] == selected['sha256']
                 for role, selected in self.selected_hook.items()) and self.keeps_boot(self.boot_target or self.live_boot),
             'Assembled firmware changed. Use host tools/install.')
        self.ready_to_write()
        self.save_phase('boot')
        tree = result['esp']
        with self.esp(True) as root:
            identity.unpack((root / identity.FILE).read_bytes())
            if self.mode == 'reinstall-macos':
                # A previous BOOT.BIN belongs to the erased disk. Never advertise it for the new one.
                for old in ('EFI/DARWIN/BOOT.PREV.BIN', 'EFI/DARWIN/BOOT.PREV.ID'):
                    (root / old).unlink(missing_ok=True)
            for file in sorted(tree.rglob('*')):
                rel = file.relative_to(tree).as_posix()
                if not file.is_file() or rel in (VERSION, BOOT):
                    continue
                if rel == main.MENU and (root / rel).is_file():
                    continue
                put(root, rel, file)
            esp_firmware.CACHE['stage_esp'](owner_inputs.FIRMWARE, root)
            put(root, sensors.PACK, self.pack)
            put(root, sensors.DIGEST, (self.pack_digest + '\n').encode())
            owner_inputs.publish(root, self.args.serial, self.pack_digest)
            put(root, BOOT, tree / BOOT)
            put(root, VERSION, self.file('version'))
            assembly['check_scan'](root, self.manifest['disk_bytes'])
            if self.environment:
                self.publish_environment(root, *self.environment)
        if self.boot_target:
            self.commit_first_hook(tree)
        self.mark_boot()
        with self.esp(True) as root:
            (root / STATE).unlink()
            os.sync()

    def commit_first_hook(self, tree):
        """Reopen the finished ESP read-only. Keep its verified original mounted throughout flash and recovery."""
        with self.esp() as root:
            need(json.loads((root / STATE).read_text()) == self.state_record('boot'), 'Stale install state')
            backup = self.verify_backup(root / BACKUP)
            need(main.digest(backup / 'backup.json') == main.digest(self.work / 'backup/backup.json'),
                 'Android backup changed')
            menu = (root / main.MENU).read_text()
            systems = LAYOUT_SYSTEMS[self.args.layout]
            need(set(main.menu_config.parse_unixnu_toml(menu)['systems']) == set(systems), 'Unexpected boot menu')
            directory = main.menu_config.installer_directory(menu)
            if self.environment_deferred:
                need(directory is None, 'Unexpected installer entry')
            else:
                _, _, pin, version = self.environment
                need(directory == f'EFI/installer/{version}-{pin}', 'Wrong installer generation')
                subprocess.run([SELF_IMAGE, root, '--manifest-sha256', pin], check=True)
            loaders = ['EFI/UniXNU/UniXNU.efi']
            if 'linux' in systems:
                loaders.append('EFI/UniXNU/Ext4Dxe.efi')
            for rel in (BOOT, *loaders):
                need(main.digest(root / rel) == main.digest(tree / rel), 'ESP boot file readback failed')
            need(main.digest(root / VERSION) == main.digest(self.file('version')), 'Installed version changed')
            self.write_boot(self.boot_target, original=backup / 'android/boot_a.img')

    def restore_android(self):
        self.events.step('boot')
        backup = self.verify_backup(self.work / 'backup')
        # init_boot_a and vendor_boot_a were compared in full. No reason to flash identical partitions.
        self.write_boot(backup / 'android/boot_a.img')
        self.events.step('partition')
        self.check_power()
        original = stock(self.table)
        self.write_table(self.table, original, commands(self.table, original))
        self.table = original
        for name in ('metadata', 'userdata'):
            self.erase(name)
        self.channel.run('installer-device clear-sdam-guard && sync')

    def create_file(self, name):
        flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW
        fd = self._scratch.fd if self._scratch else None
        return os.fdopen(os.open(name if fd is not None else self.work / name, flags, 0o600, dir_fd=fd), 'wb')

    def fetch_environment(self, release, step):
        need(release, 'No authenticated installer release. Use host tools/install.')
        pin, version = release['manifest_sha256'], release['version']
        files = release_files(release['manifest'], pin, version)
        spec = files['installer.img']
        need(spec['size'] == self.current['boot_a']['bytes'] and spec['sha256'] == release['sha256']
             and release['image_url'] == f'{ASSETS}/v{version}/installer.img', 'Wrong installer image identity')
        assembly = self.assembly()
        image, manifest = self.work / 'installer.img', self.work / RELEASE_MANIFEST
        progress = assembly['Progress'](self.events.transferred, step, spec['size'])

        def check(path):
            need(path.stat().st_size == spec['size'] and main.digest(path) == spec['sha256'],
                 'Unverified installer image')

        with self.create_file(RELEASE_MANIFEST) as stream:
            stream.write(release['manifest'])
        target = Path(f'/proc/self/fd/{self._scratch.fd}') / image.name if self._scratch else image
        assembly['download'](release['image_url'], target, progress, check, spec['size'], opener=open_release)
        need(not self._scratch or self._scratch.owned(), 'Installer scratch replaced')
        return image, manifest, pin, version

    def publish_environment(self, root, image, manifest, pin, version):
        """Only installer-self-image owns generation staging, menu locking and switching."""
        require_helper()
        files = release_files(manifest.read_bytes(), pin, version)
        space = sum(files[name]['size'] for name in ENVIRONMENT_FILES - {'installer.img'})
        need(shutil.disk_usage(root).free > space + 4 * MIB, 'Insufficient ESP space for another generation')
        # Persist the authenticated pin first. If publication is interrupted,
        # neither this record nor the old running image can authorize pruning.
        pending = dict(version=version, pin=pin, serial=self.args.serial)
        put(root, PENDING, json.dumps(pending, sort_keys=True).encode())
        subprocess.run([SELF_IMAGE, root, '--from', image, '--manifest', manifest, '--manifest-sha256', pin],
                       check=True, timeout=SELF_IMAGE_TIMEOUT)

    def update_installer(self):
        require_helper()
        self.events.step('download')
        target = self.fetch_environment(self.target_release, 'download')
        self.ready_to_write()
        with self.esp(True) as root:
            self.publish_environment(root, *target)

    def running_generation(self, root):
        """Bind the boot to the menu and record. A missing record still needs an independent release pin."""
        def present(path):
            # Only ENOENT proves absence. Path.exists can also mask I/O errors.
            try:
                (root / path).lstat()
            except FileNotFoundError:
                return False
            return True

        if present(UPDATE_TXN) or present(STATE):
            return None
        marker = next((path for path in (PENDING, CLEANUP) if present(path)), None)
        version = (REPO / 'VERSION').read_text().strip()
        directory = main.menu_config.installer_directory((root / main.MENU).read_text())
        if marker:
            pending = root / marker
            need(not pending.is_symlink() and pending.is_file() and pending.stat().st_size <= 4096, 'Invalid pending generation')
            record = json.loads(pending.read_bytes())
            pin = record['pin']
            need(record['serial'] == self.args.serial and re.fullmatch('[0-9a-f]{64}', pin)
                 and record['version'] == version, 'Different pending generation')
        else:
            if not directory:
                return None
            active = root / directory
            if not any(p != active and p.is_dir() for p in active.parent.iterdir()):
                return None
            # Candidate only. Never authorize a write from the directory suffix.
            pin = directory.rsplit('-', 1)[-1]
        need(directory == f'EFI/installer/{version}-{pin}', 'Active installer differs')
        manifest = root / directory / '.installer-manifest.json'
        need(manifest.stat().st_size <= MIB, 'Oversized installer manifest')
        raw = manifest.read_bytes()
        files = release_files(raw, pin, version)
        meta = json.loads(self.path('/etc/piano-installer.json').read_bytes())
        cmdline = self.path('/proc/cmdline').read_bytes()
        need(meta['version'] == version and meta['kernel_sha256'] == files['Image']['sha256']
             and meta['dtb_sha256'] == files['piano.dtb']['sha256']
             and files['cmdline'] == dict(size=len(cmdline), sha256=hashlib.sha256(cmdline).hexdigest())
             and [w for w in cmdline.split() if w.startswith(b'piano.installer=')] == [b'piano.installer=1']
             and [w for w in cmdline.split() if w.startswith(b'piano.initrd_sha256=')]
             == [b'piano.initrd_sha256=' + files['initramfs.img']['sha256'].encode()],
             'Running installer differs')
        return marker, pin, version, raw

    def confirm_environment(self, *, recover=False):
        """Under the setup writer lock. Return True when recovery should wait for an update."""
        if not (self.installed_layout() and self.path('/run/installer-efi').is_file()
                and self.path('/sys/firmware/efi').is_dir()
                and len(self.path('/sys/firmware/devicetree/base/chosen/piano,installed-os').read_bytes()) == 4):
            return
        require_helper()
        with self.esp() as root:
            generation = self.running_generation(root)
            if not generation:
                return
            marker, pin, version, raw = generation
            if not marker:
                if not recover:
                    return True
                probe = subprocess.run([SELF_IMAGE, root, '--manifest-sha256', pin, '--check-obsolete'],
                                       timeout=SELF_IMAGE_TIMEOUT, capture_output=True, text=True)
                if probe.returncode:
                    print(probe.stdout or probe.stderr or 'No eligible installer siblings.')
                    return
        if not marker:
            # Fetch exact-tag metadata only during an update, with the ESP unmounted.
            try:
                release = latest_release(version=version, manifest=raw)
            except (OSError, http.client.HTTPException):
                print('Installer cleanup deferred until release metadata is available.')
                return True
            if not release or release['manifest_sha256'] != pin:
                print('Installer cleanup deferred. No matching installer release.')
                return
        self.current = self.boot_inputs()
        self.apply = True
        try:
            self.ready_to_write()
            with self.esp(True) as root:
                need(self.running_generation(root) == generation, 'Installer changed before confirmation')
                helper = [SELF_IMAGE, root, '--manifest-sha256', pin]
                if marker == PENDING:
                    subprocess.run([*helper, '--check-running'], check=True, timeout=SELF_IMAGE_TIMEOUT)
                    # Commit before deleting any rollback bytes. A subsequent EFI
                    # boot can revalidate this same record and resume cleanup.
                    os.replace(root / PENDING, root / CLEANUP)
                os.sync()
                try:
                    action = '--confirm' if marker else '--recover'
                    result = subprocess.run([*helper, action], check=True, timeout=SELF_IMAGE_TIMEOUT,
                                            capture_output=True, text=True)
                    print(result.stdout, end='')
                    if marker:
                        (root / CLEANUP).unlink()
                    os.sync()
                except (OSError, subprocess.SubprocessError) as error:
                    print(getattr(error, 'stdout', None) or getattr(error, 'stderr', None)
                          or 'Installer cleanup deferred to the next matching EFI boot.')
        finally:
            self.apply = False

    def run(self, *, confirmed=False):
        work = self.work
        try:
            self._run(confirmed)
            if self.update_downloads is not None:
                self.update_downloads.clear()
        finally:
            self.cleanup()
            self.work = self.args.work = work

    def _run(self, confirmed):
        need(confirmed is True, 'Final confirmation required')
        if self._scratch is None:
            if self._parent is not None:
                need(not self._parent.is_symlink(), 'Expected a work directory')
                self._parent.mkdir(parents=True, exist_ok=True)
            self._scratch = Scratch('setup-', self._parent)
            self.work = self.args.work = self._scratch.path
        self.events.step('check')
        self.connect()
        self.prepare()
        if self.mode in ('install', 'reinstall-macos', 'update') and not self.resuming_update:
            self.sums = self.assembly()['release_sums'](self.work)
        self.apply = True
        try:
            self.ready_to_write()
            if self.mode in ('install', 'reinstall-macos'):
                self.install()
            elif self.mode == 'update':
                self.update()
            elif self.mode == 'restore-android':
                self.restore_android()
            else:
                self.update_installer()
        finally:
            self.apply = False
            self.channel.run('sync && blockdev --setro ' + CFG['disk'])
