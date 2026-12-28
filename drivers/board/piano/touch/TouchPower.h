// SPDX-License-Identifier: BSD-2-Clause-Patent
// PianoTouch's power states (docs/power.md §4, package/include/PianoPowerContract.h; docs/drivers/touch.md §16): the system's
// (setPowerState off for suspend-to-idle, restart and shutdown; on after them) and the display's (NativeGopDisplay's
// piano-display-power, which it publishes with piano-backlight=2; absent: on). Portable: tests/touch_host.cpp.
//   on          frames read and decoded, the gestures reported (the frame pace of TouchPace.h)
//   display off nothing reported (a touch on a dark screen must not click, nor wake it), every contact and gesture ended at the
//               change, the latch looked at once per kMutedReadMs and only announced frames read (never busy: no CPU latency
//               hold); read errors and watchdog
//               frames are only counted (a TDDI stops scanning with its panel, Ubuntu: the THP stream stopped at panel disable)
//   suspended   no frame read at all (the facts give the NT36532E no sleep command of its own: stopping the reads is what stops
//               the host's work; Ubuntu stopped touch transfers before the SPI bus suspended), the latency hold released, the
//               TLMM interrupt masked at the pin (touch is no wake source, as in Ubuntu); the thread parked until on
// On resume or unmute, probe the controller when the display is on. Keep a compatible reference so held fingers can be
// detected, even after full suspend. A download recalibrates the controller even at the same version. A retained
// reference may instead have drifted during sleep, so bound the wait before relearning.
#ifndef PIANO_TOUCH_POWER_H
#define PIANO_TOUCH_POWER_H
#include <stdint.h>
#include "TouchTrack.h"

namespace pianotouch {

constexpr unsigned kResumeDownloads = 2;
constexpr uint32_t kDisplayPollMs = 250;   // how often the frame thread reads piano-display-power

// Cancel on quiesce or loss. Only an intact decoded frame with clear glass can open the next input epoch.
struct TouchRearm {
  bool waiting = false;
  uint64_t firstBlockedMs = 0;
  unsigned blocked = 0;
  void quiesce() { waiting = true; blocked = 0; }

  // Only count occupied decodes while reporting. Relearning still requires a clear decode.
  bool stale(unsigned points, uint64_t now)
  {
    if (!waiting || !points) return false;
    if (!blocked) firstBlockedMs = now;
    // Allow a brief hold but reserve ~0.62 s of a 2 s wake budget for TouchMatrix.h's
    // 16 probe + 32 sample + 1 clear frames at TouchPace.h's active ~12.6 ms cadence.
    // Require eight observations even if the controller is scanning slowly.
    constexpr unsigned minFrames = 8, timeoutMs = 1250;
    if (blocked < minFrames) ++blocked;
    if (blocked < minFrames || now - firstBlockedMs < timeoutMs) return false;
    blocked = 0;
    return true;
  }

  // A resting finger can enter the median at either wake reset. A different
  // finger lifting says nothing about this site, even after many quiet scans.
  struct Footprint {
    uint16_t row, col, lastRow, lastCol;
    unsigned misses;
  };
  Footprint footprints[kMaxPoints] = {};
  unsigned footprintCount = 0;
  bool wakeReference = false;
  static constexpr int radius = 3;  // maximum slide in electrode pitches per decode

  void relearn(Matrix &m, const MatrixConfig &cfg)
  {
    // The finger can move between the type probe and the median samples.
    // Only losses against the new reference locate the learned electrodes.
    footprintCount = 0;
    wakeReference = true;
    matrixReset(m, cfg);
  }

  // Require the loss to fall by half outside the 3x3 core to distinguish a
  // fingertip from a fading broad offset (testWakeRearm, sigma 0.8 vs 4).
  static bool localized(const Matrix &m, unsigned r, unsigned c)
  {
    const unsigned n = r * m.cols + c;
    const int32_t center = m.delta[n];
    return (r < 2 || 2 * m.delta[n - 2 * m.cols] > center) && (r + 2 >= m.rows || 2 * m.delta[n + 2 * m.cols] > center) &&
           (c < 2 || 2 * m.delta[n - 2] > center) && (c + 2 >= m.cols || 2 * m.delta[n + 2] > center);
  }

