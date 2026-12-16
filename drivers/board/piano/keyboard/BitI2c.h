// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge to drivers/common/include/Sm8750BitI2c.h.
#ifndef PIANO_KEYBOARD_BIT_I2C_H
#define PIANO_KEYBOARD_BIT_I2C_H
#include <Sm8750BitI2c.h>

namespace pianokeyboard {
using sm8750i2c::BitI2c;
using sm8750i2c::I2c;
using sm8750i2c::LineIo;
using sm8750i2c::i2cName;
}  // namespace pianokeyboard
#endif
