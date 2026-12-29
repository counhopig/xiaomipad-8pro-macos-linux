#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate the board-specific USB host survey data."""
import argparse
import json
from pathlib import Path
import runpy
import tomllib

REPO = Path(__file__).resolve().parents[4]
_SDAM = runpy.run_path(str(REPO / "tools/build-support/sdam.py"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    board = tomllib.loads(args.board.read_text())
    usb = board["usb"]
    mux = usb["host"]
    external = "external" in board.get("display", {})
    pins = mux.get("sbu_i2c_pins") if external else [0, 0]
    if external and (mux.get("sbu_mux"), mux.get("sbu_i2c_bus"), mux.get("sbu_i2c_address"), pins) != (
        "dioo,dio4485", 3, 0x42, [44, 45]
    ):
        raise SystemExit("unsupported piano SBU switch or I2C wiring")
    otg_boost_ma = board.get("power", {}).get("otg_boost_ma", 500)
    if not isinstance(otg_boost_ma, int) or isinstance(otg_boost_ma, bool) or not 0 <= otg_boost_ma <= 65535:
        raise SystemExit(f"otg_boost_ma {otg_boost_ma!r}: expected integer mA in 0..65535")
    stage0 = board["boot"]["stage0"]
    trace = mux["trace_sdam_offset"]
    try:
        _SDAM["validate_sdam_allocations"](board, source=str(args.board))
    except ValueError as exc:
        raise SystemExit(str(exc)) from None
    orientation_gpio = mux.get("orientation_gpio")
    if orientation_gpio is None and mux.get("sbu_mux") == "dioo,dio4485":
        orientation_gpio = 61
    if orientation_gpio is not None:
        if not isinstance(orientation_gpio, int) or isinstance(orientation_gpio, bool) or not 0 <= orientation_gpio < 256:
            raise SystemExit(f"orientation_gpio {orientation_gpio!r}: expected TLMM GPIO 0..255")
        for base, count in board.get("tlmm", {}).get("reserved_ranges", ()):
            if base <= orientation_gpio < base + count:
                raise SystemExit(
                    f"orientation_gpio {orientation_gpio} falls in TLMM reserved range {base}..{base + count - 1}"
                )
    rows = [f"    {{0x{register:02x}, 0x{value:02x}}}," for register, value in usb["repeater"]["tuning"]]
    args.output.write_text("\n".join([
        "// SPDX-License-Identifier: BSD-2-Clause-Patent",
        "#pragma once",
        "#include <stdint.h>",
        "namespace pianousb {",
        f"constexpr bool externalDisplay = {'true' if external else 'false'};",
        f"constexpr char muxName[] = {json.dumps(mux.get('sbu_mux', 'none'))};",
        f"constexpr unsigned muxPins[] = {{{pins[0]}, {pins[1]}}};",
        f"constexpr unsigned muxBus = {mux.get('sbu_i2c_bus', 0)};",
        f"constexpr unsigned muxAddress = {mux.get('sbu_i2c_address', 0):#x};",
        f"constexpr bool hasOrientationGpio = {'true' if orientation_gpio is not None else 'false'};",
        f"constexpr unsigned orientationGpio = {orientation_gpio if orientation_gpio is not None else 0};",
        f"constexpr uint16_t traceSdamPpid = {stage0['sdam_ppid']:#x};",
        f"constexpr uint8_t traceSdamOffset = {trace:#x};",
        f"constexpr uint16_t otgBoostMa = {otg_boost_ma}u;",
        f"constexpr uint16_t ponLogPpids[] = {{{', '.join(f'{v:#x}' for v in mux['pon_log_ppids'])}}};",
        "constexpr struct { uint8_t reg, value; } repeater[] = {",
        *rows, "};", "}", "",
    ]))


if __name__ == "__main__":
    main()
