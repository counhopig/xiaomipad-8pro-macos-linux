// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic type-29 fixtures. No captured data or device calibration.
#include "StylusSolver.h"
#include <array>
#include <cassert>
#include <cstdio>

using namespace pianotouch;
using namespace pianotouch::stylus;
using namespace nt36532e::stylus;

static std::array<uint8_t, 5160> packet;
static SolverScratch scratch;
static StylusSolution result;

static void put(size_t offset, uint32_t value, unsigned bytes = 2)
{
  for (unsigned i = 0; i < bytes; ++i) packet[offset + i] = uint8_t(value >> (8 * i));
}

static void checksum(size_t header, size_t end)
{
  uint32_t sum = 0;
  for (size_t i = 20; i < end; i += 2) sum += le16(packet.data() + i);
  const uint32_t words = (end - 20) / 4;
  put(header + 4, 0u - sum);
  put(header + 8, words, 4);
  put(header + 12, ~(0u - sum));
  put(header + 16, ~words, 4);
}

static void reset(int32_t baseline = 0)
{
  packet.fill(0);
  packet[0] = 0xa5;
  packet[48] = 60;
  packet[49] = 40;
  packet[56] = 29;
  packet[71] = 12;
  packet[72] = 40;
  packet[73] = 60;
  packet[74] = 8;
  packet[75] = 1;
  put(76, 1200);
  for (size_t i = 100; i < 3940; i += 2) put(i, baseline);
}

static void peak(bool ring, unsigned x, unsigned y, int32_t amplitude = 1016)
{
  assert(x < 40 && y < 60);
  put((ring ? 2020 : 100) + 2 * (11 * 40 + x), amplitude);
  put((ring ? 2980 : 1060) + 2 * (8 * y + 7), amplitude);
}

static bool solve(SolverConfig cfg = {})
{
  checksum(3940, 3940);
  checksum(0, packet.size());
  StylusFrameInfo info;
  assert(parseStylusFrame(packet.data(), packet.size(), info));
  const bool ok = solveStylus({packet.data(), packet.size()}, cfg, scratch, result);
  assert(result.pen.valid == ok);
  return ok;
}

static void baseline()
{
  for (int32_t level : {0, -1, -32768, 32767, 17}) {
    reset(level);
    assert(!solve());
  }
  uint32_t seed = 1;
  PenFusion fusion(20);
  for (unsigned frame = 0; frame < 100; ++frame) {
    reset();
    for (size_t i = 100; i < 3940; i += 2) {
      seed = seed * 1664525 + 1013904223;
      put(i, int32_t(seed >> 27) - 16);
    }
    assert(!solve());
    assert(fusion.matrixFrame(frame, result.pen).reportCount == 0);
    assert(fusion.forwardTouches(1));
  }
}

static void grid()
{
  for (unsigned x : {0u, 1u, 2u}) {
    for (unsigned y : {0u, 1u, 2u}) {
      reset();
      for (bool ring : {false, true}) {
        peak(ring, 39 * x / 2, 59 * y / 2);
        peak(ring, (39 * x + 1) / 2, (59 * y + 1) / 2);
      }
      assert(solve());
      assert(result.tip.xQ8 == int32_t(x * 3199 * 128));
      assert(result.tip.yQ8 == int32_t(y * 2135 * 128));
      assert(result.ring.xQ8 == result.tip.xQ8 && result.ring.yQ8 == result.tip.yQ8);
      assert(result.pen.point.x == int32_t((3199 * x + 1) / 2));
      assert(result.pen.point.y == int32_t((2135 * y + 1) / 2));
      assert(result.tip.snrQ8 == 1000 * 256 && result.ring.energy == 2000u + 1000u * ((x == 1) + (y == 1)));
      assert(!result.pen.tiltX && !result.pen.tiltY);
    }
  }
}

static void tilt()
{
  for (int dx : {-1, 1}) {
    for (int dy : {-1, 1}) {
      reset();
      peak(false, 20, 30);
      peak(true, 20 + dx, 30 + dy);
      assert(solve());
      assert(result.pen.tiltX == dx * 10 && result.pen.tiltY == dy * 5);
      assert(result.tiltXQ8 * dx > 2623 && result.tiltXQ8 * dx < 2626);
      assert(result.tiltYQ8 * dy > 1156 && result.tiltYQ8 * dy < 1160);
    }
  }
  reset();
  peak(false, 0, 59, -32768);
  peak(true, 39, 0, -32768);
  assert(!solve());
  SolverConfig cfg;
  cfg.negative = true;
  cfg.degreesPerPixelQ8 = 65535;
  assert(solve(cfg));
  assert(result.pen.tiltX == 60 && result.pen.tiltY == -60);
  cfg.swapXY = true;
  assert(solve(cfg));
  assert(result.pen.point.x == 3199 && result.pen.point.y == 0);
  cfg.flipX = cfg.flipY = true;
  assert(solve(cfg));
  assert(result.pen.point.x == 0 && result.pen.point.y == 2135);
  assert(result.pen.tiltX == 60 && result.pen.tiltY == -60);
}

static void extremes()
{
  reset();
  peak(false, 39, 59, 32767);
  assert(!solve());  // no ring
  peak(true, 39, 59, 32767);
  assert(solve());
  assert(result.tip.energy == 2 * (32767 - 16));
  peak(false, 0, 0, 20000);
  assert(solve() && result.pen.point.x == 3199 && result.pen.point.y == 2135);
  peak(false, 0, 0, 32767);
  assert(!solve());
  assert(!result.pen.valid && !result.tip.energy);
  reset();
  peak(false, 10, 10);
  peak(true, 11, 11);
  assert(solve());
  const auto *data = packet.data();
  for (size_t len = 0; len < packet.size(); ++len)
    assert(!solveStylus({data, len}, {}, scratch, result) && !result.pen.valid);
  assert(!solveStylus({nullptr, packet.size()}, {}, scratch, result));
  packet[100] ^= 1;
  assert(!solveStylus({data, packet.size()}, {}, scratch, result));
  checksum(0, packet.size());
  assert(!solveStylus({data, packet.size()}, {}, scratch, result));
}

int main()
{
  baseline();
  grid();
  tilt();
  extremes();
  std::puts("stylus_solver_host: passed");
}
