// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Session.h"
#include <cassert>
#include <cstdio>

using namespace piano::bridge;
static Event last;
static unsigned count;
static void collect(Event e) { last = e; ++count; }

static void testReconnect()
{
  Reconnect retry;
  assert(retry.schedule() == 1 && retry.waiting);
  const auto stale = retry.generation;
  assert(!retry.schedule());
  retry.reset();  // a HID arrival cancels the pending BLE work
  assert(!retry.ready(stale));
  const unsigned expected[] = {1, 2, 4, 8, 16, 32, 32, 32};
  for (unsigned delay : expected) {
    assert(retry.schedule() == delay);
    assert(!retry.ready(stale) && retry.waiting);
    assert(retry.ready(retry.generation) && !retry.waiting);
    assert(!retry.ready(retry.generation));
  }
  retry.reset();
  assert(retry.schedule() == 1);
}

static void testRelay()
{
  assert(candidateModel(0x22, 0x5081, 21, 1, 2) == PenModel::P81C);
  assert(candidateModel(0x22, 0x4d80, 15, 1, 2) == PenModel::M80p);
  assert(candidateModel(0x22, 0x5081, 21, 1, 6) == PenModel::unknown);
  assert(candidateModel(0x22, 0x5081, 20, 1, 2) == PenModel::unknown);
  assert(candidateModel(0x22, 0x4d80, 65, 1, 2) == PenModel::unknown);
  assert(candidateModel(0x22, 0x15081, 21, 1, 2) == PenModel::unknown);
  assert(candidateModel(0x23, 0x5081, 21, 1, 2) == PenModel::unknown);
  Session device(collect);
  Relay state;
  static_assert(Relay::heartbeatNs == 50000000);
  assert(!device.begin(PenModel::unknown));
  const auto id = device.begin(PenModel::M80p);
  const uint8_t max[15] = {5, 255, 31}, over[15] = {5, 0, 32};
  const uint8_t upper[] = {2, 0x4b}, lower[] = {2, 0x4e}, wrong[] = {2, 0x6e};
  assert(!device.report(id, 0, 5, over, 15));
  assert(device.report(id, 1, 5, max, 15));
  auto v = state.accept(last);
  assert(v.connected && v.pressure == 16383 && !v.buttons);
  assert(device.report(id, 2, 2, upper, 2));
  assert(state.accept(last).buttons == 2);
  assert(device.report(id, 3, 2, lower, 2));
  assert(state.accept(last).buttons == 1);
  assert(device.report(id, 4, 2, wrong, 2) && count == 3 && device.unknownButtons() == 1);
  // Last confirmed switch was at 3 ns. Neither silence nor an unknown R2 renews it.
  assert(state.snapshot(1000000002).buttons == 1);
  v = state.snapshot(1000000003);
  assert(v.connected && !v.buttons && v.pressure == 16383);
  device.end(6000000000ULL);
  v = state.accept(last);
  assert(!v.connected && !v.buttons && !v.pressure);
  assert(!state.snapshot(6000000000ULL).connected);
  assert(!device.report(id, 6100000000ULL, 5, max, 15));
  v = state.accept({id + 1, 1, 0, Kind::pressure, 17});
  assert(v.connected && !v.buttons && v.pressure == 17);
  assert(state.snapshot(0).connected && state.snapshot(0).pressure == 17);
  state.accept({id + 1, 2, 1, Kind::neutral, 0});
  v = state.accept({id + 2, 1, 2, Kind::squeeze, 1});
  assert(v.connected && v.buttons == 1 && v.pressure == 8192);
  count = 0;
}

