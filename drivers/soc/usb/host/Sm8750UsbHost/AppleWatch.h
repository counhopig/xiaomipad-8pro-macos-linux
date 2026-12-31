// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "XhciHost.h"

namespace sm8750usbhost {
struct AppleState {
  uint32_t usbcmd, usbsts, portsc[4], pmsc[2], hlpmc[2], power, devices, vidPid, mfindex, iman;
  uint64_t dcbaap, erstba, erdp;
};

struct AppleWatch {
  AppleState last;
  bool seeded;
  uint64_t start, lastLine;
  struct Summary { uint32_t changes, suppressed; };
  Summary accumulated;
  static constexpr unsigned powerBit = 1u << 6;

  // Compare adjacent samples so even a change that reverted before the summary remains visible.
  bool due(const AppleState &s, uint64_t now, Summary &out)
  {
    const uint32_t bits = (s.usbcmd != last.usbcmd) | (bool((s.usbsts ^ last.usbsts) & ~kUsbStsEint) << 1) |
        ((s.portsc[0] != last.portsc[0]) << 2) | ((s.portsc[1] != last.portsc[1]) << 3) |
        ((s.dcbaap != last.dcbaap) << 4) | ((s.erstba != last.erstba) << 5) | ((s.power != last.power) << 6) |
        ((s.devices != last.devices) << 7) | ((s.vidPid != last.vidPid) << 8) |
        (bool((s.pmsc[0] ^ last.pmsc[0]) & ~kPmscL1sMask) << 9) | (bool((s.pmsc[1] ^ last.pmsc[1]) & ~kPmscL1sMask) << 10);
    last = s;
    accumulated.changes |= bits;
    if (now - lastLine < 30000) {   // existing 30 s heartbeat is also the change budget
      if (bits) ++accumulated.suppressed;
      return false;
    }
    out = accumulated;
    accumulated = {};
    lastLine = now;
    return true;
  }
};

struct StormReport {
  struct Counts { uint64_t delivered, strays, polls; };
  Counts base, delta;
  uint64_t mask, enable, lastMask, lastEnable, start, trip, masked;
  uint32_t session, tripSession, entries, pending;

  void begin()
  {
    ++session;
    __atomic_store_n(&mask, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&enable, 0, __ATOMIC_RELAXED);
  }

  // One primary writer. Freeze the window before polling starts or another enable can change the evidence.
  void capture(uint32_t count, uint64_t since, uint64_t now, uint64_t off, Counts c)
  {
    tripSession = session;
    entries = count;
    start = since;
    trip = now;
    masked = off;
    lastMask = __atomic_load_n(&mask, __ATOMIC_RELAXED);
    lastEnable = __atomic_load_n(&enable, __ATOMIC_RELAXED);
    delta = {c.delivered - base.delivered, c.strays - base.strays, c.polls - base.polls};
    __atomic_store_n(&pending, 1u, __ATOMIC_RELEASE);
  }

  // Single thread consumer. Defer an unclocked read until resume, or report unavailable at final drain.
  template<class Hal, class Log>
  void report(Hal &h, const Xhci &x, uint64_t now, bool closing, Log log)
  {
    if (!__atomic_load_n(&pending, __ATOMIC_ACQUIRE)) return;
    const bool valid = x.sane && h.glueClocked() && prtcap(h.rd(kXhci + kGctl)) == kPrtcapHost;
    if (!valid && !closing) return;
    const auto at = xhciAt(x);
    const auto ir = at.rt + kRtIr0;
    const uint32_t sts = valid ? h.rd(at.op + kOpUsbSts) : 0, iman = valid ? h.rd(ir + kIrIman) : 0;
    const uint64_t erdp = valid ? rd64(h, ir + kIrErdp) : 0;
    const uint32_t p1 = valid && x.maxPorts ? h.rd(portscAt(x, 1)) : 0;
    const uint32_t p2 = valid && x.maxPorts > 1 ? h.rd(portscAt(x, 2)) : 0;
    __atomic_store_n(&pending, 0u, __ATOMIC_RELEASE);
    using U = unsigned long long;
    log("SPI 133 stormed owner=host session=%u delta entries=%u delivered=%llu strays=%llu polls=%llu "
        "ticks start=%llu mask=%llu enable=%llu trip=%llu masked=%llu sample=%llu "
        "valid=%u USBSTS=%08x IMAN=%08x ERDP=%#llx EHB=%u PORTSC=%08x,%08x",
        tripSession, entries, U(delta.delivered), U(delta.strays), U(delta.polls), U(start), U(lastMask), U(lastEnable),
        U(trip), U(masked), U(now), valid, sts, iman, U(erdp), !!(erdp & kErdpEhb), p1, p2);
  }
};
}  // namespace sm8750usbhost
