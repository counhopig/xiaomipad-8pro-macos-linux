// SPDX-License-Identifier: BSD-2-Clause-Patent
// The host session's boundary (PortRole.h PortSession, ControllerLoan.h): PianoPower's contract commits the UCSI statuses and
// publishes the observation and the presence word as its worker does after each pass; the port manager's decisions for each pass
// are Sm8750UsbHost.cpp portManager's. A status in flight leaves the session; a detach UCSI confirmed ends it; the next plug enters
// host mode again.
#include <cstdio>
#include "ChargeContract.h"
#include "UsbcObservation.h"
#include "PortRole.h"
#include "PortNotification.h"
#include "ControllerLoan.h"

namespace {

using namespace sm8750usbhost;
using sm8750usbc::UsbcPresence;

int gFailures = 0;

void check(bool cond, const char *msg)
{
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++gFailures;
  }
}

constexpr uint32_t kUfp = 1u << 19 | 1u << 20 | 2u << 29;   // connected, we source VBUS, the partner a UFP (an OTG drive)
constexpr uint32_t kDfp = 1u << 19 | 1u << 29;              // connected, we sink, the partner a DFP (a computer)

// PianoPower's side: the UCSI contract, and after each frame the word and the observation its worker publishes.
struct Power {
  Sm8750ChargeContract c;
  uint32_t word = 0;
  uint64_t now = 1000;
  Power() { sm8750_contract_init(&c); }
  void sample() { word = UsbcPresence::next(word, c.status_valid, c.connected); }
  Sm8750UsbcObservation observation() const { return sm8750_usbc_observe(&c, 1, 1, now); }
  void link(bool up)
  {
    sm8750_contract_link(&c, up);
    c.initialized = up;
    sample();
  }
  void frame(uint32_t opcode, uint32_t cci, uint32_t flags, bool inFlight)
  {
    uint8_t f[64] = {};
    sm8750_contract_put32(f, SM8750_CONTRACT_OWNER);
    sm8750_contract_put32(f + 4, 1);
    sm8750_contract_put32(f + 8, opcode);
    f[13] = 1;  // UCSI 1.0
    sm8750_contract_put32(f + 16, cci);
    sm8750_contract_put32(f + 28, flags);
    if (inFlight) c.in_flight = SM8750_CONTRACT_READ;
    sm8750_contract_receive(&c, now, f, opcode == SM8750_CONTRACT_NOTIFY ? 24 : sizeof f);
    sample();
  }
  void status(uint32_t flags)  // GET_CONNECTOR_STATUS, then the ACK that commits it
  {
    c.stage = Sm8750ContractStatus;
    frame(SM8750_CONTRACT_READ, 1u << 31 | 9u << 8, flags, true);
    frame(SM8750_CONTRACT_READ, 1u << 29, 0, true);
  }
  void notify() { frame(SM8750_CONTRACT_NOTIFY, 0, 0, false); }
  void commandComplete()  // the notification read: a command's completion, then its ACK
  {
    frame(SM8750_CONTRACT_READ, 1u << 31, 0, true);
    frame(SM8750_CONTRACT_READ, 1u << 29, 0, true);
  }
  void connectorChange() { frame(SM8750_CONTRACT_READ, 1u << 1, 0, true); }  // the notification read: connector 1 changed
};

