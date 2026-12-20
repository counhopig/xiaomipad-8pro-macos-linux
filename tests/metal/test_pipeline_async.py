# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the real asynchronous selectors with SDK descriptors and a controlled receiver."""
from pathlib import Path
import re
import subprocess
import sys
from submit_frontend import between, frontend_source

out, sdk = map(Path, sys.argv[1:3])
source = frontend_source()
# Also extract the old implementation so it fails on the submission thread.
region = between(source, '@implementation NBDeviceMethods', '// SPI: a precompiled pipeline library')
helpers = between(region, 'static void makePipelineAsync(', '- (void)newComputePipelineStateWithDescriptor:') if 'static void makePipelineAsync(' in region else ''
methods = re.findall(r'(?ms)^- \(void\)new(?:Render|Compute)PipelineState.*?^}', region)
assert len(methods) == 7
(out / 'pipeline_async.inc').write_text(helpers + '\n'.join(methods))
exe = out / 'pipeline-async'
subprocess.run(['xcrun', 'clang++', '-isysroot', sdk, '-std=c++17', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', out,
                'tests/metal/test_pipeline_async.mm', '-framework', 'Foundation', '-framework', 'Metal', '-o', exe],
               check=True)
subprocess.run([exe], check=True, timeout=60)
subprocess.run([exe, 'exit'], check=True, timeout=30)
