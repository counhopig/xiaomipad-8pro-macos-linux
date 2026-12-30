// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS tablet fields are not the 11-byte HID report. SPI owns contact,
// position and range. A BLE update alone must never start or prolong a stroke.
#pragma once
#include "StylusHidModel.h"
#include "TouchPower.h"

namespace touchpen {
struct Ble {
  unsigned pressure = 0, buttons = 0;
  bool connected = false;
};

// machdep.piano_stylus_ble is unversioned text: "pressure buttons connected"
// or "d=width height", decimal with an optional trailing NUL. Only a valid
// SPI point samples the cached pressure and buttons.
inline bool parseBle(const char *p, size_t n, Ble &out)
{
  if (!p || !n || n > 10) return false;
  if (!p[n - 1]) --n;
  if (n < 5 || n > 9 || p[n - 4] != ' ' || p[n - 2] != ' ' ||
      p[n - 3] < '0' || p[n - 3] > '3' || (p[n - 1] != '0' && p[n - 1] != '1')) return false;
  unsigned value = 0;
  for (size_t i = 0; i < n - 4; ++i) {
    if (p[i] < '0' || p[i] > '9') return false;
    value = 10 * value + unsigned(p[i] - '0');
  }
  if (value > pianotouch::stylus::kPressureMax) return false;
  out = p[n - 1] == '1' ? Ble{value, unsigned(p[n - 3] - '0'), true} : Ble{};
  return true;
}

struct Display {
  int32_t width, height;
};

inline bool parseDisplay(const char *p, size_t n, Display &out)
{
  if (!p || !n || n > 14) return false;
  if (!p[n - 1]) --n;
  if (n < 5 || n > 13 || p[0] != 'd' || p[1] != '=') return false;
  int32_t dim[2]{};
  unsigned axis = 0;
  for (size_t i = 2; i < n; ++i) {
    if (p[i] == ' ' && !axis && dim[0] >= 2) {
      ++axis;
      continue;
    }
    if (p[i] < '0' || p[i] > '9') return false;
    dim[axis] = dim[axis] * 10 + p[i] - '0';
    if (dim[axis] > 32767) return false;
  }
  if (dim[1] < 2) return false;
  out = {dim[0], dim[1]};
  return true;
}

// One publication covers the timestamp, both buttons and all fourteen bits.
// Static storage keeps a late sysctl independent of the driver's lifetime.
class Mailbox {
  static constexpr uint64_t closed = ~uint64_t(0);
  uint64_t word_ = closed;
  uint32_t display_ = ~0u;
public:
  void enable()
  {
    __atomic_store_n(&display_, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&word_, 0, __ATOMIC_RELEASE);
  }
  void disable()
  {
    __atomic_store_n(&word_, closed, __ATOMIC_RELEASE);
    __atomic_store_n(&display_, ~0u, __ATOMIC_RELEASE);
  }
  bool resize(Display d)
  {
    const uint32_t dims = (uint32_t(d.width) << 16) | uint32_t(d.height);
    uint32_t old = __atomic_load_n(&display_, __ATOMIC_ACQUIRE);
    while (old != ~0u) {
      if (__atomic_compare_exchange_n(&display_, &old, dims, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return true;
    }
    return false;
  }
  Display display(uint32_t rotation) const
  {
    const uint32_t d = __atomic_load_n(&display_, __ATOMIC_ACQUIRE);
    // Display bounds and touch rotation arrive independently. Keep the
    // reported scale, but use the orientation of this SPI frame.
    const int32_t w = d && d != ~0u ? int32_t(d >> 16) : 1600;
    const int32_t h = d && d != ~0u ? int32_t(d & 65535) : 1068;
    if (((rotation == 90 || rotation == 270) && w > h) ||
        ((rotation == 0 || rotation == 180) && w < h)) return {h, w};
    return {w, h};
  }
  bool write(Ble b, uint64_t now)
  {
    uint64_t old = __atomic_load_n(&word_, __ATOMIC_ACQUIRE);
    const uint64_t update = b.connected ? ((now + 1) << 16) | (b.buttons << 14) | b.pressure : 0;
    while (old != closed) {
      if (__atomic_compare_exchange_n(&word_, &old, update, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return true;
    }
    return false;
  }
  Ble read(uint64_t now) const
  {
    const uint64_t v = __atomic_load_n(&word_, __ATOMIC_ACQUIRE);
    if (!v || v == closed) return {};
    const uint64_t stamp = (v >> 16) - 1;
    // A concurrent publisher can be one clock tick newer than this poll.
    if (now >= stamp && now - stamp >= 1000) return {};
    return {unsigned(v & 0x3fff), unsigned((v >> 14) & 3), true};
  }
};

struct Event {
  bool inRange = false, tipDown = false;
  uint16_t buttons = 0, pressure = 0;
  int16_t tiltX = 0, tiltY = 0;
  int32_t rawX = 0, rawY = 0;  // rotated tablet coordinates
  int32_t x = 0, y = 0;        // desktop points
  uint8_t subx = 0, suby = 0;
  Display bounds{};
  uint32_t rotation = 0;
};

inline void attributes(Event &e, Ble b)
{
  e.buttons = unsigned(e.tipDown) | (e.inRange && b.connected ? (b.buttons & 3) << 1 : 0);
  const unsigned p = b.pressure > 16383 ? 16383 : b.pressure;
  e.pressure = !e.tipDown ? 0 : !b.connected ? 32768 : !p ? 1 : (p * 65535 + 8191) / 16383;
}

inline int32_t scaleQ8(int32_t q, int32_t source, int32_t destination)
{
  q = pianotouch::stylus::clampRange(q, 0, (source - 1) * 256);
  return int32_t(int64_t(q) * (destination - 1) / (source - 1));
}

inline Event sample(pianotouch::stylus::PenPoint point, bool down, uint32_t rotation, Display bounds, Ble b,
                    int32_t fractionX = 0, int32_t fractionY = 0)
{
  const PatPoint p = pat_rotate(rotation, point.point.x, point.point.y, pianotouch::kPanelW, pianotouch::kPanelH);
  Event e{true, down};
  e.bounds = bounds;
  e.rotation = rotation;
  e.rawX = p.x;
  e.rawY = p.y;
  // Carry the signed Q8 centroid remainder through the same rotation as tilt.
  int32_t rx = fractionX, ry = fractionY;
  switch (rotation) {
  case 90:  rx = -fractionY; ry = fractionX; break;
  case 180: rx = -fractionX; ry = -fractionY; break;
  case 270: rx = fractionY; ry = -fractionX; break;
  }
  const auto x = scaleQ8(p.x * 256 + rx, p.width, bounds.width);
  const auto y = scaleQ8(p.y * 256 + ry, p.height, bounds.height);
  e.x = x >> 8;
  e.y = y >> 8;
  e.subx = uint8_t(x);
  e.suby = uint8_t(y);
  pianotouch::stylus::PenAxes axes;
  axes.flags = pianotouch::stylus::kInRange;
  axes.tiltX = point.tiltX;
  axes.tiltY = point.tiltY;
  const auto mapped = pianotouch::stylus::mapPen({point.point, axes}, rotation);
  e.tiltX = int16_t(mapped.axes.tiltX * 32767 / 90);
  e.tiltY = int16_t(mapped.axes.tiltY * 32767 / 90);
  attributes(e, b);
  return e;
}

inline Event release(Event e)
{
  e.tipDown = e.inRange = false;
  e.tiltX = e.tiltY = e.pressure = e.buttons = 0;
  return e;
}

struct Stroke {
  Event last{};
  uint64_t lastPoint = 0;
  bool expired(uint64_t now) const
  {
    return last.inRange && now >= lastPoint && now - lastPoint >= 80;
  }
  // A validated lift can outlive the position signal. Keep proximity and
  // lastPoint until the original range deadline, even on repeated lifts.
  template <class Emit>
  void liftWithoutPoint(bool frameValid, bool tipDown, Emit emit)
  {
    if (!frameValid || tipDown || !last.inRange || !last.tipDown) return;
    auto up = last;
    up.tipDown = false;
    up.pressure = up.buttons = 0;
    if (emit(up)) last = up;
  }
  // lost() already arms this gate on the first proximity edge. Never
  // consume an empty snapshot while hovering, or twice after range exit.
  bool forwardTouches(pianotouch::TouchRearm &gate, unsigned contacts) const
  {
    return !last.inRange && gate.report(contacts);
  }
};
}  // namespace touchpen
