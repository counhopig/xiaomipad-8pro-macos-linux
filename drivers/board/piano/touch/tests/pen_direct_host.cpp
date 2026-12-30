// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PenDirect.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#if defined(__APPLE__) || defined(PIANO_TEST_NX_SDK)
#include <IOKit/hidsystem/IOLLEvent.h>
#else
// Field stand-in for hosts without Darwin headers. No layout or ABI assumptions.
enum { NX_TABLETPROXIMITY = 1, NX_MOUSEMOVED, NX_LMOUSEDOWN, NX_LMOUSEUP, NX_LMOUSEDRAGGED };
constexpr int NX_SUBTYPE_TABLET_POINT = 1;
struct NXTabletPointData {
  int32_t x, y;
  uint16_t buttons, pressure, deviceID;
  struct { int16_t x, y; } tilt;
};
struct NXEventData {
  struct {
    uint16_t vendorID, tabletID, pointerID, deviceID, systemTabletID, vendorPointerType;
    uint32_t pointerSerialNumber, capabilityMask;
    uint64_t uniqueID;
    uint8_t pointerType, enterProximity;
  } proximity;
  struct Tablet { NXTabletPointData point; };
  struct {
    uint8_t subx, suby, pressure, subType;
    int16_t eventNum;
    int32_t click;
    Tablet tablet;
  } mouse;
  struct {
    int32_t dx, dy;
    uint8_t subx, suby, subType, reserved1;
    Tablet tablet;
  } mouseMove;
};
#endif
#include "PenNx.h"

using namespace pianotouch;
using namespace touchpen;

static void mailbox()
{
  Ble b;
  for (auto p : {"", "0", "0 0", "1  0 1", "-1 0 1", "16384 0 1", "0 4 1", "0 0 2",
                 "0 0 1x", "0 0 1 ", "0 0 1\n", "0 + 1", "m=1", "s=65535", "999999 0 1"})
    assert(!parseBle(p, strlen(p), b));
  assert(!parseBle(nullptr, 0, b) && !parseBle("1\0 2 1", 6, b));
  assert(parseBle("16383 3 1", 10, b) && b.connected && b.pressure == 16383 && b.buttons == 3);
  Mailbox box;
  assert(!box.write(b, 0));
  box.enable();
  assert(box.write(b, 0) && box.read(999).buttons == 3 && !box.read(1000).connected);
  Display d{};
  for (auto s : {"d=1 5", "d=0 100", "d=200 0", "d=100  100", "d=30 40 ", "d=-10 3", "d=32768 100",
                 "d=12 123456", "d=22", "d=3 3 3", "d=3 x", "d=3 4\n", "d:30 40", "1 0 1"})
    assert(!parseDisplay(s, strlen(s), d));
  assert(!parseDisplay(nullptr, 4, d) && !parseDisplay("d=1\0 50", 7, d));
  assert(parseDisplay("d=1200 1800", 12, d) && box.resize(d));
  assert(box.display(90).width == 1200 && box.display(90).height == 1800);
  assert(box.display(180).width == 1800 && box.display(180).height == 1200);
  // A CG update can precede, follow or miss a touch rotation.
  for (auto cmd : {"d=1600 1068", "d=1068 1600"}) {
    assert(parseDisplay(cmd, strlen(cmd), d) && box.resize(d));
    for (unsigned angle : {0u, 90u, 180u, 270u}) {
      const auto bounds = box.display(angle);
      const bool portrait = angle == 90 || angle == 270;
      assert(bounds.width == (portrait ? 1068 : 1600));
      assert(bounds.height == (portrait ? 1600 : 1068));
    }
  }
  assert(!box.read(1000).connected);  // display commands cannot refresh BLE
  for (unsigned t = 1050; t <= 3000; t += 50) {
    assert(box.write(b, t));
    const auto state = box.read(t + 49);
    assert(state.connected && state.buttons == 3 && state.pressure == 16383);
  }
  assert(parseBle("123 3 0", 7, b) && !b.connected && !b.buttons && !b.pressure);
  assert(box.write(b, 3001) && !box.read(3001).buttons);
  box.disable();
  assert(!box.resize(d));
  assert(!box.write({1, 1, true}, 3002) && !box.read(3002).connected);
}