// Sm8750UsbHost's port manager, one pass's decisions in portManager's order
// (including viewDirty caching and GPIO61 re-sampling); the loan's hardware steps succeed.
struct Manager {
  PortWitnesses w;
  PortView v;
  PortSession session;
  PortPins pins;
  LaneLoan lane;
  RoleSwitch rs;
  ControllerLoan loan;
  Sm8750UsbcObservation previous{};
  uint32_t events = 0;
  uint32_t viewRebuilds = 0;
  LoanEnd ended = LoanEnd::none;
  bool first = true;
  bool ready = false;
  bool fresh = false;
  bool gpioAvailable = true;
  bool gpioPinHigh = false;  // live hardware GPIO61 level; sampled into w.gpioHigh only when viewDirty
  bool ordered = true;
  bool reassigned = false;
  bool startOk = true;
  bool returnOk = true;
  int startedVbus = -1;
  unsigned startedOrientation = 0;
  Manager()
  {
    rs.enabled = true;
    rs.debounceMs = 1000;
  }
  SwitchAction pass(const Sm8750UsbcObservation &o, const uint32_t *presence, uint64_t now)
  {
    bool viewDirty = first;
    first = false;
    const bool notified = events != pins.events;
    if (notified) {
      events = pins.events;
      w.panSeen = true;
      w.pan = pins.now;
      viewDirty = true;
    }
    fresh = observePort(w, o, now);
    const bool lostDsp = previous.owned && o.generation != previous.generation;
    if (fresh != ready || o.generation != previous.generation || o.seq != previous.seq) {
      if (!notified && o.generation != previous.generation) w.panSeen = false;
      ready = fresh;
      viewDirty = true;
    }
    previous = o;
    if (!viewDirty && pendingPanOrientation(ready, session, v)) viewDirty = true;
    if (viewDirty) {
      w.gpioRead = gpioAvailable;
      w.gpioHigh = gpioAvailable && gpioPinHigh;
      v = portView(w);
      ++viewRebuilds;
    }
    const bool detached = session.follow(ready, v, presence);
    if (detached) rs.detached(now);
    if ((detached || (ready && !v.connected) || (!notified && lostDsp)) && pins.display.lanes) pins.take({});
    const bool connected = session.connected && !detached;
    SwitchAction a = rs.step(session.host ? Role::host : Role::device, connected, now);
    ended = LoanEnd::none;
    if (loan.phase == LoanPhase::host) {
      ended = loan.end(now, connected, session.host, true);
      if (ended != LoanEnd::none) a = SwitchAction::toDevice;
    }
    const int orientation = ordered ? pins.usbOrientation(session.orientation) : -1;
    reassigned = ordered && loan.phase == LoanPhase::host && lane.reassign(orientation);
    if (reassigned) {
      a = SwitchAction::toDevice;
      if (ended == LoanEnd::none) ended = loan.end(now, true, false, true);
    }
    if (a == SwitchAction::toHost) {
      if (loan.begin(now, 0, false)) {
        if (startOk) {
          startedVbus = session.vbus;
          startedOrientation = orientation >= 0 ? unsigned(orientation + 1) : session.orientation;
          lane = {orientation, ordered && orientation >= 0};
          loan.started();
          rs.done(a, true);
        } else {
          loan.returning();
          loan.returned(true, true, true);
          rs.done(a, false);
        }
      } else {
        rs.done(a, false);
      }
    } else if (a == SwitchAction::toDevice && loan.returning()) {
      lane.usb3 = false;
      loan.returned(returnOk, returnOk, returnOk);
      rs.done(a, returnOk);
      if (loanEndBars(ended) || !returnOk) rs.failedThisConnection = true;
    }
    if (!connected) loan.disconnected();
    return a;
  }
  SwitchAction pass(const Power &p) { return pass(p.observation(), &p.word, p.now); }
  bool hosting() const { return loan.phase == LoanPhase::host && rs.current == Role::host; }
  bool clean() const { return ended == LoanEnd::none && !rs.failedThisConnection; }
};

// A UFP plugged in: host mode after the debounce.
void enter(Power &p, Manager &m, const char *what)
{
  m.pass(p);
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::toHost && m.hosting(), what);
}

