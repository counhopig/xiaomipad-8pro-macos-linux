// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <map>
#include <vector>
#include "ComboPhy.h"
#include "ControllerLoan.h"
#include "PortRole.h"
#include "PortEvents.h"
#include "Dio4485Switch.h"
#include "PortNotification.h"

using namespace sm8750usbhost;

struct Bus {
  uint8_t enable = 0x9b, select = 0x1d;
  bool taken = false, delivered = true;
  bool acquire() { return taken = true; }
  void release() { taken = false; }
  unsigned step = 0, fail = 0;
  std::vector<unsigned> trace;
  bool read(uint8_t reg, uint8_t &v)
  {
    assert(reg == 4 || reg == 5);
    v = reg == 4 ? enable : select;
    return ++step != fail;
  }
  bool write(uint8_t reg, uint8_t v)
  {
    assert(reg == 4 || reg == 5);
    if (reg == 5) assert(!(enable & 0x60));
    trace.push_back(reg << 8 | v);
    if (!delivered && step + 1 == fail) { ++step; return false; }
    (reg == 4 ? enable : select) = v; // NACK after data
    return ++step != fail;
  }
  void delayUs(unsigned us) { trace.push_back(us); }
};

struct Hal {
  std::map<uint64_t, uint32_t> regs;
  unsigned resets = 0, accesses = 0;
  bool supply = true;
  unsigned wcn = 1256, hs = 912;
  std::vector<uint64_t> writes;
  bool rails() { return supply && railFloor(wcn, 1200, 128) && railFloor(hs, 880, 128); }
  void delayUs(unsigned) {}
  void sleepMs(unsigned) {}
  uint32_t rd(uint64_t pa)
  {
    if (pa >= kQmp && pa < kQmp + kQmpBytes) ++accesses;
    return regs[pa];
  }
  void wr(uint64_t pa, uint32_t v)
  {
    if (pa >= kQmp && pa < kQmp + kQmpBytes) ++accesses;
    if (pa == sm8750hw::kGcc + kGccPhyBcr && v) ++resets;
    regs[pa] = v;
    writes.push_back(pa);
  }
};

static void testPower()
{
  using P = PortPower;
  for (unsigned arrival : {0u, 750u}) {
    for (auto fault : {P::attach, P::driver, P::request, P::awake}) {
      P pm;
      std::vector<P::Step> calls, expected;
      bool published = !arrival, rejected = false;
      auto call = [&](P::Step step) {
        if (step == P::parent) return published;
        calls.push_back(step);
        if (!rejected && step == fault) {
          rejected = true;
          return false;
        }
        return true;
      };
      for (unsigned t = 0; t < 5000; ++t) {
        published = t >= arrival;
        assert(!pm.advance(true, t, call));
        assert(!pm.ready());
      }
      for (auto step : {P::attach, P::driver, P::request}) {
        expected.push_back(step);
        if (step == fault) expected.push_back(step);
      }
      assert(calls == expected && pm.requested);
      pm.power(true);
      assert(pm.advance(true, 5000, call) == (fault != P::awake));
      assert(pm.advance(true, 5250, call) && pm.ready() && !pm.nextRetryMs);
      pm.power(false);
      assert(!pm.ready());
      pm.power(true);
      assert(pm.advance(true, 6000, call));
      assert(calls.size() == expected.size() + 3 && calls.back() == P::awake);
    }
  }
  for (auto fault : {P::parent, P::attach, P::driver, P::request, P::awake}) {
    P pm;
    unsigned calls[5] = {};
    auto call = [&](P::Step step) { ++calls[step]; return step != fault; };
    for (unsigned t = 0; t <= 12000; ++t) assert(!pm.advance(false, t, call));
    assert(!calls[P::parent] && !pm.nextRetryMs && !pm.failed);
    for (unsigned t = 0; t <= 12000; ++t) assert(!pm.advance(true, t, call));
    assert(pm.failed && !pm.nextRetryMs && !pm.ready());
    // No callback in the last case, so even the awake probe is barred.
    assert(calls[fault] == (fault == P::parent ? 40u : fault == P::awake ? 0u : 5u));
    pm.power(true);
    assert(!pm.advance(true, 20000, [](P::Step) { assert(false); return true; }));
    assert(!pm.ready());
  }
}

