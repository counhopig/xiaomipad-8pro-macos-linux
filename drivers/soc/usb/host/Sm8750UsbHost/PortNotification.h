// SPDX-License-Identifier: BSD-2-Clause-Patent
// PortPins adapted from UniXNU-xiaomipad8pro 751a0a12 via onepluspad-2pro-macos 4c19514f.
#pragma once
#include "Ucsi.h"
#include <Sm8750UsbcPort.h>

namespace sm8750usbhost {

// One snapshot under the relay lock. Even if a pass spans a whole unplug /
// replug, the plug count changes. IRQ alone must not cancel link training.
struct PortPins {
  sm8750ucsi::PortNotification now{};
  Sm8750PortDisplay display{};
  uint32_t events = 0, sequence = 0;
  bool received = false;

  bool accept(uint32_t seq)
  {
    if (received && int32_t(seq - sequence) <= 0) return false;
    received = true;
    sequence = seq;
    return true;
  }

  bool take(const sm8750ucsi::PortNotification &p)
  {
    using namespace sm8750ucsi;
    ++events;
    now = p;
    const unsigned pin = p.dp & 63;
    uint8_t lanes = 0;
    if (p.full && p.svid == kSvidDp && p.orientation <= 1) {
      if (p.mux == kMuxDp4 && (pin == 3 || pin == 5)) lanes = 4;
      if (p.mux == kMuxUsb3Dp && (pin == 4 || pin == 6)) lanes = 2;
    }
    const bool high = lanes && (p.dp & 0x40);
    const uint8_t orientation = lanes ? p.orientation : 0;
    const bool changed = high != display.hpd || lanes != display.lanes || orientation != display.orientation;
    display.plugs += high && !display.hpd;
    display.irqs += high && (p.dp & 0x80);
    display.hpd = high;
    display.orientation = orientation;
    display.lanes = lanes;
    return changed;
  }

  int usbOrientation(unsigned witness) const
  {
    if (display.lanes == 4) return -1;
    if (display.lanes == 2) return display.orientation;
    return witness == 1 || witness == 2 ? int(witness - 1) : -1;
  }
};

// Only the port thread changes the loan. A failed PIPE start must not
// repeatedly re-loan the same pins. A different assignment gets a new try.
struct LaneLoan {
  int requested = -1;
  bool usb3 = false;
  bool reassign(int next) const
  {
    return next != requested && (usb3 || next >= 0);
  }
};

// The port thread owns the handshake. Only the power callback writes on.
// A successful add queues an asynchronous connection, even if XNU could
// not allocate it. Wait for kOn without ever submitting the same add again.
struct PortPower {
  enum Step { parent, attach, driver, request, awake };
  bool attached = false, registered = false, requested = false, on = false, failed = false;
  unsigned attempts = 0;
  uint64_t nextRetryMs = 0, waitUntilMs = 0;

  bool ready() const
  {
    return attached && registered && requested && !failed && __atomic_load_n(&on, __ATOMIC_ACQUIRE);
  }
  void power(bool up) { __atomic_store_n(&on, up, __ATOMIC_RELEASE); }

  void fail()
  {
    failed = true;
    nextRetryMs = waitUntilMs = 0;
  }

  template<class Call>
  bool submit(Step step, uint64_t now, Call &call)
  {
    if (!call(step)) {
      if (++attempts >= 5) fail();
      else nextRetryMs = now + (250u << (attempts - 1));
      return false;
    }
    attempts = 0;
    nextRetryMs = 0;
    if (step == attach) attached = true;
    else if (step == driver) registered = true;
    else requested = true;
    waitUntilMs = now + 10000;
    return true;
  }

  // Called after acknowledging kOff. Registration can deliver an initial
  // kOff while the request for kOn still needs a retry.
  template<class Call>
  uint64_t sleep(bool pmReady, uint64_t now, Call call)
  {
    if (pmReady) {
      nextRetryMs = waitUntilMs = 0; // give the next wake its own parent probe
      return 0;
    }
    if (failed || !waitUntilMs) return 0;
    if (now >= waitUntilMs) fail();
    else if (registered && !requested && now >= nextRetryMs) submit(request, now, call);
    return nextRetryMs && nextRetryMs < waitUntilMs ? nextRetryMs : waitUntilMs;
  }

  // Return permission for this pass only. Parent clocks can lag our kOn.
  template<class Call>
  bool advance(bool enabled, uint64_t now, Call call)
  {
    if (!enabled || failed) return false;
    if (!waitUntilMs) waitUntilMs = now + 10000;
    if (!requested && now >= waitUntilMs) {
      fail();
      return false;
    }
    if (!requested && now < nextRetryMs) return false;
    if (!attached && !call(parent)) {
      nextRetryMs = now + 250;
      return false;
    }
    while (!requested) {
      const Step step = !attached ? attach : !registered ? driver : request;
      if (!submit(step, now, call)) return false;
    }
    if (ready()) {
      if (call(awake)) {
        nextRetryMs = waitUntilMs = 0;
        return true;
      }
      if (now >= waitUntilMs) fail();
      else nextRetryMs = now + 250;
    } else if (now >= waitUntilMs) {
      fail();
    } else {
      nextRetryMs = waitUntilMs; // setPowerState kicks the thread
    }
    return false;
  }
};

struct DisplayPass {
  using Callback = bool (*)(void *, const Sm8750PortDisplay *);
  Callback callback = nullptr;
  void *context = nullptr;
  bool stale = false;

  void attach(Callback pass, void *ctx)
  {
    context = ctx;
    __atomic_store_n(&callback, pass, __ATOMIC_RELEASE);
  }
  bool run(const Sm8750PortDisplay &port)
  {
    auto pass = __atomic_load_n(&callback, __ATOMIC_ACQUIRE);
    return !pass || pass(context, &port);
  }
  void invalidate() { __atomic_store_n(&stale, true, __ATOMIC_RELEASE); }
  void begin() { __atomic_store_n(&stale, false, __ATOMIC_RELEASE); }
  bool changed() const { return __atomic_load_n(&stale, __ATOMIC_ACQUIRE); }
};

} // namespace sm8750usbhost
