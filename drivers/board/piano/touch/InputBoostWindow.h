// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace touchboost {
// One frame-thread budget for finger and pen, matching the keyboard's 50 ms.
struct InputBoostWindow {
  uint64_t lastNs;
  bool admit(uint64_t now)
  {
    if (lastNs && now - lastNs < 50000000ull) return false;
    lastNs = now;
    return true;
  }
};
}
