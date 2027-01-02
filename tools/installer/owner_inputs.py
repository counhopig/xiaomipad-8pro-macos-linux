# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Resolve owner data to a private tmpfs. Reading a generation never repairs or publishes it."""
from contextlib import ExitStack, contextmanager
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve()
sys.path[:0] = [str(HERE.parents[1]), str(HERE.parents[1] / 'build-support'),
                str(HERE.parents[2] / 'boot/installer/thp-touch')]
import calibration
import firmware_cache
import fp_extract as fp
import sensors
import stock_device
import stock_schema as stock
from stock_schema import need

OWNER = Path('/run/owner')
FIRMWARE = OWNER / 'piano-firmware'
RAM = Path('/lib/firmware')
ESP_CACHE = Path('EFI/DARWIN/firmware')
PACK = Path(sensors.PACK)


def fingerprint_assets(root):
    """Snapshot only Slice 3A's flat layout. Nested legacy packs stay with the manual installer."""
    with fp.directory(Path(root)) as fd:
        names = {fp.VERSION, fp.TA, *(name for name, _ in fp.MODELS.values())}
        fp.check(set(fp.entries(fd)) == names)
        info = {n: os.stat(n, dir_fd=fd, follow_symlinks=False) for n in names}
        fp.check(all(stat.S_ISREG(s.st_mode) and s.st_nlink == 1 for s in info.values()))
        assets = {fp.VERSION: fp.read(fd, fp.VERSION, 4)}
        for name, _ in fp.MODELS.values():
            size = info[name].st_size
            fp.check(4096 <= size <= 0x124800)  # fp_extract.models
            assets[name] = fp.read(fd, name, size)
        # piano_gfpia.read_models requires word alignment only for ASP.
        fp.check(len(assets['cap-s-2.bin']) % 4 == 0 and assets['cap-s-2.bin'] != assets['mistouch.bin'])
        assets[fp.TA] = fp.assemble(fd)  # require complete segments, not just ELF headers
        fp.check(set(fp.entries(fd)) == names)
        for name, before in info.items():
            after = os.stat(name, dir_fd=fd, follow_symlinks=False)
            fp.check(os.path.samestat(before, after) and before.st_ctime_ns == after.st_ctime_ns)
        return assets


@contextmanager
def fingerprint():
    """Keep both the optional stock extraction and the Data-only archive in private RAM."""
    if os.environ.get('PIANO_PUBLIC_PREBUILT') == '1':
        yield None
        return
    with ExitStack() as stack:
        try:
            tmp = stack.enter_context(tempfile.TemporaryDirectory(dir=OWNER))
            archive = Path(tmp) / 'data.tar'
            root = OWNER / 'fingerprint'
            try:
                root.lstat()
            except FileNotFoundError:
                root = Path(tmp) / 'assets'
                # The supervisor installs signal handlers, even when setup runs on a worker thread.
                # Match sensors_for: stock_device.run_worker has a 60 s deadline plus teardown.
                result = subprocess.run([sys.executable, '-IBS', stock_device.HERE, 'collect-fingerprint', root],
                                        check=True, capture_output=True, timeout=75)
                fp.check(json.loads(result.stdout)['status'] == 'ok')
            assets = fingerprint_assets(root)
            with tarfile.open(archive, 'x') as tar:
                os.chmod(archive, 0o600)
                directory = tarfile.TarInfo('private/var/piano/fingerprint')
                directory.type, directory.mode = tarfile.DIRTYPE, 0o700
                tar.addfile(directory)
                for name, data in assets.items():
                    entry = tarfile.TarInfo(directory.name + '/' + name)
                    entry.mode, entry.size = 0o600, len(data)
                    tar.addfile(entry, io.BytesIO(data))
        except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
            print('Warning: Goodix fingerprint assets unavailable or invalid. Continuing without Touch ID.', file=sys.stderr)
            archive = None
        yield archive


def verify(root):
    try:
        return firmware_cache.resolve(root, require_index=True)
    except (OSError, RecursionError) as error:
        raise ValueError('Missing or unsafe owner firmware') from error


def inventory_key(entries):
    # Keep existing device/panel calibration and sensor keys when upgrading a
    # schema-1 generation. Each digest already binds its file's length.
    record = stock.inventory(entries)
    del record['sizes']
    return hashlib.sha256(json.dumps(record, sort_keys=True).encode()).hexdigest()


def unpack(archive, destination):
    limits = {e['path']: e['max_bytes'] for e in firmware_cache.pins()}
    limits['COMPLETE'] = 65536
    # The immutable, private collection includes the inventory from the partition reader.
    raw = stock.read_file(archive.parent, archive.name, sum(limits.values()) + 32768)
    with tarfile.open(fileobj=io.BytesIO(raw), mode='r:') as stream:
        for item in stream:
            limit = limits.pop(item.name, None)
            need(limit and item.type in (tarfile.REGTYPE, tarfile.AREGTYPE) and not item.sparse
                 and 0 < item.size <= limit, 'Invalid owner firmware archive')
            path = destination / item.name
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open('xb') as out:
                shutil.copyfileobj(stream.extractfile(item), out)
    need(not limits, 'Incomplete owner firmware')
    verify(destination)


