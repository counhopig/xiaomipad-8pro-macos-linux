#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the remote processor service and its audio client against this kernel."""
from pathlib import Path
import os
import runpy
import subprocess
import sys

repo = Path('/project')
work = Path('/build/audio')
work.mkdir(exist_ok=True)
local = repo / 'drivers/soc'
audio = local / 'audio/Sm8750Audio'
power = local / 'power'
adsp = power / 'Sm8750Power'
board_name = os.environ.get('BOARD', 'piano')
board_toml = repo / 'boards' / board_name / 'board.toml'
board_audio = repo / 'drivers/board' / board_name / 'audio'
drivers = runpy.run_path(str(repo / 'tools/build-support/drivers.py'))
subprocess.run([sys.executable, local/'audio/board-header.py', board_toml, work/'PianoAudioBoard.h'], check=True)
deps = [work, drivers['INCLUDE']]
targets = sys.argv[1:] or ['PianoAdsp', 'PianoAudio']
if 'PianoAdsp' in targets:
    sources = ['Sm8750Adsp.cpp', 'Sm8750AdspFirmware.c', 'QcomGlink.c', 'QcomQmp.c',
               'QcomRpmh.c', 'QcomSmem.c', 'QcomSmp2p.c', 'Sm8750Qrtr.c', 'QcomQrtr.c', 'QrtrPorts.c']
    common = repo / 'drivers/common'
    drivers['compile_driver']('PianoAdsp', [local/'adsp/PianoAdsp.cpp', *(adsp/n for n in sources),
                              common/'fat/FatVolume.c', common/'mdt/QcomMdt.c', common/'scm/Sm8750Scm.c'],
                              [adsp, *deps], descriptor=local/'adsp/PianoAdsp.json')
if 'PianoAudio' in targets:
    common = repo / 'drivers/common'
    subprocess.run([sys.executable, board_audio/'fs19xx-preset.py', work/'Fs19xxPresetData.h'], check=True)
    soc_sources = [local/'audio'/n for n in ('PianoAudio.cpp', 'PcmDma.cpp', 'HardwareJobs.cpp', 'CapturePipeline.cpp')]
    board_sources = [board_audio/n for n in ('PianoAmps.cpp', 'PianoCapture.cpp', 'Fs19xx.c', 'AudioAmps.c',
                     'AudioSha256.c', 'AudioSafety.c', 'AudioVa.c', 'AudioPreset.c')]
    drivers['compile_driver']('PianoAudio', [*soc_sources, *board_sources, common/'fat/FatVolume.c',
                              *(audio/n for n in ('Sm8750Gpr.c', 'Sm8750AudioReach.c', 'AudioSequence.c'))],
                              [board_audio, local/'audio', local/'audio-input', audio, *deps, adsp],
                              descriptor=board_audio/'PianoAudio.json')
