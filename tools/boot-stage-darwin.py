#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage the boot manager launcher and the UniXNU.efi application, with the DarwinBoot loader, into a firmware tree."""
import argparse
import json
import os
import re
from pathlib import Path
import runpy
import shutil
import tomllib


def render_boot_board_header(board_cfg):
    """C constants for the menu drivers from boards/piano/board.toml; a missing optional key disables its feature."""
    chosen = board_cfg["adt"]["chosen"]
    spmi = (chosen.get("torch") or chosen["piano-torch"])["u64"]
    inp = board_cfg["input"]
    boot = board_cfg.get("boot", {})
    stage0 = boot.get("stage0", {})
    mailbox = stage0.get("mailbox_base", 0)
    sdam_ppid = stage0.get("sdam_ppid", 0)
    sdam_offset = stage0.get("sdam_offset", 0)
    sdam_stage_offset = stage0.get("sdam_stage_offset", 0)
    reason = boot.get("menu", {})
    values = [
        ("PIANO_SPMI_CORE", spmi["spmi-core"], "UL"),
        ("PIANO_SPMI_CONFIG", spmi["spmi-config"], "UL"),
        ("PIANO_SPMI_OBSERVER", spmi["spmi-observer"], "UL"),
        ("PIANO_SPMI_CHANNELS", spmi["spmi-channels"], "UL"),
        ("PIANO_INPUT_PON_PPID", inp["pon_ppid"], "U"),
        ("PIANO_INPUT_PON_POWER_BIT", inp["pon_power_bit"], "U"),
        ("PIANO_INPUT_PON_VOL_UP_BIT", inp["pon_vol_up_bit"], "U"),
        ("PIANO_INPUT_PON_VOL_DOWN_BIT", inp["pon_vol_down_bit"], "U"),
        ("PIANO_INPUT_GPIO_PPID", inp["gpio_ppid"], "U"),
        ("PIANO_INPUT_GPIO_VOL_DOWN_BIT", inp["gpio_vol_down_bit"], "U"),
        ("PIANO_INPUT_GPIO_VOL_UP_BIT", inp["gpio_vol_up_bit"], "U"),
        ("PIANO_KERNEL_LOAD", stage0.get("kernel_load", 0), "ULL"),
        ("PIANO_INITRD_TOP", stage0.get("initrd_top", 0), "ULL"),
        ("PIANO_MAILBOX_BASE", mailbox, "UL"),
        ("PIANO_SDAM_PPID", sdam_ppid, "U"),
        ("PIANO_SDAM_OFFSET", sdam_offset, "U"),
        ("PIANO_SDAM_STAGE_OFFSET", sdam_stage_offset, "U"),
        ("PIANO_REBOOT_REASON_PPID", reason.get("reboot_reason_ppid", 0), "U"),
        ("PIANO_REBOOT_REASON_OFFSET", reason.get("reboot_reason_offset", 0), "U"),
        ("PIANO_REBOOT_REASON_SHIFT", reason.get("reboot_reason_shift", 0), "U"),
        ("PIANO_REBOOT_MODE_BOOTLOADER", reason.get("reboot_mode_bootloader", 0), "U"),
    ]
    return "/* SPDX-License-Identifier: BSD-2-Clause-Patent */\n#pragma once\n" + "".join(
        f"#define {name:<30} {value:#x}{suffix}\n" for name, value, suffix in values)