void testStatusInFlight()
{
  Power p;
  Manager m;
  p.link(true);
  m.pass(p);
  p.status(kUfp);
  enter(p, m, "a UFP: host mode");

  p.now += 100;
  p.notify();
  check(m.pass(p) == SwitchAction::none && !m.fresh, "a notification pending: the snapshot is not fresh ...");
  check(m.hosting() && m.clean(), "... and the session goes on, nothing held against the connection");
  p.now += 100;
  p.commandComplete();
  check(m.pass(p) == SwitchAction::none && m.fresh && m.hosting() && m.clean(), "the notification a command's completion: the session goes on");

  p.now += 5000;
  p.notify();
  m.pass(p);
  p.status(kUfp);
  check(m.pass(p) == SwitchAction::none && m.hosting() && m.clean(), "the 5 s refresh's notification and status: the session goes on");

  p.now += SM8750_CONTRACT_FRESH_MS + 1;
  check(m.pass(p) == SwitchAction::none && !m.fresh && m.hosting() && m.clean(), "a snapshot past its age: the session goes on");

  p.link(false);
  check(m.pass(p) == SwitchAction::none && m.hosting() && m.clean(), "UCSI lost: the session goes on");
  p.link(true);
  p.status(kUfp);
  check(m.pass(p) == SwitchAction::none && m.hosting() && m.clean() && m.lane.usb3 && !m.reassigned && UsbcPresence::detaches(p.word) == 0,
        "UCSI back with the UFP: no detach, USB 3 session goes on without reassign");

  // A plain !fresh pass with no pending PAN does not spuriously rebuild PortView.
  p.now += 100;
  p.notify();
  check(m.pass(p) == SwitchAction::none && !m.fresh && m.hosting() && m.lane.usb3 && !m.reassigned,
        "plain !fresh pass keeps USB 3 session without reassign");
  const uint32_t buildsBefore = m.viewRebuilds;
  p.now += 100;
  check(m.pass(p) == SwitchAction::none && !m.fresh && m.hosting() && m.viewRebuilds == buildsBefore,
        "repeated plain !fresh pass leaves cached PortView untouched");

  // A real 4-lane DisplayPort PAN still reassigns the SuperSpeed lanes even while UCSI status is in flight.
  sm8750ucsi::PortNotification dp4{true, true, 0, 0, sm8750ucsi::kMuxDp4, 0, 0, 0};
  dp4.svid = sm8750ucsi::kSvidDp;
  dp4.dp = 0x43;
  m.pins.take(dp4);
  check(m.pass(p) == SwitchAction::toDevice && m.reassigned && !m.hosting(),
        "4-lane DP PAN during status in flight still yields SuperSpeed lanes");
  p.commandComplete();
  m.pins.take({});
  check(m.pass(p) == SwitchAction::toHost && m.hosting() && m.lane.usb3 && !m.reassigned,
        "after 4-lane DP PAN clears: USB 3 host resumes cleanly without extra debounce");

  // Debounce finishing during status in flight still starts host mode with committed VBUS and orientation.
  {
    Power dp;
    Manager dm;
    dp.link(true);
    dp.status(kUfp);
    check(dm.pass(dp) == SwitchAction::none, "UFP detected before notify");
    dp.notify();
    dp.now += dm.rs.debounceMs;
    check(dm.pass(dp) == SwitchAction::toHost && !dm.fresh && dm.hosting() && dm.lane.usb3 &&
              dm.startedVbus == 1 && dm.startedOrientation == 1,
          "debounce completing while status in flight uses committed VBUS and orientation");
  }

  // Single reverse USB-only PAN while debouncing during !fresh, followed later by
  // GPIO61 flipping high with NO second PAN: production viewDirty caching must
  // re-sample GPIO61 at debounce expiry and start lane 1 with reverse PHY hint.
  {
    Power fp;
    Manager fm;
    fp.link(true);
    fp.status(kUfp);
    check(fm.pass(fp) == SwitchAction::none && fm.session.orientation == 1,
          "normal UFP starts debounce with committed normal orientation");
    fp.notify();
    fp.now += fm.rs.debounceMs / 2;
    sm8750ucsi::PortNotification usbRev{true, true, 0, 1, sm8750ucsi::kMuxUsb3, 0, 0, 0};
    fm.pins.take(usbRev);
    check(fm.pass(fp) == SwitchAction::none && !fm.fresh && !fm.v.agree && fm.session.orientation == 1 &&
              pendingPanOrientation(fm.ready, fm.session, fm.v),
          "single reverse PAN with GPIO61 still low does not flip committed orientation");
    const uint32_t eventsAfterPan = fm.events;
    fm.gpioPinHigh = true;  // GPIO61 settles high with no second PAN and UCSI still !fresh
    fp.now += fm.rs.debounceMs - fm.rs.debounceMs / 2;
    check(fm.pass(fp) == SwitchAction::toHost && !fm.fresh && fm.events == eventsAfterPan &&
              fm.v.agree && fm.hosting() && fm.lane.usb3 && fm.lane.requested == 1 &&
              fm.startedOrientation == 2 && fm.startedVbus == 1,
          "debounce expiry re-samples GPIO61 after single reverse PAN and starts lane 1 with reverse hint");
  }

  // Sustained disagreement: single reverse USB-only PAN arrives during !fresh,
  // GPIO61 stays low through debounce expiry -> committed old orientation is kept.
  {
    Power sp;
    Manager sm;
    sp.link(true);
    sp.status(kUfp);
    check(sm.pass(sp) == SwitchAction::none && sm.session.orientation == 1,
          "normal UFP starts debounce before sustained-disagreement test");
    sp.notify();
    sp.now += sm.rs.debounceMs / 2;
    sm8750ucsi::PortNotification usbRev{true, true, 0, 1, sm8750ucsi::kMuxUsb3, 0, 0, 0};
    sm.pins.take(usbRev);
    check(sm.pass(sp) == SwitchAction::none && !sm.fresh && !sm.v.agree && sm.session.orientation == 1,
          "reverse PAN with GPIO61 low marks disagreement");
    sp.now += sm.rs.debounceMs - sm.rs.debounceMs / 2;
    check(sm.pass(sp) == SwitchAction::toHost && !sm.fresh && !sm.v.agree && sm.hosting() &&
              sm.lane.usb3 && sm.lane.requested == 0 && sm.startedOrientation == 1 && sm.startedVbus == 1,
          "sustained PAN/GPIO61 disagreement keeps committed normal orientation at debounce expiry");
  }

  // Symmetric reverse -> normal flip during !fresh with delayed GPIO61 fall.
  {
    Power np;
    Manager nm;
    nm.gpioPinHigh = true;
    np.link(true);
    np.status(kUfp);
    check(nm.pass(np) == SwitchAction::none && nm.session.orientation == 2,
          "reverse UFP starts debounce with committed reverse orientation");
    np.notify();
    np.now += nm.rs.debounceMs / 2;
    sm8750ucsi::PortNotification usbNorm{true, true, 0, 0, sm8750ucsi::kMuxUsb3, 0, 0, 0};
    nm.pins.take(usbNorm);
    check(nm.pass(np) == SwitchAction::none && !nm.fresh && !nm.v.agree && nm.session.orientation == 2,
          "single normal PAN with GPIO61 still high does not flip committed reverse orientation");
    nm.gpioPinHigh = false;
    np.now += nm.rs.debounceMs - nm.rs.debounceMs / 2;
    check(nm.pass(np) == SwitchAction::toHost && !nm.fresh && nm.v.agree && nm.hosting() &&
              nm.lane.usb3 && nm.lane.requested == 0 && nm.startedOrientation == 1 && nm.startedVbus == 1,
          "debounce expiry re-samples GPIO61 fall and starts lane 0 with normal hint");
  }

  // Fast reverse replug while already hosting USB 3 on lane 0 during !fresh:
  // (a) agreeing USB-only PAN + GPIO61 immediately reassigns off lane 0 and restarts on lane 1.
  {
    Power rp;
    Manager rm;
    rp.link(true);
    rp.status(kUfp);
    enter(rp, rm, "normal UFP enters USB 3 host on lane 0");
    check(rm.lane.usb3 && rm.lane.requested == 0 && rm.startedOrientation == 1,
          "initial host session runs on lane 0 with normal hint");
    rp.now += 100;
    rp.notify();
    sm8750ucsi::PortNotification usbRev{true, true, 0, 1, sm8750ucsi::kMuxUsb3, 0, 0, 0};
    rm.pins.take(usbRev);
    rm.gpioPinHigh = true;
    check(rm.pass(rp) == SwitchAction::toDevice && !rm.fresh && rm.reassigned && !rm.hosting() &&
              rm.ended == LoanEnd::role && rm.session.orientation == 2,
          "fast reverse replug while hosting during !fresh tears down stale lane 0");
    check(rm.pass(rp) == SwitchAction::toHost && !rm.fresh && rm.hosting() && rm.lane.usb3 &&
              rm.lane.requested == 1 && rm.startedOrientation == 2 && rm.startedVbus == 1,
          "re-entry after !fresh reverse replug starts USB 3 on lane 1 with reverse hint");
  }

  // (b) single reverse USB-only PAN arrives while hosting on lane 0 with GPIO61 lagging,
  // then GPIO61 flips high before the next poll pass with no second PAN.
  {
    Power hp;
    Manager hm;
    hp.link(true);
    hp.status(kUfp);
    enter(hp, hm, "normal UFP enters USB 3 host on lane 0 before delayed-GPIO flip");
    hp.now += 100;
    hp.notify();
    sm8750ucsi::PortNotification usbRev{true, true, 0, 1, sm8750ucsi::kMuxUsb3, 0, 0, 0};
    hm.pins.take(usbRev);
    check(hm.pass(hp) == SwitchAction::none && !hm.fresh && !hm.v.agree && hm.hosting() &&
              hm.lane.requested == 0 && hm.session.orientation == 1,
          "hosting session holds lane 0 while reverse PAN and GPIO61 disagree");
    const uint32_t eventsAfterPan = hm.events;
    hm.gpioPinHigh = true;
    hp.now += 1000;
    check(hm.pass(hp) == SwitchAction::toDevice && !hm.fresh && hm.events == eventsAfterPan &&
              hm.v.agree && hm.reassigned && !hm.hosting() && hm.ended == LoanEnd::role &&
              hm.session.orientation == 2,
          "next poll pass re-samples GPIO61 after single reverse PAN and tears down stale lane 0");
    check(hm.pass(hp) == SwitchAction::toHost && !hm.fresh && hm.hosting() && hm.lane.usb3 &&
              hm.lane.requested == 1 && hm.startedOrientation == 2 && hm.startedVbus == 1,
          "re-entry after delayed-GPIO reverse replug starts lane 1 with reverse hint");
  }

  // (c) 2-lane DP + USB 3 PAN (kMuxUsb3Dp) in reverse while GPIO61 still lags during !fresh:
  // display.orientation drives lane 1, and PHY hint must match lane 1 (reverse=2), never stale 1.
  {
    Power dp2p;
    Manager dp2m;
    dp2p.link(true);
    dp2p.status(kUfp);
    enter(dp2p, dp2m, "normal UFP enters USB 3 host on lane 0 before 2-lane DP reverse PAN");
    dp2p.now += 100;
    dp2p.notify();
    sm8750ucsi::PortNotification dp2Rev{true, true, 0, 1, sm8750ucsi::kMuxUsb3Dp, 0x44, sm8750ucsi::kSvidDp, 0};
    dp2m.pins.take(dp2Rev);
    check(dp2m.pass(dp2p) == SwitchAction::toDevice && !dp2m.fresh && !dp2m.v.agree &&
              dp2m.reassigned && !dp2m.hosting() && dp2m.ended == LoanEnd::role,
          "2-lane DP reverse PAN during !fresh tears down stale lane 0 even while GPIO61 lags");
    check(dp2m.pass(dp2p) == SwitchAction::toHost && !dp2m.fresh && dp2m.hosting() &&
              dp2m.lane.usb3 && dp2m.lane.requested == 1 && dp2m.startedOrientation == 2 && dp2m.startedVbus == 1,
          "2-lane DP reverse PAN starts lane 1 with matching reverse PHY hint even before GPIO61 settles");
  }

  // (d) Board without an orientation GPIO (!gpioAvailable): a USB-only reverse PAN during !fresh
  // has no disagreeing witness (v.agree == true) and updates orientation cleanly.
  {
    Power ngp;
    Manager ngm;
    ngm.gpioAvailable = false;
    ngp.link(true);
    ngp.status(kUfp);
    sm8750ucsi::PortNotification usbNorm{true, true, 0, 0, sm8750ucsi::kMuxUsb3, 0, 0, 0};
    ngm.pins.take(usbNorm);
    check(ngm.pass(ngp) == SwitchAction::none && ngm.session.orientation == 1,
          "no-GPIO board commits normal orientation from initial PAN");
    ngp.notify();
    sm8750ucsi::PortNotification usbRev{true, true, 0, 1, sm8750ucsi::kMuxUsb3, 0, 0, 0};
    ngm.pins.take(usbRev);
    ngp.now += ngm.rs.debounceMs;
    check(ngm.pass(ngp) == SwitchAction::toHost && !ngm.fresh && ngm.v.agree && ngm.hosting() &&
              ngm.lane.usb3 && ngm.lane.requested == 1 && ngm.startedOrientation == 2 && ngm.startedVbus == 1,
          "no-GPIO board switches to lane 1 with reverse hint on !fresh reverse PAN");
  }
}

