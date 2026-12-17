// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "ErhaiCameraBoard.h"
#include "piano/PianoCamera/CameraSurvey.h"

namespace sm8750camera {

// A bare name is true to PE_parse_boot_argn. Require exactly one explicit opt-in.
inline bool pianoSurveyEnabled(const char *args)
{
  constexpr char key[] = "sm8750-camera";
  constexpr size_t n = sizeof key - 1;
  bool enabled = false;
  if (!args) return false;
  while (*args) {
    while (*args == ' ' || *args == '\t') ++args;
    const char *begin = args;
    while (*args && *args != ' ' && *args != '\t') ++args;
    const size_t length = args - begin;
    if (length < n || memcmp(begin, key, n) || (length > n && begin[n] != '=')) continue;
    if (enabled || length != n + 2 || begin[n + 1] != '1') return false;
    enabled = true;
  }
  return enabled;
}

inline void pianoSurvey(const pianocamera::Loader &loader, pianocamera::Survey &out)
{
  namespace ref = pianocamera;
  // The imported register list is board specific. Reject different routes before issuing any reads.
  static_assert(ref::kPinCount == 10 && ref::kPins[ref::kPinCciSda].gpio == ERHAI_CAMERA_REAR_SDA &&
                ref::kPins[ref::kPinCciScl].gpio == ERHAI_CAMERA_REAR_SCL &&
                ref::kPins[ref::kPinRearMclk].gpio == ERHAI_CAMERA_REAR_MCLK_GPIO &&
                ref::kPins[ref::kPinRearReset].gpio == ERHAI_CAMERA_REAR_RESET_GPIO &&
                ref::kPins[ref::kPinRearAvdd].gpio == ERHAI_CAMERA_REAR_AVDD_GPIO);
  static_assert(ref::kPins[ref::kPinFrontSda].gpio == ERHAI_CAMERA_FRONT_SDA &&
                ref::kPins[ref::kPinFrontScl].gpio == ERHAI_CAMERA_FRONT_SCL &&
                ref::kPins[ref::kPinFrontMclk].gpio == ERHAI_CAMERA_FRONT_MCLK_GPIO &&
                ref::kPins[ref::kPinFrontReset].gpio == ERHAI_CAMERA_FRONT_RESET_GPIO &&
                ref::kPins[ref::kPinFrontAvdd].gpio == ERHAI_CAMERA_FRONT_AVDD_GPIO);
  // GCC and TLMM only, even if firmware left a camera domain clocked.
  ref::survey(loader, {}, ref::SurveyOptions{false, false, false, false, false, false}, out);
}

template <class Publish>
bool controlOutputs(const pianocamera::Survey &s, unsigned failures, Publish publish)
{
  if (failures) return false;
  for (unsigned i = 0; i < pianocamera::kPinCount; ++i) {
    const auto &pin = pianocamera::kPins[i];
    if (pin.role != pianocamera::PinRole::reset && pin.role != pianocamera::PinRole::supplyEnable) continue;
    if (!publish(pin, pianocamera::pinDrivenHigh(s.pins[i].cfg, s.pins[i].io))) return false;
  }
  return true;
}

}  // namespace sm8750camera
