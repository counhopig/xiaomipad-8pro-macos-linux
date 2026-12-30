// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic type-29 fixtures. No captured data or device calibration.
#include "StylusPacket.h"
#include <cassert>
#include <cstdio>

using namespace pianotouch;
using namespace pianotouch::stylus;
using namespace nt36532e::stylus;

using namespace fixture;
static SolverScratch scratch;
static StylusSolution result;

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
        peak(ring, 59 * x / 2, 39 * (2 - y) / 2);
        peak(ring, (59 * x + 1) / 2, (39 * (2 - y) + 1) / 2);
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
  // Default type-29 orientation used even when GPIO100 is unmapped.
  reset();
  peak(false, 10, 5);
  peak(true, 11, 6);
  assert(solve() && result.hasRing);
  assert(result.pen.point.y == 1861 && result.pen.tiltY == -41);
  for (int dx : {-1, 1}) {
    for (int dy : {-1, 1}) {
      reset();
      peak(false, 30, 20);
      peak(true, 30 + dx, 20 - dy);
      assert(solve() && result.hasRing && result.tipDown);
      assert(result.pen.tiltX == dx * 41 && result.pen.tiltY == dy * 41);
      assert(result.tiltXQ8 * dx >= 10409 && result.tiltXQ8 * dx <= 10411);
      assert(result.tiltYQ8 * dy >= 10509 && result.tiltYQ8 * dy <= 10512);
    }
  }
  reset();
  peak(false, 0, 39, -32768);
  peak(true, 59, 0, -32768);
  assert(!solve());
  SolverConfig cfg;
  cfg.negative = true;
  cfg.degreesPerPixelQ8 = 65535;
  assert(solve(cfg) && result.hasRing && !result.pen.tiltX && !result.pen.tiltY);
  cfg.borderTiltMarginPx = 0;
  cfg.flipY = false;
  assert(solve(cfg) && result.pen.tiltX == 60 && result.pen.tiltY == -60);
  cfg.swapXY = true;
  assert(solve(cfg) && result.pen.point.x == 3199 && result.pen.point.y == 0);
  cfg.flipX = cfg.flipY = true;
  assert(solve(cfg) && result.pen.point.x == 0 && result.pen.point.y == 2135);
  assert(result.pen.tiltX == 60 && result.pen.tiltY == -60);
}

static void contactWithoutPosition()
{
  reset();
  assert(!solve() && result.frameValid && result.tipDown && !result.pen.valid);
  packet[80] = 1;
  assert(!solve() && result.frameValid && !result.tipDown && !result.pen.valid);
  // Neither a bad outer checksum nor an invalid inner checksum is a lift.
  packet[100] ^= 1;
  assert(!solveStylus({packet.data(), packet.size()}, {}, scratch, result) && !result.frameValid);
  checksum(0, packet.size());
  assert(!solveStylus({packet.data(), packet.size()}, {}, scratch, result) && !result.frameValid);
}

static void calibration()
{
  // Asymmetric axes, first lanes, no use of the peak fixture helper.
  reset();
  put(100 + 2 * (12 * 39), 1016);
  put(1060 + 2 * 59, 1016);
  packet[80] = 1;
  assert(solve() && !result.hasRing && !result.tipDown);
  assert(result.pen.point.x == 3199 && !result.pen.point.y);
  SolverConfig cfg;
  cfg.flipY = false;
  assert(solve(cfg) && result.pen.point.y == 2135);
  for (unsigned i = 0; i <= 4; ++i) {
    reset();
    peak(false, i, 20);
    peak(true, i + 1, 19);
    assert(solve());
    const int faded = result.tiltXQ8, edge = result.pen.point.x;
    SolverConfig untapered;
    untapered.borderTiltMarginPx = 0;
    assert(solve(untapered) && result.pen.tiltY == 41);
    assert(faded == (edge < 160 ? result.tiltXQ8 * edge / 160 : result.tiltXQ8));
  }
  reset();
  peak(false, 25, 20);
  peak(true, 25, 20);
  peak(true, 29, 24);
  assert(solve() && result.hasRing && result.ring.energy == 4000);
  peak(false, 28, 23);
  assert(!solve());  // tip window is narrower, equal second maximum
  reset(17);
  peak(false, 18, 19, 32);  // 8 lanes: (16+7)/8 < 3
  assert(!solve());
  // Constant unit background in both planes, SNR exactly three.
  reset();
  for (unsigned i = 0; i < 40; ++i) put(100 + 24 * i, 17);
  for (unsigned i = 0; i < 60; ++i) put(1060 + 2 * i, 17);
  peak(false, 25, 16, 17);
  assert(!solve());
  peak(false, 25, 16, 18);
  assert(solve() && result.tip.snrQ8 == 3 * 256);
}

static void extremes()
{
  reset();
  peak(false, 59, 0, 32767);
  assert(solve() && !result.hasRing && !result.pen.tiltX && !result.pen.tiltY);
  peak(true, 59, 0, 32767);
  assert(solve());
  assert(result.tip.energy == 2 * (32767 - 16));
  peak(false, 0, 39, 20000);
  assert(solve() && result.pen.point.x == 3199 && result.pen.point.y == 2135);
  peak(false, 0, 39, 32767);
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
  contactWithoutPosition();
  calibration();
  extremes();
  std::puts("stylus_solver_host: passed");
}
