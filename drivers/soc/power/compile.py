#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the board's PMIC GLINK battery and USB-C observer."""
import json
import os
from pathlib import Path
import runpy
import sys
import tomllib


def write_board_header(board_toml: Path, output: Path) -> bool:
    full = tomllib.loads(board_toml.read_text())
    board = full['power']
    layout = board['battery_layout']
    if layout not in ('oplus', 'xiaomi-mca') or not 1 <= board['ucsi_connector'] <= 127:
        raise ValueError('Unsupported battery layout or UCSI connector')

    product_name = full.get('adt', {}).get('product', {}).get('string', {}).get('product-name', '')
    is_piano = (layout == 'xiaomi-mca') or ('Xiaomi' in product_name)
    direct_gauges = bool(board.get('direct_gauges', is_piano))
    allow_oplus = not is_piano and layout == 'oplus'

    device_name = board.get('device_name', 'xiaomi-bq27z561' if is_piano else 'oplus-battmgr')
    manufacturer = board.get('manufacturer', 'Xiaomi' if is_piano else 'OnePlus')
    pack_serial = board.get('pack_serial', 'PIANO-BATTERY-INTERNAL' if is_piano else 'PIANO-BATTERY-INTERNAL')
    if len(pack_serial) != 22:
        raise ValueError('[power] pack_serial must be 22 ASCII characters')

    capacity_mah = int(board.get('design_capacity_mah', 9200 if is_piano else 12140))
    min_full_mah = int(board.get('min_full_mah', 2000 if is_piano else 4000))

    pump = board.get('pump', {})
    tlmm = int(board.get('tlmm', pump.get('tlmm', 0x0f100000)))
    gauge_addr = int(board.get('gauge_address', 0x55))
    default_pins = [pump.get('primary_pins', [52, 53]), [12, 13]]
    gauge_pins = board.get('gauge_pins', default_pins)
    if len(gauge_pins) != 2 or any(len(pair) != 2 for pair in gauge_pins):
        raise ValueError('[power] gauge_pins must contain two [sda, scl] pairs')

    connectors = pump.get('connectors', [])
    if is_piano and (pump.get('chip') != 'sc8541' or len(connectors) != 2 or
                     len(set(connectors)) != 2 or pump.get('primary_pins') != gauge_pins[0]):
        raise ValueError('MCA supervision requires both connectors and the SC8541 on gauge bus A')
    os4 = board.get('mca_os4_metadata', [])
    if not isinstance(os4, list) or any(not isinstance(d, str) or len(d) != 64 or
                                      any(c not in '0123456789abcdef' for c in d) for d in os4):
        raise ValueError('[power] mca_os4_metadata requires lowercase SHA-256 values')
    digests = ', '.join('{' + ','.join(f'0x{v:02x}' for v in bytes.fromhex(d)) + '}' for d in os4)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text('\n'.join([
        '// SPDX-License-Identifier: BSD-2-Clause-Patent',
        '#pragma once',
        f'#define PIANO_PMIC_CHANNEL {json.dumps(board["glink_channel"])}',
        f'#define PIANO_UCSI_CONNECTOR {board["ucsi_connector"]}',
        f'#define PIANO_FIXED_PD_MV {board["fixed_pd_mv"]}',
        f'#define PIANO_PD_INPUT_MAX_UA {board["fixed_pd_max_input_ua"]}',
        f'#define PIANO_PUMP_SOURCE_5V_UA {board["pump_source_5v_input_ua"]}',
        f'#define PIANO_OTG_BOOST_MA {board["otg_boost_ma"]}',
        f'#define PIANO_MCA_OS4_METADATA {digests}',
        f'#define PIANO_POWER_DEVICE_NAME {json.dumps(device_name)}',
        f'#define PIANO_POWER_MANUFACTURER {json.dumps(manufacturer)}',
        f'#define PIANO_POWER_PACK_SERIAL {json.dumps(pack_serial)}',
        f'#define PIANO_POWER_CAPACITY_MAH {capacity_mah}u',
        f'#define PIANO_POWER_MIN_FULL_MAH {min_full_mah}',
        f'#define PIANO_POWER_USE_BQ27Z561 {1 if direct_gauges else 0}',
        f'#define PIANO_POWER_ALLOW_OPLUS_BATTMGR {1 if allow_oplus else 0}',
        f'#define PIANO_POWER_TLMM {tlmm:#x}ULL',
        f'#define PIANO_MCA_CONNECTORS {", ".join(json.dumps(n) for n in connectors)}',
        f'#define PIANO_MCA_PUMP_ADDRESS {pump.get("address", 0):#x}u',
        f'#define PIANO_POWER_GAUGE_ADDR {gauge_addr:#x}u',
        f'#define PIANO_POWER_GAUGE_A_SDA {gauge_pins[0][0]}u',
        f'#define PIANO_POWER_GAUGE_A_SCL {gauge_pins[0][1]}u',
        f'#define PIANO_POWER_GAUGE_B_SDA {gauge_pins[1][0]}u',
        f'#define PIANO_POWER_GAUGE_B_SCL {gauge_pins[1][1]}u',
        '',
    ]))
    return direct_gauges


