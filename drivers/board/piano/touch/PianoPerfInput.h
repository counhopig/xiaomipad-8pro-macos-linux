// SPDX-License-Identifier: BSD-2-Clause-Patent
// Input boost event notifications to Sm8750Dpu and Sm8750Thermal via runtime
// IOService::copyMatchingService + callPlatformFunction (no link dependency).
#ifndef PIANO_PERF_INPUT_H
#define PIANO_PERF_INPUT_H
#include <IOKit/IOService.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <mach/mach_time.h>

namespace pianoperf {

enum Source : uint32_t { kTouch = 1, kKeyboard = 2, kPointer = 3, kButtons = 4 };

class InputNotifier {
 public:
  static constexpr uint64_t kMinGapNs = 8000000ull;
  static constexpr uint64_t kRetryNs = 1000000000ull;

  void notify(uint32_t source)
  {
    const uint64_t now = nowNs();
    if (lastNs_ && now - lastNs_ < kMinGapNs) return;
    lastNs_ = now;
    if (IOService *dpu = cached(dpu_, dpuLookupNs_, now, "Sm8750Dpu")) {
      if (!dpuSym_) dpuSym_ = OSSymbol::withCStringNoCopy("Sm8750DpuInput");
      if (dpuSym_ && !dpu->isInactive())
        dpu->callPlatformFunction(dpuSym_, false, reinterpret_cast<void *>(uintptr_t(source)), nullptr, nullptr, nullptr);
    }
  }
  // CPU hints follow accepted active reports. DPU pre-wake keeps its own debounce.
  void delivered(uint32_t source)
  {
    const uint64_t now = nowNs();
    if (lastCpuNs_ && now - lastCpuNs_ < kMinGapNs) return;
    lastCpuNs_ = now;
    IOService *svc = cached(svc_, lookupNs_, now, "Sm8750Thermal");
    if (!svc || svc->isInactive()) return;
    if (!sym_) sym_ = OSSymbol::withCStringNoCopy("sm8750-perf-input");
    if (sym_) svc->callPlatformFunction(sym_, false, reinterpret_cast<void *>(uintptr_t(source)), nullptr, nullptr, nullptr);
    ++sent_;
  }
  uint32_t sent() const { return sent_; }

 private:
  static uint64_t nowNs()
  {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
  }
  static IOService *lookup(const char *cls)
  {
    OSDictionary *match = IOService::serviceMatching(cls);
    IOService *s = match ? IOService::copyMatchingService(match) : nullptr;
    OSSafeReleaseNULL(match);
    return s;
  }
  static IOService *cached(IOService *&slot, uint64_t &lookupNs, uint64_t now, const char *cls)
  {
    IOService *svc = __atomic_load_n(&slot, __ATOMIC_ACQUIRE);
    if (svc) return svc;
    if (lookupNs && now - lookupNs < kRetryNs) return nullptr;
    lookupNs = now;
    svc = lookup(cls);
    if (!svc) return nullptr;
    IOService *expected = nullptr;
    if (!__atomic_compare_exchange_n(&slot, &expected, svc, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      svc->release();
      svc = expected;
    }
    return svc;
  }
  IOService *svc_ = nullptr, *dpu_ = nullptr;
  const OSSymbol *sym_ = nullptr, *dpuSym_ = nullptr;
  uint64_t lastNs_ = 0, lastCpuNs_ = 0, lookupNs_ = 0, dpuLookupNs_ = 0;
  uint32_t sent_ = 0;
};

}  // namespace pianoperf

#endif
