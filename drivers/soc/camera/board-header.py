#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate camera board constants from the supplied board.toml."""
import json
from pathlib import Path
import sys
import tomllib

def generate(source, target):
    c = tomllib.loads(Path(source).read_text())['camera']
    names = ['rear_address','rear_sda','rear_scl','rear_mclk','rear_mclk_gpio','rear_reset_ppid','rear_phy','rear_link_hz',
             'front_address','front_sda','front_scl','front_mclk','front_mclk_gpio','front_reset_gpio','front_phy','front_link_hz',
             'rear_mclk_hz','front_mclk_hz','rear_drive_ma','bus_pull','lanes']
    # The SmartSens simulator uses PMIC reset and has no external AVDD enables.
    gpio_avdd = 'rear_reset_gpio' in c
    if gpio_avdd:
        names += ['rear_reset_gpio', 'rear_avdd_gpio', 'front_avdd_gpio']
    lines = ['// SPDX-License-Identifier: BSD-2-Clause-Patent', '// Generated from board.toml; do not edit.', '#pragma once']
    for name in names:
        lines.append(f'#define ERHAI_CAMERA_{name.upper()} {int(c[name])}u')
    for side in ('rear', 'front'):
        part = c[side + '_sensor']
        prefix = 'ERHAI_CAMERA_' + side.upper()
        lines.append(f'#define {prefix}_PART {json.dumps(part["name"])}')
        lines.append(f'#define {prefix}_ID_REG {int(part["id_reg"])}u')
        lines.append(f'#define {prefix}_ID_VALUE {int(part["id_value"])}u')
    supplies = 5 if gpio_avdd else 6
    if len(c['rails']) != supplies + 3:
        raise ValueError(f'Expected {supplies} sensor LDOs and three shared PHY rails')
    for i, (name, sid, ldo, mv) in enumerate(c['rails']):
        voted = 'true' if i < supplies or not gpio_avdd else 'false'
        label = json.dumps(name)
        lines.append(f'#define ERHAI_CAMERA_RAIL_{i} {{{label}, {label}, {label}, {int(sid)}, {int(ldo)}, {int(mv)}, {voted}}}')
    Path(target).parent.mkdir(parents=True, exist_ok=True)
    Path(target).write_text('\n'.join(lines)+'\n')
if __name__ == '__main__':
    generate(*sys.argv[1:])
