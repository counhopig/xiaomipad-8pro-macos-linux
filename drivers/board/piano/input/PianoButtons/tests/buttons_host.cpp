// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of PianoButtons's portable parts: SpmiObserver.h on an SPMI arbiter v7 model (APID map, owner table, observer
// channels), Buttons.h's decoding and debounce, PowerKey.h (the power key held back for Sm8750Policy, through the debounce at the
// 10 ms rate, and its reset after a wake), and HidReports.h's buttons descriptor (parsed item by item: the bits it declares are
// the bits the driver sends).
//   tests/host-tests.toml "input-buttons"
#include "SpmiObserver.h"
#include "Buttons.h"
#include "HidReports.h"
#include "PowerKey.h"
#include <cstdio>
#include <map>
#include <vector>

using namespace pianobuttons;
static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// The arbiter: PON (PPID 0x013) twice, at APID 4 owned by EE 3 and at APID 9 owned by EE 0; GPIO6 (PPID 0x18d) at APID 200.
struct Arb {
  std::map<uint32_t, uint32_t> core, cnfg, obsv;
  std::map<uint32_t, uint8_t> regs;   // PPID << 8 | register
  std::map<uint32_t, uint32_t> apidPpid;
  uint32_t failStatus = 0;            // the status a read completes with (0: success)
  bool hang = false;                  // a read never completes
  unsigned commands = 0, delays = 0, otherWrites = 0;
  Arb()
  {
    core[0] = 0x70010000;
    core[4] = 0x80000000u | 300;      // count in bits 10:0
    place(4, 0x013, 3);
    place(9, 0x013, 0);
    place(200, 0x18d, 0);
  }
  void place(uint32_t apid, uint32_t ppid, uint32_t owner)
  {
    core[kSpmiApidMap + 4 * apid] = 1u << 31 | ppid << 8;
    cnfg[4 * apid] = owner;
    apidPpid[apid] = ppid;
  }
  static uint32_t rd(void *c, Window w, uint32_t o)
  {
    Arb &a = *static_cast<Arb *>(c);
    return (w == Window::core ? a.core : w == Window::cnfg ? a.cnfg : a.obsv)[o];
  }
  static void wr(void *c, Window w, uint32_t o, uint32_t v)
  {
    Arb &a = *static_cast<Arb *>(c);
    if (w != Window::obsv || o % kObsvStride != kObsvCmd) { ++a.otherWrites; return; }
    ++a.commands;
    const uint32_t apid = o / kObsvStride, opcode = v >> 27, reg = (v >> 4) & 0xff, count = (v & 7) + 1;
    CHECK(opcode == kOpExtReadL && count == 1);
    if (a.hang) { a.obsv[o + kObsvStatus] = 0; return; }
    a.obsv[o + kObsvStatus] = kStatusDone | a.failStatus;
    a.obsv[o + kObsvData] = a.regs[a.apidPpid[apid] << 8 | reg];
  }
  static void delay(void *c, unsigned) { ++static_cast<Arb *>(c)->delays; }
  Io io() { return {this, rd, wr, delay}; }
};