static void testPowerWorker()
{
  using P = PortPower;
  enum Outcome { recover, exhausted, delayed, missingOn };
  for (auto outcome : {recover, exhausted, delayed, missingOn}) {
    P pm;
    bool pending = false, clocks = true;
    unsigned calls[5] = {}, acks = 0;
    auto call = [&](P::Step step) {
      ++calls[step];
      if (step == P::driver) {
        pm.power(false);
        pending = true;
      }
      if (step == P::request) {
        if (calls[step] > 1) assert(acks == 1);
        return calls[step] > 1 && (outcome == recover || outcome == missingOn);
      }
      return step != P::awake || clocks;
    };
    auto asleep = [&](uint64_t now, bool ready = false) {
      if (pending) {
        pending = false;
        ++acks;
      }
      return pm.sleep(ready, now, call);
    };
    assert(!pm.advance(true, 0, call) && pending);
    assert(asleep(1) == 250 && acks == 1);
    assert(asleep(249) == 250 && calls[P::request] == 1);
    if (outcome == exhausted) { // retry cap
      assert(asleep(250) == 750 && asleep(750) == 1750);
      assert(asleep(1750) == 3750 && asleep(3750) == 0);
      assert(pm.failed && !asleep(5000) && calls[P::request] == 5);
    } else if (outcome == delayed) { // delayed worker, deadline precedes next retry
      assert(asleep(9900) == 10000 && !asleep(10000));
      assert(pm.failed && calls[P::request] == 2);
    } else {
      assert(asleep(250) == 10250 && pm.requested && !pm.ready());
      assert(calls[P::request] == 2 && !calls[P::awake]);
      if (outcome == missingOn) {
        assert(!asleep(10250) && pm.failed); // kOn never arrived
      } else {
        pm.power(true);
        assert(pm.advance(true, 251, call) && pm.ready());
        clocks = false;
        for (uint64_t t : {300u, 10301u}) {
          pm.power(false);
          pending = true;
          assert(!asleep(t, true) && !pm.waitUntilMs && !pm.nextRetryMs);
          pm.power(true);
          assert(!pm.advance(true, t + 1, call) && !pm.failed);
          assert(pm.waitUntilMs == t + 10001);
          if (t == 300) assert(!pm.advance(true, 10300, call) && !pm.failed);
        }
        clocks = true;
        assert(pm.advance(true, 10303, call) && pm.ready() && acks == 3);
      }
    }
    assert(calls[P::parent] == 1 && calls[P::attach] == 1 && calls[P::driver] == 1);
  }
}

