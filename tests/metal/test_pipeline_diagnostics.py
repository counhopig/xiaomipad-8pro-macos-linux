# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise both cold diagnostic publications with the frontend's actual expressions."""
import re
import sys
from pathlib import Path
from submit_frontend import between, frontend_source

src = frontend_source()
lookup = between(src[src.index('// With diagnostics on: which Metal functions'):],
                 'if(handle && diagOn())', '  if(fs) {')
loaded, = re.findall(r'^static .*gCompilerLoaded.*;$', src, re.M)
version = between(src, 'static char gCompilerVersion', 'static unsigned char gCompilerUuid')
publish = between(src, 'snprintf(gCompilerVersion,', '  GLOG(')
library, render = re.findall(r',(gCompilerLoaded[^,\n;]*)[)\]];', src)
(Path(sys.argv[1]) / 'pipeline_diagnostics.inc').write_text(f'''
{loaded}
{version}
static const char *libraryText() {{ return {library}; }}
static const char *renderText() {{ return {render}; }}
static void publishVersion(unsigned long version) {{
    {publish}
}}
static void render(bool handle) {{
    {lookup}
    }}
}}
''')
