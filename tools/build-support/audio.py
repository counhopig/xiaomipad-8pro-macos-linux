#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build keys of the Qualcomm audio processor and the board playback transport."""
import hashlib
import os
import runpy
import tomllib
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[2]
AUDIO = PROJECT / 'drivers/soc/audio'
ADSP = PROJECT / 'drivers/soc/adsp'
_COMPILER_INPUTS = runpy.run_path(str(PROJECT / 'tools/build-support/compiler_inputs.py'))
KERNEL_BUILD_KEYS = _COMPILER_INPUTS['KERNEL_BUILD_KEYS']
DRIVER_GROUP_FUNCTIONS = _COMPILER_INPUTS['DRIVER_GROUP_FUNCTIONS']
ALL_SCOPED_FUNCTIONS = _COMPILER_INPUTS['ALL_SCOPED_FUNCTIONS']
drivers_py_digest = _COMPILER_INPUTS['drivers_py_digest']
is_kernel_abi_patch = _COMPILER_INPUTS['is_kernel_abi_patch']
hash_kernel_abi_patches = _COMPILER_INPUTS['hash_kernel_abi_patches']
compiler_inputs = _COMPILER_INPUTS['compiler_inputs']


def version(inputs=None, *, firmware_root=None):
    board_name = os.environ.get('BOARD', 'piano')
    board = tomllib.loads(((PROJECT / 'boards' / board_name / 'board.toml')).read_text())
    product = board['adt']['product']['string']['product-name']
    digest = hashlib.sha256(repr((board['audio'], board['adsp'], product)).encode())
    digest.update(compiler_inputs('audio'))
    pc = runpy.run_path(str(PROJECT / 'tools/build-support/product_cache.py'))
    sources = pc['sources']
    suffixes = ('.cpp', '.c', '.h', '.hpp', '.inc', '.py', '.json', '.patch', '.toml')
    files = [Path(__file__), PROJECT/'drivers/soc/wifi/Sm8750Wifi/WifiSmmuWindow.h']
    power = PROJECT/'drivers/soc/power'
    for folder in (AUDIO, ADSP, PROJECT/'drivers/soc/audio-input', PROJECT/'drivers/soc/audio-output', power/'Sm8750Power'):
        files.extend(p for p in sources(folder) if p.suffix in suffixes)
    board_audio = PROJECT / 'drivers/board' / board_name / 'audio'
    if board_audio.is_dir():
        files.extend(p for p in sources(board_audio)
                     if 'tests' not in p.relative_to(board_audio).parts
                     and p.suffix in suffixes)
    if board_name == 'piano' and inputs is not None:
        preset = (firmware_root or Path(inputs) / 'piano-firmware') / 'fs19xx.fsm'
        if preset.is_file():
            files.append(preset)
    for path in files:
        label = path.relative_to(PROJECT).as_posix() if path.is_relative_to(PROJECT) else path.name
        digest.update(label.encode() + b'\0' + path.read_bytes() + b'\0')
    return digest.hexdigest()
