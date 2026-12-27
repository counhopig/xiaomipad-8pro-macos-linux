# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Use the same size and SHA-256 for private embedding and ESP reads."""
from pathlib import Path
import struct


def emit(directory, pins):
    lines = ['#pragma once', '#include "EspFirmware.h"']
    for label, filename, size, digest in pins:
        words = ', '.join(f'0x{word:08x}' for word in struct.unpack('>8I', bytes.fromhex(digest)))
        stem, ext = filename.rsplit('.', 1)
        lines.append(f'static constexpr espfw::Pin {label} = {{"{stem}", "{ext}", {size}, {{{words}}}}};')
    Path(directory, 'EspPins.h').write_text('\n'.join(lines) + '\n')