static void testSpmi()
{
  Arb m;
  const Io io = m.io();
  const Arbiter a = spmiArbiter(io);
  CHECK(a.v7 && a.count == 300 && a.version == 0x70010000);
  const Apid pon = spmiFindApid(io, a, kPonPpid), gpio = spmiFindApid(io, a, kGpioPpid), none = spmiFindApid(io, a, 0x071);
  CHECK(pon.apid == 9 && pon.owner == 0);   // EE 0's entry over EE 3's
  CHECK(gpio.apid == 200 && gpio.owner == 0);
  CHECK(none.apid < 0);

  m.regs[0x013 << 8 | kRegRtStatus] = 0xc0;
  m.regs[0x18d << 8 | kRegRtStatus] = 0x01;
  uint8_t v = 0;
  uint32_t st = 0;
  CHECK(spmiRead8(io, pon.apid, kRegRtStatus, &v, &st) == ReadResult::ok && v == 0xc0 && st == kStatusDone);
  CHECK(spmiRead8(io, gpio.apid, kRegRtStatus, &v) == ReadResult::ok && v == 0x01);
  CHECK(m.otherWrites == 0);   // the only stores are observer commands

  m.failStatus = 1u << 2;   // denied
  v = 0x5a;
  CHECK(spmiRead8(io, pon.apid, kRegRtStatus, &v, &st) == ReadResult::error && v == 0x5a && st == (kStatusDone | 4));
  m.failStatus = 0;
  m.hang = true;
  const unsigned before = m.delays;
  // 1000 polls of 1 us, then (Sm8750Spmi.h) up to 5000 us more inside the hold for the command in flight to finish
  CHECK(spmiRead8(io, pon.apid, kRegRtStatus, &v) == ReadResult::timeout && m.delays - before == 1000 + 5000);

  Arb old;
  old.core[0] = 0x50000000;   // v5: not read
  CHECK(!spmiArbiter(old.io()).v7);
}

static void testDecode()
{
  CHECK(kPonKeys == 0xc0 && kGpioKeys == 0x01);
  CHECK(decodeKeys(0x00, 0x01) == 0);
  CHECK(decodeKeys(0x80, 0x01) == kKeyPower);
  CHECK(decodeKeys(0x40, 0x01) == kKeyVolumeDown);   // PMK8550 RESIN
  CHECK(decodeKeys(0x00, 0x00) == kKeyVolumeUp);     // PM8550 GPIO6, active low
  CHECK(decodeKeys(0xff, 0xfe) == kKeysAll);
  CHECK(decodeKeys(0x3f, 0xff) == 0);   // other PON bits are not keys
}

