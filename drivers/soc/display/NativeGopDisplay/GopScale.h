// SPDX-License-Identifier: BSD-2-Clause-Patent
// Source/destination validation, presentation policy and integer bilinear CPU fallback.
#pragma once
#include "GopCompose.h"

namespace gopscale {

using gopcompose::BaseGeometry;
using gopcompose::Plan;
using gopcompose::Rect;
using gopcompose::RowSource;
using gopcompose::Tables;

inline BaseGeometry resolve(BaseGeometry g, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh)
{
  const Rect source = gopcompose::panelRect(sw, sh), dest = gopcompose::panelRect(dw, dh);
  if (g.source.empty() || g.source.x < 0 || g.source.y < 0 || g.source.right() > sw || g.source.bottom() > sh)
    g.source = source;
  if (g.destination.empty() || g.destination.x < -65536 || g.destination.y < -65536 ||
      g.destination.right() > 65536 || g.destination.bottom() > 65536)
    g.destination = dest;
  return g;
}

inline bool identity(const BaseGeometry &g, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh)
{
  // Allocation padding beyond an unshifted native ROI is not a scale operation.
  return sw >= dw && sh >= dh && g.source == gopcompose::panelRect(dw, dh) && g.destination == g.source;
}

// Copy-thread state. UBWC cannot be composed by the CPU. Once the scaler is
// unavailable, retire the failed scanout with a native boot flip and wait for
// new content. Only an unconfirmed boot latch needs another attempt.
struct NativeRecovery {
  bool required = false, pending = false;

  template <class Boot, class Notify>
  void recover(bool refused, Boot boot, Notify notify)
  {
    const bool first = refused && !required;
    if (first) required = pending = true;
    if (pending && boot()) pending = false;
    if (first) notify();
  }
};

// Work loop only. Publication can fail independently of the boot latch.
// Clear pending before notifying, since a producer can submit synchronously.
struct NativePublication {
  bool pending = false;

