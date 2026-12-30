// SPDX-License-Identifier: BSD-2-Clause-Patent
if (scenario == 2) {
  auto *c = static_cast<Sm8750GunyahClient *>(client);
  result = {{0, kExpectsWakeup}};
  immediate = kickOnRun = true;
  assert(!run() && !event.event && !qos && !c->running && !rm.machines->resumeMask);
  assert(waits == 1 && !blocks && !clears);
  immediate = false;
  Line &line = rm.lines[0];
  assert(line.wait(line.now() - 1, 0) && clears == 1 && !blocks);
  lostRace = true;
  assert(!line.wait(line.now() - 1, 0) && clears == 2 && blocks == 1);
  lostRace = false;
#if GUNYAH_POLL
  // A kick during the first HVC avoids blocking once. The next wait must block.
  assert(polls == 1 && c->pollUs[0] == 20);
  auto poll = [&](uint64_t deadline = 0) {
    tick = 0;
    qos = true;
    bool hit = pollWake(&line, line.now(), deadline, c->pollUs[0]);
    qos = false;
    return hit;
  };
  kickAt = 3;
  for (int i = 0; i < 8; ++i) assert(poll());
  assert(c->pollUs[0] == 200);
  kickAt = 0;
  assert(!poll() && tick == 201 && c->pollUs[0] == 100);
  assert(poll(5) && tick == 5);
  step = 500;  // Scheduled out past the window.
  assert(!poll() && tick == 1000);
  step = 1;
  pressureAt = 4;
  assert(!poll() && tick == 4);
  pressureAt = 0;
  assert(!run() && !event.event && !qos && blocks == 2);
  sched_run_buckets[0] = 4;
  self.sched_flags = TH_SFLAG_ABORTED_MASK;
  assert(!poll() && tick == 1);
  self.sched_flags = 0;
  step = 0;
  for (int i = 0; i < 10; ++i) assert(!poll());
  assert(c->pollUs[0] == 1);
  step = 1;
  unsigned before = polls;
  for (auto state : {kSystemReset, kPoweredOff, kReady, kBlocked}) {
    result = {{0, state}};
    assert(!run() && !qos && polls == before);
  }
#endif
  tick = 0;
  result = {{99}};
  assert(!run() && !event.event && !qos && !c->running);
  tick = 500;
  assert(run() == kIOReturnDeviceError && !qos && !c->running);
  result = {{kRetry}};
  unsigned beforeWait = waits;
  assert(!run() && !event.event && !qos && waits == beforeWait);
}