static void testDebounce()
{
  {   // Power is held at boot. Volume down bounces across both edges of volume up.
    Debounce d;
    const uint8_t up = kKeyPower | kKeyVolumeUp;
    CHECK(d.busy() && d.update(true, kKeyPower, 0) == 0);
    CHECK(d.update(true, kKeyPower, 40) == 0 && d.busy());
    CHECK(d.update(true, up, 50) == 0);
    CHECK(d.update(true, kKeysAll, 70) == 0);
    CHECK(d.update(true, up, 80) == 0);
    CHECK(d.update(true, up, 90) == kKeyVolumeUp);
    CHECK(d.update(true, kKeyPower, 100) == kKeyVolumeUp);
    CHECK(d.update(true, kKeyPower | kKeyVolumeDown, 120) == kKeyVolumeUp);
    CHECK(d.update(true, kKeyPower, 130) == kKeyVolumeUp);
    CHECK(d.update(true, kKeyPower, 140) == 0 && d.busy());
    CHECK(d.update(false, kKeysAll, 150) == 0 && d.busy());
    CHECK(d.update(false, kKeysAll, 190) == 0 && !d.busy());
  }
  {   // A late power press must not extend a volume release or be shortened by it.
    Debounce d;
    CHECK(d.update(true, 0, 0) == 0);
    CHECK(d.update(true, 0, 40) == 0 && !d.busy());
    CHECK(d.update(true, kKeyVolumeDown, 50) == 0);
    CHECK(d.update(true, kKeyVolumeDown, 90) == kKeyVolumeDown);
    CHECK(d.update(true, 0, 100) == kKeyVolumeDown);
    CHECK(d.update(true, kKeyPower, 120) == kKeyVolumeDown);
    CHECK(d.update(true, kKeyPower, 140) == 0 && d.busy());
    CHECK(d.update(true, kKeyPower, 160) == kKeyPower);
  }
  {   // a press after kDebounceMs of stable samples, a release likewise; a 20 ms bounce changes nothing
    Debounce d;
    uint64_t t = 0;
    for (; t < 100; t += kPollMs) CHECK(d.update(true, 0, t) == 0);
    CHECK(d.update(true, kKeyVolumeUp, t) == 0);
    t += kPollMs;
    CHECK(d.update(true, kKeyVolumeUp, t) == 0);
    t += kPollMs;
    CHECK(d.update(true, kKeyVolumeUp, t) == 0);
    t += kPollMs;
    CHECK(d.update(true, kKeyVolumeUp, t) == 0);   // 30 ms
    t += kPollMs;
    CHECK(d.update(true, kKeyVolumeUp, t) == kKeyVolumeUp);   // 40 ms
    t += kPollMs;
    CHECK(d.update(true, 0, t) == kKeyVolumeUp);   // a 20 ms bounce
    t += kPollMs;
    CHECK(d.update(true, 0, t) == kKeyVolumeUp);
    t += kPollMs;
    CHECK(d.update(true, kKeyVolumeUp, t) == kKeyVolumeUp);
    for (unsigned i = 0; i < 4; ++i) CHECK(d.update(true, 0, t += kPollMs) == kKeyVolumeUp);   // up for 0-30 ms
    CHECK(d.update(true, 0, t += kPollMs) == 0);   // released after 40 ms up
  }
  {   // a key down from the start is reported only after it has been up once
    Debounce d;
    uint64_t t = 1000;
    for (unsigned i = 0; i < 20; ++i, t += kPollMs) CHECK(d.update(true, kKeyPower, t) == 0);
    for (unsigned i = 0; i < 6; ++i, t += kPollMs) CHECK(d.update(true, 0, t) == 0);
    uint8_t got = 0;
    for (unsigned i = 0; i < 6; ++i, t += kPollMs) got = d.update(true, kKeyPower, t);
    CHECK(got == kKeyPower);
  }
  {   // read errors: shorter than the debounce keep the key, longer release it
    Debounce d;
    uint64_t t = 0;
    for (unsigned i = 0; i < 10; ++i, t += kPollMs) d.update(true, 0, t);
    for (unsigned i = 0; i < 6; ++i, t += kPollMs) d.update(true, kKeyVolumeDown, t);
    CHECK(d.update(true, kKeyVolumeDown, t) == kKeyVolumeDown);
    t += kPollMs;
    CHECK(d.update(false, 0, t) == kKeyVolumeDown);
    t += kPollMs;
    CHECK(d.update(true, kKeyVolumeDown, t) == kKeyVolumeDown);
    uint8_t got = kKeyVolumeDown;
    for (unsigned i = 0; i < 6; ++i) got = d.update(false, kKeyVolumeDown, t += kPollMs);
    CHECK(got == 0);
  }
}

// The key thread's waits (nextSampleMs + Debounce) over a press of `length` ms starting at `start`: whether it was reported, when (ms
// after the press began), and the samples in the ten quiet seconds before it. With interrupts the thread wakes at both edges.
struct PressRun {
  bool reported = false, released = false;
  uint64_t reportedAfter = 0;
  unsigned quietSamples = 0;
};
static PressRun runPress(bool interrupt, uint64_t start, uint64_t length, uint8_t key = kKeyVolumeUp)
{
  Debounce d;
  PressRun r;
  const uint64_t end = start + length + 3000;
  for (uint64_t t = 0; t < end;) {
    const uint8_t down = d.update(true, t >= start && t < start + length ? key : 0, t);
    if (t >= start - 10000 && t < start) ++r.quietSamples;
    if ((down & key) && !r.reported) {
      r.reported = true;
      r.reportedAfter = t - start;
    }
    if (r.reported && !(down & key)) r.released = true;
    uint64_t next = t + nextSampleMs(d.busy(), false, interrupt);
    if (interrupt)
      for (uint64_t edge : {start, start + length})
        if (t < edge && edge < next) next = edge;
    t = next;
  }
  return r;
}

