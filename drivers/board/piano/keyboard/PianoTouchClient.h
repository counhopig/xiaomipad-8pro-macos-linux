// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge from pianotouch contact queries to PianoTouch / ErhaiTouchClient.h.
#ifndef PIANO_TOUCH_CLIENT_H
#define PIANO_TOUCH_CLIENT_H
#include <ErhaiTouchClient.h>

namespace pianotouch {
using erhaitouch::kContactMarginMs;
using erhaitouch::overlaps;

#ifdef KERNEL
using erhaitouch::uptimeMs;

inline IOService *service()
{
  static IOService *volatile found = nullptr;
  if (IOService *s = found) return s;
  static const char *const kClasses[] = {"PianoTouch", erhaitouch::kServiceClass};
  for (const char *cls : kClasses) {
    OSDictionary *matching = IOService::serviceMatching(cls);
    IOService *s = matching ? IOService::copyMatchingService(matching) : nullptr;
    OSSafeReleaseNULL(matching);
    if (s) {
      if (!__sync_bool_compare_and_swap(&found, nullptr, s)) s->release();
      return found;
    }
  }
  return nullptr;
}

inline uint64_t lastContactMs()
{
  IOService *s = service();
  if (!s) return 0;
  uint64_t ms = 0;
  if (s->callPlatformFunction("PianoTouchContact", false, &ms, nullptr, nullptr, nullptr) == kIOReturnSuccess) return ms;
  if (s->callPlatformFunction(erhaitouch::kFunctionContact, false, &ms, nullptr, nullptr, nullptr) == kIOReturnSuccess) return ms;
  return 0;
}

inline bool screenTouchedDuring(uint32_t tapMs) { return overlaps(lastContactMs(), uptimeMs(), tapMs); }
#endif
}  // namespace pianotouch
#endif