void testDetach()
{
  Power p;
  Manager m;
  p.link(true);
  p.status(kUfp);
  enter(p, m, "a UFP: host mode");

  p.notify();
  p.connectorChange();
  check(m.pass(p) == SwitchAction::none && m.hosting() && m.clean(), "a connector change, its status not read yet: the session goes on");
  p.status(0);
  check(UsbcPresence::detaches(p.word) == 1, "the port read empty: one detach");
  check(m.pass(p) == SwitchAction::toDevice && m.ended == LoanEnd::unplug, "the detach ends the session (unplug)");
  check(m.loan.phase == LoanPhase::device && !m.loan.latched && !m.rs.failedThisConnection,
        "the controller back to device mode, nothing held against the next connection");

  p.now += 3000;
  p.status(kUfp);
  enter(p, m, "the next plug: host mode again");

  p.status(0);
  p.status(kUfp);
  check(m.pass(p) == SwitchAction::toDevice && m.ended == LoanEnd::unplug,
        "unplugged and plugged in again within one status read: the detach ends the session");
  check(m.pass(p) == SwitchAction::none && m.rs.deadline() == p.now + m.rs.debounceMs, "the new connection waits its own debounce");
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::toHost && m.hosting(), "the new connection: host mode again");

  p.link(false);
  m.pass(p);
  p.link(true);
  p.status(0);
  check(m.pass(p) == SwitchAction::toDevice && m.ended == LoanEnd::unplug,
        "unplugged while UCSI was away: the detach counted on its return ends the session");

  // Detach counted in UsbcPresence while the observation is already !fresh:
  // PortSession must clear its committed fields so a subsequent !fresh pass cannot revive host mode.
  p.now += 3000;
  p.status(kUfp);
  enter(p, m, "re-plug before !fresh detach: host mode");
  p.status(0);
  p.notify();
  check(m.pass(p) == SwitchAction::toDevice && !m.fresh && m.ended == LoanEnd::unplug &&
            !m.session.host && !m.session.connected && m.session.vbus == -1 && m.session.orientation == 0,
        "detach observed while !fresh ends session and clears committed state");
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::none && !m.fresh && !m.hosting() &&
            !m.session.host && !m.session.connected && m.session.vbus == -1 && m.session.orientation == 0,
        "subsequent !fresh pass after detach stays in device mode");
  p.commandComplete();
  check(m.pass(p) == SwitchAction::none && m.fresh && !m.hosting() && !m.session.connected,
        "fresh empty status after !fresh detach stays cleanly in device mode");

  // Detach counted while !fresh even with an agreeing live PAN cached must clear
  // committed state and never re-populate orientation or revive host mode.
  p.now += 3000;
  p.status(kUfp);
  enter(p, m, "re-plug before !fresh detach with live PAN: host mode");
  sm8750ucsi::PortNotification usbNorm{true, true, 0, 0, sm8750ucsi::kMuxUsb3, 0, 0, 0};
  m.pins.take(usbNorm);
  check(m.pass(p) == SwitchAction::none && m.hosting() && m.v.panO == 1 && m.v.agree,
        "live agreeing PAN cached while hosting");
  p.status(0);
  p.notify();
  check(m.pass(p) == SwitchAction::toDevice && !m.fresh && m.ended == LoanEnd::unplug &&
            !m.session.host && !m.session.connected && m.session.vbus == -1 && m.session.orientation == 0 &&
            !pendingPanOrientation(m.ready, m.session, m.v),
        "detach while !fresh with cached PAN clears all committed fields");
  const uint32_t buildsAfterDetach = m.viewRebuilds;
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::none && !m.fresh && !m.hosting() &&
            !m.session.host && !m.session.connected && m.session.orientation == 0 &&
            m.viewRebuilds == buildsAfterDetach,
        "subsequent !fresh pass after detach ignores cached PAN");
}

