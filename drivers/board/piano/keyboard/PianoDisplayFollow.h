// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge from pianodisplay to drivers/common/include/Sm8750DisplayFollow.h.
#ifndef PIANO_DISPLAY_FOLLOW_H
#define PIANO_DISPLAY_FOLLOW_H
#include <Sm8750DisplayFollow.h>
#include <libkern/c++/OSString.h>

namespace pianodisplay {
using sm8750display::Follow;
using sm8750display::kMessagesKey;
using sm8750display::kOff;
using sm8750display::kOn;
using sm8750display::kPowerKey;
using sm8750display::kUnknown;
using sm8750display::marked;
using sm8750display::readState;

// Select the primary NativeGopDisplay instance, skipping any auxiliary display marked with NativeGopDisplayRole.
inline IOService *copyPanel()
{
  OSDictionary *match = IOService::serviceMatching("NativeGopDisplay");
  OSIterator *services = match ? IOService::getMatchingServices(match) : nullptr;
  OSSafeReleaseNULL(match);
  IOService *panel = nullptr;
  if (services != nullptr) {
    while (auto *service = OSDynamicCast(IOService, services->getNextObject())) {
      OSObject *role = service->copyProperty("NativeGopDisplayRole");
      const bool fake = role != nullptr;
      OSSafeReleaseNULL(role);
      if (!fake) {
        panel = service;
        panel->retain();
        break;
      }
    }
    services->release();
  }
  return panel;
}
}  // namespace pianodisplay
#endif
