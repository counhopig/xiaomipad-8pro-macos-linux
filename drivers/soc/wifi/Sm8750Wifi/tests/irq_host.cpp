// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of WifiIrq.h: the MSI receiver against a model of the DesignWare iMSI-RX and its level line, and the ladder's
// thread's sleep against a chip that writes a ring and then its MSI, from another thread.
#include "WifiIrq.h"
#include "WifiPbl.h"
#include "WifiDeferLog.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <thread>

using namespace sm8750wifi;
static unsigned failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

constexpr uint64_t kPage = 0x120c01000ull;

struct Controller {
  bool powered = true;
  uint32_t lo = 0, hi = 0, enable = 0, mask = 0, status = 0;
  mutable unsigned accesses = 0, unpowered = 0;
  unsigned toMemory = 0;

  uint32_t read(uint32_t off) const
  {
    ++accesses;
    if (!powered) ++unpowered;
    switch (off) {
    case kDbiMsiAddrLo: return lo;
    case kDbiMsiAddrHi: return hi;
    case kDbiMsiEnable: return enable;
    case kDbiMsiMask: return mask;
    case kDbiMsiStatus: return status;
    }
    CHECK(!"a register that is not the receiver's");
    return 0;
  }
  void write(uint32_t off, uint32_t v)
  {
    ++accesses;
    if (!powered) ++unpowered;
    switch (off) {
    case kDbiMsiAddrLo: lo = v; return;
    case kDbiMsiAddrHi: hi = v; return;
    case kDbiMsiEnable: enable = v; return;
    case kDbiMsiMask: mask = v; return;
    case kDbiMsiStatus: status &= ~v; return;
    }
    CHECK(!"a register that is not the receiver's");
  }
  void msi(uint64_t address, uint32_t vector)
  {
    if (address != (uint64_t(hi) << 32 | lo) || !(enable & 1u << vector)) ++toMemory;
    else status |= 1u << vector;
  }
  bool line() const { return (status & enable & ~mask) != 0; }
};
struct Io {
  Controller &c;
  uint32_t read(uint32_t off) const { return c.read(off); }
  void write(uint32_t off, uint32_t v) const { c.write(off, v); }
};

static void receiver()
{
  Controller c;
  const Io io{c};
  c.status = 1u << 9;   // left by the boot loader
  c.mask = ~0u;
  MsiReceiver r;
  CHECK(!r.take(io) && c.accesses == 0);   // closed: a stray entry reads nothing
  r.start(io, kPage);
  CHECK(r.open && !c.line());

  c.msi(kPage, kMsiVectorDp);
  CHECK(c.line() && !c.toMemory);
  CHECK(r.take(io) == 1u << kMsiVectorDp && !c.line());
  CHECK(!r.take(io) && r.taken == 1);      // the line's last level seen again: nothing latched, nothing counted
  // a flood while the thread is at work: no further interrupt, and one as soon as it is done
  for (unsigned i = 0; i < 1000; ++i) {
    c.msi(kPage, i % 2 ? kMsiVectorDp : kMsiVectorCe);
    CHECK(!c.line());
  }
  r.arm(io);
  CHECK(c.line());
  CHECK(r.take(io) == (1u << kMsiVectorDp | 1u << kMsiVectorCe) && !c.line());
  CHECK(r.taken == 2 && r.takenDp == 2 && r.takenCe == 1 && r.takenMhi == 0);
  r.arm(io);
  CHECK(!c.line());
  const unsigned before = c.accesses;
  r.arm(io);
  CHECK(c.accesses == before);             // no interrupt since: a sleep costs no register access
  for (uint32_t vector : {0u, 1u, 2u}) {   // BHI and MHI's two event rings
    c.msi(kPage, vector);
    CHECK(r.take(io) == 1u << vector);
    r.arm(io);
  }
  CHECK(r.takenMhi == 3 && r.takenCe == 1);

  // the radio goes off with an MSI on its way: the line is down, and nothing touches the controller any more
  c.msi(kPage, kMsiVectorCe);
  r.stop(io);
  CHECK(!r.open && !c.line());
  c.powered = false;
  r.arm(io);
  r.stop(io);
  CHECK(!r.take(io) && c.unpowered == 0);
  // and comes back, at another address, with whatever the controller held
  c = Controller{};
  c.status = ~0u;
  r.start(io, kPage + 0x1000);
  CHECK(!c.line());
  c.msi(kPage + 0x1000, kMsiVectorMhi);
  CHECK(c.line() && r.take(io) == 1u);
}

// The sleep, call by call.
struct Script {
  bool wasKicked = false, onLine = true, kick = false;
  uint64_t count = 0;
  std::function<bool()> ring = [] { return false; };
  mutable unsigned armed = 0, waited = 0;
  mutable uint32_t waitedMs = 0;
  bool kicked() const { return wasKicked; }
  bool entries() const { return ring(); }
  void arm() const { ++armed; }
  bool wait(uint32_t ms) const { return ++waited, waitedMs = ms, kick; }
  bool live() const { return onLine; }
  uint64_t interrupts() const { return count; }
};