  // Sub-node motion can depress the trailing edge more than the peak. Check
  // the original 3x3 footprint even as the positive counterpart moves away.
  static bool depressed(const Matrix &m, const Footprint &f)
  {
    const int32_t limit = -lowLevel(m.cfg);
    for (unsigned r = f.row ? f.row - 1 : 0; r < m.rows && r <= unsigned(f.row) + 1; ++r)
      for (unsigned c = f.col ? f.col - 1 : 0; c < m.cols && c <= unsigned(f.col) + 1; ++c) {
        const int32_t d = m.delta[r * m.cols + c];
        // A re-press can mask a retired loss while the reference is frozen.
        if (f.misses == kReferenceSettleFrames && (d > kCoordinateReduce || d <= limit)) return true;
        if (d <= limit && localized(m, r, c)) return true;
      }
    // A clipped half-step has no trailing electrode. Check the old peak
    // and its same-edge neighbor against the rise one pitch inward.
    const bool topBottom = !f.row || unsigned(f.row) + 1 == m.rows;
    const bool leftRight = !f.col || unsigned(f.col) + 1 == m.cols;
    if (!topBottom && !leftRight) return false;
    const unsigned n = f.row * m.cols + f.col;
    const int32_t center = m.delta[n];
    const bool corner = topBottom && leftRight && m.rows >= 2 && m.cols >= 2;
    if (corner && f.misses == kReferenceSettleFrames) return 2 * center <= limit;
    if (2 * center > limit || !localized(m, f.row, f.col)) return false;
    for (unsigned i = 0; i < m.pointCount; ++i) {
      const int dr = int(m.points[i].row) - f.row, dc = int(m.points[i].col) - f.col;
      if (dr * dr + dc * dc > 2) continue;
      if (leftRight && dc && ((f.row && center + m.delta[n - m.cols] <= limit) ||
                              (unsigned(f.row) + 1 < m.rows && center + m.delta[n + m.cols] <= limit))) return true;
      if (topBottom && dr && ((f.col && center + m.delta[n - 1] <= limit) ||
                              (unsigned(f.col) + 1 < m.cols && center + m.delta[n + 1] <= limit))) return true;
    }
    return corner && cornerSlide(m, f.row, f.col, -center);
  }

  // A corner slide can cancel both negative neighbors and peak on either edge.
  static bool cornerSlide(const Matrix &m, unsigned r, unsigned c, int32_t loss)
  {
    const unsigned y = r ? r - 1 : 1, x = c ? c - 1 : 1;
    if (m.delta[y * m.cols + x] <= kCoordinateReduce) return false;
    for (unsigned i = 0; i < m.pointCount; ++i) {
      const MatrixPoint &p = m.points[i];
      const bool adjacent = (p.row == y && (p.col == x || p.col == c)) || (p.row == r && p.col == x);
      if (!adjacent || !p.strong || p.area < 2 || 2 * p.peak < loss) continue;
      // Check the loss against the wake samples too. Cancel row and column
      // offsets using electrodes outside the fingertip core where possible.
      const unsigned y2 = m.rows == 2 ? y : (r ? r - 2 : 2);
      const unsigned x2 = m.cols == 2 ? x : (c ? c - 2 : 2);
      auto contrast = [&](const auto *a) {
        return a[r * m.cols + c] - a[r * m.cols + x2] - a[y2 * m.cols + c] + a[y2 * m.cols + x2];
      };
      const int32_t remaining = contrast(m.reference) - loss;
      unsigned lost = 0;
      for (unsigned k = 0; k < m.refCount; ++k)
        if (contrast(m.samples[k]) > remaining + kCoordinateReduce) ++lost;
      return 2 * lost > m.refCount;
    }
    return false;
  }

  // Find negative peaks in electrode space, including a lift without a
  // positive peak. As in matrixFeed, break 3x3 ties in scan order. Matching
  // from the minimum keeps the shoulder of a four-node move out of range.
  void discover(const Matrix &m)
  {
    const int32_t limit = -lowLevel(m.cfg);
    for (unsigned n = 0; n < m.nodes && footprintCount < kMaxPoints; ++n) {
      const int32_t center = m.delta[n];
      if (2 * center > limit) continue;
      const unsigned r = n / m.cols, c = n % m.cols;
      if (!localized(m, r, c)) continue;
      bool minimum = true, supported = false, rising = false;
      for (unsigned y = r ? r - 1 : 0; y < m.rows && y <= r + 1; ++y)
        for (unsigned x = c ? c - 1 : 0; x < m.cols && x <= c + 1; ++x) {
          const unsigned j = y * m.cols + x;
          if (m.delta[j] < center || (j < n && m.delta[j] == center)) minimum = false;
          // Ignore the same noise floor as the centroid, with polarity reversed.
          if (j != n && m.delta[j] < -kCoordinateReduce) supported = true;
          if (m.delta[j] > kCoordinateReduce) rising = true;
        }
      if (!minimum) continue;
      bool known = false;
      for (unsigned i = 0; i < footprintCount; ++i)
        if (detail::absolute(int(r) - footprints[i].row) <= 1 && detail::absolute(int(c) - footprints[i].col) <= 1) known = true;
      if (known) continue;
      Footprint f{uint16_t(r), uint16_t(c), uint16_t(r), uint16_t(c), 0};
      if (!supported) {
        if (m.rows < 2 || m.cols < 2 || (r && r + 1 < m.rows) || (c && c + 1 < m.cols)) continue;
        if (!cornerSlide(m, r, c, -center)) {
          // Any inward rise can precede a slide. Retire only an isolated loss.
          if (rising) continue;
          f.misses = kReferenceSettleFrames;
        }
      } else if (center > limit && !depressed(m, f)) continue;
      footprints[footprintCount++] = f;
    }
  }