def main():
    repo = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("firmware", type=Path)
    parser.add_argument("--board-config", type=Path, default=repo / "boards" / os.environ.get("BOARD", "piano") / "board.toml")
    parser.add_argument("--esp-name", required=True, help="GPT name of the ESP that holds UniXNU.efi")
    args = parser.parse_args()
    if not re.fullmatch("[A-Za-z0-9_-]{1,35}", args.esp_name):
        parser.error("Expected an ASCII GPT partition label")

    firmware = args.firmware
    board_dir = args.board_config.resolve().parent
    os.environ.setdefault("BOARD", board_dir.name)
    dts = sorted(board_dir.glob("*.dts"))
    if len(dts) != 1:
        raise ValueError(f"{board_dir}: expected one .dts file")
    board_cfg = tomllib.loads(args.board_config.read_text())

    def replace_exact(text, old, new, label):
        if text.count(old) != 1:
            raise ValueError(f"Unexpected {label} source (expected 1 match for {old!r})")
        return text.replace(old, new)

    board_name = board_dir.name
    if board_name == "piano":
        package_dir = firmware / "Platforms/Xiaomi/pianoPkg"
    else:
        raise ValueError(f"Unsupported board {board_name!r} for the UEFI stage")
    pkg = f"{board_name}Pkg"
    board = package_dir
    driver = board / "DarwinLoader"
    driver.mkdir()

    # boot/darwin/DarwinBoot: UniXNU/DarwinBoot's arm64e MH_FILESET parser and EL1 handoff (see NOTICE).
    def source(name):
        return (repo / "boot/darwin/DarwinBoot" / name).read_bytes()

    for name in ("Entry.S", "BootArgs.h", "WindowSize.h"):
        (driver / name).write_bytes(source(name))
    c = source("DarwinBoot.c").decode()

    def part(a, b):
        return c[c.index(a):c.index(b)]

    readers = (
        part("#define WINDOW_SIZE", "STATIC EFI_HANDLE")
        + part("STATIC UINT32 U32", "STATIC\nEFI_STATUS\nReadBootVideo")
        + part("STATIC\nEFI_STATUS\nParseKernelHeader", "STATIC\nBOOLEAN\nValidTrustCaches")
        + part("STATIC\nEFI_STATUS\nGetMap", "// End of the run")
    )
    readers = replace_exact(
        readers,
        "(U32 (Data + Header + 8) != U32 (Data + 8))",
        "(((U32 (Data + Header + 8) ^ U32 (Data + 8)) & 0x00ffffff) != 0)",
        "DarwinBoot header",
    )
    readers = replace_exact(readers, "!DarwinWindowSizeValid (*WindowSize)", "*WindowSize != mExpectedWindowSize", "DarwinBoot window")
    (driver / "DarwinReaders.inc").write_text("// SPDX-License-Identifier: BSD-2-Clause-Patent\n" + readers)

    shutil.copyfile(repo / "drivers/common/include/FirmwareSha256.h", driver / "FirmwareSha256.h")
    for name in ("Handoff.h", "MemoryHandoff.inc", "DarwinLoader.c", "DarwinLoader.inf", "DarwinBundle.c",
                 "DarwinBundle.h", "DarwinHash.cpp", "DarwinEvidence.h", "DarwinPrevCompat.h", "PianoMemoryFdt.h", "PianoMemoryFdt.c"):
        shutil.copyfile(repo / "boot/darwin" / name, driver / name)
    memory_rules = runpy.run_path(str(repo / "tools/piano-memory.py"))
    reservations = memory_rules["render_board_reserved_header"](board_cfg, dts[0])
    for directory in (board / "Library/MemoryMapLib", driver):
        (directory / "PianoBoardReserved.h").write_text(reservations)
    shutil.copyfile(repo / "firmware/diagnostic/Checkpoint.h", driver / "Checkpoint.h")

    bm_src = repo / "firmware/boot-manager"
    bm_dir = board / "BootManager"
    bm_dir.mkdir()
    board_header = render_boot_board_header(board_cfg)
    (bm_dir / "PianoBootBoard.h").write_text(board_header)
    for name in ("ButtonsLogic.h", "PianoBootTerminal.h", "PianoButtonsDxe.c", "PianoButtonsDxe.inf", "PianoSdam.h",
                 "UniXNULaunchDxe.c", "UniXNULaunchDxe.inf"):
        shutil.copyfile(bm_src / name, bm_dir / name)
    shutil.copyfile(repo / "firmware/diagnostic/Checkpoint.h", bm_dir / "Checkpoint.h")
    shutil.copyfile(repo / "boot/darwin/Handoff.h", bm_dir / "Handoff.h")
    (bm_dir / "BoardPartition.h").write_text(
        '/* SPDX-License-Identifier: BSD-2-Clause-Patent */\n#define UFS_ESP_NAME L"' + args.esp_name + '"\n')
    # The launcher's error page uses the EDK II text console font of the pinned tree, without its console driver.
    shutil.copyfile(firmware / "Mu_Basecore/MdeModulePkg/Universal/Console/GraphicsConsoleDxe/LaffStd.c",
                    bm_dir / "LaffStd.c")
    (bm_dir / "GraphicsConsole.h").write_text("/* SPDX-License-Identifier: BSD-2-Clause-Patent */\n"
                                              "#include <Uefi.h>\n#include <Uefi/UefiInternalFormRepresentation.h>\n")

    unixnu_lib = firmware / "package/UniXNUPkg/Library/UniXNULib"
    if not unixnu_lib.is_dir():
        raise ValueError("Expected staged package/UniXNUPkg/Library/UniXNULib (pass --unixnu to fw-prepare-diagnostic.py)")
    (unixnu_lib / "PianoBootBoard.h").write_text(board_header)
    shutil.copyfile(repo / "boot/stage0/handoff.h", unixnu_lib / "stage0_handoff.h")
    shutil.copyfile(repo / "boot/darwin/Handoff.h", unixnu_lib / "Handoff.h")
    shutil.copyfile(repo / "boot/darwin/DarwinPrevCompat.h", unixnu_lib / "DarwinPrevCompat.h")
    shutil.copyfile(bm_src / "BootHandoff.h", unixnu_lib / "BootHandoff.h")
    shutil.copyfile(bm_src / "PianoSdam.h", unixnu_lib / "PianoSdam.h")
    shutil.copyfile(bm_src / "PianoBootTerminal.h", unixnu_lib / "PianoBootTerminal.h")
    shutil.copyfile(bm_src / "LinuxFdtTransplant.h", unixnu_lib / "LinuxFdtTransplant.h")
    shutil.copyfile(bm_src / "PianoBootBridge.c", unixnu_lib / "PianoBootBridge.c")
    shutil.copyfile(bm_src / "PickerLogic.h", unixnu_lib / "PickerLogic.h")
    shutil.copyfile(bm_src / "UiPicker.c", unixnu_lib / "UiPicker.c")
    shutil.copyfile(bm_src / "generated/PickerAssets.h", unixnu_lib / "PickerAssets.h")
    shutil.copyfile(repo / "firmware/diagnostic/Checkpoint.h", unixnu_lib / "Checkpoint.h")

    rt_dir = board / "RtPropertiesLib"
    rt_dir.mkdir()
    for name in ("RtPropertiesLib.c", "RtPropertiesLib.inf"):
        shutil.copyfile(repo / "firmware" / board_name / name, rt_dir / name)

    product_name = board_cfg["adt"]["product"]["string"]["product-name"]
    cfg_c = unixnu_lib / "Config.c"
    cfg_c.write_text(
        replace_exact(
            cfg_c.read_text(),
            '  "title = \\"OnePlus Pad 2 Pro\\"\\n"',
            f'  "title = \\"{json.dumps(product_name)[1:-1]}\\"\\n"',
            "Config.c built-in title",
        )
    )

    # The firmware has no BDS: the last a priori driver (UniXNULaunchDxe.c) starts UniXNU.efi, so only the protocols
    # the application and its Darwin loader use are dispatched: no variables, RTC or capsules. tools/uefi-ufs-stage.py
    # adds the ESP drivers before the launcher. ConSplitterDxe gives the system table the console handles UEFI 2.10
    # section 4.3 requires even with no active console; the buttons driver after it connects to it.
    mods = [
        "MdeModulePkg/Universal/PCD/Dxe/Pcd.inf",
        "MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf",
        "ArmPkg/Drivers/CpuDxe/CpuDxe.inf",
        "ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf",
        "ArmPkg/Drivers/TimerDxe/TimerDxe.inf",
        "EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf",
        "MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf",
        "MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf",
        "SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf",
        "MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf",
        f"{pkg}/BootManager/PianoButtonsDxe.inf",
        f"{pkg}/BootManager/UniXNULaunchDxe.inf",
    ]
    # The application links the Darwin loader as a NULL library. A RAM boot firmware carries it in its volume; the
    # ESP firmware does not (tools/uefi-ufs-stage.py drops it).
    app = "UniXNUPkg/Application/UniXNU/UniXNU.inf"

    old = f"{pkg}/Diagnostic/Banner.inf"
    dsc = board / f"{board_name}.dsc"
    dsc_text = replace_exact(
        dsc.read_text(),
        "[Components]",
        "  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf\n\n[Components]",
        f"{board_name}.dsc UniXNULib",
    )
    app_component = app + f" {{\n    <LibraryClasses>\n      NULL|{pkg}/DarwinLoader/DarwinLoader.inf\n  }}"
    rt_null_libs = (
        "    <LibraryClasses>\n"
        "      DebugLib|MdePkg/Library/BaseDebugLibNull/BaseDebugLibNull.inf\n"
        "      ReportStatusCodeLib|MdePkg/Library/BaseReportStatusCodeLibNull/BaseReportStatusCodeLibNull.inf\n"
    )
    dsc_mods = []
    for m in mods:
        if m == "MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf":
            dsc_mods.append(m + " {\n" + rt_null_libs + "  }")
        elif m == "MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf":
            dsc_mods.append(m + " {\n" + rt_null_libs +
                            f"      NULL|{pkg}/RtPropertiesLib/RtPropertiesLib.inf\n  }}")
        else:
            dsc_mods.append(m)
    dsc.write_text(replace_exact(dsc_text, old, "\n  ".join([*dsc_mods, app_component]), f"{board_name}.dsc components"))

    fdf = board / f"{board_name}.fdf"
    s = replace_exact(
        fdf.read_text(),
        "  APRIORI DXE {\n    INF " + old + "\n  }",
        "  APRIORI DXE {\n" + "".join("    INF " + m + "\n" for m in mods) + "  }",
        f"{board_name}.fdf APRIORI",
    )
    fdf.write_text(replace_exact(s, "  INF " + old, "\n".join("  INF " + m for m in [*mods, app]), f"{board_name}.fdf INF"))


if __name__ == "__main__":
    main()