static void sleep()
{
  SleepWatch w;
  Script p;
  p.wasKicked = true;
  CHECK(sleepForWork(w, p, 1000) == Slept::no && !p.waited && !p.armed);   // the receiver stays masked: another turn comes
  p.wasKicked = false;
  p.ring = [] { return true; };
  CHECK(sleepForWork(w, p, 1000) == Slept::no && !p.waited && !p.armed);
  p.ring = [&] { return p.armed != 0; };                                  // written while the receiver was masked
  CHECK(sleepForWork(w, p, 1000) == Slept::no && !p.waited && p.armed == 1);
  p.ring = [] { return false; };
  CHECK(sleepForWork(w, p, ~0u) == Slept::clock && p.waitedMs == kSleepMaxMs && !w.lost);
  CHECK(sleepForWork(w, p, 2) == Slept::clock && p.waitedMs == 2);
  p.kick = true;
  CHECK(sleepForWork(w, p, 1000) == Slept::kick);
  p.count = 1;
  CHECK(sleepForWork(w, p, 1000) == Slept::interrupt);

  // entries that nobody announced: the sleeps get short, and long again with the next interrupt
  p.kick = false;
  p.ring = [&] { return p.waited % 2 == 0; };   // empty before the sleep, not after it
  p.waited = 1;
  CHECK(sleepForWork(w, p, 1000) == Slept::lost && w.lost == 1);
  p.waited = 1;
  CHECK(sleepForWork(w, p, 1000) == Slept::lost && p.waitedMs == kSleepLostMs && w.inARow == 2);
  p.waited = 1;
  CHECK(sleepForWork(w, p, 2) == Slept::clock && w.lost == 2);            // too short to say
  p.ring = [] { return false; };
  p.count = 2;
  CHECK(sleepForWork(w, p, 1000) == Slept::interrupt && !w.inARow);
  CHECK(sleepForWork(w, p, 1000) == Slept::clock && p.waitedMs == kSleepMaxMs && w.lost == 2);
  p.onLine = false;                                                      // no line at all
  CHECK(sleepForWork(w, p, 1000) == Slept::clock && p.waitedMs == kSleepLostMs);
}