def main() -> None:
    if len(sys.argv) == 4 and sys.argv[1] == '--header':
        write_board_header(Path(sys.argv[2]), Path(sys.argv[3]))
        return
    repo = Path('/project')
    work = Path('/build/power')
    work.mkdir(exist_ok=True)
    stray = work / 'mipps_keys_local.h'
    if stray.exists() or stray.is_symlink():
        raise SystemExit('Unexpected MiPPS header in the power build directory')
    here = Path(__file__).resolve().parent
    board_toml = repo / 'boards' / os.environ.get('BOARD', 'piano') / 'board.toml'
    direct_gauges = write_board_header(board_toml, work / 'PianoPowerBoard.h')
    drivers = runpy.run_path(str(repo / 'tools/build-support/drivers.py'))
    sources = [here / 'PianoPower.cpp', here / 'PowerSource.cpp', here / 'AppleSMCBridge.cpp',
               here / 'protocol/BatteryBattmgr.c', here / 'Sm8750Power/PortEvents.c']
    if direct_gauges:
        sources.append(here / 'PianoCharging/PianoPower/ChargePolicy.c')
        sources.append(here / 'PianoCharging/PianoPower/ChargePumpSession.c')
        sources.append(here / 'PianoCharging/PianoPower/ChargeMipps.c')
    includes = [here, here / 'protocol']
    mipps_dir = os.environ.get('PIANO_MIPPS_KEYS_DIR')
    mode = os.environ.get('PIANO_MIPPS_KEYS_MODE', 'external' if mipps_dir else 'none')
    public = os.environ.get('PIANO_PUBLIC_PREBUILT') == '1'
    if public and (mode != 'none' or mipps_dir or os.environ.get('PIANO_DISABLE_LOCAL_MIPPS_KEYS') != '1'):
        raise SystemExit('Public power build requires keyless mode')
    if mode == 'none':
        defines = ['PIANO_DISABLE_LOCAL_MIPPS_KEYS=1']
    else:
        if mode == 'external' and mipps_dir:
            directory = Path(mipps_dir)
            includes.append(directory)
        elif mode == 'repo':
            directory = here
        else:
            raise SystemExit('Invalid MiPPS key mode or missing external directory')
        header = directory / 'mipps_keys_local.h'
        if not header.is_file() or header.is_symlink():
            raise SystemExit('Selected MiPPS header must be a regular file')
        defines = [f'PIANO_MIPPS_KEYS_HEADER="{header.absolute()}"']
    keyed = mode != 'none'
    includes.extend([work, here / 'Sm8750Power', repo / 'drivers/common/tlmm'])
    previous_mask = os.umask(0o077) if keyed else None
    try:
        drivers['compile_driver'](
            'PianoPower',
            sources,
            includes,
            defines=defines,
            hid_event_service=True,
            descriptor=here / 'PianoPower.json',
            extra_flags=('-fno-caret-diagnostics',) if keyed else (),
            private=keyed,
            redact_diagnostics=keyed,
        )
    finally:
        if previous_mask is not None:
            os.umask(previous_mask)


if __name__ == '__main__':
    main()
