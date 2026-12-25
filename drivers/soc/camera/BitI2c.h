// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge to drivers/common/include/Sm8750BitI2c.h.
#ifndef SM8750_CAMERA_BIT_I2C_H
#define SM8750_CAMERA_BIT_I2C_H
#include "../../common/include/Sm8750BitI2c.h"

namespace sm8750camera {
using sm8750i2c::BitI2c;
using sm8750i2c::I2c;
using sm8750i2c::LineIo;
using sm8750i2c::i2cName;
}  // namespace sm8750camera
#endif