void testRole()
{
  Power p;
  Manager m;
  p.link(true);
  p.status(kUfp);
  enter(p, m, "a UFP: host mode");

  // Same connection: UFP -> DFP (LoanEnd::role) -> UFP resumes host mode after the debounce.
  p.status(kDfp);
  check(m.pass(p) == SwitchAction::toDevice && m.ended == LoanEnd::role && !m.rs.failedThisConnection &&
            m.loan.phase == LoanPhase::device && !m.loan.latched,
        "the partner a DFP by a committed status: device mode, clean return unlatches for the same connection");
  p.status(kUfp);
  check(m.pass(p) == SwitchAction::none && m.rs.deadline() == p.now + m.rs.debounceMs,
        "swapped back to UFP on the same connection: waits the debounce");
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::toHost && m.hosting() && m.rs.toHost == 2,
        "after the debounce on the same connection: step() returns toHost and begin() succeeds");

  // Timeout still bars another session until unplug.
  m.loan.deadline = p.now + 500;
  p.now += 500;
  check(m.pass(p) == SwitchAction::toDevice && m.ended == LoanEnd::timeout && m.rs.failedThisConnection && m.loan.latched,
        "a timed-out session bars the connection and stays latched");
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::none && !m.hosting() && m.rs.deadline() == 0,
        "after a timeout on the same connection: no new session and no past deadline");
  p.status(0);
  m.pass(p);
  p.status(kUfp);
  enter(p, m, "after detach following a timeout, the next plug: host mode");

  // Startup failure still bars another session until unplug.
  p.status(0);
  m.pass(p);
  m.startOk = false;
  p.status(kUfp);
  m.pass(p);
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::toHost && !m.hosting() && m.rs.failedThisConnection && m.rs.deadline() == 0,
        "a failed host start bars the connection and leaves no past deadline");
  p.now += m.rs.debounceMs;
  check(m.pass(p) == SwitchAction::none && !m.hosting() && m.rs.deadline() == 0,
        "after a failed start on the same connection: stays in device mode");
  p.status(0);
  m.pass(p);
  m.startOk = true;
  p.status(kUfp);
  enter(p, m, "after detach following a failure, the next plug: host mode");

  // When begin() refuses, RoleSwitch::deadline() must not return a timestamp in the past (no 1 ms spin).
  {
    Power rp;
    Manager rm;
    rp.link(true);
    rp.status(kUfp);
    rm.loan.latched = true;
    check(rm.pass(rp) == SwitchAction::none && rm.rs.deadline() == rp.now + rm.rs.debounceMs,
          "before debounce with a latched loan: normal debounce deadline");
    rp.now += rm.rs.debounceMs;
    check(rm.pass(rp) == SwitchAction::toHost && !rm.hosting() && rm.rs.failedThisConnection && rm.rs.deadline() == 0,
          "when begin() refuses: connection barred and deadline is 0 (not in the past)");
    rp.now += 1;
    check(rm.pass(rp) == SwitchAction::none && rm.rs.deadline() == 0,
          "next pass after begin() refusal: no retry and no 1 ms spin");
  }

  // Failed reclaim after a role swap holds the controller and bars the connection without a past deadline.
  {
    Power fp;
    Manager fm;
    fp.link(true);
    fp.status(kUfp);
    enter(fp, fm, "a UFP before a failed role return: host mode");
    fm.returnOk = false;
    fp.status(kDfp);
    check(fm.pass(fp) == SwitchAction::toDevice && fm.ended == LoanEnd::role && fm.loan.phase == LoanPhase::held &&
              fm.loan.latched && fm.rs.failedThisConnection && fm.rs.deadline() == 0,
          "role swap with failed reclaim: controller held, connection barred, deadline 0");
    fp.status(kUfp);
    fp.now += fm.rs.debounceMs;
    check(fm.pass(fp) == SwitchAction::none && !fm.hosting() && fm.rs.deadline() == 0,
          "same connection after failed role return: no host retry and no past deadline");
    fp.status(0);
    fm.pass(fp);
    fp.status(kUfp);
    fm.pass(fp);
    fp.now += fm.rs.debounceMs;
    check(fm.pass(fp) == SwitchAction::toHost && !fm.hosting() && fm.loan.phase == LoanPhase::held &&
              fm.rs.failedThisConnection && fm.rs.deadline() == 0,
          "next plug while controller stays held: begin() refuses and deadline is 0");
  }

  check(loanEndBars(LoanEnd::timeout) && loanEndBars(LoanEnd::failure) && !loanEndBars(LoanEnd::unplug) && !loanEndBars(LoanEnd::role),
        "timeout and failure bar the connection; unplug and data-role swap do not");
}

void testNoUcsi()
{
  for (int published = 0; published < 2; ++published) {
    Power p;
    Manager m;
    for (int i = 0; i < 3; ++i, p.now += 2000)
      check(m.pass(Sm8750UsbcObservation{}, published ? &p.word : nullptr, p.now) == SwitchAction::none && m.loan.phase == LoanPhase::idle &&
                m.rs.current == Role::device && !m.rs.deadline(),
            published ? "UCSI never up, the word unknown: device mode, no loan" : "no presence word: device mode, no loan");
  }
}

}  // namespace

int main()
{
  testStatusInFlight();
  testDetach();
  testRole();
  testNoUcsi();
  if (gFailures) return 1;
  std::printf("usb-host-session: ok\n");
  return 0;
}