  // Follow the nearest positive peak up to three nodes per decoded frame.
  // Leave other contacts in strength order. Once lifted, matrixFeed's normal
  // quiet-frame adaptation removes the depression without resetting the panel.
  void filterSlides(Matrix &m, Tracker &tr)
  {
    if (!wakeReference) return;
    // Free faded sites before looking for new ones, even at capacity.
    for (unsigned i = 0; i < footprintCount;) {
      const Footprint &f = footprints[i];
      if (f.row >= m.rows || f.col >= m.cols || !depressed(m, f)) footprints[i] = footprints[--footprintCount];
      else ++i;
    }
    discover(m);
    if (!footprintCount) return;
    // A lifting footprint must not steal a peak from an existing drag.
    bool live[kMaxPoints] = {}, matched[kMaxTracks] = {};
    const unsigned pairs = m.pointCount ? detail::trackPairs(tr, m.points, m.pointCount) : 0;
    for (unsigned i = 0; i < pairs; ++i) {
      const Tracker::Pair &pair = tr.pairs[i];
      const Track &t = tr.t[pair.slot];
      if (t.state == TrackState::active && !t.palm && !matched[pair.slot] && !live[pair.point])
        matched[pair.slot] = live[pair.point] = true;
    }
    for (unsigned i = 0; i < footprintCount; ++i) {
      Footprint &f = footprints[i];
      // Retire only this site. Keep its location until the loss fades so
      // discovery cannot mistake a lift tail for a second slide.
      if (f.misses == kReferenceSettleFrames) continue;
      unsigned nearest = m.pointCount;
      int best = radius * radius + 1;
      for (unsigned j = 0; j < m.pointCount; ++j) {
        if (live[j]) continue;
        const int dr = int(m.points[j].row) - f.lastRow, dc = int(m.points[j].col) - f.lastCol;
        const int distance = dr * dr + dc * dc;
        if (distance < best) { nearest = j; best = distance; }
      }
      if (nearest < m.pointCount) {
        f.lastRow = m.points[nearest].row;
        f.lastCol = m.points[nearest].col;
        f.misses = 0;
        --m.pointCount;
        for (unsigned j = nearest; j < m.pointCount; ++j) {
          m.points[j] = m.points[j + 1];
          live[j] = live[j + 1];
        }
      } else ++f.misses;
    }
  }

  bool report(unsigned points)
  {
    if (!waiting) return true;
    if (!points) waiting = false;
    return false;
  }
};

// The panel worker requests a park before sending panel sleep commands. The frame thread acknowledges only once SPI is idle.
class PanelPark {
 public:
  enum State : uint32_t { released, requested, held };
  State state() const { return State(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  void request() { transition(released, requested); }
  bool acknowledge() { return transition(requested, held); }
  bool cancelRequest() { return transition(requested, released); }
  void release() { __atomic_store_n(&state_, released, __ATOMIC_RELEASE); }

 private:
  bool transition(uint32_t from, State to)
  {
    return __atomic_compare_exchange_n(&state_, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
  uint32_t state_ = released;
};

enum class PowerMode : uint8_t { on, displayOff, suspended };
enum class PowerStep : uint8_t { none, suspend, resume, mute, unmute };

struct TouchPower {
  bool followDisplay = true;   // piano-touch-display (0: the display's state is ignored)
  PowerMode mode = PowerMode::on;
  uint32_t suspends = 0, resumes = 0, mutes = 0, unmutes = 0;
  bool displayChanged(int state) const { return followDisplay && (state == 0 || state == 1); }
  bool reporting() const { return mode == PowerMode::on; }
  bool reading() const { return mode != PowerMode::suspended; }
  bool muted() const { return mode == PowerMode::displayOff; }
  // display: 1 on, 0 off, -1 unknown (not published: counts as on). The step to act on now, at most one per call.
  PowerStep step(bool systemOff, int display, bool panelOff = false)
  {
    const bool dark = panelOff || (followDisplay && display == 0);
    switch (mode) {
    case PowerMode::on:
      if (systemOff) { mode = PowerMode::suspended; ++suspends; return PowerStep::suspend; }
      if (dark) { mode = PowerMode::displayOff; ++mutes; return PowerStep::mute; }
      return PowerStep::none;
    case PowerMode::displayOff:
      if (systemOff) { mode = PowerMode::suspended; ++suspends; return PowerStep::suspend; }
      if (!dark) { mode = PowerMode::on; ++unmutes; return PowerStep::unmute; }
      return PowerStep::none;
    case PowerMode::suspended:
      if (systemOff) return PowerStep::none;
      mode = dark ? PowerMode::displayOff : PowerMode::on;
      ++resumes;
      return PowerStep::resume;
    }
    return PowerStep::none;
  }
};

inline bool resetOnRestart(unsigned tried, bool forced, bool referenced, bool compatible)
{
  return tried || forced || !referenced || !compatible;
}

// Bound each recovery pass. The frame loop schedules a later attempt if this pass exhausts the budget.
enum class Restart : uint8_t { keep, download, giveUp };
inline Restart restartPlan(bool stateKept, unsigned downloadsTried)
{
  if (stateKept) return Restart::keep;
  return downloadsTried < kResumeDownloads ? Restart::download : Restart::giveUp;
}

}  // namespace pianotouch
#endif
