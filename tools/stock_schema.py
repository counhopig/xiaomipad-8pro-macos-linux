# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Metadata and allowlists for read-only piano stock collection (no stock bytes)."""
import hashlib
import os
from pathlib import Path
import re
import stat
import tomllib

PROFILE = Path(__file__).resolve().parents[1] / 'pins/stock-piano.toml'
MAX_PACK = 4 << 20
MAX_ENTRIES = 8192
# Allow one block of data padding and one ustar header per entry, plus tar record padding.
MAX_ARCHIVE = MAX_PACK + MAX_ENTRIES * 1024 + 10240
ODM = 'odm/etc/sensors/config/'
VENDOR = 'vendor/etc/sensors/'
REGISTRY = 'sensors/registry/'
OPTIONAL = ('sns_reg_version', 'parsed_file_list.csv', 'file1', 'file2')
VENDOR_FILES = ('sns_reg_config', 'sns_odp_config', 'hals.conf')
SOURCE_ROOTS = dict(vendor_a='firmware/', odm_a='firmware/', modem_a='image/peach/', bluetooth_a='image/')


def need(condition, reason):
    if not condition:
        raise ValueError(reason)


def relative(path):
    return (isinstance(path, str) and len(path.encode()) < 255 and '\\' not in path
            and path.isprintable() and all(p not in ('', '.', '..') for p in path.split('/')))


def allowed(path, rom, directory=False):
    if not relative(path):
        return False
    if rom:
        if directory:
            return any(root.startswith(path + '/') for root in (ODM, VENDOR + 'config/'))
        if path == ODM + 'json.lst' or path in (VENDOR + n for n in VENDOR_FILES):
            return True
        prefix, _, leaf = path.rpartition('/')
        return prefix + '/' in (ODM, VENDOR + 'config/') and bool(re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.-]*\.json', leaf))
    if directory and (REGISTRY + 'registry/').startswith(path + '/'):
        return True
    return path.startswith(REGISTRY + 'registry/') or (not directory and path in (REGISTRY + n for n in OPTIONAL))


def pin(row):
    need(type(row['bytes']) is int and 0 < row['bytes'] <= 16 << 20
         and re.fullmatch('[0-9a-f]{64}', row['sha256']), 'Invalid stock size or digest')


def load(path=PROFILE):
    with path.open('rb') as source:
        doc = tomllib.load(source)
    need(doc['schema'] == 1 and doc['board'] == 'piano', 'Wrong stock schema or board')
    outputs = set()
    for row in doc['firmware']:
        pin(row)
        part, source, output = row['partition'], row['source'], row['output']
        need(part in SOURCE_ROOTS and relative(source) and source.startswith(SOURCE_ROOTS[part])
             and relative(output) and output.casefold() not in outputs and row['consumer'] and row['profile']
             and type(row['required']) is bool and row['region'] in ('any', 'CN')
             and row['panel'] in ('any', 'BOE', 'CSOT'), 'Invalid firmware mapping')
        outputs.add(output.casefold())
        if row['region'] == 'CN':
            variant = row['global_variant']
            pin(variant)
            need(source == 'image/peach/bd_p81.elf' and variant['region'] == 'GL' and not variant['qualified']
                 and variant['source'] == 'image/peach/bd_p81gl.elf', 'Unknown WLAN variant')
    files = doc['sensors']['files']
    names = {row['path'].casefold() for row in files}
    need(len(outputs) == 17 and len(files) == len(names) == 66 and ODM + 'json.lst' in names
         and VENDOR + 'sns_reg_config' in names and sum(f['bytes'] for f in files) <= MAX_PACK,
         'Incomplete reference profile')
    for row in files:
        pin(row)
        need(allowed(row['path'], True), 'Invalid sensor mapping')
    return doc


def read_file(root, path, limit):
    """Walk each component below a trusted mount, without following links or crossing mounts."""
    need(relative(path), 'Invalid stock path')
    fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        device = os.fstat(fd).st_dev
        parts = path.split('/')
        for i, component in enumerate(parts):
            last = i == len(parts) - 1
            flags = os.O_RDONLY | os.O_NOFOLLOW | (os.O_NONBLOCK if last else os.O_DIRECTORY)
            child = os.open(component, flags, dir_fd=fd)
            os.close(fd)
            fd = child
            info = os.fstat(fd)
            need(info.st_dev == device, 'Stock path crosses mounts')
        need(stat.S_ISREG(info.st_mode) and 0 <= info.st_size <= limit, 'Invalid stock file type or size')
        with os.fdopen(fd, 'rb', closefd=False) as stream:
            data = stream.read(info.st_size + 1)
        need(len(data) == info.st_size, 'Short or changing stock file')
        return data
    finally:
        os.close(fd)


def firmware(root, row):
    data = read_file(root, row['source'], row['bytes'])
    need(len(data) == row['bytes'] and hashlib.sha256(data).hexdigest() == row['sha256'],
         'Stock firmware does not match the reference profile')
    return data
