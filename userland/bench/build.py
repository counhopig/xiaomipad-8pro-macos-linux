#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the identical workload for macOS arm64e and Linux aarch64 in the pinned build container.
Build Metal-only programs separately with tools/build-support/metal_programs.py.
"""
import os
from pathlib import Path
import subprocess
import sys
root=Path(__file__).resolve().parent
out=Path(sys.argv[1]); out.mkdir(parents=True,exist_ok=True)
def run(*args): subprocess.run([str(a) for a in args],check=True)
sdk=os.environ['MACOS_SDK']
cc=os.environ.get('CC','/usr/lib/llvm-21/bin/clang')
run(cc,'-target','arm64e-apple-macos14.0','-isysroot',sdk,'-std=c11','-D_DARWIN_C_SOURCE','-O2','-Wall','-Wextra','-Werror','-c',root/'piano-bench.c','-o',out/'bench.o')
run(os.environ['LD'],'-arch','arm64e','-platform_version','macos','14.0','26.1','-syslibroot',sdk,'-o',out/'piano-bench-macos',out/'bench.o','-framework','IOKit','-framework','CoreFoundation','-framework','CoreGraphics','-lSystem')
run(os.environ['SIGNER'],'sign','--config-file','/dev/null','--binary-identifier','org.unixnu.piano-bench',out/'piano-bench-macos')
run(cc,'--target=aarch64-linux-gnu','--gcc-toolchain=/usr','-std=c11','-O2','-Wall','-Wextra','-Werror','-pthread',root/'piano-bench.c','-o',out/'piano-bench-linux')
# Reuse the project's CodeDirectory reader; expose exactly the hash needed by trust_bundle.
import runpy
trust=runpy.run_path(str(root.parents[1]/'tools/build-support/trustcache.py'))
(out/'cdhash.txt').write_text(trust['cdhash'](out/'piano-bench-macos').hex()+'\n')
