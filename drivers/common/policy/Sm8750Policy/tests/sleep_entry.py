# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise patched entry, enqueue, dispatch and completion with a fake PM gate and clock."""
from pathlib import Path
import sys

patch = Path(sys.argv[1]).read_text().split('diff --git a/iokit/Kernel/IOServicePM.cpp')[0]
added = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+'))


def block(start):
    return added[added.index(start):].split('#endif', 1)[0]


# Exercise both added hooks in their source contexts, before the stock
# capability rollback or graphics promotion can reach powerd.
def balance_before(anchor):
    hunk = patch.split(anchor, 1)[0].rsplit('@@', 1)[1]
    code = hunk.rsplit('+#if defined(XNU_VM_GUEST)', 1)[1].split('+#endif')[0]
    return '\n'.join(line[1:] for line in code.splitlines() if line.startswith('+'))


revert = balance_before('systemDidNotSleep();')
gain = balance_before('tracePoint( kIOPMTracePointDarkWakeExit );')
policy = (Path(__file__).resolve().parents[1] / 'Sm8750Policy.cpp').read_text()
drain = policy.split('    // gpio95 rising since', 1)[0].rsplit('    }\n', 1)[1]
activity = policy.split('case Kind::userActive:', 1)[1].split('case Kind::thermalProfile:', 1)[0]
dispatch = block('case kPowerEventSm8750DarkWake:')
submit = block('else if (functionName && functionName->isEqualTo("sm8750-dark-wake"))')
start = block('if (sm8750_sleep_enabled()')
will_sleep = balance_before('if (waitForReply) {')
finish = block('if (sm8750SleepEnterMs && ((changeFlags')
print('''
#include "Policy.h"
#include <cassert>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <initializer_list>
constexpr unsigned kSystemTransitionCapability = 1, kSystemTransitionSleep = 2;
constexpr unsigned kIOPMSystemCapabilityGraphics = 1, kIOPMNotDone = 2;
constexpr unsigned kSm8750SleepEntry = 0x875, NSEC_PER_MSEC = 1000000;
uint64_t sm8750SleepEnterMs, now, policyEntry;
bool sm8750WakePending, sm8750WillSleepOutstanding;
bool enabled = true;
bool sm8750_sleep_enabled() { return enabled; }
bool CAP_LOSS(unsigned) { return true; }
uint64_t mach_absolute_time() { return now * NSEC_PER_MSEC; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void messageClients(unsigned, void *entry) { policyEntry = uintptr_t(entry); }

void begin(unsigned _systemTransitionType) {
''', start, '''
}
constexpr unsigned powerd = 1, legacyApp = 2, kernel = 4;
bool tellChangeDown(unsigned mask = powerd | legacyApp) {
  // systemMessageFilter rejects powerd capability interest for legacy messages.
  // Only an allowed kNotifyApps client reaches the patched filter hook.
  if (!(mask & legacyApp)) return false;
  constexpr unsigned kIOMessageSystemWillSleep = 1;
  struct Interest { unsigned messageType; } app{kIOMessageSystemWillSleep};
  auto *context = &app;
''', will_sleep, '''
  return true;
}
void done(unsigned _systemTransitionType, unsigned changeFlags, unsigned _pendingCapability) {
''', finish, '''
}
enum { kPowerEventSm8750DarkWake, kPowerEventSm8750UserWake };
enum { kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotReady };
enum { kIOPMSleepReasonSoftware = 10, kIOPMSleepReasonIdle, kIOPMSleepReasonClamshell };
enum { kFullWakeReasonNone, kFullWakeReasonLocalUser };
constexpr unsigned kSystemTransitionNone = 0, kIOPMSystemCapabilityCPU = 4;
struct Symbol {
  const char *name;
  bool isEqualTo(const char *s) { return !strcmp(name, s); }
};
struct Queue {
  unsigned event;
  void *arg0;
  uint64_t arg1;
  bool submitPowerEvent(unsigned e, void *a, uint64_t b) {
    event = e; arg0 = a; arg1 = b;
    return true;
  }
} queue, *pmPowerStateQueue = &queue;

int submit(Symbol *functionName, void *param1, void *param2, void *param3) {
  if (!functionName) return kIOReturnBadArgument;
''', submit, '''
  return kIOReturnNotReady;
}

using namespace sm8750policy;
struct IOService {
  unsigned active = 0, submissions = 0;
  void callPlatformFunction(const char *name, bool, void *a, void *b, void *c, void *) {
    Symbol fn{name};
    assert(submit(&fn, a, b, c) == kIOReturnSuccess);
    ++submissions;
  }
  void requestUserActive(void *, const char *) { ++active; }
  void note(const char *, ...) {}
  void perform(WakeEdge edge, const Inputs &in, const Action &x, bool act) {
    IOService *root = this;
    Config fConfig;
    fConfig.act = act;
    uint64_t fSleepEnterMs = policyEntry;
    unsigned fUserActive = 0;
    switch (x.kind) {
      case Kind::userActive:
''', activity, '''
      default: assert(false);
    }
  }
};


struct HallWorker : IOService {
  Engine fEngine;
  WakeEdge fHall{};
  int fLock = 0;
  void IOLockLock(int) {}
  void IOLockUnlock(int) {}
  explicit HallWorker(Config config) : fEngine(config) {}
  void perform(const Actions &actions, const Inputs &in, bool, WakeEdge edge) {
    for (unsigned i = 0; i < actions.n; ++i) {
      const Action &x = actions.a[i];
      if (x.kind != Kind::root && x.kind != Kind::thermalProfile && x.kind != Kind::gpuCeiling)
        IOService::perform(edge, in, x, true);
    }
  }
  void drain(const Inputs &in, uint64_t now) {
''', drain, '''
  }
};

void hallOrder() {
  Config config;
  config.act = config.lid = true;
  policyEntry = 100;
  unsigned failures = 0;
  for (unsigned age : {44999u, 45000u, 278000u}) {
    for (bool earlyDrain : {false, true}) {
      HallWorker worker(config);
      Inputs in;
      in.sleepOn = true;
      in.screen = Screen::off;
      in.lid = Lid::closed;
      worker.drain(in, policyEntry);
      in.lid = Lid::open;
      const uint64_t edge = policyEntry + age;
      if (earlyDrain) worker.drain(in, edge);
      worker.fHall = {policyEntry, edge, true};
      worker.drain(in, edge + 1);
      worker.drain(in, edge + 2);
      worker.fHall = {policyEntry, edge, true}; // duplicate notification after the edge was consumed
      worker.drain(in, edge + 3);
      fprintf(stderr, "age=%u earlyDrain=%d activity=%u dedicated=%u\\n",
              age, earlyDrain, worker.active, worker.submissions);
      if (worker.active != 1 || worker.submissions != 1) {
        ++failures;
        continue;
      }
      assert(queue.arg1 == policyEntry);
      assert(queue.event == (age < 45000 ? kPowerEventSm8750UserWake : kPowerEventSm8750DarkWake));
      if (age >= 45000) assert((uintptr_t)queue.arg0 == ((edge << 8) | kWakeLid));
    }
  }
  assert(!failures);
}

struct Gate {
  bool systemDarkWake = true, clamshellClosed = false, systemShutdown = false, gWillShutdown = false;
  bool lowBatteryCondition = false, thermalWarningState = false, thermalEmergencyState = false;
  bool acAdaptorConnected = false, sustainable = true, darkWakeExit = false;
  unsigned _systemTransitionType = kSystemTransitionNone, fullWakeReason = kFullWakeReasonNone;
  unsigned caps = kIOPMSystemCapabilityCPU, lastSleepReason = kIOPMSleepReasonIdle;
  unsigned promotions = 0, cancels = 0, overrides = 0;
  bool CAP_CURRENT(unsigned bit) { return caps & bit; }
  bool checkSystemCanSustainFullWake() {
    return sustainable && (!clamshellClosed || acAdaptorConnected) && !lowBatteryCondition && !thermalWarningState && !thermalEmergencyState;
  }
  void requestFullWake(unsigned reason) {
    assert(reason == kFullWakeReasonLocalUser);
    fullWakeReason = reason;
    ++promotions;
  }
  void sm8750_s2idle_cancel(const char *, const char *) { ++cancels; }
  void cancelIdlePowerDown(Gate *) { ++cancels; }
  int getRUN_STATE() { return 0; }
  static constexpr int kCPSReasonSustainFullWake = 0;
  void changePowerStateWithOverrideTo(int, int) { ++overrides; }

  // Model the observed powerd contract. A no-sleep notification retires
  // the outstanding request without advancing the real wake clock.
  uint64_t wake = 0x1ccc5191c, lastCall = 0;
  unsigned resets = 0;
  bool canLight() const { return lastCall <= wake; }
  static constexpr unsigned kIOMessageSystemWillNotSleep = 1;
  struct Notifier {
    Notifier *get() { return this; }
    explicit operator bool() const { return true; }
  } systemCapabilityNotifier;
  void messageClient(unsigned msg, Notifier *target, void *payload) {
    assert(msg == kIOMessageSystemWillNotSleep && target == &systemCapabilityNotifier && !payload);
    ++resets;
    lastCall = 0;
  }
  void revertOn() {
''', revert, '''
  }
  void gainGraphics() {
''', gain, '''
  }

  void drain() {
    void *arg0 = queue.arg0;
    uint64_t arg1 = queue.arg1;
    switch (queue.event) {
''', dispatch, '''
    }
  }
  void expect(unsigned count) {
    const bool pending = sm8750WakePending, exit = darkWakeExit;
    drain();
    assert(promotions == count && !cancels && !overrides);
    assert(sm8750WakePending == pending && darkWakeExit == exit);
  }
};

void enqueue(uint64_t age, uintptr_t source = sm8750policy::kWakePowerKey) {
  Symbol dark{"sm8750-dark-wake"};
  now = policyEntry + age;
  assert(submit(&dark, (void *)policyEntry, (void *)now, (void *)source) == kIOReturnSuccess);
  assert(queue.event == kPowerEventSm8750DarkWake && queue.arg1 == policyEntry);
  assert(((uintptr_t)queue.arg0 & 255) == source);
}

void stable() {
  using namespace sm8750policy;
  now = 100;
  begin(kSystemTransitionCapability);
  done(kSystemTransitionCapability, 0, kIOPMSystemCapabilityCPU);
  IOService policy;
  Inputs in;
  in.screen = Screen::off;
  in.lid = Lid::open;
  in.sleepOn = true;
  const Action key{Kind::userActive, kWakePowerKey, "power", 0};
  const WakeEdge late{policyEntry, policyEntry + 45000, true};
  policy.perform(late, in, key, false);
  assert(!policy.active && !policy.submissions);
  policy.perform({0, late.ms, true}, in, key, true);
  policy.perform({policyEntry - 1, late.ms, true}, in, key, true);
  assert(policy.active == 2 && !policy.submissions);
  policy.perform({policyEntry, late.ms - 1, true}, in, key, true);
  assert(policy.active == 3 && policy.submissions == 1 && queue.event == kPowerEventSm8750UserWake);
  policy.perform(late, in, key, true);
  assert(policy.active == 4 && policy.submissions == 2 && queue.event == kPowerEventSm8750DarkWake);
  assert(queue.arg1 == policyEntry && ((uintptr_t)queue.arg0 >> 8) == late.ms);
  now = late.ms + 1000;
  Gate{}.expect(0); // delayed worker must not refresh the timestamp
  enqueue(44999);
  Gate{}.expect(0);
  Symbol early{"sm8750-user-wake"};
  assert(submit(&early, (void *)policyEntry, nullptr, nullptr) == kIOReturnSuccess);
  assert(queue.event == kPowerEventSm8750UserWake);
  Gate entry;
  entry._systemTransitionType = kSystemTransitionSleep;
  entry.drain();
  assert(entry.cancels == 1 && entry.overrides == 1 && entry.darkWakeExit && sm8750WakePending);
  sm8750WakePending = false;
  for (unsigned age : {45000u, 278000u, 1008000u}) {
    for (auto source : {kWakeKeyboard, kWakeLid, kWakePowerKey}) {
      enqueue(age, source);
      for (auto reason : {kIOPMSleepReasonIdle, kIOPMSleepReasonSoftware, kIOPMSleepReasonClamshell}) {
        Gate g;
        g.lastSleepReason = reason;
        g.expect(1);
        g.expect(1); // duplicate while local promotion is pending
      }
      --now;
      Gate{}.expect(0);
      now += 1000;
      Gate{}.expect(1);
      ++now;
      Gate{}.expect(0);
    }
  }
  enqueue(1008000, kWakeUsb);
  Gate{}.expect(0);
  enqueue(1008000);
  for (auto member : {&Gate::clamshellClosed, &Gate::systemShutdown, &Gate::gWillShutdown,
                      &Gate::lowBatteryCondition, &Gate::thermalWarningState, &Gate::thermalEmergencyState,
                      &Gate::darkWakeExit, &Gate::systemDarkWake, &Gate::sustainable}) {
    Gate g;
    g.*member = !(g.*member);
    g.expect(0);
  }
  Gate noCPU, graphics, badReason, transition;
  noCPU.caps = 0;
  graphics.caps |= kIOPMSystemCapabilityGraphics;
  badReason.lastSleepReason = 99;
  transition._systemTransitionType = kSystemTransitionCapability;
  noCPU.expect(0);
  graphics.expect(0);
  badReason.expect(0);
  transition.expect(0);
  enabled = false;
  Gate{}.expect(0);
  enabled = true;
  sm8750WakePending = true;
  Gate{}.expect(0);
  sm8750WakePending = false;
  begin(kSystemTransitionSleep);
  transition._systemTransitionType = kSystemTransitionSleep;
  transition.expect(0);
  done(kSystemTransitionSleep, 0, 0);
  Gate{}.expect(0);
  ++now;
  begin(kSystemTransitionCapability);
  done(kSystemTransitionCapability, 0, kIOPMSystemCapabilityCPU);
  assert(policyEntry && queue.arg1 != policyEntry);
  Gate{}.expect(0); // replay the previous token in the new epoch
  enqueue(45000);
  Gate{}.expect(1);
  done(kSystemTransitionCapability, 0, kIOPMSystemCapabilityGraphics);
  Gate{}.expect(0);
  queue.arg1 = 0;
  Gate{}.expect(0);
}

void rapidPower() {
  enum Phase { asking, losingGraphics, dark, sleeping };
  for (auto power : {Power::external, Power::battery}) {
    for (auto phase : {asking, losingGraphics, dark, sleeping}) {
      Gate g;
      g.lastSleepReason = kIOPMSleepReasonSoftware;
      Inputs in;
      in.screen = Screen::off;
      in.lid = Lid::open;
      in.sleepOn = true;
      in.power = power;
      IOService policy;
      const Action key{Kind::userActive, kWakePowerKey, "power", 0};
      const auto first = ++now;
      for (unsigned delay : {684u, 120u}) {
        ++now;
        begin(kSystemTransitionCapability);
        g._systemTransitionType = kSystemTransitionCapability;
        g.caps = kIOPMSystemCapabilityCPU | kIOPMSystemCapabilityGraphics;
        g.darkWakeExit = false;
        g.fullWakeReason = kFullWakeReasonNone;
        if (phase != asking) {
          tellChangeDown();
          g.lastCall = 0x1e74fad4c; // Software Sleep pid=-1, WillSleep at 13:20:15.138
          assert(!g.canLight());
        }
        if (phase == dark || phase == sleeping) {
          g.caps = kIOPMSystemCapabilityCPU;
          done(kSystemTransitionCapability, 0, g.caps);
          g._systemTransitionType = phase == dark ? kSystemTransitionNone : kSystemTransitionSleep;
          if (phase == sleeping) {
            begin(kSystemTransitionSleep);
            assert(!tellChangeDown(powerd | kernel));
            assert(sm8750WillSleepOutstanding); // earlier full-to-dark delivery
          }
        }
        now += delay;
        policy.perform({policyEntry, now, true}, in, key, true);
        assert(queue.event == kPowerEventSm8750UserWake && queue.arg1 == policyEntry);
        const auto overrides = g.overrides, resets = g.resets;
        g.drain();
        g.drain(); // duplicate edge
        assert(g.overrides == overrides + 1 && sm8750WakePending);
        if (phase == asking) {
          // SyncTellClientsPowerDown uses stock tellNoChangeDown.
          g.messageClient(Gate::kIOMessageSystemWillNotSleep, &g.systemCapabilityNotifier, nullptr);
        } else if (phase == dark) {
          assert(g.fullWakeReason == kFullWakeReasonLocalUser);
          g.gainGraphics();
        } else {
          g.revertOn();
        }
        assert(!sm8750WillSleepOutstanding);
        g.gainGraphics(); // before completion can retire the token
        assert(g.canLight() && g.wake == 0x1ccc5191c && g.resets == resets + 1);
        done(phase == sleeping ? kSystemTransitionSleep : kSystemTransitionCapability,
             phase == dark ? 0 : kIOPMNotDone,
             phase == dark ? g.caps | kIOPMSystemCapabilityGraphics : g.caps);
        assert(!sm8750WakePending && !policyEntry);
        if (phase == sleeping) g.gainGraphics(); // subsequent promotion must not reset twice
        g.drain(); // retired token
        assert(g.resets == resets + 1 && g.overrides == overrides + 1);
      }
      assert(now - first < 1000 && policy.submissions == 2);
    }
  }
}

void directSleep() {
  Symbol early{"sm8750-user-wake"};
  enum Phase { asking, masked, full };
  for (auto phase : {asking, masked, full}) {
    now = 1000;
    begin(kSystemTransitionSleep);
    Gate g;
    g._systemTransitionType = kSystemTransitionSleep;
    g.lastSleepReason = kIOPMSleepReasonIdle;
    if (phase == full) g.caps |= kIOPMSystemCapabilityGraphics;
    // Fresh wake with no prior graphics loss. Mirror the stock sleep mask.
    const unsigned highest = g.caps;
    unsigned mask = powerd | legacyApp | kernel;
    if (!(g.caps & kIOPMSystemCapabilityGraphics)) mask &= ~legacyApp;
    if (!(highest & kIOPMSystemCapabilityGraphics)) mask &= ~kernel;
    const bool appWillSleep = phase != asking && tellChangeDown(mask);
    assert(appWillSleep == (phase == full));
    // Even with legacy apps masked, the capability reply may still be pending
    // before priority notification. Cancel during that wait.
    if (phase == masked) assert(mask == 1 && !appWillSleep);
    const bool outstanding = sm8750WillSleepOutstanding;
    assert(submit(&early, (void *)policyEntry, nullptr, nullptr) == kIOReturnSuccess);
    g.drain();
    assert(sm8750WakePending);
    g.revertOn();
    if (phase != asking)
      printf("direct post-app mask=%u appWillSleep=%d outstanding=%d WillNotSleep=%u\\n",
             mask, appWillSleep, outstanding, g.resets);
    assert(outstanding == appWillSleep && g.resets == unsigned(appWillSleep));
    done(kSystemTransitionSleep, kIOPMNotDone, 0);
  }
}

void protectedSleep() {
  now = 1000;
  begin(kSystemTransitionCapability);
  tellChangeDown();
  Symbol early{"sm8750-user-wake"};
  assert(submit(&early, (void *)policyEntry, nullptr, nullptr) == kIOReturnSuccess);
  for (bool gain : {false, true}) {
    for (bool ac : {false, true}) {
      Gate g;
      g.acAdaptorConnected = ac;
      sm8750WakePending = false;
      g.drain();
      assert(sm8750WakePending && sm8750WillSleepOutstanding);
      g.clamshellClosed = true;
      if (gain) g.gainGraphics(); else g.revertOn();
      assert(!g.resets);
    }
    for (auto flag : {&Gate::systemShutdown, &Gate::gWillShutdown, &Gate::lowBatteryCondition,
                      &Gate::thermalWarningState, &Gate::thermalEmergencyState, &Gate::sustainable}) {
      Gate g;
      sm8750WakePending = false;
      g.*flag = !(g.*flag);
      g.expect(0);
      g.*flag = !(g.*flag);
      g.drain();
      assert(sm8750WakePending && sm8750WillSleepOutstanding);
      g.*flag = !(g.*flag);
      if (gain) g.gainGraphics(); else g.revertOn();
      assert(!g.resets);
    }
  }
  sm8750WakePending = false;
  Gate emergency;
  emergency.lastSleepReason = 99;
  emergency.expect(0);
  Gate real;
  real.drain();
  assert(sm8750WakePending && sm8750WillSleepOutstanding);
  done(kSystemTransitionSleep, 0, 0);
  assert(!sm8750WillSleepOutstanding);
  real.gainGraphics();
  assert(!real.resets);
}

int main() {
  rapidPower();
  protectedSleep();
  directSleep();
  puts("sleep_entry: #321 rapid AC/battery cycles, late lid closure, direct ask and emergency exclusions passed");
  hallOrder();
  stable();
  using namespace sm8750policy;
  for (unsigned abort : {0u, kIOPMNotDone}) {
    now += 100;
    begin(kSystemTransitionCapability);
    const auto queued = policyEntry;
    assert(cancelSleep(queued, ++now, Lid::open, kWakePowerKey));
    done(kSystemTransitionCapability, 0, 0);
    ++now;
    begin(kSystemTransitionSleep);
    assert(queued && queued == sm8750SleepEnterMs && policyEntry == queued);
    done(kSystemTransitionSleep, abort, 0);
    assert(!policyEntry && !sm8750SleepEnterMs);
    ++now;
    begin(kSystemTransitionSleep);
    assert(policyEntry == now && sm8750SleepEnterMs != queued);
    done(kSystemTransitionSleep, 0, 0);
  }
}
''')
