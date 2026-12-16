# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply the storage-free diagnostic profile to a staged firmware tree."""
import os
import re
from pathlib import Path
import shutil
import sys

root, diag, secpart = map(Path, sys.argv[1:])
BOARD = os.environ.get("BOARD") or "erhai"
if BOARD == "piano":
    board = root / "Platforms/Xiaomi/pianoPkg"
    DSC, FDF = "piano.dsc", "piano.fdf"
elif BOARD == "erhai":
    board = root / "Platforms/OnePlus/erhaiPkg"
    DSC, FDF = "erhai.dsc", "erhai.fdf"
else:
    raise SystemExit(f"Unsupported board {BOARD!r} for the UEFI profile")
PKG = f"{BOARD}Pkg"
BIN = BOARD
sil = root / "Silicon/Silicium/SiliciumPkg"
qcom = root / "Silicon/Qualcomm"
def edit(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        raise ValueError(f"Unexpected source in {path}")
    path.write_text(text.replace(old, new))

def trim(path, marker, end=""):
    text = path.read_text()
    start, rest = text.split(marker, 1)
    path.write_text(start + end)

# Use an explicit component list in the diagnostic DSC and FV.
for path in [sil / "SiliciumPkg.dsc.inc", qcom / "QcomPkg/QcomPkg.dsc.inc",
             qcom / "PakalaPkg/PakalaPkg.dsc.inc"]:
    trim(path, "[Components]")
dsc = board / DSC
trim(dsc, "  UniXNULib|", f"""[Components]
  SiliciumPkg/Sec/Sec.inf {{
    <LibraryClasses>
      NULL|MdeModulePkg/Library/LzmaCustomDecompressLib/LzmaCustomDecompressLib.inf
  }}
  MdeModulePkg/Core/Dxe/DxeMain.inf
  {PKG}/Diagnostic/Banner.inf
""")
edit(dsc, "  gUniXNUPkgTokenSpaceGuid.PcdUniXNURamDiskHandoff|0xA8000000", "  gQcomPkgTokenSpaceGuid.PcdBuildXblHobs|FALSE")
edit(dsc, "PcdDebugPrintErrorLevel|0x00000000", "PcdDebugPrintErrorLevel|0x80000003")
fdf = board / FDF
text = fdf.read_text()
fdf.write_text(text.split("  !include Include/APRIORI.inc")[0] + f"""  APRIORI DXE {{
    INF {PKG}/Diagnostic/Banner.inf
  }}
  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF {PKG}/Diagnostic/Banner.inf
  !include Include/RAW.inc

[FV.FVMAIN_COMPACT]""" + text.split("[FV.FVMAIN_COMPACT]")[1])
memory = board / "Library/MemoryMapLib/MemoryMapLib.c"
# The driver's HobLib reads the same physical handoff after SEC enables the MMU.
if BOARD == "piano":
    text = memory.read_text()
    replaced, count = re.subn(r'\n};\n\nVOID\nGetMemoryMap', ',\n  {0}\n};\n#include "DiagnosticMemory.c.inc"\n\nVOID\nGetMemoryMap', text, count=1)
    if count != 1:
        raise ValueError(f"Unexpected source in {memory}")
    memory.write_text(replaced)
else:
    edit(memory, "NS_DEVICE}\n};", 'NS_DEVICE},\n  {0}\n};\n#include "DiagnosticMemory.c.inc"')
edit(memory, '*MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);', '*MemoryDescriptorCount = mRegionCount;')
shutil.copyfile(diag.parent / BOARD / "DiagnosticMemory.c.inc", memory.with_name("DiagnosticMemory.c.inc"))
sec = qcom / "PakalaPkg/Library/PlatformSecLib/PlatformSec.c"
inf = sec.with_name("PlatformSecLib.inf")
edit(inf, "  ArmSmmuDetachLib", "  MemoryMapLib")
trim(sec, "#include <Library/ArmSmmuDetachLib.h>", """#include "Checkpoint.h"
extern UINT64 gSecEntryArg0;
BOOLEAN MapDiagnosticMailbox(UINT64 Base, UINT32 Bytes);

VOID
PlatformInitialize (VOID)
{
  // Preserve the scanout and stream configuration installed by the bootloader.
  struct mailbox *box = (struct mailbox *)(UINTN)gSecEntryArg0;
  if (!MapDiagnosticMailbox(box->base, box->size))
    system_reset();
}
""")
shutil.copyfile(diag / "Checkpoint.h", sec.with_name("Checkpoint.h"))
target = root / f"Binaries/{BIN}/RawFiles/SecParti.cfg"
target.parent.mkdir(parents=True, exist_ok=True)
shutil.copyfile(secpart, target)
shutil.copytree(diag, board / "Diagnostic")
