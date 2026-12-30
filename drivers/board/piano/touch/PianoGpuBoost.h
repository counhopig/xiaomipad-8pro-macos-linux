// SPDX-License-Identifier: BSD-2-Clause-Patent
// GPU input boost request, sender side: runtime lookup of Sm8750Gpu and
// callPlatformFunction("sm8750-gpu-boost") with no static link dependency.
// Thread context only; zero-initialised static storage, no constructor.
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include "InputBoostWindow.h"

namespace pianogpuboost {
struct InputBoostSender {
  IOService *gpu;
  const OSSymbol *function;
  touchboost::InputBoostWindow window;
  uint64_t nextLookupNs;
  bool off;

  void note()
  {
    if (off) return;
    uint64_t now = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &now);
    if (!window.admit(now)) return;
    if (!gpu) {
      if (now < nextLookupNs) return;
      nextLookupNs = now + 2000000000ull;
      if (!function) function = OSSymbol::withCStringNoCopy("sm8750-gpu-boost");
      OSDictionary *match = IOService::serviceMatching("Sm8750Gpu");
      if (!match || !function) {
        OSSafeReleaseNULL(match);
        return;
      }
      gpu = IOService::copyMatchingService(match);
      match->release();
      if (!gpu) return;
    }
    if (gpu->callPlatformFunction(function, false, nullptr, nullptr, nullptr, nullptr) == kIOReturnUnsupported) off = true;
  }
};
}  // namespace pianogpuboost
