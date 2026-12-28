# SPDX-License-Identifier: MIT
"""Strict numeric subset of the mainline v1.6.7 THP extractor. No pen fields or original text."""
import hashlib
import os
from pathlib import Path
import re

from stock_schema import need, read_file

PANELS = {'boe': 26, 'csot': 4}
MAX_INI = 2 << 20
SUFFIXES = ('x_l', 'x_r', 'y_u', 'y_d')


def validate(data, panel):
    fields = data.split()
    need(panel in PANELS and len(fields) == 104 and all(re.fullmatch(rb'[0-9]{1,5}', f) for f in fields),
         'Bad calibration format')
    vendor, base, size, gain, *positions = map(int, fields)
    need(vendor == PANELS[panel] and 0 < base <= 10000 and 0 < size < 10680 and gain <= 10000,
         'Wrong panel or edge mapping')
    for axis, extent in ((positions[:40], 2136), (positions[40:], 3200)):
        need(axis[-1] < extent and all(a < b for a, b in zip(axis, axis[1:])), 'Invalid electrode order')
    return data


def extract(raw, panel):
    need(0 < len(raw) <= MAX_INI and b'\0' not in raw, 'Bad calibration size')
    text = re.sub(r'#[^\n]*', '', raw.decode()).replace('\\\n', '')
    keys = {}

    def value(name, count=1):
        matches = list(re.finditer(r'(?m)^\s*' + name + r'[ \t]*=[ \t]*', text))
        need(len(matches) == 1, 'Missing or duplicate electrode field')
        tail = text[matches[0].end():]
        if count == 1:
            token = tail.partition('\n')[0].strip()
            need(re.fullmatch(r'[0-9]{1,5}', token), 'Invalid numeric calibration')
            return int(token)
        array = re.match(r'\s*\{([0-9,\s]+)\}[ \t\r]*(?:\n|$)', tail)
        need(array, 'Invalid calibration array')
        tokens = array[1].strip().removesuffix(',').split(',')
        need(len(tokens) == count and all(re.fullmatch(r'\s*[0-9]{1,5}\s*', x) for x in tokens),
             'Bad electrode table')
        return list(map(int, tokens))

    for key, expected in (('hal_row_num', 40), ('hal_col_num', 60), ('normal_super_resolution', 10),
                          ('display_x_resolution', 2136), ('display_y_resolution', 3200)):
        need(value(key) == expected, 'Wrong panel geometry')
    for key in ('cfg_lcd_', 'cfg_k_'):
        edges = {value(key + side + '_edge') for side in SUFFIXES}
        need(len(edges) == 1, 'Asymmetric edge mapping')
        keys[key] = edges.pop() * 10
    x = value('default_mapping_x', 40 * 60)
    y = value('default_mapping_y', 40 * 60)
    rows, cols = x[::60], y[:60]
    need(x == [a for a in rows for _ in cols] and y == cols * len(rows), 'Nonseparable mapping')
    numbers = [value('project_vendor_id'), value('cfg_lcd_base_edge') * 10, *keys.values(), *rows, *cols]
    return validate((' '.join(map(str, numbers)) + '\n').encode(), panel)


def probe(root, panel):
    need(panel in PANELS, 'Unknown touch panel')
    matches = []
    for base in ('odm', 'vendor'):
        for folder in ('firmware', 'etc', 'etc/touch'):
            try:
                matches.append(read_file(root / base, f'{folder}/piano_nova_{panel}_thp_config.ini', MAX_INI))
            except FileNotFoundError:
                continue
    need(len(matches) == 1, 'Missing or ambiguous THP calibration')
    return extract(matches[0], panel)


def device():
    node, = Path('/dev').glob('nvt-thp-*')
    panel = (Path('/sys/class/misc') / node.name / 'device/panel_vendor').read_text().strip()
    need(panel in PANELS and not node.is_symlink() and node.is_char_device(), 'Unknown touch transport')
    return node, panel


def name(serial, panel, inventory):
    need(serial and panel in PANELS and len(inventory) == 64, 'Missing owner identity')
    return 'touch-' + hashlib.sha256(f'{serial}/{panel}/{inventory}'.encode()).hexdigest()


def cached(root, serial, panel, inventory):
    key = name(serial, panel, inventory)
    data = read_file(root, key, 2048)
    digest, _, data = data.partition(b'\n')
    need(digest == hashlib.sha256(key.encode() + data).hexdigest().encode(), 'Bad calibration digest')
    return validate(data, panel)


def publish(root, serial, panel, inventory, data):
    validate(data, panel)
    key = name(serial, panel, inventory)
    root.mkdir(parents=True, exist_ok=True)
    need(not root.is_symlink(), 'Invalid calibration cache')
    pending = root / (key + '.new')
    pending.unlink(missing_ok=True)
    with pending.open('xb') as out:
        out.write(hashlib.sha256(key.encode() + data).hexdigest().encode() + b'\n' + data)
        out.flush()
        os.fsync(out.fileno())
    pending.replace(root / key)
    need(cached(root, serial, panel, inventory) == data, 'Calibration readback failed')
