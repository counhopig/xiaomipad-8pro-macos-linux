// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge from pianokeyboard to drivers/common/rpmh/CmdDb.h.
// The keyboard's supplies are piano's vreg_l11b_1p8 (vddio, "ldob11", 1800 mV) and vreg_l14b_3p3 (dvdd, "ldob14", 3296 mV) (boot DT
// keyboard@4c; Project-SunUEFI PianoPogoBoard.c), a VRM resource each: +0 voltage in mV, +4 enable, +8 mode (7: high power).
#ifndef PIANO_KEYBOARD_CMD_DB_H
#define PIANO_KEYBOARD_CMD_DB_H
#include "../../../common/rpmh/CmdDb.h"

namespace pianokeyboard {
using sm8750_rpmh::RscLayout;
using sm8750_rpmh::cmdDbFind;
using sm8750_rpmh::kCmdDbMagic;
using sm8750_rpmh::rscLayout;
}  // namespace pianokeyboard
#endif