static void testWaits()
{
  // Interrupts: nothing at all while the keys are quiet, and a press is reported one debounce after it began, whatever its length
  // above that and wherever it falls.
  for (uint64_t phase = 0; phase < 40; phase += 3)
    for (uint64_t length : {45ull, 82ull, 400ull, 2000ull}) {
      const PressRun r = runPress(true, 20000 + phase, length, kKeyPower);
      CHECK(r.reported && r.released && r.quietSamples == 0);
      CHECK(r.reportedAfter <= kDebounceMs + kPollMs);
    }
  CHECK(!runPress(true, 20000, 30).reported);   // below the debounce
  // Without a working interrupt: every deliberate press still arrives.
  for (uint64_t phase = 0; phase < 40; ++phase) {
    const PressRun r = runPress(false, 20000 + phase, 100);
    CHECK(r.reported && r.released && r.reportedAfter <= kIdlePollMs + kDebounceMs + kPollMs);
  }
  // A failed read or report is tried again soon, whatever the keys say.
  CHECK(nextSampleMs(false, true, true) == kPollMs && nextSampleMs(true, false, true) == kPollMs);
  // A key held at start (never up yet) is sampled until it is released, and never reported.
  Debounce d;
  for (uint64_t t = 0; t < 2000; t += kPollMs) {
    CHECK(d.update(true, kKeyPower, t) == 0);
    CHECK(nextSampleMs(d.busy(), false, true) == kPollMs);
  }
}

// The poll loop's power-key path as PianoButtons.cpp runs it: raw samples every 10 ms through Debounce, PowerKey on its output, the
// report to macOS per sample, Sm8750Policy's answer. Records every report change and every question to Sm8750Policy.
struct KeyRun {
  struct Ask { uint64_t at; uint32_t heldMs; };
  std::vector<std::pair<uint64_t, uint8_t>> reports;   // (ms, report) at each change, a pulse as two entries
  std::vector<Ask> asks;
  Debounce d;
  PowerKey k;
  KeyCombo combo;
  unsigned screenshots = 0;
  bool lit = true;
  uint8_t sent = 0;
  unsigned attempts = 0, reject = 0;
  void send(uint8_t keys, uint64_t t)
  {
    if (++attempts == reject) return;
    sent = keys;
    reports.push_back({t, keys});
  }
  bool policyThere = true, policyTakes = true;
  uint8_t mask = kKeysAll;
  void sample(uint8_t raw, uint64_t t)
  {
    const ComboStep action = combo.update(d.update(true, raw, t), policyThere && lit, true, t);
    if (action.consumePower) k.reset();
    if (action.screenshot) ++screenshots;
    const uint8_t down = action.keys;
    const bool power = down & kKeyPower;
    const bool hold = k.starts(power) && (mask & kKeyPower) && policyThere;
    uint32_t held = 0;
    const PowerStep step = k.update(power, hold, t, &held);
    const uint8_t report = k.report(down, mask);
    combo.flushVolume(report, [&](uint8_t keys) {
      send(keys, t);
      return sent == keys;
    });
    if (step == PowerStep::ask) {
      asks.push_back({t, held});
      if (!policyTakes) {
        reports.push_back({t, uint8_t(report | kKeyPower)});
        reports.push_back({t, report});
        sent = report;
      }
    }
    if (report != sent) send(report, t);
  }
  // raw: the power key down from `from` for `length` ms (plus `other` held throughout), sampled every 10 ms until `until`
  void press(uint64_t from, uint64_t length, uint64_t until, uint8_t other = 0, uint64_t start = 0)
  {
    for (uint64_t t = start; t < until; t += kPollMs) sample(uint8_t(other | (t >= from && t < from + length ? kKeyPower : 0)), t);
  }
};