// A chip and the thread, for real: every entry is taken, by interrupts alone (a wait never runs out).
static void ladder()
{
  Controller c;
  const Io io{c};
  MsiReceiver r;
  std::mutex irq, m;
  std::condition_variable cv;
  std::atomic<uint32_t> head{0};
  uint32_t gen = 0;
  uint32_t tail = 0;
  r.start(io, kPage);
  auto interrupt = [&] {   // under irq
    if (!c.line()) return;
    if (!r.take(io)) return;
    std::lock_guard g(m);
    ++gen;
    cv.notify_all();
  };
  constexpr uint32_t kEntries = 200000;
  std::thread chip([&] {
    for (uint32_t i = 0; i < kEntries; ++i) {
      head.store(i + 1, std::memory_order_release);
      {
        std::lock_guard g(irq);
        c.msi(kPage, kMsiVectorDp);
        interrupt();
      }
      if (i % 500 == 0) std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
  });
  struct Port {
    uint32_t seen;
    std::function<bool()> ring;
    std::function<void()> unmask;
    std::mutex &m;
    std::condition_variable &cv;
    uint32_t &gen;
    MsiReceiver &r;
    std::mutex &irq;
    bool kicked() const { std::lock_guard g(m); return gen != seen; }
    bool entries() const { return ring(); }
    void arm() const { unmask(); }
    bool wait(uint32_t) const
    {
      std::unique_lock g(m);
      return cv.wait_for(g, std::chrono::seconds(5), [&] { return gen != seen; });
    }
    bool live() const { return true; }
    uint64_t interrupts() const { std::lock_guard g(irq); return r.taken; }
  };
  SleepWatch w;
  unsigned sleeps = 0, clocks = 0;
  while (tail != kEntries) {
    uint32_t seen;
    { std::lock_guard g(m); seen = gen; }
    tail = head.load(std::memory_order_acquire);
    if (tail == kEntries) break;
    const Port port{seen, [&] { return head.load(std::memory_order_acquire) != tail; },
                    [&] { std::lock_guard g(irq); r.arm(io); interrupt(); }, m, cv, gen, r, irq};
    const Slept slept = sleepForWork(w, port, kSleepMaxMs);
    sleeps += slept != Slept::no;
    clocks += slept == Slept::clock || slept == Slept::lost;
  }
  chip.join();
  CHECK(tail == kEntries && !clocks && !w.lost && !c.toMemory);
  CHECK(sleeps > 0 && r.taken < kEntries / 10);   // a burst costs one interrupt, not one an entry
}

static void deferLogIsolation()
{
  struct FakeWaiter {
    unsigned kicks = 0;
    void kick() { ++kicks; }
  };
  DeferLogCtx<FakeWaiter> run1, run2;
  char buf1[64] = {}, buf2[64] = {};
  run1.buffer = buf1;
  run1.run = 1;
  run1.exited = 0;   // stalled inside console log sink across deferFlush() timeout
  run1.count = 1;

  // Run #2 starts with its own isolated context and buffer while run #1 is still stalled.
  run2.buffer = buf2;
  run2.run = 1;
  run2.exited = 0;
  run2.count = 1;
  run2.work.kick();

  // Run #1 exits late: only run #1's exited flag flips; run #2 stays live and unfreed.
  __atomic_store_n(&run1.exited, 1u, __ATOMIC_RELEASE);
  CHECK(__atomic_load_n(&run1.exited, __ATOMIC_ACQUIRE) == 1u);
  CHECK(__atomic_load_n(&run2.exited, __ATOMIC_ACQUIRE) == 0u);
  CHECK(run1.buffer != run2.buffer && run2.count == 1 && run2.work.kicks == 1);

  // Run #2 exits cleanly.
  __atomic_store_n(&run2.exited, 1u, __ATOMIC_RELEASE);
  CHECK(__atomic_load_n(&run2.exited, __ATOMIC_ACQUIRE) == 1u);
}

// Model the endpoint separately from the root port. A rejected MME can read back
// as a different nonzero width, so falling back must actually reprogram it.
static void negotiation()
{
  auto check = [](unsigned mmc, uint32_t receive, bool reject, unsigned expected, bool wide = true) {
    uint32_t cfg[64] = {};
    constexpr unsigned cap = 0x50;
    cfg[cap / 4] = 5u | ((mmc << 1 | (wide ? kMsiCtl64 : 0u) | kMsiCtlMask) << 16);
    unsigned attempts = 0;
    auto rd = [&](unsigned off) { return cfg[off / 4]; };
    auto wr = [&](unsigned off, uint32_t value) {
      if (off == cap && (value >> 16 & kMsiCtlMmeMask)) {
        ++attempts;
        CHECK((value >> 16 & kMsiCtlMmeMask) == 4u << 4);
        if (reject) value = (value & ~(kMsiCtlMmeMask << 16)) | (2u << 20);
      }
      cfg[off / 4] = value;
    };
    MsiSetup m;
    const uint64_t address = wide ? kPage : 0x1000;
    unsigned vectors = negotiateMsi(m, rd, wr, cap, address, receive);
    CHECK(vectors == expected && m.enabled == (expected != 0));
    if (!expected) { CHECK(m.why && !attempts && !rd(cap + 4)); return; }
    CHECK(attempts == unsigned(expected == 16 || reject));
    CHECK((rd(cap) >> 16 & kMsiCtlMmeMask) == (expected == 16 ? 0x40u : 0u));
    CHECK(m.data == 0 && m.addressLo == uint32_t(address));
  };
  check(4, 0xffff, false, 16);
  check(5, ~0u, false, 16, false);
  check(4, 0xffff, true, 1);
  check(4, 0xff7f, false, 1);
  check(4, 1, false, 1);
  check(4, 0xfffe, false, 0);
  for (unsigned mmc : {0u, 1u, 2u, 3u, 6u, 7u}) check(mmc, ~0u, false, 1);
}

static void storm()
{
  Controller c;
  const Io io{c};
  MsiReceiver r;
  r.start(io, kPage);
  c.msi(kPage, 15);
  CHECK(r.take(io) == (1u << 15) && r.takenDp == 1);
  for (unsigned i = 0; i < 1000; ++i) c.msi(kPage, 7);
  CHECK(!c.line() && !r.take(io));
  for (unsigned vector : {0u, 1u, 2u}) {
    c.msi(kPage, vector);
    CHECK(c.line() && r.take(io) == (1u << vector));
    CHECK(c.status == (1u << 7) && !c.line());
  }
  r.arm(io);
  CHECK(c.line() && r.take(io) == (1u << 7) && r.takenCe == 1);
  r.arm(io);
  c.msi(kPage, 0);
  CHECK(r.take(io) == 1 && !c.mask);
  c.msi(kPage, 2);
  c.msi(kPage, 8);
  CHECK(r.take(io) == 0x104 && !(c.mask & 7u) && (c.mask & 0x100u));
  CHECK(r.takenMhi == 5 && r.takenDp == 2);
}

int main()
{
  negotiation();
  storm();
  receiver();
  sleep();
  ladder();
  deferLogIsolation();
  std::printf("irq_host: %s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
}