def previous(esp, destination):
    for name in ('current', 'previous'):
        source = esp / ESP_CACHE / name
        try:
            entries = verify(source)
        except (ValueError, OSError, RecursionError):
            continue
        for entry in entries:
            rel = entry['path']
            data = firmware_cache.checked(source, rel, entry['size'], entry['sha256'])
            firmware_cache.write_checked(destination, rel, data, entry)
        (destination / 'COMPLETE').write_text(json.dumps(stock.inventory(entries), sort_keys=True))
        need(verify(destination) == entries, 'Cached owner firmware changed')
        return True
    return False


def aliases(root, dest, *, wireless):
    """Only the six WCN7860 files or the two DT firmware-name entries. Never load from FAT."""
    rows = [r for r in stock.load()['firmware'] if ('ath12k' in r if wireless else r['consumer'] == 'NT36532')]
    need(len(rows) == (6 if wireless else 2), 'Incomplete firmware aliases')
    entries = {e['path']: e for e in verify(root)}
    for row in rows:
        entry = entries[row['output']]
        data = firmware_cache.checked(root, row['output'], entry['size'], entry['sha256'])
        if wireless:
            names = ['ath12k/WCN7860/hw2.0/' + row['ath12k']]
        else:
            names = ['novatek/piano/' + row['output'],
                     'novatek/piano/novatek_nt36532e_' + row['panel'].lower() + '_fw.bin']
        for name in names:
            target = dest / name
            target.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as out:
                out.write(data)
            os.replace(out.name, target)
            firmware_cache.verified(dest, name, entry['size'], entry['sha256'])


def bootstrap(esp, serial):
    node, panel = calibration.device()
    OWNER.mkdir(mode=0o700, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OWNER) as tmp:
        root = Path(tmp) / 'firmware'
        data = None
        if esp and previous(esp, root):
            try:
                data = calibration.cached(esp / ESP_CACHE, serial, panel, inventory_key(verify(root)))
            except (ValueError, OSError):
                stock_device.supervise('collect-touch')
        else:
            stock_device.supervise('collect-owner')
            unpack(stock_device.RUN / 'firmware.tar', root)
        if not data:
            data = calibration.validate(stock.read_file(stock_device.RUN, 'electrodes', 2048), panel)
        if FIRMWARE.exists():
            shutil.rmtree(FIRMWARE)
        root.rename(FIRMWARE)
        (OWNER / 'electrodes').write_bytes(data)
    aliases(FIRMWARE, RAM, wireless=False)
    return node


def sensors_for(esp, serial):
    """Require an exact device-bound cached pack or a checked live ROM archive."""
    inventory = inventory_key(verify(FIRMWARE))
    key = calibration.name(serial, calibration.device()[1], inventory) + '.sensors'
    path = OWNER / PACK.name
    if esp:
        try:
            blob = stock.read_file(esp, PACK.as_posix(), stock.MAX_PACK)
            digest = sensors.validate(blob)
            if stock.read_file(esp / ESP_CACHE, key, 64) == digest.encode():
                path.write_bytes(blob)
                return path, digest
        except (OSError, ValueError):
            pass
    report = subprocess.run(['installer-device', 'collect-sensors'], check=True, capture_output=True,
                            text=True, timeout=75).stdout
    need('ROM_ARCHIVE rom.tar' in report, 'No live ODM sensor configuration')
    for name in ('persist.tar', 'rom.tar'):
        shutil.copyfile(stock_device.RUN / name, OWNER / name)
    pack = sensors.build(report, OWNER, live_rom=True)
    return pack, sensors.validate(pack.read_bytes())


def publish(esp, serial, digest):
    panel = calibration.device()[1]
    directory = esp / ESP_CACHE
    entries = verify(FIRMWARE)
    need(verify(directory / 'current') == entries, 'ESP owner inventory differs')
    inventory = inventory_key(entries)
    need(sensors.validate(stock.read_file(esp, PACK.as_posix(), stock.MAX_PACK)) == digest, 'Sensor readback failed')
    calibration.publish(directory, serial, panel, inventory, (OWNER / 'electrodes').read_bytes())
    key = calibration.name(serial, panel, inventory) + '.sensors'
    pending = directory / (key + '.new')
    pending.write_text(digest)
    os.replace(pending, directory / key)
    os.sync()
    need(stock.read_file(directory, key, 64) == digest.encode(), 'Sensor marker readback failed')