static void testPowerKey()
{
  {   // no Sm8750Policy: reported as it happens (as before), nobody asked
    KeyRun r;
    r.policyThere = false;
    r.press(1000, 300, 3000);
    CHECK(r.asks.empty());
    CHECK(r.reports.size() == 2 && r.reports[0].second == kKeyPower && r.reports[1].second == 0);
    CHECK(r.reports[0].first >= 1000 + kDebounceMs && r.reports[0].first <= 1000 + kDebounceMs + kPollMs);
    CHECK(r.reports[1].first >= 1300 + kDebounceMs && r.reports[1].first <= 1300 + kDebounceMs + kPollMs);
  }
  {   // Sm8750Policy takes a short press: nothing reaches macOS; asked once, on the release, with the press's length
    KeyRun r;
    r.press(1000, 300, 3000);
    CHECK(r.reports.empty());
    CHECK(r.asks.size() == 1 && r.asks[0].heldMs >= 290 && r.asks[0].heldMs <= 310);
    CHECK(r.asks[0].at >= 1300 + kDebounceMs && r.asks[0].at <= 1300 + kDebounceMs + kPollMs);
    CHECK(r.k.shortPresses() == 1 && r.k.longPresses() == 0 && !r.k.reported());
  }
  {   // Sm8750Policy does not take it (level 1, no system sleep, powerkey=0): the Power usage down and up at the release
    KeyRun r;
    r.policyTakes = false;
    r.press(1000, 200, 3000);
    CHECK(r.asks.size() == 1);
    CHECK(r.reports.size() == 2 && r.reports[0].second == kKeyPower && r.reports[1].second == 0 && r.reports[0].first == r.asks[0].at &&
          r.reports[1].first == r.asks[0].at);
  }
  {   // a long press: down at 1.5 s, up at the release; Sm8750Policy is not asked
    KeyRun r;
    r.press(1000, 2500, 5000);
    CHECK(r.asks.empty());
    CHECK(r.reports.size() == 2 && r.reports[0].second == kKeyPower && r.reports[1].second == 0);
    const uint64_t pressed = r.reports[0].first - kLongPressMs;   // the debounced press
    CHECK(pressed >= 1000 + kDebounceMs && pressed <= 1000 + kDebounceMs + kPollMs);
    CHECK(r.reports[1].first >= 3500 + kDebounceMs && r.reports[1].first <= 3500 + kDebounceMs + kPollMs);
    CHECK(r.k.longPresses() == 1 && r.k.shortPresses() == 0);
  }
  {   // the threshold: 1490 ms debounced is short; a press seen down 1500 ms after its debounced start is long
    KeyRun s;
    s.press(1000, 1490, 4000);
    CHECK(s.asks.size() == 1 && s.asks[0].heldMs == 1490 && s.reports.empty());
    KeyRun l;
    l.press(1000, 1510, 4000);
    CHECK(l.asks.empty() && l.reports.size() == 2);
  }
  {   // the other keys pass while the power key is held back; a volume key held with it stays reported
    KeyRun r;
    for (uint64_t t = 0; t < 4000; t += kPollMs)
      r.sample(uint8_t((t >= 500 && t < 3000 ? kKeyVolumeUp : 0) | (t >= 1000 && t < 1400 ? kKeyPower : 0)), t);
    CHECK(r.asks.size() == 1);
    CHECK(r.reports.size() == 2 && r.reports[0].second == kKeyVolumeUp && r.reports[1].second == 0);
  }
  {   // the power key masked out of the report: never held back, never reported, never asked
    KeyRun r;
    r.mask = kKeyVolumeUp | kKeyVolumeDown;
    r.press(1000, 300, 3000);
    CHECK(r.asks.empty() && r.reports.empty());
  }
  {   // Sm8750Policy appears during a press that started reported: it stays reported until its release
    KeyRun r;
    r.policyThere = false;
    for (uint64_t t = 0; t < 3000; t += kPollMs) {
      if (t == 1100) r.policyThere = true;
      r.sample(t >= 1000 && t < 1500 ? kKeyPower : 0, t);
    }
    CHECK(r.asks.empty() && r.reports.size() == 2);
    r.press(3500, 200, 5000, 0, 3000);   // the next press is held back
    CHECK(r.asks.size() == 1 && r.reports.size() == 2);
  }
  {   // a system sleep during a long press (reported down): after the wake the filter and the key are reset; the key read up
      // gives the release at once; a key still down after the wake is reported only after it has been up once
    KeyRun r;
    r.press(1000, 3000, 2800);   // long press reported at ~2540 ms, still down at 2800
    CHECK(r.reports.size() == 1 && r.reports[0].second == kKeyPower);
    r.d = Debounce();
    r.k.reset();
    r.press(0, 0, 3200, 0, 2800);   // after the wake: up
    CHECK(r.reports.size() == 2 && r.reports[1].second == 0 && r.reports[1].first == 2800);
    KeyRun h;
    h.press(1000, 3000, 2800);
    h.d = Debounce();
    h.k.reset();
    for (uint64_t t = 2800; t < 5000; t += kPollMs) h.sample(kKeyPower, t);   // held through the wake: not reported, not asked
    CHECK(h.asks.empty() && h.reports.size() == 2 && h.reports[1].second == 0);
    for (uint64_t t = 5000; t < 6000; t += kPollMs) h.sample(0, t);
    CHECK(h.asks.empty() && h.reports.size() == 2);
    h.press(6000, 200, 7000, 0, 6000);   // the next real press goes to Sm8750Policy
    CHECK(h.asks.size() == 1);
  }
}

