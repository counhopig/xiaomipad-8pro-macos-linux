// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility helpers bridging UniXNU-piano's PianoTouch to the base repo's
// Sm8750Irq.h, Sm8750PowerContract.h, and Sm8750DisplayFollow.h headers.
#pragma once

#include <Sm8750Irq.h>
#include <Sm8750PowerContract.h>
#include <Sm8750DisplayFollow.h>
#include <libkern/c++/OSString.h>

namespace pianocompat {

// Wait on a generation counter with optional unbounded wait or disabled timer
// coalescing, extending sm8750irq::waitFor.
inline bool waitFor(volatile uint32_t *gen, uint32_t seen, uint32_t ms, bool timed = true, bool coalesce = true)
{
  if (sm8750irq::generation(gen) != seen) return true;
  const event_t event = (event_t)(uintptr_t)gen;
  if (!timed) {
    assert_wait(event, THREAD_UNINT);
  } else {
    const uint32_t leeway = coalesce && ms >= 20 ? ms / 8 : 0;
    assert_wait_timeout_with_leeway(event, THREAD_UNINT,
                                    leeway ? TIMEOUT_URGENCY_SYS_NORMAL | TIMEOUT_URGENCY_LEEWAY : TIMEOUT_URGENCY_SYS_NORMAL,
                                    ms ? ms : 1, leeway, NSEC_PER_MSEC);
  }
  if (sm8750irq::generation(gen) != seen) {
    clear_wait(current_thread(), THREAD_AWAKENED);
    return true;
  }
  thread_block(THREAD_CONTINUE_NULL);
  return sm8750irq::generation(gen) != seen;
}

struct Waiter {
  volatile uint32_t gen;
  uint32_t now() const { return sm8750irq::generation(&gen); }
  void kick() { sm8750irq::kick(&gen); }
  bool wait(uint32_t seen, uint32_t ms, bool coalesce = true) { return waitFor(&gen, seen, ms, true, coalesce); }
  void wait(uint32_t seen) { waitFor(&gen, seen, 0, false); }
};

// Extends sm8750irq::tlmm::Pin with preserveLatch support while sharing the
// base repo's Sm8750TlmmIrq summary interrupt table and handler.
struct TlmmPin : sm8750irq::tlmm::Pin {
  using sm8750irq::tlmm::Pin::latchOnly;
  using sm8750irq::tlmm::Pin::open;

  void latchOnly(uintptr_t pageVa, sm8750irq::tlmm::Trigger t, bool preserveLatch)
  {
    page = pageVa;
    masked = sm8750irq::tlmm::intrCfg(sm8750irq::rd32(pageVa + sm8750irq::tlmm::kIntrCfg), t, false);
    armed = masked | sm8750irq::tlmm::kCfgEnable;
    mask();
    if (!preserveLatch) clear();
  }

  bool open(const char *who, unsigned gpioValue, uintptr_t pageVa, sm8750irq::tlmm::Trigger t, char *why, size_t whySize,
            bool preserveLatch, unsigned sharedWakeSlot = sm8750irq::tlmm::kSlots)
  {
    ok = false;
    gpio = gpioValue;
    if (whySize) why[0] = 0;
    latchOnly(pageVa, t, preserveLatch);
    if (gpio >= sm8750irq::tlmm::kGpios || sm8750irq::tlmm::reserved(gpio)) {
      snprintf(why, whySize, "gpio%u is not the HLOS's", gpio);
      return false;
    }
    s = sm8750irq::tlmm::shared(who, why, whySize);
    if (!s) return false;
    if (s->state != sm8750irq::tlmm::kStateUp) {
      if (s->foreign)
        snprintf(why, whySize, "gpio%u is enabled to the apps processor by someone else: the summary line stays off", s->foreign - 1);
      else if (!why[0])
        snprintf(why, whySize, "the summary line is %s", s->state == sm8750irq::tlmm::kStateStorm ? "disabled (storm)" : "not attached");
      return false;
    }
    for (unsigned i = 0; i < sm8750irq::tlmm::kSlots; ++i) {
      const uint32_t bit = 1u << i, before = __atomic_fetch_or(&s->claimed, bit, __ATOMIC_ACQ_REL);
      if (before & bit) continue;
      slot = i;
      wakeSlot = sm8750irq::tlmm::resolveWakeSlot(i, sharedWakeSlot, sm8750irq::tlmm::kSlots);
      s->masked[i] = masked;
      s->wakeSlot[i] = wakeSlot;
      __atomic_store_n(&s->gpio1[i], gpio + 1, __ATOMIC_RELEASE);
      ok = true;
      return true;
    }
    snprintf(why, whySize, "no free slot (%u in use)", sm8750irq::tlmm::kSlots);
    return false;
  }
};

// Find the panel's NativeGopDisplay instance, skipping any fake DP display role.
inline IOService *copyPanel()
{
  OSDictionary *match = IOService::serviceMatching("NativeGopDisplay");
  OSIterator *services = match ? IOService::getMatchingServices(match) : nullptr;
  OSSafeReleaseNULL(match);
  IOService *panel = nullptr;
  if (services != nullptr) {
    while (auto *service = OSDynamicCast(IOService, services->getNextObject())) {
      OSObject *role = service->copyProperty("NativeGopDisplayRole");
      OSString *name = OSDynamicCast(OSString, role);
      const bool fake = name != nullptr && (name->isEqualTo("piano-dp-fake") || name->isEqualTo("sm8750-dp-fake"));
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

// Base repo does not publish PianoDarkIdle slots; keep a no-op adapter so
// PianoTouch's display-mute path compiles and runs with standard kMutedReadMs.
namespace dark {
constexpr uint32_t kSlotTouch = 1u << 2;
constexpr uint32_t kTouchMutedMs = 1000;
constexpr uint32_t backoffMs(uint32_t baseMs, bool active, uint32_t darkMs) { return active ? darkMs : baseMs; }

class Poller {
 public:
  using Callback = void (*)(void *context);
  void start(uint32_t, Callback, void *) {}
  bool active() const { return false; }
  void stop() {}
};
}  // namespace dark

}  // namespace pianocompat
