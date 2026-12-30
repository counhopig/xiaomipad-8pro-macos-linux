#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Origin: yzddmr6/onepluspad-2pro-macos 952414d4.
"""Compile the native service using the pinned build environment."""
from pathlib import Path
import runpy
here = Path(__file__).resolve().parent
drivers = runpy.run_path('/project/tools/build-support/drivers.py')
xnu = drivers['WORK'] / 'out/k27/xnu'
sources = ('Sm8750Gunyah.cpp', 'GunyahMachine.cpp', 'GunyahRm.cpp', 'GunyahEntry.c')
drivers['compile_driver']('Sm8750Gunyah', [here/n for n in sources],
    [here, drivers['INCLUDE'], xnu, xnu/'osfmk', xnu/'osfmk/libsa'], descriptor=here/'Sm8750Gunyah.json')
