#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the Xiaomi Pad 8 Pro (piano) SC96231 wireless pen charger driver."""
import os
from pathlib import Path
import runpy
import sys
import tomllib

# Verified from linux-sm8750 arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano.dts (&i2c13 pen-transmitter@38).
DEFAULT_HALL_GPIOS = [200, 196, 201, 197, 55, 59]
DEFAULT_KEYBOARD_GPIOS = [80, 11]


def write_board_header(board_toml: Path, output: Path) -> None:
    board = tomllib.loads(board_toml.read_text())
    pen = board['stylus']['charger']
    if len(pen['i2c_pins']) != 2:
        raise ValueError('[stylus.charger] i2c_pins must contain [sda, scl]')
    addr = int(pen['address'])
    if not (0x03 <= addr <= 0x77):
        raise ValueError(f'[stylus.charger] I2C address out of 7-bit range: {addr:#x}')

    enable_gpio = int(pen.get('enable_gpio', pen['scan_gpio']))
    lp_enable_gpio = int(pen.get('lp_enable_gpio', pen['sleep_gpio']))
    irq_gpio = int(pen['irq_gpio'])
    hall_gpios = [int(g) for g in pen.get('hall_gpios', DEFAULT_HALL_GPIOS)]
    keyboard_gpios = [int(g) for g in pen.get('keyboard_gpios', DEFAULT_KEYBOARD_GPIOS)]
    if len(hall_gpios) != 6:
        raise ValueError('[stylus.charger] hall_gpios must contain 6 TLMM GPIO numbers')
    if len(keyboard_gpios) != 2:
        raise ValueError('[stylus.charger] keyboard_gpios must contain 2 TLMM GPIO numbers')

    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text('\n'.join([
        '// SPDX-License-Identifier: BSD-2-Clause-Patent',
        '// Generated from boards/piano/board.toml [stylus.charger].',
        '#pragma once',
        '#include <stdint.h>',
        'namespace pianopencharger {',
        f'constexpr uint64_t kTlmm = {int(pen["tlmm"]):#x}ULL;',
        f'constexpr uint8_t kBoardI2cAddress = {addr:#x}u;',
        f'constexpr unsigned kI2cPins[2] = {{{int(pen["i2c_pins"][0])}u, {int(pen["i2c_pins"][1])}u}};',
        f'constexpr unsigned kEnableGpio = {enable_gpio}u;',
        f'constexpr unsigned kLpEnableGpio = {lp_enable_gpio}u;',
        f'constexpr unsigned kIrqGpio = {irq_gpio}u;',
        f'constexpr unsigned kHallGpios[6] = {{{", ".join(f"{g}u" for g in hall_gpios)}}};',
        f'constexpr unsigned kKeyboardGpios[2] = {{{", ".join(f"{g}u" for g in keyboard_gpios)}}};',
        '}', '']))


def main() -> None:
    if len(sys.argv) == 4 and sys.argv[1] == '--header':
        write_board_header(Path(sys.argv[2]), Path(sys.argv[3]))
        return
    repo = Path('/project')
    here = Path(__file__).resolve().parent
    work = Path('/build/pen-charger')
    board_toml = repo / 'boards' / os.environ.get('BOARD', 'piano') / 'board.toml'
    write_board_header(board_toml, work / 'PianoPenChargerBoard.h')
    drivers = runpy.run_path(str(repo / 'tools/build-support/drivers.py'))
    drivers['compile_driver']('PianoPenCharger', [here / 'PianoPenCharger.cpp'],
                              [here, work, repo / 'drivers/common/tlmm'],
                              descriptor=here / 'PianoPenCharger.json')


if __name__ == '__main__':
    main()
