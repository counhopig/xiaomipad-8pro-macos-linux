#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the native frontend after the board's audio transport."""
from pathlib import Path
import os
import runpy
import tomllib

repo = Path('/project')
local = repo / 'drivers/soc/audio-output'
work = Path('/build/audio')
source = repo / 'drivers/soc/audio/Sm8750Audio'
stage = work / 'output-frontend'
stage.mkdir(exist_ok=True)
board = tomllib.loads(((repo / 'boards' / os.environ.get('BOARD', 'erhai') / 'board.toml')).read_text())
channels = board['audio']['capture']['channels']
if channels != 2:
    raise SystemExit('The Erhai capture transport exposes interleaved stereo')
product = board.get('adt', {}).get('product', {}).get('string', {}).get('product-name', 'OnePlus')
manufacturer = product.split()[0] if product else 'OnePlus'
(stage/'ErhaiAudioFrontend.h').write_text('// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
    '#pragma once\nnamespace erhai_frontend {\n'
    f'constexpr unsigned inputChannels = {channels};\n'
    f'constexpr const char *manufacturer = "{manufacturer}";\n'
    '}\n')
drivers = runpy.run_path(str(repo / 'tools/build-support/drivers.py'))
drivers['compile_driver']('ErhaiAudioOutput',
    [local / 'ErhaiAudioOutput.cpp', source / 'Sm8750AudioDevice.cpp'],
    [stage, repo / 'drivers/soc/audio', source, drivers['INCLUDE']], descriptor=local / 'ErhaiAudioOutput.json')
