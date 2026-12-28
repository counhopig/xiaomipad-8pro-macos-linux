// SPDX-License-Identifier: BSD-2-Clause-Patent
// Offline NT36532E type-29 solver. All Q8 values have eight fractional bits.
#ifndef PIANO_TOUCH_STYLUS_SOLVER_H
#define PIANO_TOUCH_STYLUS_SOLVER_H

#include "StylusHidModel.h"

namespace nt36532e::stylus {

struct StylusPayload {
  const uint8_t *data;
  size_t length;
};

// Synthetic starting values only. Calibrate against baseline, grid and tilt
// captures before use on a panel. Flips apply after the axis permutation.
struct SolverConfig {
  bool negative = false, swapXY = false, flipX = false, flipY = false;
  uint16_t noiseFloor = 16;                 // counts per cell
  uint16_t degreesPerPixelQ8 = 32;          // signed direction is ring minus tip
};

struct SolverScratch {
  uint32_t projection[60];
};

struct Centroid {
  int32_t xQ8 = 0, yQ8 = 0;                // panel pixels
  uint32_t energy = 0;                      // sum above floor in both peak windows
  uint32_t snrQ8 = 0;                       // weaker peak / mean background ratio
};

struct StylusSolution {
  Centroid tip, ring;
  int32_t tiltXQ8 = 0, tiltYQ8 = 0;        // degrees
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

// Row-major 12x40 planes project onto columns, 60x8 onto rows. Accumulate
// at most 12 * 32768 per bin. Rectify after widening, including INT16_MIN.
inline bool projectPlane(const uint8_t *plane, bool columns, int32_t maximum, bool flip,
                         const SolverConfig &cfg, SolverScratch &scratch, AxisPeak &out)
{
  const unsigned bins = columns ? 40 : 60;
  const unsigned lanes = columns ? 12 : 8;
  auto &profile = scratch.projection;
  unsigned peak = 0;
  for (unsigned i = 0; i < bins; ++i) {
    profile[i] = 0;
    for (unsigned j = 0; j < lanes; ++j) {
      const unsigned index = columns ? j * bins + i : i * lanes + j;
      const int32_t raw = int32_t(signedValue(pianotouch::le16(plane + 2 * index), 2));
      const int32_t signal = (cfg.negative ? -raw : raw) - cfg.noiseFloor;
      if (signal > 0) profile[i] += uint32_t(signal);
    }
    if (profile[i] > profile[peak]) peak = i;
  }
  if (!profile[peak]) return false;

  // Keep a five-bin lobe, clipped at the electrodes. A separated peak
  // >= 75% of the strongest is ambiguous. Never average across two pens.
  uint32_t energy = 0, moment = 0, background = 0, count = 0;
  for (unsigned i = 0; i < bins; ++i) {
    if (i + 2 < peak || i > peak + 2) {
      if (profile[i] * 4 >= profile[peak] * 3) return false;
      background += profile[i];
      ++count;
    } else {
      energy += profile[i];
      moment += profile[i] * i;
    }
  }
  // The peak guarantees nonzero energy. At least 35 background bins
  // remain. Use one count as the minimum resolvable background.
  const uint32_t noise = (background + count - 1) / count;
  const uint32_t snr = profile[peak] * 256 / (noise ? noise : 1);
  if (snr < 4 * 256) return false;
  const int64_t divisor = int64_t(energy) * (bins - 1);
  const int32_t pixel = int32_t((int64_t(moment) * maximum * 256 + divisor / 2) / divisor);
  out = {flip ? maximum * 256 - pixel : pixel, energy, snr};
  return true;
}

inline bool locate(const uint8_t *planes, const SolverConfig &cfg, SolverScratch &scratch, Centroid &out)
{
  AxisPeak x, y;
  if (!projectPlane(planes + (cfg.swapXY ? 960 : 0), !cfg.swapXY, kXMax, cfg.flipX, cfg, scratch, x) ||
      !projectPlane(planes + (cfg.swapXY ? 0 : 960), cfg.swapXY, kYMax, cfg.flipY, cfg, scratch, y))
    return false;
  out = {x.pixelQ8, y.pixelQ8, x.energy + y.energy, x.snrQ8 < y.snrQ8 ? x.snrQ8 : y.snrQ8};
  return true;
}

inline int32_t tiltQ8(int32_t deltaQ8, uint16_t gainQ8)
{
  return pianotouch::stylus::clampRange(int32_t(int64_t(deltaQ8) * gainQ8 / 256), -kTiltMax * 256, kTiltMax * 256);
}

inline int32_t roundQ8(int32_t value)
{
  return (value + (value < 0 ? -128 : 128)) / 256;
}
}  // namespace detail

// Recheck both checksums before touching the planes. Missing or ambiguous
// ring data invalidates the solution, so no stale tilt or hover can escape.
inline bool solveStylus(StylusPayload payload, const SolverConfig &cfg, SolverScratch &scratch, StylusSolution &out)
{
  using pianotouch::stylus::kStylusTrailerOffset;
  using pianotouch::stylus::StylusFrameInfo;
  static_assert(100 + 4 * 960 == kStylusTrailerOffset);
  out = {};
  StylusFrameInfo info;
  if (!parseStylusFrame(payload.data, payload.length, info)) return false;
  Centroid tip, ring;
  if (!detail::locate(payload.data + 100, cfg, scratch, tip) ||
      !detail::locate(payload.data + 2020, cfg, scratch, ring)) return false;
  out.tip = tip;
  out.ring = ring;
  out.tiltXQ8 = detail::tiltQ8(ring.xQ8 - tip.xQ8, cfg.degreesPerPixelQ8);
  out.tiltYQ8 = detail::tiltQ8(ring.yQ8 - tip.yQ8, cfg.degreesPerPixelQ8);
  out.pen = {{detail::roundQ8(tip.xQ8), detail::roundQ8(tip.yQ8)},
             detail::roundQ8(out.tiltXQ8), detail::roundQ8(out.tiltYQ8), true};
  return true;
}

}  // namespace nt36532e::stylus
#endif