  template <class Publish, class Connected>
  void service(Publish publish, Connected connected)
  {
    if (!pending || !publish(1u, 1u)) return;
    pending = false;
    connected();
  }
};

inline Plan plan(const gopcompose::PanelState &panel, const gopcompose::Job &job,
                 const BaseGeometry &geometry, const Rect &cursor, const Rect &whole,
                 bool scaled, bool flipEnabled, bool retryPending, bool damageOk, bool hwCursor = false, bool nativeOnly = false)
{
  if (!scaled)
    return gopcompose::planJob(panel, job, cursor, whole, damageOk, hwCursor, flipEnabled && retryPending);
  if (nativeOnly) flipEnabled = false;
  // A refresh of an already-presented hardware-scaled surface needs no copy or cache clean.
  // A newer frame delayed by a GPU fence timeout (retryPending) still retries hardware scanout.
  if (panel.flipped && job.refresh && !retryPending)
    return Plan{};
  Plan draw;
  if (job.kind == gopcompose::Job::kNone)
    return draw;
  const bool fullJob = job.kind == gopcompose::Job::kFull;
  if (fullJob || panel.flipped || (!panel.current && job.base) || retryPending) {
    if (panel.flipped && !fullJob && !retryPending) {
      if (cursor.empty() && (!hwCursor || panel.cursor.empty()))
        return draw;
      if (hwCursor && flipEnabled && job.flip && !job.refresh) {
        draw.tryFlip = true;
        draw.cursorOnlyFlip = true;
      }
    }
    const bool canFlip = flipEnabled && job.base && (hwCursor || cursor.empty()) && geometry.destination == whole;
    // Try DPU scaling on swaps and post-fence-timeout retries, never on post-fallback VBL refreshes.
    if (canFlip && ((!job.refresh && job.flip && fullJob) || (job.refresh && retryPending)))
      draw.tryFlip = true;
    draw.cursorForced = !hwCursor && (job.flip || (flipEnabled && retryPending)) && !cursor.empty();
    draw.rect[0] = whole;
    draw.count = 1;
    draw.full = true;
    draw.bootBack = job.flip || panel.flipped || (flipEnabled && retryPending);
    return draw;
  }
  const gopcompose::Damage damage = gopcompose::cursorDamage(panel.cursor, cursor);
  draw.count = damage.count;
  for (unsigned i = 0; i < damage.count; ++i)
    draw.rect[i] = damage.rect[i];
  return draw;
}

struct Axis {
  uint32_t lo = 0, hi = 0, weight = 0;
};

inline Axis axis(int32_t d, int32_t origin, int32_t length, int32_t start, int32_t count)
{
  const int64_t p = (int64_t(d - origin) * 2 + 1) * count * 256 / (int64_t(length) * 2) - 128;
  if (p <= 0)
    return {uint32_t(start), uint32_t(start), 0};
  if (p >= int64_t(count - 1) * 256)
    return {uint32_t(start + count - 1), uint32_t(start + count - 1), 0};
  const uint32_t lo = uint32_t(start + p / 256);
  return {lo, lo + 1, uint32_t(p & 255)};
}

inline uint32_t lerp(uint32_t a, uint32_t b, uint32_t w)
{
  const uint32_t rb = ((((a & 0x00ff00ffu) * (256 - w) + (b & 0x00ff00ffu) * w + 0x00800080u) >> 8) & 0x00ff00ffu);
  const uint32_t gg = ((((a & 0x0000ff00u) * (256 - w) + (b & 0x0000ff00u) * w + 0x00008000u) >> 8) & 0x0000ff00u);
  return 0xff000000u | rb | gg;
}

// The two source rows an output row lies between, kept for the next one: a source row is read once.
struct Rows {
  uint32_t *a = nullptr, *b = nullptr;
  int32_t ya = -1, yb = -1;
  // a holds row y.lo; returns row y.hi. load(uint32_t *out, uint32_t y) reads one.
  template <typename Load> const uint32_t *fetch(const Axis &y, Load load)
  {
    if (ya != int32_t(y.lo)) {
      if (yb == int32_t(y.lo)) {
        uint32_t *const row = a;
        a = b;
        b = row;
        yb = ya;
      } else {
        load(a, y.lo);
      }
      ya = int32_t(y.lo);
    }
    if (y.hi == y.lo)
      return a;
    if (yb != int32_t(y.hi)) {
      load(b, y.hi);
      yb = int32_t(y.hi);
    }
    return b;
  }
};

inline void loadRow(uint32_t *out, void *raw, const RowSource &s, uint32_t y, const Tables &t)
{
  const size_t n = size_t(s.width) * gopcompose::bytesPerPixel(s.format);
  memcpy(raw, s.bytes + uint64_t(y) * s.rowBytes, n);
  gopcompose::convertSpan(s.format, raw, out, s.width, t);
}

// xmap is indexed by panel x and prepared once per worker; raw holds s.width * 8 bytes.
inline void row(uint32_t *out, void *raw, int32_t y, int32_t x0, int32_t x1, const RowSource &s,
                const BaseGeometry &g, const Axis *xmap, Rows &cache, const Tables &t)
{
  for (int32_t x = x0; x < x1; ++x)
    out[x] = gopcompose::kBlack;
  if (y < g.destination.y || y >= g.destination.bottom())
    return;
  const int32_t left = int32_t(gopcompose::max64(x0, g.destination.x));
  const int32_t right = int32_t(gopcompose::min64(x1, g.destination.right()));
  if (right <= left)
    return;
  const Axis yy = axis(y, g.destination.y, g.destination.h, g.source.y, g.source.h);
  const uint32_t *second = cache.fetch(yy, [&](uint32_t *line, uint32_t at) { loadRow(line, raw, s, at, t); });
  for (int32_t x = left; x < right; ++x) {
    const Axis xx = xmap[x];
    out[x] = lerp(lerp(cache.a[xx.lo], cache.a[xx.hi], xx.weight),
                  lerp(second[xx.lo], second[xx.hi], xx.weight), yy.weight);
  }
}

// Layer 1's rectangles, checked: the surface as it is, at the origin given, when they make no sense.
inline BaseGeometry cursorGeometry(BaseGeometry g, uint32_t w, uint32_t h)
{
  if (g.source.empty() || g.source.x < 0 || g.source.y < 0 || g.source.right() > w || g.source.bottom() > h)
    g.source = gopcompose::panelRect(w, h);
  if (g.destination.empty() || g.destination.w > 65536 || g.destination.h > 65536) {
    g.destination.w = g.source.w;
    g.destination.h = g.source.h;
  }
  return g;
}

inline bool sameSize(const BaseGeometry &g) { return g.source.w == g.destination.w && g.source.h == g.destination.h; }

// Where a glyph (surface coordinates) is in the scaled picture, whose (0, 0) is the destination's corner: with the pixel around it that
// blends its edge.
inline Rect scaledGlyph(const Rect &glyph, const BaseGeometry &g)
{
  const Rect in = gopcompose::intersect(glyph, g.source);
  if (in.empty())
    return {};
  const auto low = [](int64_t v, int32_t to, int32_t from) { return v * to / from - 1; };
  const auto high = [](int64_t v, int32_t to, int32_t from) { return (v * to + from - 1) / from + 1; };
  return gopcompose::intersect(gopcompose::makeRect(low(in.x - g.source.x, g.destination.w, g.source.w),
                                                    low(in.y - g.source.y, g.destination.h, g.source.h),
                                                    high(in.right() - g.source.x, g.destination.w, g.source.w),
                                                    high(in.bottom() - g.source.y, g.destination.h, g.source.h)),
                               gopcompose::panelRect(uint32_t(g.destination.w), uint32_t(g.destination.h)));
}

// DpuCursor and blendOver use straight alpha. Weight colours by coverage while filtering so transparent
// texels cannot darken the outline, then return straight BGRA for both paths. The weights sum to 65536.
inline uint32_t glyphPixel(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t x, uint32_t y)
{
  const uint32_t wa = (a >> 24) * (256 - x) * (256 - y), wb = (b >> 24) * x * (256 - y);
  const uint32_t wc = (c >> 24) * (256 - x) * y, wd = (d >> 24) * x * y;
  const uint32_t sum = wa + wb + wc + wd, alpha = (sum + 32768) >> 16;
  if (!alpha) return 0;
  uint32_t pixel = alpha << 24;
  for (unsigned shift = 0; shift < 24; shift += 8) {
    const uint32_t channel = (a >> shift & 255) * wa + (b >> shift & 255) * wb +
                             (c >> shift & 255) * wc + (d >> shift & 255) * wd;
    pixel |= ((channel + sum / 2) / sum) << shift;
  }
  return pixel;
}

// The output starts at the part's corner. The two cached input rows hold s.width words each.
inline void scaleGlyph(uint32_t *out, uint32_t outWidth, const Rect &part, const Rect &glyph,
                       const RowSource &s, const BaseGeometry &g, uint32_t *rows)
{
  const Rect in = gopcompose::intersect(glyph, g.source);
  Rows cache;
  cache.a = rows;
  cache.b = rows + s.width;
  for (int32_t y = part.y; y < part.bottom(); ++y, out += outWidth) {
    const Axis yy = axis(y, 0, g.destination.h, g.source.y, g.source.h);
    const uint32_t *second = cache.fetch(yy, [&](uint32_t *line, uint32_t at) {
      // The filter footprint extends past the glyph. The rest of the surface is not cursor content.
      memset(line, 0, size_t(s.width) * 4);
      if (!in.empty() && int64_t(at) >= in.y && int64_t(at) < in.bottom())
        memcpy(line + in.x, s.bytes + uint64_t(at) * s.rowBytes + size_t(in.x) * 4, size_t(in.w) * 4);
    });
    for (int32_t x = part.x; x < part.right(); ++x) {
      const Axis xx = axis(x, 0, g.destination.w, g.source.x, g.source.w);
      out[x - part.x] = glyphPixel(cache.a[xx.lo], cache.a[xx.hi], second[xx.lo], second[xx.hi], xx.weight, yy.weight);
    }
  }
}

} // namespace gopscale