static void lostRelease()
{
  Session hid(collect);
  Relay relay;
  const auto id = hid.begin();
  constexpr uint64_t ms = 1000000;
  const uint8_t down[] = {2, 0x6e}, up[] = {2, 0}, unknown[] = {2, 0x77}, pressure[15] = {5, 0x25, 0x16};
  auto report = [&](uint64_t t, const auto &r) {
    assert(hid.report(id, t * ms, r[0], r, sizeof r));
    return relay.accept(last);
  };
  assert(!relay.snapshot(0).connected);
  assert(report(0, pressure).pressure == 5669);
  assert(report(0, down).buttons == 1);
  // No more HID reports for five seconds, including a lost release.
  for (unsigned t = 50; t <= 5000; t += 50) {
    auto v = relay.snapshot(t * ms);
    assert(v.connected && v.pressure == 5669 && v.buttons == unsigned(t < 1000));
  }
  assert(report(5010, down).buttons == 1);
  assert(report(5900, pressure).buttons == 1);
  const auto before = count;
  assert(hid.report(id, 6000 * ms, 2, unknown, sizeof unknown) && count == before);
  assert(relay.snapshot(6009 * ms).buttons == 1);
  assert(!report(6010, pressure).buttons);  // R5 before the next heartbeat
  assert(report(6100, down).buttons == 1 && report(6900, down).buttons == 1);
  assert(relay.snapshot(7100 * ms).buttons == 1);  // real R2 renews the button
  assert(!report(7101, up).buttons && report(7102, down).buttons == 1);
  hid.end(7103 * ms);
  auto v = relay.accept(last);
  assert(!v.connected && !v.pressure && !v.buttons);
  const auto next = hid.begin();
  assert(!hid.report(id, 7104 * ms, 2, down, sizeof down));
  assert(hid.report(next, 7105 * ms, 5, pressure, sizeof pressure));
  v = relay.accept(last);
  assert(v.connected && !v.buttons && v.pressure == 5669);
  count = 0;
}

int main()
{
  testRelay();
  lostRelease();
  testReconnect();
  Session pressure(collect);
  const auto token = pressure.begin();
  for (unsigned v = 0; v <= 16384; ++v) {
    const uint8_t input[15] = {5, uint8_t(v), uint8_t(v >> 8)};
    assert(!pressure.report(token, v, 0x105, input, sizeof input));
    assert(pressure.report(token, v, 5, input, sizeof input) == (v < 16384));
    if (v < 16384) assert(last.kind == Kind::pressure && last.value == v);
  }
  assert(count == 16384);
  pressure.end(16385);
  count = 0;
  Session s(collect);
  const uint8_t down[] = {2, 0x6e}, up[] = {2, 0}, unknown[] = {2, 0x4b}, badId[] = {5, 0x4b};
  const uint8_t high[15] = {5, 0xff, 0x3f}, zero[15] = {5};
  for (uint64_t n = 1; n <= 1000; ++n) {
    const auto epoch = s.begin();
    assert(epoch == n && !s.begin());
    assert(!s.report(epoch - 1, 11, 2, down, 2));
    assert(!s.report(epoch - 1, 11, 2, unknown, 2));
    assert(!s.report(epoch, 11, 2, badId, 2));
    assert(!s.report(epoch, 11, 2, unknown, 1));
    assert(!s.report(epoch, 11, 2, nullptr, 2));
    assert(!s.report(epoch, 11, 6, high, 15));
    assert(!s.report(epoch, 11, 1, up, 2));
    assert(!s.report(epoch, 11, 5, high, 14));
    assert(s.report(epoch, 12, 2, down, 2));
    assert(last.kind == Kind::squeeze && last.value == 1 && last.sequence == 1);
    assert(s.report(epoch, 12, 2, unknown, 2));
    assert(s.unknownButtons() == n && last.kind == Kind::squeeze && last.value == 1 && last.sequence == 1);
    assert(s.report(epoch, 12, 5, high, 15));
    assert(last.kind == Kind::pressure && last.value == 16383 && last.sequence == 2);
    assert(!s.report(epoch, 11, 5, zero, 15));
    assert(s.report(epoch, 13, 2, up, 2) && last.kind == Kind::squeeze && !last.value);
    assert(s.report(epoch, 13, 5, zero, 15) && last.kind == Kind::pressure && !last.value);
    assert(s.report(epoch, 14, 2, down, 2));
    assert(s.report(epoch, 15, 5, high, 15));
    s.end(10);
    s.end(16);
    assert(!s.report(epoch, 17, 2, down, 2));
    assert(last.epoch == n && last.kind == Kind::neutral && !last.value && last.timeNs == 15);
    assert(last.sequence == 7 && count == n * 7);
  }
  auto epoch = s.begin();
  for (unsigned usage = 1; usage <= 255; ++usage) {
    if (usage == 0x6e) continue;
    const uint8_t r2[] = {2, uint8_t(usage)};
    assert(s.report(epoch, 20, 2, r2, 2));
  }
  assert(s.unknownButtons() == 1254 && count == 7000);
  s.end(21);
  assert(last.kind == Kind::neutral && last.sequence == 1 && count == 7001);
  std::printf("stylus session: 1001 epochs, %u events, unknown R2 and retry tests passed\n", count);
}