static void tablet()
{
  Mailbox box;
  box.enable();
  const stylus::PenPoint p{{0, 0}, 60, -30, true};
  const int corners[][4] = {{0, 0, 60, -30}, {1067, 0, 30, 60}, {1599, 1067, -60, 30}, {0, 1599, -30, -60}};
  for (unsigned i = 0; i < 4; ++i) {
    const auto h = sample(p, false, 90 * i, box.display(i * 90), {100, 3, true});
    assert(h.x == corners[i][0] && h.y == corners[i][1] && !h.subx && !h.suby);
    assert(h.tiltX == corners[i][2] * 32767 / 90 && h.tiltY == corners[i][3] * 32767 / 90);
    assert(h.inRange && !h.pressure && h.buttons == 6);
    auto d = sample(p, true, 90 * i, box.display(i * 90), {0, 1, true});
    assert(d.pressure == 1 && d.buttons == 3);
    attributes(d, {});
    assert(d.pressure == 32768 && d.buttons == 1);
    const auto up = release(d);
    assert(!up.inRange && !up.tipDown && !up.buttons && !up.pressure && !up.tiltX && !up.tiltY);
    assert(up.x == d.x && up.y == d.y);
  }
  const auto sub = sample(p, false, 0, {kPanelW, kPanelH}, {}, 63, 127);
  assert(sub.x == 0 && sub.subx == 63 && sub.y == 0 && sub.suby == 127);
  const auto rot = sample(p, false, 90, {kPanelH, kPanelW}, {}, 63, 127);
  assert(rot.x == kPanelH - 2 && rot.subx == 129 && rot.y == 0 && rot.suby == 63);
  assert(sample(p, false, 90, {1272, 1910}, {}).x == 1271);
  unsigned prior = 0;
  for (unsigned pressure = 0; pressure <= 16383; ++pressure) {
    const auto e = sample(p, true, 0, box.display(0), {pressure, 2, true});
    assert(e.pressure > prior && e.pressure == (pressure ? (pressure * 65535 + 8191) / 16383 : 1));
    assert(e.buttons == 5);
    prior = e.pressure;
  }
  assert(prior == 65535);
}

static void dispatch()
{
  Dispatcher dispatcher;
  int types[2]{}, count = 0;
  NXEventData data[2]{};
  auto send = [&](Event e, uint64_t t) {
    count = 0;
    dispatcher.send(e, t, [&](int type, NXEventData &d) {
      assert(count < 2);
      types[count] = type;
      data[count++] = d;
    });
  };
  auto e = sample({{12, 24}, 27, -26, true}, false, 0, {kPanelW, kPanelH}, {100, 1, true}, 11, 33);
  send(e, 0);
  assert(count == 2 && types[0] == NX_TABLETPROXIMITY && types[1] == NX_MOUSEMOVED);
  const auto &prox = data[0].proximity;
  assert(prox.enterProximity == 1 && prox.pointerType == 1 && prox.vendorID == 0x1af4);
  assert(prox.tabletID == 0x5454 && prox.deviceID == 1 && prox.capabilityMask == 0x05c7);
  const auto &move = data[1].mouseMove;
  assert(!move.dx && !move.dy && !move.reserved1 && move.tablet.point.buttons == 2);
  e.tipDown = true;
  attributes(e, {0, 1, true});
  send(e, 10);
  assert(count == 1 && types[0] == NX_LMOUSEDOWN);
  const auto &mouse = data[0].mouse;
  assert(mouse.eventNum == 1 && mouse.click == 1 && mouse.subType == NX_SUBTYPE_TABLET_POINT);
  assert(mouse.subx == 11 && mouse.suby == 33 && mouse.pressure == 1);
  assert(mouse.tablet.point.pressure == 1 && mouse.tablet.point.buttons == 3);
  e.x += 3;
  e.y -= 2;
  attributes(e, {5669, 3, true});
  send(e, 12);
  const auto &drag = data[0].mouseMove;
  assert(count == 1 && types[0] == NX_LMOUSEDRAGGED && drag.subType == NX_SUBTYPE_TABLET_POINT);
  assert(drag.dx == 3 && drag.dy == -2 && drag.subx == 11 && drag.suby == 33);
  const auto &tp = drag.tablet.point;
  assert(tp.x == 12 && tp.y == 24 && tp.deviceID == 1 && tp.buttons == 7);
  assert(tp.pressure == e.pressure && drag.reserved1 == (e.pressure >> 8));
  assert(tp.tilt.x == 9830 && tp.tilt.y == -9466);
  attributes(e, {16383, 0, true});
  send(e, 13);
  assert(drag.reserved1 == 255 && tp.pressure == 65535 && !drag.dx && !drag.dy);
  e.tipDown = false;
  attributes(e, {100, 1, true});
  send(e, 14);
  assert(count == 1 && types[0] == NX_LMOUSEUP && !mouse.pressure && mouse.eventNum == 1);
  assert(!mouse.tablet.point.pressure && !mouse.tablet.point.buttons);
  send(release(e), 15);
  assert(count == 1 && types[0] == NX_TABLETPROXIMITY && !prox.enterProximity);
  send(release(e), 16);
  assert(!count);
  e.tipDown = true;
  attributes(e, {});
  auto click = [&](uint64_t ms, int x, int clicks, int num) {
    e.x = x;
    send(e, ms);
    assert(count == 2 && types[0] == NX_TABLETPROXIMITY && types[1] == NX_LMOUSEDOWN);
    assert(data[1].mouse.click == clicks && data[1].mouse.eventNum == num);
    send(release(e), ms + 80);
    assert(count == 2 && types[0] == NX_LMOUSEUP && types[1] == NX_TABLETPROXIMITY);
    assert(!data[1].proximity.enterProximity && mouse.eventNum == num && mouse.click == clicks);
    assert(!mouse.tablet.point.buttons && !mouse.tablet.point.pressure);
  };
  e.y = 24;
  click(360, 20, 2, 2);
  click(710, 28, 3, 3);
  click(791, 28, 3, 4);
  click(1142, 28, 1, 5);
  click(1230, 37, 1, 6);
  e.bounds = {1280, 854};
  click(1330, 37, 1, 7);  // never continue a click across a display reconfiguration
  e.rotation = 180;
  click(1430, 37, 1, 8);
}