int main()
{
  testPowerWorker();
  testPower();
  using namespace sm8750hw;
  using namespace sm8750ucsi;
  for (unsigned lanes : {2, 4}) {
    Bus b;
    assert(routeAux(b, lanes, 0));
    assert((b.trace == std::vector<unsigned>{0x4fb, 15}));
    b.trace.clear();
    assert(routeAux(b, lanes, 0) && b.trace.empty());
    assert(routeAux(b, lanes, 1));
    assert((b.trace == std::vector<unsigned>{0x49b, 35, 0x57d, 0x4fb, 15}));
    assert(routeAux(b, 0, 1) && b.enable == 0x9b && b.select == 0x1d);
    assert(!routeAux(b, 1, 0) && !routeAux(b, lanes, 2));
    for (unsigned i = 1; i <= 5; ++i) {
      Bus bad;
      bad.enable = 0xfb;
      bad.fail = i;
      assert(!routeAux(bad, lanes, 1));
      assert(bad.select == 0x1d && bad.enable == (i < 3 ? 0xfb : 0x9b));
    }
  }
  for (bool delivered : {false, true}) {
    for (unsigned failure : {3, 4, 5, 6, 7}) {
      Bus b;
      b.enable = 0xff;
      b.delivered = delivered;
      b.fail = failure;
      int route = 1;
      assert(!applyRoute(b, route, 2, 2, true) && route == -1);
      assert(b.enable == 0x9f && b.select == 0x1d && b.trace[b.trace.size() - 2] == 35);
      assert(applyRoute(b, route, 0, 0, true) && !route && b.taken);
      assert(applyRoute(b, route, 0, 0, false) && !b.taken);
    }
  }
  PortPins pins;
  uint8_t pan[32] = {12,128,0,0,2,0,0,0,22,0,1,255,0,1,2};
  pan[20] = 0x43;
  assert(!sm8750_port_publish(pan, 32));
  Sm8750PortClient client{[](void *context, const Sm8750PortEvent *e) {
    auto &p = *static_cast<PortPins *>(context);
    if (p.accept(e->sequence)) p.take(decodePort(e->data, e->length));
  }};
  assert(sm8750_port_events(&client, &pins) == 0);
  Sm8750PortEvent cached;
  assert(sm8750_port_snapshot(&cached));
  client.event(&pins, &cached);
  assert(pins.display.hpd && pins.display.plugs == 1);
  pan[20] = 3;
  assert(sm8750_port_publish(pan, 32) == 1);
  client.event(&pins, &cached);
  assert(!pins.display.hpd && pins.display.plugs == 1);
  pins = {};
  PortNotification p{true, true, 0, 1, kMuxUsb3, 0, 0, 0};
  assert(!pins.take(p) && pins.usbOrientation(2) == 1);
  p.svid = kSvidDp;
  for (unsigned pin : {3, 4, 5, 6}) {
    p.mux = pin % 2 ? kMuxDp4 : kMuxUsb3Dp;
    p.dp = pin | 0x40;
    assert(pins.take(p) && pins.display.hpd);
    assert(pins.usbOrientation(1) == (pin % 2 ? -1 : 1));
    p.dp |= 0x80;
    assert(!pins.take(p));
  }
  assert(pins.display.plugs == 1 && pins.display.irqs == 4);
  assert(pins.take({}) && pins.take(p) && pins.display.plugs == 2);
  p.orientation = 2;
  assert(pins.take(p) && !pins.display.hpd);
  p.orientation = 0;
  p.dp = 0x43;
  assert(!pins.take(p) && !pins.display.lanes);
  DisplayPass pass;
  pass.run(pins.display);
  pass.attach([](void *ctx, const Sm8750PortDisplay *d) {
    assert(!d->awake);
    static_cast<DisplayPass *>(ctx)->invalidate();
    return true;
  }, &pass);
  pass.begin();
  pass.run(pins.display);
  assert(pass.changed());
  pass.begin();
  assert(!pass.changed());

  LaneLoan allocation;
  ControllerLoan loan;
  RoleSwitch rs;
  rs.enabled = true;
  rs.debounceMs = 0;
  for (int next : {-1, 1, -1, 1}) {
    if (rs.current == Role::host) {
      assert(allocation.reassign(next) && loan.end(0, true, false, false) == LoanEnd::role);
      assert(loan.returning());
      loan.returned(true, true, true);
      rs.done(SwitchAction::toDevice, true);
    }
    assert(rs.step(Role::host, true, 0) == SwitchAction::toHost && loan.begin(0, 0, false));
    loan.started();
    rs.done(SwitchAction::toHost, true);
    allocation = {next, next >= 0};
    assert(!allocation.reassign(next));
  }
  assert(loan.returning());
  loan.returned(true, true, false);
  assert(loan.phase == LoanPhase::held && !loan.begin(0, 0, false));
  pass.begin();
  assert(pass.run({}) && pass.changed());

  Hal h;
  ComboPhy phy(h);
  h.supply = false;
  assert(!phy.on(kPhyDisplay, false, true) && !h.accesses);
  h.supply = true;
  h.hs = 879;
  assert(!phy.on(kPhyDisplay, false, true) && h.writes.empty() && h.wcn == 1256);
  h.hs = 912;
  assert(!phy.on(kPhyDisplay, false, true) && !h.accesses);
  assert((h.writes == std::vector<uint64_t>{kTcsrUsb3ClkRef, kGcc + kGccUsb3PhyGdsc,
                                           kGcc + kGccUsb3PhyGdsc, kTcsrUsb3ClkRef}));
  assert(h.hs == 912 && h.wcn == 1256);
  h.regs[kGcc + kGccUsb3PhyGdsc + kGdscCfgOff] = kGdscPowerUpComplete;
  h.regs[kGcc + kGccUsb3PhyGdsc] = kGdscPwrOn;
  assert(phy.on(kPhyUsb3, false, true) && h.resets == 1);
  assert(phy.on(kPhyDisplay, false, true) && h.resets == 1);
  assert(!phy.on(kPhyDisplay, true, true) && !phy.on(kPhyDisplay, false, false));
  assert(h.regs[kQmp + kComMode] == 3 && h.regs[kQmp + kComTypec] == 3);
  phy.off(kPhyDisplay);
  assert(h.regs[kQmp + kUsbPcsStart] == 3);
  phy.off(kPhyUsb3);
  assert(phy.on(kPhyDisplay, true, false) && h.resets == 2);
  assert(!phy.on(kPhyUsb3, true, false) && h.regs[kQmp + kComMode] == 2);
  const auto accesses = h.accesses;
  h.regs[kGcc + kGccUsb3PhyAux] = kCbcrClkOff;
  phy.off(kPhyDisplay);
  assert(accesses == h.accesses);
  assert(!phy.on(kPhyDisplay, false, false) && accesses == h.accesses);
  h.regs[kGcc + kGccUsb3PhyAux] = 0;
  assert(phy.on(kPhyDisplay, false, false));
  h.regs[kQmp + kPcsStatus] = kPcsPhyStatus;
  assert(!phy.on(kPhyUsb3, false, false));
  assert(!phy.fits(true, false));
  phy.off(kPhyDisplay);
  assert(h.hs == 912 && h.wcn == 1256 && !h.regs[kTcsrUsb3ClkRef]);
  PortPower pm;
  pm.requested = pm.registered = true;
  assert(!pm.ready());
  pm.attached = true;
  assert(!pm.ready());
  for (int i = 0; i < 3; ++i) {
    pm.power(true);
    assert(pm.ready() && phy.on(kPhyDisplay, false, true));
    pm.power(false);
    assert(!pm.ready());
    pass.attach([](void *ctx, const Sm8750PortDisplay *d) {
      assert(!d->awake);
      static_cast<ComboPhy<Hal> *>(ctx)->off(kPhyDisplay);
      return true;
    }, &phy);
    assert(pass.run({}) && phy.fits(true, false));
    const unsigned accesses = h.accesses;
    h.regs[kGcc + kGccUsb3PhyAux] = kCbcrClkOff;
    phy.off(kPhyDisplay);
    assert(accesses == h.accesses);
    h.regs[kGcc + kGccUsb3PhyAux] = 0;
  }
}
