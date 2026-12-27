#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Optionally embed a verified stock FourSemi fs19xx.fsm preset when staged locally.

If no preset file is staged at build time, emits PIANO_FS19XX_EMBEDDED_PRESET=0 so
PianoAudio loads the verified stock preset from the tablet ESP at runtime via NativeUfs.
"""
import hashlib
import os
import runpy
from pathlib import Path
import struct
import sys

STOCK_SIZE = 4348
STOCK_SHA256 = 'ab060b8476065bd789f327f7f8e724a2e17d94e93a85e2e8aa4b4954ce88b90e'


def fsm_crc16(data: bytes) -> int:
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc >> 1) ^ 0xa001) if (crc & 1) else (crc >> 1)
    return crc & 0xffff


def find_staged_preset(repo: Path) -> Path | None:
    env_path = os.environ.get('FS19XX_PRESET_PATH')
    if env_path:
        candidate = Path(env_path)
        if not candidate.is_file():
            raise SystemExit(f'FS19XX_PRESET_PATH does not exist: {candidate}')
        return candidate
    candidate = repo / 'firmware/vendor/piano/audio/fs19xx.fsm'
    return candidate if candidate.is_file() else None


def emit_header(preset_path: Path | None, destination: Path) -> None:
    lines = [
        '// SPDX-License-Identifier: BSD-2-Clause-Patent',
        '#pragma once',
        '#include <stdint.h>',
    ]
    if preset_path is None:
        lines.append('#define PIANO_FS19XX_EMBEDDED_PRESET 0')
        lines.append('static const uint8_t piano_fs19xx_preset_bytes[1] = {0};')
        lines.append('static const uint32_t piano_fs19xx_preset_size = 0u;')
        destination.write_text('\n'.join(lines) + '\n')
        return

    data = preset_path.read_bytes()
    if len(data) != STOCK_SIZE:
        raise ValueError(f'unexpected fs19xx.fsm size: {len(data)} (expected {STOCK_SIZE})')
    digest = hashlib.sha256(data).hexdigest()
    if digest != STOCK_SHA256:
        raise ValueError(f'unexpected fs19xx.fsm sha256: {digest}')
    declared_size, declared_crc = struct.unpack_from('<2H', data, 22)
    if declared_size != len(data) or fsm_crc16(data[26:]) != declared_crc:
        raise ValueError('invalid fs19xx.fsm container header or CRC16')

    lines.append('#define PIANO_FS19XX_EMBEDDED_PRESET 1')
    lines.append(f'static const uint32_t piano_fs19xx_preset_size = {len(data)}u;')
    lines.append(f'static const uint8_t piano_fs19xx_preset_bytes[{len(data)}] = {{')
    for off in range(0, len(data), 16):
        chunk = ', '.join(f'0x{b:02x}' for b in data[off:off + 16])
        lines.append(f'    {chunk},')
    lines.append('};')
    destination.write_text('\n'.join(lines) + '\n')


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit('Usage: fs19xx-preset.py OUTPUT_HEADER')
    repo = Path(__file__).resolve().parents[4]
    output = Path(sys.argv[1])
    preset = None if os.environ.get('PIANO_FS19XX_EMBEDDED_PRESET') == '0' else find_staged_preset(repo)
    emit_header(preset, output)
    runpy.run_path(str(repo / 'drivers/common/fat/esp_pin.py'))['emit'](
        output.parent, [('presetPin', 'fs19xx.fsm', STOCK_SIZE, STOCK_SHA256)])


if __name__ == '__main__':
    main()
