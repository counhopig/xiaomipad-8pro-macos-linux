// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include "BtBringup.h"
#include "PianoBtUartIrq.h"

using namespace sm8750bt;

static void checkLastValid()
{
  struct Fifo {
    uint32_t status;
    unsigned pops;
  } fifo{};
  Hw hw{};
  hw.ctx = &fifo;
  hw.read = [](void *ctx, unsigned win, uint32_t off) -> uint32_t {
    auto &f = *static_cast<Fifo *>(ctx);
    assert(win == kWinSe);
    if (off == kRxFifoStatus) return f.status;
    if (off == kRxFifo) ++f.pops;
    else assert(off == kSIrqStatus);
    return 0;
  };
  uint8_t raw[4]{};
  Port p{};
  p.hw = &hw;
  p.raw = raw;
  p.rawCap = sizeof raw;
  for (unsigned last = 0; last <= 1; ++last) {
    for (unsigned valid = 0; valid <= 7; ++valid) {
      // Zero denotes a full word and unpackWord caps 5..7 at four bytes.
      const size_t bytes = last && valid && valid < 4 ? valid : 4;
      for (size_t room = 3; room <= 4; ++room) {
        fifo = {1u | (last ? kRxLast : 0u) | (valid << kRxLastValidShift), 0};
        p.rawHave = p.rawCap - room;
        const bool fits = bytes <= room;
        const bool runnable = portFastYield(p, fifo.status, false, false, false, false);
        const size_t taken = portPoll(p);
        assert(runnable == fits);
        assert(fifo.pops == (fits ? 1u : 0u));
        assert(taken == (fits ? bytes : 0));
        assert(p.rawHave == p.rawCap - room + taken);
      }
    }
  }
}

int main()
{
  checkLastValid();
  Port p{};
  p.rawCap = 32768;
  p.rawHave = p.rawCap - 1;
  const auto check = [&](uint32_t status, bool runnable) {
    assert(portFastYield(p, status, false, false, false, false) == runnable);
    assert(rawSnapshotFits(p, decodeRxStatus(status)) == runnable);
  };
  constexpr uint32_t fullWord = 1;
  constexpr uint32_t lastOne = kRxLast | (1u << kRxLastValidShift);
  check(fullWord, false);  // A blocked TTY leaves one free byte. Take the 1 ms fallback.
  check(0, false);
  check(lastOne, false);  // No words even with stale last-byte flags.
  check(1 | lastOne, true);
  check(1 | kRxLast | (2u << kRxLastValidShift), false);
  check(1 | kRxLast, false);  // Zero valid field means four bytes.

  PianoBtWakeGate wake;
  const uint32_t obs = wake.load();
  wake.kick([] {});
  assert(portFastYield(p, fullWord, false, false, false, wake.load() != obs));
  assert(portFastYield(p, fullWord, false, true, false, false));
  assert(portFastYield(p, fullWord, true, false, false, false));
  assert(portFastYield(p, fullWord, false, false, true, false));

  p.rawHave -= 3;  // Reader made enough room for exactly one word.
  check(fullWord, true);
  check(2 | lastOne, false);
  --p.rawHave;
  check(2 | lastOne, true);
  p.rawHave = p.rawCap;
  check(1 | lastOne, false);
  ++p.rawHave;  // Retained park tail.
  check(1 | lastOne, false);
}
