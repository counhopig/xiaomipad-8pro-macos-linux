// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from yzddmr6/onepluspad-2pro-macos a54d7fa5 Sm8750GunyahClient.h.
// Open Sm8750Gunyah with type 1 and boolean com.apple.security.hypervisor.
// Only the opening task may issue methods and traps. Never retry as type 0.
#pragma once
#include "Sm8750GunyahClient.h"

#define SM8750_GUNYAH_RAM_LABEL 0x52414du
enum { kSm8750GunyahNamedClient = 1 };
enum {
  // RAM bytes and free owner address, both 2 MiB aligned. Unmap after Stop.
  kSm8750GunyahNamedCreate,
  // DTB offset and room within the input image (out-of-line, <= 64 MiB). Returns vCPU count.
  kSm8750GunyahNamedStart,
  kSm8750GunyahNamedStop,
};
enum {
  // vCPU and event pointer. Supply the last read answer in value, otherwise zero.
  // Retry EventNone with the returned value. EventExit carries the exit reason.
  kSm8750GunyahTrapRun,
  kSm8750GunyahTrapRing,   // 32-bit doorbell label
};
struct Sm8750GunyahEvent {
  uint64_t event, address, width, value;
};
enum { kSm8750GunyahExitFailed, kSm8750GunyahExitOff, kSm8750GunyahExitReset };
