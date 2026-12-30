// SPDX-License-Identifier: BSD-2-Clause-Patent
// NT36532E Type 29. Defaults from the BOE panel and Focus Pen Pro.
// Positions and angles use eight fractional bits. Flips follow permutation.
#ifndef PIANO_TOUCH_STYLUS_SOLVER_H
#define PIANO_TOUCH_STYLUS_SOLVER_H

#include "StylusHidModel.h"

namespace nt36532e::stylus {

struct StylusPayload {
  const uint8_t *data;
  size_t length;
};

struct SolverConfig {
  bool negative = false, swapXY = false, flipX = false, flipY = true;
  uint16_t noiseFloor = 16;
  uint16_t degreesPerPixelQ8 = 192;
  uint16_t borderTiltMarginPx = 160;
};

struct SolverScratch {
  uint32_t projection[60];
};

struct Centroid {
  int32_t xQ8 = 0, yQ8 = 0;
  uint32_t energy = 0;
  uint32_t snrQ8 = 0;
};

struct StylusSolution {
  Centroid tip, ring;
  int32_t tiltXQ8 = 0, tiltYQ8 = 0;
  bool frameValid = false, hasRing = false, tipDown = false;
  pianotouch::stylus::PenPoint pen;
};

namespace detail {
using pianotouch::stylus::kTiltMax;
using pianotouch::stylus::kXMax;
using pianotouch::stylus::kYMax;
using pianotouch::stylus::detail::signedValue;
struct AxisPeak {
  int32_t pixelQ8;
  uint32_t energy, snrQ8;
};

// Four little-endian 480-cell planes. Y is 40 rows by 12 coarse X lanes,
// X is 8 coarse Y rows by 60 columns. A bin sums at most 12 * 32768.
// Even the nine-bin ring moment fits in uint32_t. Scale in int64_t.
inline bool projectPlane(const uint8_t *plane, bool binIsRow, int32_t maximum, bool flip,
                         unsigned halfWin, bool rejectSecondPeak,
                         const SolverConfig &cfg, SolverScratch &scratch, AxisPeak &out)
{
  const unsigned bins = binIsRow ? 40 : 60;
  const unsigned lanes = binIsRow ? 12 : 8;
  auto &profile = scratch.projection;
  unsigned peak = 0;
  for (unsigned i = 0; i < bins; ++i) {
    uint32_t acc = 0;
    for (unsigned j = 0; j < lanes; ++j) {
      const unsigned index = binIsRow ? i * lanes + j : j * bins + i;
      const int32_t raw = int32_t(signedValue(pianotouch::le16(plane + 2 * index), 2));
      const int32_t signal = (cfg.negative ? -raw : raw) - cfg.noiseFloor;
      if (signal > 0) acc += uint32_t(signal);
    }
    profile[i] = acc;
    if (acc > profile[peak]) peak = i;
  }
  if (!profile[peak]) return false;

  uint32_t energy = 0, moment = 0, background = 0, count = 0;
  for (unsigned i = 0; i < bins; ++i) {
    const unsigned dist = i > peak ? i - peak : peak - i;
    if (dist > halfWin) {
      if (rejectSecondPeak && profile[i] * 4 >= profile[peak] * 3) return false;
      background += profile[i];
      ++count;
    } else {
      energy += profile[i];
      moment += profile[i] * i;
    }
  }
  if (!energy || !count) return false;
  const uint32_t noise = (background + count - 1) / count;
  const uint32_t snr = profile[peak] * 256 / (noise ? noise : 1);
  if (snr < 3 * 256) return false;
  const int64_t divisor = int64_t(energy) * (bins - 1);
  const int32_t pixel = int32_t((int64_t(moment) * maximum * 256 + divisor / 2) / divisor);
  out = {flip ? maximum * 256 - pixel : pixel, energy, snr};
  return true;
}

inline bool locate(const uint8_t *planes, unsigned halfWin, bool rejectSecondPeak,
                   const SolverConfig &cfg, SolverScratch &scratch, Centroid &out)
{
  AxisPeak x, y;
  if (!projectPlane(planes + (cfg.swapXY ? 0 : 960), cfg.swapXY, kXMax, cfg.flipX, halfWin, rejectSecondPeak, cfg, scratch, x) ||
      !projectPlane(planes + (cfg.swapXY ? 960 : 0), !cfg.swapXY, kYMax, cfg.flipY, halfWin, rejectSecondPeak, cfg, scratch, y))
    return false;
  out = {x.pixelQ8, y.pixelQ8, x.energy + y.energy, x.snrQ8 < y.snrQ8 ? x.snrQ8 : y.snrQ8};
  return true;
}

inline int32_t tiltQ8(int32_t deltaQ8, uint16_t gainQ8)
{
  return pianotouch::stylus::clampRange(int32_t(int64_t(deltaQ8) * gainQ8 / 256), -kTiltMax * 256, kTiltMax * 256);
}

inline int32_t taperAxisTilt(int32_t tilt, int32_t posPx, int32_t maxPx, uint16_t margin)
{
  if (!margin) return tilt;
  int32_t edge = posPx < (maxPx - posPx) ? posPx : (maxPx - posPx);
  if (edge < 0) edge = 0;
  if (edge >= int32_t(margin)) return tilt;
  return int32_t(int64_t(tilt) * edge / margin);
}

inline int32_t roundQ8(int32_t value)
{
  return (value + (value < 0 ? -128 : 128)) / 256;
}
}  // namespace detail

inline bool solveStylus(StylusPayload payload, const SolverConfig &cfg, SolverScratch &scratch, StylusSolution &out)
{
  using pianotouch::stylus::kStylusTrailerOffset;
  using pianotouch::stylus::StylusFrameInfo;
  static_assert(100 + 4 * 960 == kStylusTrailerOffset);
  out = {};
  StylusFrameInfo info;
  if (!parseStylusFrame(payload.data, payload.length, info)) return false;
  out.frameValid = true;
  out.tipDown = info.rawDistance == 0;  // contact survives a failed position solve
  Centroid tip, ring;
  if (!detail::locate(payload.data + 100, 2, true, cfg, scratch, tip)) return false;
  out.tip = tip;
  const int32_t tx = detail::roundQ8(tip.xQ8);
  const int32_t ty = detail::roundQ8(tip.yQ8);
  // A clipped or weak ring can lose tilt without losing a valid tip.
  if (detail::locate(payload.data + 2020, 4, false, cfg, scratch, ring)) {
    out.ring = ring;
    out.hasRing = true;
    int32_t ax = detail::tiltQ8(ring.xQ8 - tip.xQ8, cfg.degreesPerPixelQ8);
    int32_t ay = detail::tiltQ8(ring.yQ8 - tip.yQ8, cfg.degreesPerPixelQ8);
    out.tiltXQ8 = detail::taperAxisTilt(ax, tx, detail::kXMax, cfg.borderTiltMarginPx);
    out.tiltYQ8 = detail::taperAxisTilt(ay, ty, detail::kYMax, cfg.borderTiltMarginPx);
  }
  out.pen = {{tx, ty}, detail::roundQ8(out.tiltXQ8), detail::roundQ8(out.tiltYQ8), true};
  return true;
}

}  // namespace nt36532e::stylus
#endif