static void quickReland()
{
  Stroke stroke;
  Dispatcher dispatcher;
  int types[4]{}, count = 0;
  uint64_t now = 0;
  auto emit = [&](const Event &e) {
    dispatcher.send(e, now, [&](int type, NXEventData &data) {
      assert(count < 4 && type != NX_LMOUSEDRAGGED);
      types[count++] = type;
      if (type == NX_LMOUSEUP) {
        assert(e.x == 135 && e.subx == 37 && !e.tipDown && e.inRange);
        assert(!data.mouse.pressure && !data.mouse.tablet.point.pressure && !data.mouse.tablet.point.buttons);
      }
    });
    return true;
  };
  auto down = [&](int x) {
    stroke.last = sample({{x, 200}, 0, 0, true}, true, 0, {kPanelW, kPanelH}, {5669, 1, true}, 37);
    stroke.lastPoint = now;
    assert(emit(stroke.last));
  };
  stroke.liftWithoutPoint(true, false, emit);  // no range
  down(135);
  assert(count == 2 && types[0] == NX_TABLETPROXIMITY && types[1] == NX_LMOUSEDOWN);
  stroke.liftWithoutPoint(false, false, emit);  // checksum failure
  stroke.liftWithoutPoint(true, true, emit);    // weak signal while touching
  assert(count == 2 && stroke.last.tipDown);
  now = 10;
  stroke.liftWithoutPoint(true, false, emit);
  stroke.liftWithoutPoint(true, false, emit);
  assert(count == 3 && types[2] == NX_LMOUSEUP && !stroke.last.tipDown);
  assert(!stroke.last.buttons && !stroke.last.pressure && stroke.lastPoint == 0 && stroke.expired(80));
  now = 30;
  down(1084);
  assert(count == 4 && types[3] == NX_LMOUSEDOWN && stroke.last.x == 1084);
}

static void palmAndTimeout()
{
  Stroke s;
  TouchRearm gate;
  assert(s.forwardTouches(gate, 2));
  gate.quiesce();  // same cancellation as lost()
  s.last = sample({{100, 100}, 0, 0, true}, true, 0, {1600, 1068}, {1, 1, true});
  s.lastPoint = 50;
  assert(!s.forwardTouches(gate, 0) && gate.waiting);
  assert(!s.expired(129));
  attributes(s.last, {});  // disconnect cannot extend or end SPI range
  assert(s.last.buttons == 1 && s.expired(130));
  s.last = release(s.last);
  for (unsigned i = 0; i < 1000; ++i) assert(!s.forwardTouches(gate, 1));
  assert(!s.forwardTouches(gate, 0) && !gate.waiting);
  assert(s.forwardTouches(gate, 1));
}

#ifdef PIANO_TEST_PEN_METHODS
#include "StylusPacket.h"
#include "InputBoostWindow.h"
#include "TouchPace.h"

// Kernel-facing dependencies of the three methods built by the host manifest.
struct PianoTouch {
  struct {
    touchboost::InputBoostWindow window{};
    unsigned requests = 0;
    uint64_t ns = 1;
    void note() { if (window.admit(ns)) ++requests; }
  } gGpuBoost;
  bool reject = false;
  Stroke fPen;
  Mailbox gPenBle;
  TouchPower fPower;
  struct { bool closed() const { return false; } } fCover;
  struct { bool rotate = false; } gArgs;
  PatRotation fRotation{};
  int fPanel = kPanelUnknown;
  bool fStopping = false;
  nt36532e::stylus::SolverScratch fPenScratch{};
  PianoTouch *fPenSvc = this;
  Dispatcher dispatcher;
  uint64_t now = 0;
  int count = 0, types[8]{};
  unsigned pressure = 0;

