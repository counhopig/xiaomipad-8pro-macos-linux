// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge from pianobacklight to drivers/common/include/ErhaiBacklightClient.h.
#ifndef PIANO_BACKLIGHT_CLIENT_H
#define PIANO_BACKLIGHT_CLIENT_H
#include <ErhaiBacklightClient.h>

namespace pianobacklight {
using erhaibacklight::KeyWatch;
using erhaibacklight::kModRightCtrl;
using erhaibacklight::kUsageBrightnessDown;
using erhaibacklight::kUsageBrightnessUp;
using erhaibacklight::kUsageKey1;
using erhaibacklight::kUsageKey2;

#ifdef KERNEL
using erhaibacklight::ambient;
using erhaibacklight::service;
using erhaibacklight::step;

inline bool keysEnabled()
{
  static int enabled = -1;
  if (enabled < 0) {
    uint32_t value = 0;
    const bool piano = PE_parse_boot_argn("piano-backlight-keys", &value, sizeof value) && value;
    enabled = (piano || erhaibacklight::keysEnabled()) ? 1 : 0;
  }
  return enabled == 1;
}
#endif
}  // namespace pianobacklight
#endif
