# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise patched entry, enqueue, dispatch and completion with a fake PM gate and clock."""
from pathlib import Path
import sys

patch = Path(sys.argv[1]).read_text().split('diff --git a/iokit/Kernel/IOServicePM.cpp')[0]
added = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+'))


def block(start):
    return added[added.index(start):].split('#endif', 1)[0]


policy = (Path(__file__).resolve().parents[1] / 'Sm8750Policy.cpp').read_text()
drain = policy.split('    // gpio95 rising since', 1)[0].rsplit('    }\n', 1)[1]
activity = policy.split('case Kind::userActive:', 1)[1].split('case Kind::thermalProfile:', 1)[0]
dispatch = block('case kPowerEventSm8750DarkWake:')
submit = block('else if (functionName && functionName->isEqualTo("sm8750-dark-wake"))')
start = block('if (sm8750_sleep_enabled()')
finish = block('if (sm8750SleepEnterMs &&')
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
bool sm8750WakePending;
bool enabled = true;
bool sm8750_sleep_enabled() { return enabled; }
bool CAP_LOSS(unsigned) { return true; }
uint64_t mach_absolute_time() { return now * NSEC_PER_MSEC; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void messageClients(unsigned, void *entry) { policyEntry = uintptr_t(entry); }

void begin(unsigned _systemTransitionType) {
''', start, '''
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
  bool sustainable = true, darkWakeExit = false;
  unsigned _systemTransitionType = kSystemTransitionNone, fullWakeReason = kFullWakeReasonNone;
  unsigned caps = kIOPMSystemCapabilityCPU, lastSleepReason = kIOPMSleepReasonIdle;
  unsigned promotions = 0, cancels = 0, overrides = 0;
  bool CAP_CURRENT(unsigned bit) { return caps & bit; }
  bool checkSystemCanSustainFullWake() { return sustainable; }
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

int main() {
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