// A HID 1.11 short-item walk of the buttons descriptor: the input bits in order with their (page, usage).
static void testDescriptor()
{
  struct Field { uint32_t page, usage; bool constant; };
  std::vector<Field> bits;
  std::vector<uint32_t> usages;
  uint32_t page = 0, size = 0, count = 0, depth = 0, appPage = 0, appUsage = 0;
  const uint8_t *p = kButtonsDescriptor, *end = p + sizeof kButtonsDescriptor;
  while (p < end) {
    const uint8_t prefix = *p++;
    const unsigned n = (prefix & 3) == 3 ? 4 : prefix & 3;
    CHECK(p + n <= end);
    uint32_t value = 0;
    for (unsigned i = 0; i < n; ++i) value |= uint32_t(p[i]) << (8 * i);
    p += n;
    switch (prefix & 0xfc) {
    case 0x04: page = value; break;
    case 0x74: size = value; break;
    case 0x94: count = value; break;
    case 0x08: usages.push_back(value); break;
    case 0xa0:
      if (!depth) { appPage = page; appUsage = usages.empty() ? 0 : usages[0]; CHECK(value == 1); }
      ++depth;
      usages.clear();
      break;
    case 0xc0: CHECK(depth > 0); --depth; break;
    case 0x80:
      for (uint32_t i = 0; i < size * count; ++i)
        bits.push_back({page, (value & 1) || usages.empty() ? 0 : usages[i < usages.size() ? i : usages.size() - 1], (value & 1) != 0});
      usages.clear();
      break;
    case 0x14: case 0x24: break;   // logical minimum/maximum
    default: std::printf("FAIL: unexpected item %02x\n", prefix); ++failures;
    }
  }
  CHECK(depth == 0);
  CHECK(appPage == deviceInfo(Kind::buttons).usagePage && appUsage == deviceInfo(Kind::buttons).usage);
  CHECK(bits.size() == 8 * kButtonsReportBytes);
  auto bitOf = [&](uint8_t key) { unsigned i = 0; while (!((key >> i) & 1)) ++i; return bits[i]; };
  CHECK(!bitOf(kKeyPower).constant && bitOf(kKeyPower).page == 0x0c && bitOf(kKeyPower).usage == 0x30);
  CHECK(!bitOf(kKeyVolumeUp).constant && bitOf(kKeyVolumeUp).usage == 0xe9);
  CHECK(!bitOf(kKeyVolumeDown).constant && bitOf(kKeyVolumeDown).usage == 0xea);
  for (unsigned i = 3; i < bits.size(); ++i) CHECK(bits[i].constant);
  CHECK(deviceInfo(Kind::buttons).descriptor == kButtonsDescriptor && deviceInfo(Kind::buttons).descriptorBytes == sizeof kButtonsDescriptor);
}

