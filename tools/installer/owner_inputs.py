# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Resolve owner data to a private tmpfs. Reading a generation never repairs or publishes it."""
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve()
sys.path[:0] = [str(HERE.parents[1]), str(HERE.parents[1] / 'build-support'),
                str(HERE.parents[2] / 'boot/installer/thp-touch')]
import calibration
import firmware_cache
import sensors
import stock_device
import stock_schema as stock
from stock_schema import need

OWNER = Path('/run/owner')
FIRMWARE = OWNER / 'piano-firmware'
RAM = Path('/lib/firmware')
ESP_CACHE = Path('EFI/DARWIN/firmware')
PACK = Path(sensors.PACK)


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
