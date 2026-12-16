#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the board's charge-pump driver."""
import json
import os
from pathlib import Path
import runpy
import sys
import tomllib


def _pins(pair):
    return '{%d, %d}' % tuple(pair)


def write_board_header(board_toml: Path, output: Path) -> None:
    board = tomllib.loads(board_toml.read_text())
    pump = board['power']['pump']
    usbss = board['usb']['host']
    thermistors = {c['name'] for c in board['thermal']['connectors']}
    if len(pump['connectors']) != 2 or not set(pump['connectors']) <= thermistors:
        raise ValueError('[power.pump] connectors must name two [thermal] connectors')

    chip = pump.get('chip')
    if chip is None:
        chip = 'sc8541' if pump['address'] == 0x6a else 'sc8547a'
    if chip not in ('sc8547a', 'sc8541'):
        raise ValueError(f'Unsupported [power.pump] chip: {chip!r}')
    is_sc8541 = (chip == 'sc8541')
    dual_pump = (not is_sc8541) and (pump['primary_pins'] != pump['secondary_pins'])
    has_irq = int(pump['irq_gpio']) > 0
    has_wcd939x_usbss = (usbss.get('sbu_mux') == 'qcom,wcd9395-usbss')

    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text('\n'.join([
        '// SPDX-License-Identifier: BSD-2-Clause-Patent',
        '// Generated from board.toml [power.pump] and [usb.host].',
        '#pragma once',
        '#include <stdint.h>',
        '#include "PumpSession.h"',
        'namespace erhaipump {',
        f'constexpr uint64_t kTlmm = {pump["tlmm"]:#x}ULL;',
        f'constexpr uint8_t kPumpAddress = {pump["address"]:#x};',
        f'constexpr unsigned kPumpPins[2][2] = {{{_pins(pump["primary_pins"])}, {_pins(pump["secondary_pins"])}}};',
        f'constexpr unsigned kIrqGpio = {pump["irq_gpio"]};',
        f'constexpr unsigned kUsbssPins[2] = {_pins(pump["usbss_pins"])};',
        f'constexpr uint8_t kUsbssAddress = {usbss["sbu_i2c_address"]:#x};',
        f'constexpr bool kPumpIsSc8541 = {"true" if is_sc8541 else "false"};',
        f'constexpr bool kHasDualPump = {"true" if dual_pump else "false"};',
        f'constexpr bool kHasIrq = {"true" if has_irq else "false"};',
        f'constexpr bool kHasWcd939xUsbss = {"true" if has_wcd939x_usbss else "false"};',
        f'constexpr Session::Config kSessionConfig = {{{pump["battery_overvoltage_uv"]}, {pump["input_overcurrent_ua"]}}};',
        '// The session\'s connector thermistors (0 battery, 1 USB) by their Sm8750Thermal names.',
        f'constexpr const char *kConnectors[2] = {{{", ".join(json.dumps(n) for n in pump["connectors"])}}};',
        '}', '']))


def main() -> None:
    if len(sys.argv) == 4 and sys.argv[1] == '--header':
        write_board_header(Path(sys.argv[2]), Path(sys.argv[3]))
        return
    repo = Path('/project')
    here = Path(__file__).resolve().parent
    work = Path('/build/pump')
    board_toml = repo / 'boards' / os.environ.get('BOARD', 'piano') / 'board.toml'
    write_board_header(board_toml, work / 'ErhaiPumpBoard.h')
    drivers = runpy.run_path(str(repo / 'tools/build-support/drivers.py'))
    drivers['compile_driver']('ErhaiPump', [here / 'ErhaiPump.cpp'],
                              [here, here.parent, work, repo / 'drivers/common/tlmm'],
                              descriptor=here / 'ErhaiPump.json')


if __name__ == '__main__':
    main()
