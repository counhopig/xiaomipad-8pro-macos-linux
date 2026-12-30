// SPDX-License-Identifier: BSD-2-Clause-Patent
// Include IOLLEvent.h first. The host suite supplies a field-level stand-in.
#pragma once
#include "PenDirect.h"

namespace touchpen {
// Owned by the pen work loop. No allocation and no retained event pointers.
class Dispatcher {
  Event previous_{};
  uint64_t lastDown_ = 0;
  int32_t clickX_ = 0, clickY_ = 0;
  int16_t eventNum_ = 0;
  unsigned clicks_ = 0;

  void beginClick(const Event &e, uint64_t now)
  {
    const int64_t dx = int64_t(e.x) * 256 + e.subx - clickX_;
    const int64_t dy = int64_t(e.y) * 256 + e.suby - clickY_;
    const bool near = dx * dx + dy * dy <= 8 * 8 * 256 * 256;
    if (clicks_ && now >= lastDown_ && now - lastDown_ <= 350 && near) {
      if (clicks_ < 3) ++clicks_;
    } else clicks_ = 1;
    lastDown_ = now;
    clickX_ = e.x * 256 + e.subx;
    clickY_ = e.y * 256 + e.suby;
    eventNum_ = eventNum_ == 32767 ? 1 : eventNum_ + 1;
  }

  static void point(NXTabletPointData &p, const Event &e, bool up)
  {
    p.x = e.rawX;
    p.y = e.rawY;
    p.deviceID = 1;
    p.buttons = up ? 0 : e.buttons;
    p.pressure = e.pressure;
    p.tilt.x = e.tiltX;
    p.tilt.y = e.tiltY;
  }

public:
  template <class Post>
  void send(const Event &e, uint64_t now, Post post)
  {
    const bool entering = e.inRange && !previous_.inRange;
    const bool leaving = !e.inRange && previous_.inRange;
    if (!e.inRange && !leaving) return;
    auto proximity = [&](bool enter) {
      NXEventData d{};
      auto &p = d.proximity;
      p.vendorID = 0x1af4;
      p.tabletID = 0x5454;
      p.pointerID = p.deviceID = p.systemTabletID = 1;
      p.vendorPointerType = 0x0802;
      // Stable virtual identity shared by both models. Never a physical serial.
      p.pointerSerialNumber = 1;
      p.uniqueID = 0x1af454540001ULL;
      p.capabilityMask = 0x05c7;
      p.pointerType = 1;
      p.enterProximity = enter;
      post(NX_TABLETPROXIMITY, d);
    };
    if (entering) {
      if (e.rotation != previous_.rotation || e.bounds.width != previous_.bounds.width ||
          e.bounds.height != previous_.bounds.height) clicks_ = 0;
      proximity(true);
    }
    const uint8_t p8 = !e.tipDown ? 0 : e.pressure < 256 ? 1 : e.pressure >> 8;
    NXEventData d{};
    if (previous_.tipDown != e.tipDown) {
      if (e.tipDown) beginClick(e, now);
      d.mouse.subx = e.subx;
      d.mouse.suby = e.suby;
      d.mouse.eventNum = eventNum_;
      d.mouse.click = clicks_;
      d.mouse.pressure = p8;
      d.mouse.subType = NX_SUBTYPE_TABLET_POINT;
      point(d.mouse.tablet.point, e, !e.tipDown);
      post(e.tipDown ? NX_LMOUSEDOWN : NX_LMOUSEUP, d);
    } else if (e.inRange) {
      d.mouseMove.dx = entering ? 0 : e.x - previous_.x;
      d.mouseMove.dy = entering ? 0 : e.y - previous_.y;
      d.mouseMove.subx = e.subx;
      d.mouseMove.suby = e.suby;
      d.mouseMove.subType = NX_SUBTYPE_TABLET_POINT;
      d.mouseMove.reserved1 = p8;
      point(d.mouseMove.tablet.point, e, false);
      post(e.tipDown ? NX_LMOUSEDRAGGED : NX_MOUSEMOVED, d);
    }
    if (leaving) proximity(false);
    previous_ = e;
  }
};
}  // namespace touchpen
