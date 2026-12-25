// SPDX-License-Identifier: BSD-2-Clause-Patent
// Local compatibility bridge for ORIGIN.toml's piano/PianoCamera/CameraRpmh.h
// (avoids pulling drivers/board/piano/keyboard onto camera's -I path).
#ifndef SM8750_CAMERA_PIANO_CMD_DB_H
#define SM8750_CAMERA_PIANO_CMD_DB_H
#include "../../../common/rpmh/CmdDb.h"

namespace pianokeyboard {
using sm8750_rpmh::RscLayout;
using sm8750_rpmh::cmdDbFind;
using sm8750_rpmh::kCmdDbMagic;
using sm8750_rpmh::rscLayout;
}  // namespace pianokeyboard
#endif