static void testScreenshot()
{
  CHECK(decodeKeys(0xc0, 1) == kScreenshotKeys);
  for (auto first : {kKeyPower, kKeyVolumeDown}) {
    for (auto last : {kKeyPower, kKeyVolumeDown}) {
      for (unsigned gap : {0u, 10u, 140u, 150u, 160u}) {
        KeyRun r;
        for (unsigned t = 0; t < 900; t += kPollMs) {
          r.sample(t < 100 ? 0 : t < 100 + gap ? first : t < 400 ? kScreenshotKeys : t < 700 ? last : 0, t);
          CHECK(r.screenshots == unsigned(gap <= 150 && t >= 440));
        }
        CHECK(r.asks.size() == unsigned(gap > 150));
        CHECK(r.reports.size() == (gap > 150 ? 2u : 0u));
      }
    }
  }
  KeyCombo faulty;
  faulty.update(kScreenshotKeys, true, true, 10);
  const ComboStep lost = faulty.update(0, true, false, 100);
  CHECK(lost.consumePower && !lost.screenshot && !lost.keys);
  KeyRun tap, other, sleep, absent, held;
  sleep.lit = false;
  absent.policyThere = false;
  for (unsigned t = 0; t < 2200; t += kPollMs) {
    uint8_t keys = t >= 100 && t < 200 ? kScreenshotKeys : 0;
    tap.sample(keys & kKeyVolumeDown, t);
    other.sample(keys ? kKeyPower | kKeyVolumeUp : 0, t);
    sleep.sample(keys, t);
    absent.sample(keys, t);
    held.sample(t >= 100 && t < 1900 ? kScreenshotKeys : 0, t);
  }
  CHECK(!tap.screenshots && tap.reports.size() == 2 && tap.reports[0].first == 240 && tap.reports[0].second == kKeyVolumeDown);
  CHECK(!other.screenshots && other.reports.size() == 2 && other.reports[0].first == 140 && other.asks.size() == 1);
  CHECK(!sleep.screenshots && sleep.asks.size() == 1);
  CHECK(!absent.screenshots && absent.reports.size() == 2 && absent.reports[0].second == kScreenshotKeys);
  CHECK(!held.screenshots && held.asks.empty() && held.reports.size() == 2 && held.reports[0].first == 1640);
}

static void testVolumeRetry()
{
  for (unsigned edge : {1u, 2u}) {
    KeyRun r;
    r.reject = edge;
    for (unsigned t = 0; t < 600; t += kPollMs)
      r.sample(t >= 100 && t < 200 ? kKeyVolumeDown : 0, t);
    std::printf("Rejected edge %u: %zu accepted reports\n", edge, r.reports.size());
    CHECK(r.reports.size() == 2 && r.reports[0].second == kKeyVolumeDown && !r.reports[1].second);
    CHECK(r.reports.size() == 2 && r.reports[0].first == (edge == 1 ? 250u : 240u) && r.reports[1].first == 250);
    for (unsigned t = 600; t < 1000; t += kPollMs)
      r.sample(t >= 700 && t < 800 ? kKeyVolumeDown : 0, t);
    CHECK(r.reports.size() == 4 && r.reports[2].second == kKeyVolumeDown && !r.reports[3].second);
    CHECK(r.attempts == 5 && !r.screenshots && r.asks.empty());
  }
}

int main()
{
  testVolumeRetry();
  testScreenshot();
  testSpmi();
  testDecode();
  testDebounce();
  testWaits();
  testPowerKey();
  testDescriptor();
  if (failures) {
    std::printf("buttons_host: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("buttons_host: all passed\n");
  return 0;
}
