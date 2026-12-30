// SPDX-License-Identifier: BSD-2-Clause-Patent
// The D6 runner appends Sm8750Dp::select. Inject port actions only with
// host.lock dropped, including a second caller during the first sleep.
#include "DpHandoffModel.h"
#include <functional>

using namespace sm8750dp;
using IOReturn = int;
constexpr int kIOReturnSuccess = 0, kIOReturnBadArgument = -1, kIOReturnUnsupported = -2,
              kIOReturnExclusiveAccess = -3, kIOReturnNotReady = -4, kIOReturnNoDevice = -5,
              kIOReturnAborted = -6, kIOReturnTimeout = -7;
constexpr int THREAD_UNINT = 1, THREAD_TIMED_OUT = 2, kMillisecondScale = 1000000;

bool locked;
int current_thread() { return 1; }
void IOLockLock(int) { CHECK(!locked); locked = true; }
void IOLockUnlock(int) { CHECK(locked); locked = false; }
void sm8750_port_kick() { CHECK(!locked); }
void clock_interval_to_deadline(unsigned ms, int scale, uint64_t *deadline)
{
  CHECK(ms == 10000 && scale == kMillisecondScale);
  *deadline = 42;
}
std::function<int()> step;
int IOLockSleepDeadline(int lock, void *, uint64_t deadline, int)
{
  CHECK(deadline == 42);
  IOLockUnlock(lock);
  auto run = step;
  const int result = run();
  IOLockLock(lock);
  return result;
}

struct Sm8750Dp {
  struct Host : sm8750dp::test::ModeClient {
    int lock = 0, worker = 0;
    Sm8750DpModeClient v2{};
    Sm8750DpClient client{};
    void *context = nullptr;
  } host;
  bool output = true, clientFresh = false;
  IOReturn select(Sm8750DpModeRequest *);
};

int main()
{
  Sm8750Dp dp;
  auto &h = dp.host;
  Sm8750DpModeRequest r;
  r.context = &dp;
  r.client = {[](void *, uint64_t, const Sm8750DpDisplay *, Sm8750DpState) { return 0; },
              [](void *, uint64_t) {}, [](void *, uint64_t) {}};
  --r.size;
  CHECK(dp.select(&r) == kIOReturnBadArgument);
  ++r.size;
  CHECK(!dp.select(&r) && dp.clientFresh && dp.select(&r) == kIOReturnExclusiveAccess);
  r.op = kSm8750DpSelect;
  r.epoch = h.modes.epoch;
  r.sequence = 1;
  r.timing = h.sink.modes[0].timing;
  CHECK(dp.select(&r) == kIOReturnNotReady);
  h.worker = current_thread();
  CHECK(dp.select(&r) == kIOReturnNotReady);
  h.worker = 2;
  {
    auto saved = h.modes;
    h.modes.epoch = UINT64_MAX;
    h.modes.table.count = 0;
    h.modes.commit(0, h.sink, kSm8750DpActive);
    CHECK(h.modes.epoch == 1);
    h.modes.generation = UINT64_MAX;
    h.modes.table.modes[1].timing.width = 1920;
    auto next = r;
    next.timing = h.modes.table.modes[1].timing;
    step = [&] {
      CHECK(!h.modes.owns(0) && h.modes.owns(1));
      CHECK(h.modes.pending->target.width == 1920 && h.modes.choice.width == 2560);
      return THREAD_TIMED_OUT;
    };
    CHECK(dp.select(&next) == kIOReturnTimeout);
    h.modes.sequence = UINT64_MAX;
    next.sequence = 0;
    CHECK(dp.select(&next) == kIOReturnAborted);
    next.sequence = 1;
    step = [] { return THREAD_TIMED_OUT; };
    CHECK(dp.select(&next) == kIOReturnTimeout);
    next.sequence = UINT64_MAX;
    CHECK(dp.select(&next) == kIOReturnAborted);
    h.modes = saved;
    h.wakes = 0;
  }
  unsigned sleeps = 0;
  step = [&] {
    CHECK(++sleeps <= 2);
    if (sleeps == 1) return 0;
    auto newer = r;
    newer.sequence = 3;
    newer.timing = h.sink.modes[1].timing;
    step = [&] {
      IOLockLock(0);
      h.sink.current = 1;
      h.modes.commit(h.modes.generation, h.sink, kSm8750DpActive);
      h.finish(h.modes.generation, 0);
      IOLockUnlock(0);
      return THREAD_TIMED_OUT; // completion won the deadline race
    };
    CHECK(!dp.select(&newer) && newer.actual == newer.timing);
    return 0;
  };
  CHECK(dp.select(&r) == kIOReturnAborted && h.wakes == 2);
  r.sequence = 2;
  CHECK(dp.select(&r) == kIOReturnAborted);
  r.sequence = 4;
  step = [] { return THREAD_TIMED_OUT; };
  CHECK(dp.select(&r) == kIOReturnTimeout && !h.modes.pending);
  r.sequence = 5;
  step = [&] {
    IOLockLock(0);
    h.finish(h.modes.generation - 1, 0);
    CHECK(h.modes.pending && !h.modes.pending->done);
    h.modes.table.count = 0;
    h.finish(h.modes.generation, kIOReturnNoDevice);
    IOLockUnlock(0);
    return 0;
  };
  CHECK(dp.select(&r) == kIOReturnNoDevice && !locked && h.wakes == 4);
}
