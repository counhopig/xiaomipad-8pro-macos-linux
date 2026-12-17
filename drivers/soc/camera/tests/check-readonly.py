#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Reject hardware write operations in the load-only survey interface."""
from pathlib import Path
import re
base = Path(__file__).resolve().parents[1]
for header in ('CameraSurvey.h', 'piano/PianoCamera/CameraHw.h', 'piano/PianoCamera/CameraSurvey.h', 'Sm8750CameraSurvey.h'):
    source = (base / header).read_text()
    source = re.sub(r'/\*.*?\*/|//[^\n]*', '', source, flags=re.S)
    for pattern in (r'\b(?:wr|wrQuiet|store|write|write32|put|putQuiet|vrm)\s*\(', r'\b(?:asm|__asm__)\b', r'volatile\s+[^;]*\*'):
        if re.search(pattern, source):
            raise SystemExit(f'{header} contains a hardware-write capability: {pattern}')
    print(f'{header}: load-only survey interface')
