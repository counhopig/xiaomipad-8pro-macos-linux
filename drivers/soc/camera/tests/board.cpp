// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wiring only, from sm8750-xiaomi-piano-camera.dtsi (camera_wide and camera_front).
// The S5KJN1 and OV32D40 use the same slave address on separate buses.
#include "ErhaiCameraBoard.h"

static_assert(ERHAI_CAMERA_REAR_ADDRESS == 0x10 && ERHAI_CAMERA_REAR_PHY == 1);
static_assert(ERHAI_CAMERA_REAR_SDA == 115 && ERHAI_CAMERA_REAR_SCL == 116);
static_assert(ERHAI_CAMERA_REAR_LINK_HZ == 700000000 && ERHAI_CAMERA_REAR_MCLK == 1);
static_assert(ERHAI_CAMERA_REAR_RESET_PPID == 0);  // TLMM GPIO6, no PMIC reset
static_assert(ERHAI_CAMERA_FRONT_ADDRESS == 0x10 && ERHAI_CAMERA_FRONT_PHY == 4);
static_assert(ERHAI_CAMERA_FRONT_SDA == 4 && ERHAI_CAMERA_FRONT_SCL == 5);
static_assert(ERHAI_CAMERA_FRONT_LINK_HZ == 842400000 && ERHAI_CAMERA_FRONT_MCLK == 4);
static_assert(ERHAI_CAMERA_FRONT_RESET_GPIO == 7 && ERHAI_CAMERA_LANES == 4);