  PianoTouch() { gPenBle.enable(); }
  bool inputQuiescing() { return false; }
  uint64_t nowMs() { return now; }
  void lost(uint64_t) {}
  void setProperty(const char *, uint64_t, int) {}
  void releasePen();
  void pollPen(uint64_t);
  FrameResult penFrame(const uint8_t *, uint32_t);
  bool emitPen(const Event &e)
  {
    if (reject) return false;
    dispatcher.send(e, now, [&](int type, NXEventData &data) {
      assert(count < 8);
      types[count++] = type;
      if (type == NX_LMOUSEDRAGGED) pressure = data.mouseMove.tablet.point.pressure;
    });
    return true;
  }
  void frame(int x, bool hover = false)
  {
    using namespace fixture;
    reset();
    if (x < 0) packet[80] = 1;
    else {
      if (hover) packet[80] = 1;
      peak(false, x, 5);
      peak(true, x + 1, 6);
    }
    checksum(3940, 3940);
    checksum(0, packet.size());
    assert(penFrame(packet.data(), packet.size()) == FrameResult::usable);
  }
};
#include "PenMethods.inc"

static void penBoost()
{
  PianoTouch p;
  p.frame(-1);
  p.frame(5, true);
  assert(!p.fPen.last.tipDown && !p.gGpuBoost.requests);
  p.reject = true;
  p.frame(5);
  assert(!p.gGpuBoost.requests);
  p.reject = false;
  p.frame(5);
  assert(p.gGpuBoost.requests == 1);
  p.gGpuBoost.ns += 49999999;
  p.frame(6);
  assert(p.gGpuBoost.requests == 1);
  ++p.gGpuBoost.ns;
  p.frame(7);
  assert(p.gGpuBoost.requests == 2);
  p.gGpuBoost.ns += 64000000;
  p.frame(-1);
  p.fStopping = true;
  p.frame(8);
  p.releasePen();
  assert(!p.fPen.last.inRange && p.gGpuBoost.requests == 2);
}

static void bleBetweenFrames()
{
  PianoTouch p;
  p.frame(5);
  assert(p.fPen.last.x == 135 && p.types[1] == NX_LMOUSEDOWN);
  p.now = 10;
  p.frame(-1);
  assert(p.types[2] == NX_LMOUSEUP);
  p.now = 30;
  p.frame(40);
  assert(p.fPen.last.x == 1084 && p.types[3] == NX_LMOUSEDOWN);
  Ble b;
  assert(parseBle("100 0 1", 7, b) && p.gPenBle.write(b, 31));
  p.pollPen(p.now = 32);
  assert(p.count == 4 && p.fPen.lastPoint == 30);
  p.now = 33;
  p.frame(40);
  assert(p.count == 5 && p.types[4] == NX_LMOUSEDRAGGED && p.pressure == 400);
  p.pollPen(p.now = 112);
  assert(p.count == 5);
  p.pollPen(p.now = 113);
  assert(p.count == 7 && p.types[5] == NX_LMOUSEUP && p.types[6] == NX_TABLETPROXIMITY && !p.fPen.last.inRange);
}

static void unknownPanel()
{
  for (unsigned angle : {0u, 90u, 180u, 270u}) {
    PianoTouch unknown, csot;
    csot.fPanel = kPanelCsot;
    unknown.fRotation.shown = csot.fRotation.shown = angle;
    unknown.frame(10);
    csot.frame(10);
    const auto &a = unknown.fPen.last, &b = csot.fPen.last;
    if (!angle) assert(a.y == 930 && a.tiltY == -14927);
    assert(a.x == b.x && a.y == b.y && a.subx == b.subx && a.suby == b.suby);
    assert(a.tiltX == b.tiltX && a.tiltY == b.tiltY);
  }
}
#endif

int main()
{
  mailbox();
  tablet();
  dispatch();
  quickReland();
#ifdef PIANO_TEST_PEN_METHODS
  penBoost();
  bleBetweenFrames();
  unknownPanel();
  puts("pen driver: BLE between SPI frames and unknown panel in four rotations passed");
#endif
  palmAndTimeout();
  puts("direct stylus: 16384 levels, four rotations, NX events, multi-click, palm, timeout, BLE passed");
}
