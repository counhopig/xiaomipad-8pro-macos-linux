// SPDX-License-Identifier: BSD-2-Clause-Patent
// The root port receives both endpoint MSI and direct ring writes. Coalesce data
// until the ladder sleeps, but leave BHI and both MHI event rings deliverable.
#pragma once
#include <stdint.h>
#include "WifiHw.h"
#include "WifiPbl.h"

namespace sm8750wifi {

// The RC enable bits are a prerequisite, not evidence of the endpoint's width.
// Reuse the legacy programmer for both layouts. Change only its final enable
// write, with base data zero (aligned for 16). Never settle on 2/4/8 vectors.
template <class Read, class Write>
inline unsigned negotiateMsi(MsiSetup &m, Read rd, Write wr, uint32_t cap, uint64_t address, uint32_t receive)
{
  if (!(receive & 1u)) {
    renew(m);
    m.why = "root port cannot receive vector zero";
    return 0;
  }
  bool requested = false;
  auto program = [&](uint32_t off, uint32_t value) {
    const uint32_t ctl = value >> 16;
    const unsigned mmc = (ctl & kMsiCtlMmcMask) >> 1;
    if (off == cap && (ctl & kMsiCtlEnable) && (mmc == 4 || mmc == 5) &&
        (receive & kMsiReceive16) == kMsiReceive16) {
      requested = true;
      value |= kMsiCtlMme16 << 16;
    }
    wr(off, value);
  };
  const bool on = msiEnable(m, rd, program, cap, address, kMsiVectorMhi);
  if (requested && on && (m.ctl & kMsiCtlMmeMask) == kMsiCtlMme16) return kMsiVectorsWanted;
  if (requested) msiEnable(m, rd, wr, cap, address, kMsiVectorMhi);
  if (m.enabled && !(m.ctl & kMsiCtlMmeMask)) return 1;
  if (m.ctl & (kMsiCtlEnable | kMsiCtlMmeMask)) {
    wr(cap, rd(cap) & ~(kMsiCtlEnable << 16));
    m.enabled = false;
    m.why = "MSI readback mismatch";
  }
  return 0;
}

// `io` is {read(off), write(off, value)} on the root port's DBI space. The owner serializes the calls: the interrupt handler
// runs on another CPU than the ladder's thread, and no register may be touched once the controller has lost its power.
struct MsiReceiver {
  bool open = false, masked = false;
  uint64_t taken = 0, takenMhi = 0, takenCe = 0, takenDp = 0;

  // `address`: where the endpoint is told to write its MSIs. The receiver keeps such a write from the bus.
  template <class Io>
  uint32_t start(const Io &io, uint64_t address)
  {
    io.write(kDbiMsiMask, ~0u);
    io.write(kDbiMsiAddrLo, uint32_t(address));
    io.write(kDbiMsiAddrHi, uint32_t(address >> 32));
    io.write(kDbiMsiStatus, ~0u);
    io.write(kDbiMsiEnable, ~0u);
    io.write(kDbiMsiMask, 0);
    masked = false;
    open = true;
    return io.read(kDbiMsiEnable);
  }
  template <class Io>
  void stop(const Io &io)
  {
    if (!open) return;
    open = false;
    io.write(kDbiMsiMask, ~0u);
    io.write(kDbiMsiEnable, 0);
    io.write(kDbiMsiStatus, ~0u);
    (void)io.read(kDbiMsiMask);   // the line is down before the owner goes on to the power
  }
  // From the handler: the vectors that had latched, 0 when the line was not the receiver's.
  template <class Io>
  uint32_t take(const Io &io)
  {
    if (!open) return 0;
    const uint32_t vectors = io.read(kDbiMsiStatus) & (masked ? kMsiMaskMhi : ~0u);
    if (!vectors) return 0;
    if (vectors & ~kMsiMaskMhi) {
      masked = true;
      io.write(kDbiMsiMask, ~kMsiMaskMhi);
    }
    io.write(kDbiMsiStatus, vectors);
    (void)io.read(kDbiMsiMask);   // a level line: down before the end of the interrupt
    __atomic_fetch_add(&taken, 1u, __ATOMIC_RELAXED);
    if (vectors & kMsiMaskMhi) __atomic_fetch_add(&takenMhi, 1u, __ATOMIC_RELAXED);
    if (vectors & kMsiMaskCe) __atomic_fetch_add(&takenCe, 1u, __ATOMIC_RELAXED);
    if (vectors & kMsiMaskDp) __atomic_fetch_add(&takenDp, 1u, __ATOMIC_RELAXED);
    return vectors;
  }
  uint64_t takenCount() const { return __atomic_load_n(&taken, __ATOMIC_RELAXED); }
  uint64_t takenMhiCount() const { return __atomic_load_n(&takenMhi, __ATOMIC_RELAXED); }
  uint64_t takenCeCount() const { return __atomic_load_n(&takenCe, __ATOMIC_RELAXED); }
  uint64_t takenDpCount() const { return __atomic_load_n(&takenDp, __ATOMIC_RELAXED); }
  // The rings are empty and the thread is about to sleep.
  template <class Io>
  void arm(const Io &io)
  {
    if (!open || !masked) return;
    masked = false;
    io.write(kDbiMsiMask, 0);
  }
};

// The longest sleep: the clock of everything counted in seconds (scan periods, join timeouts), and the most a lost interrupt
// can hold a frame back, about the first timeout of a TCP connection (RFC 6298 section 2: 1 s).
constexpr uint32_t kSleepMaxMs = 1000;
// The longest sleep after an interrupt was lost, until one comes again: the receive ring's 2048 entries hold 12 ms at 2 Gbit/s.
constexpr uint32_t kSleepLostMs = 10;
// A ring's interrupt waits at most 4 ms (kCeStatusIrqUs): a shorter sleep says nothing about a lost one.
constexpr uint32_t kSleepJudgedMs = 5;

enum class Slept : uint8_t { no, interrupt, kick, clock, lost };   // what ended the sleep; lost: the clock, with entries nobody announced

struct SleepWatch {
  uint32_t lost = 0, inARow = 0;   // interrupts lost since the boot, and since the last one that came
  uint64_t taken = 0;              // the receiver's count as the last sleep ended

  uint32_t longest() const { return inARow ? kSleepLostMs : kSleepMaxMs; }
};

// The ladder's thread's sleep after a turn, `ms` at most, unless there is something for another turn. `port`:
//   kicked()      an interrupt or another thread came since the turn began
//   entries()     a ring has something for the next turn
//   arm()         the receiver may interrupt again
//   wait(ms)      sleeps until kicked() or the time is up; true when kicked
//   live()        the interrupt's line is attached and on
//   interrupts()  the receiver's count
template <class Port>
inline Slept sleepForWork(SleepWatch &watch, const Port &port, uint32_t ms)
{
  if (port.kicked() || port.entries()) return Slept::no;
  port.arm();
  if (port.entries()) return Slept::no;   // written while the receiver was masked
  const uint32_t longest = port.live() ? watch.longest() : kSleepLostMs;
  if (ms > longest) ms = longest;
  const bool kicked = port.wait(ms);
  const uint64_t taken = port.interrupts();
  const bool interrupted = taken != watch.taken;
  watch.taken = taken;
  if (interrupted) watch.inARow = 0;
  if (interrupted) return Slept::interrupt;
  if (kicked) return Slept::kick;
  if (ms < kSleepJudgedMs || !port.entries()) return Slept::clock;
  ++watch.lost;
  ++watch.inARow;
  return Slept::lost;
}

}  // namespace sm8750wifi
