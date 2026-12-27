#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile Sm8750Camera using the current XNU C++ recipe, without rebuilding a KC.
Arguments: recipe.json pinned-package-directory NativeKextGlue.cpp generated-header-directory output-directory
Run in the same path layout/container as the recipe.
"""
import json
import os
from pathlib import Path
import subprocess
import sys

def build(recipe, package, glue, generated, output):
    record = json.JSONDecoder().raw_decode(Path(recipe).read_text())[0]
    source = Path(__file__).resolve().parent
    package, generated, output = map(lambda p: Path(p).resolve(), (package, generated, output))
    output.mkdir(parents=True, exist_ok=True)
    tables_dir = source / 'piano/data/camera'
    tables_gen = source / 'piano/tooling/camera/sensor-tables.py'
    subprocess.run([sys.executable, str(tables_gen), 'check', str(tables_dir)], check=True)
    subprocess.run([sys.executable, str(tables_gen), 'header', str(tables_dir), str(generated / 'CameraTables.h')], check=True)
    # Generate a local compatibility header for ORIGIN.toml's piano/PianoCamera/CameraRpmh.h
    # backed by drivers/common/include/Sm8750RscIrq.h (no board/piano/keyboard on -I).
    (generated / 'PianoRscIrq.h').write_text(
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n'
        '#ifndef PIANO_RSC_IRQ_H\n'
        '#define PIANO_RSC_IRQ_H\n'
        '#include <Sm8750RscIrq.h>\n'
        '#define PIANO_RSC_IRQ_ARG SM8750_RSC_IRQ_ARG\n'
        'typedef Sm8750RscGuard PianoRscGuard;\n'
        'static inline void pianoRscDelivered(PianoRscGuard *g) { sm8750RscDelivered(g); }\n'
        'static inline int pianoRscMissed(PianoRscGuard *g, uint32_t limit) { return sm8750RscMissed(g, limit); }\n'
        'static inline int pianoRscWaitStep(int l, int d, uint32_t s, uint32_t r, uint32_t *w) { return sm8750RscWaitStep(l, d, s, r, w); }\n'
        '#endif\n'
    )
    ccache = '/usr/bin/ccache'
    objects=[]
    for file in (source/'piano/PianoCamera/Sm8750CameraPiano.cpp', Path(glue).resolve()):
        obj=output/(file.stem+'.o')
        args=iter(record['arguments']); command=[ccache] if os.access(ccache, os.X_OK) else []
        for arg in args:
            if arg==record['file']: command.append(str(file))
            elif arg=='-o': next(args); command+=['-o',str(obj)]
            elif arg in ('-MF','-MJ','-MT','-MQ'): next(args)
            elif arg=='-Xclang':
                value=next(args)
                if not value.startswith('-W'): command += [arg,value]
            elif arg not in ('-MD','-MMD','-MP','-g') and not arg.startswith('-W'): command.append(arg)
        # Put piano/PianoCamera, generated CameraTables.h, common/include (clean PianoRscIrq.h ahead of
        # ORIGIN.toml's piano/include stub), piano (local CmdDb.h bridge), and common/rpmh ahead of piano/include.
        for include in (generated, source/'piano/PianoCamera', source.parents[1]/'common/include',
                        source/'piano', source.parents[1]/'common/rpmh', source/'piano/include',
                        package/'Sm8750Power', source.parents[1]/'common/smmu', source.parents[1]/'common/log'):
            command += ['-I',str(include)]
        command += ['-DSM8750_KEXT_NAME="Camera"','-UTARGET_OS_OSX','-DTARGET_OS_OSX=1']
        # Clang's -Wall re-enables reorder-init-list in XNU's kalloc macros.
        # Apply warning groups before their individual exceptions.
        warnings = [
                    '-Wno-c99-designator','-Wno-reorder-init-list','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-Wno-missing-designated-field-initializers',
                    '-Wno-deprecated-enum-enum-conversion','-Wno-unnecessary-virtual-specifier',
                    '-Wframe-larger-than=2048']
        command += sorted(warnings, key=lambda flag: flag not in ('-Wall', '-Wextra'))
        command.append('-fstack-usage')
        result=subprocess.run(command,cwd=record['directory'],capture_output=True,text=True)
        if result.returncode: sys.exit(result.stdout+result.stderr)
        objects.append(str(obj))
    (output/'objects.json').write_text(json.dumps(objects,indent=2)+'\n')
    spec=json.loads((source/'Sm8750Camera.json').read_text());spec['objects']=str(output/'objects.json')
    (output/'Sm8750Camera.json').write_text(json.dumps(spec,indent=2)+'\n')
    print('Sm8750Camera: compiled arm64e objects and KC descriptor')
if __name__=='__main__': build(*sys.argv[1:])
