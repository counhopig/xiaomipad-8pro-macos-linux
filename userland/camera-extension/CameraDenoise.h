// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from yzddmr6/onepluspad-2pro-macos PR #1105, 4fde9913460f9bf0633acd8d6cdb8bbbcc9f7b36.
// The source snapshot and history are packed. Only output planes have arbitrary strides.
#pragma once
#include <dispatch/dispatch.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

typedef struct {
  uint8_t *storage;
  uint32_t width, height;
  int valid;
} PianoDenoise;

typedef struct {
  uint32_t dstW, dstH;
  const uint8_t *src;
  uint8_t *previous, *y, *uv;
  size_t strideY, strideUV;
  int prevValid, scalar;
  int ySpatialThresh, uvSpatialThresh, uvLumaGate, blkThresh, blkKnee, sadThresh, pixThresh, uvTempThresh;
  int yMaxAlpha, uvMaxAlpha, yBlkSlope, uvBlkSlope;
} PianoDenoiseJob;

static const uint16_t pianoRecip[21] = {
  0, 32768, 16384, 10923, 8192, 6554, 5461, 4681, 4096, 3641, 3277,
  2979, 2731, 2521, 2341, 2185, 2048, 1928, 1820, 1725, 1638,
};

#if defined(__aarch64__)
// One vector covers eight adjacent 2x2 blocks. A 13-tap sum fits in 16 bits
// (20 * 255); widen before applying the scalar filter's Q15 reciprocal.
static inline uint16x8_t pianoNormalize8(uint16x8_t sum, uint16x8_t inv)
{
  uint32x4_t lo = vmull_u16(vget_low_u16(sum), vget_low_u16(inv));
  uint32x4_t hi = vmull_high_u16(sum, inv);
  return vcombine_u16(vrshrn_n_u32(lo, 15), vrshrn_n_u32(hi, 15));
}

// For UV, both bytes of a pair share a weight and use the unfiltered
// upper-left Y sample of their block. Y has an independent weight per byte.
static inline uint8x16_t pianoSigma16(const uint8_t *src, const uint8_t *luma, ptrdiff_t stride,
                                        int threshold, int gate, const uint16_t *recip)
{
  const ptrdiff_t dx = luma ? 2 : 1;
  const ptrdiff_t x[12] = {-dx, dx, 0, 0, -dx, dx, -dx, dx, -2 * dx, 2 * dx, 0, 0};
  const ptrdiff_t y[12] = {0, 0, -1, 1, -1, -1, 1, 1, 0, 0, -2, 2};
  uint8x16_t center = vld1q_u8(src);
  uint8x16_t weights = vdupq_n_u8(4);
  uint16x8_t lo = vmull_u8(vget_low_u8(center), vget_low_u8(weights));
  uint16x8_t hi = vmull_high_u8(center, weights);
  for (int i = 0; i < 12; ++i) {
    uint8x16_t n = vld1q_u8(src + y[i] * stride + x[i]);
    uint8x16_t accept = vcleq_u8(vabdq_u8(center, n), vdupq_n_u8(threshold));
    if (luma) {
      uint8x16_t yn = vld1q_u8(luma + y[i] * 2 * stride + x[i]);
      uint8x16_t pass = vcleq_u8(vabdq_u8(vld1q_u8(luma), yn), vdupq_n_u8(gate));
      accept = vandq_u8(vandq_u8(accept, vrev16q_u8(accept)), vtrn1q_u8(pass, pass));
    }
    uint8x16_t wt = vandq_u8(accept, vdupq_n_u8(i < 4 ? 2 : 1));
    weights = vaddq_u8(weights, wt);
    lo = vmlal_u8(lo, vget_low_u8(n), vget_low_u8(wt));
    hi = vmlal_high_u8(hi, n, wt);
  }
  // Deinterleave the two bytes of each reciprocal. Weight 4 means only
  // the center survived. For weights 5..20 the table fits in two registers.
  uint8x16x2_t table = vld2q_u8((const uint8_t *)(recip + 5));
  uint8x16_t index = vsubq_u8(weights, vdupq_n_u8(5));
  uint8x16_t low = vqtbl1q_u8(table.val[0], index);
  uint8x16_t high = vqtbl1q_u8(table.val[1], index);
  lo = pianoNormalize8(lo, vreinterpretq_u16_u8(vzip1q_u8(low, high)));
  hi = pianoNormalize8(hi, vreinterpretq_u16_u8(vzip2q_u8(low, high)));
  return vbslq_u8(vceqq_u8(weights, vdupq_n_u8(4)), center, vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
}

static inline uint8x16_t pianoBlockAlpha(const PianoDenoiseJob *job, uint16x8_t diff,
                                           uint16x8_t valid, int maximum, int slope)
{
  uint16x8_t ramp = vqsubq_u16(vdupq_n_u16(job->blkThresh), diff);
  uint16x8_t alpha = vbslq_u16(vcleq_u16(diff, vdupq_n_u16(job->blkKnee)), vdupq_n_u16(maximum),
                              vshrq_n_u16(vmulq_n_u16(ramp, slope), 8));
  uint8x8_t a = vmovn_u16(vandq_u16(valid, alpha));
  return vcombine_u8(vzip1_u8(a, a), vzip2_u8(a, a));
}

static inline uint8x16_t pianoBlend16(uint8x16_t current, uint8x16_t previous, uint8x16_t alpha)
{
  // current * 256 + alpha * (previous - current) stays in [0, 255 * 256].
  uint16x8_t lo = vshll_n_u8(vget_low_u8(current), 8);
  uint16x8_t hi = vshll_high_n_u8(current, 8);
  lo = vmlsl_u8(lo, vget_low_u8(current), vget_low_u8(alpha));
  hi = vmlsl_high_u8(hi, current, alpha);
  lo = vmlal_u8(lo, vget_low_u8(previous), vget_low_u8(alpha));
  hi = vmlal_high_u8(hi, previous, alpha);
  return vcombine_u8(vrshrn_n_u16(lo, 8), vrshrn_n_u16(hi, 8));
}

static inline void pianoDenoise8(const PianoDenoiseJob *job, const uint8_t *y, const uint8_t *uv,
                                    uint8_t *prev, uint8_t *prevUv, uint8_t *dst, uint8_t *dstUv,
                                    const uint16_t *recip)
{
  const uint32_t w = job->dstW;
  uint8x16_t a = pianoSigma16(y, NULL, w, job->ySpatialThresh, 0, recip);
  uint8x16_t b = pianoSigma16(y + w, NULL, w, job->ySpatialThresh, 0, recip);
  uint8x16_t c = pianoSigma16(uv, y, w, job->uvSpatialThresh, job->uvLumaGate, recip);
  if (job->prevValid) {
    uint8x16_t pa = vld1q_u8(prev), pb = vld1q_u8(prev + w), pc = vld1q_u8(prevUv);
    uint8x16_t da = vabdq_u8(a, pa), db = vabdq_u8(b, pb), dc = vabdq_u8(c, pc);
    uint16x8_t sad = vpadalq_u8(vpaddlq_u8(da), db);
    uint16x8_t diff = vabdq_u16(vpadalq_u8(vpaddlq_u8(a), b), vpadalq_u8(vpaddlq_u8(pa), pb));
    uint16x8_t valid = vandq_u16(vcltq_u16(diff, vdupq_n_u16(job->blkThresh)),
                                vcltq_u16(sad, vdupq_n_u16(job->sadThresh)));
    uint8x16_t ay = pianoBlockAlpha(job, diff, valid, job->yMaxAlpha, job->yBlkSlope);
    uint8x16_t ac = pianoBlockAlpha(job, diff, valid, job->uvMaxAlpha, job->uvBlkSlope);
    uint8x16_t limit = vdupq_n_u8(job->pixThresh);
    a = pianoBlend16(a, pa, vandq_u8(ay, vcltq_u8(da, limit)));
    b = pianoBlend16(b, pb, vandq_u8(ay, vcltq_u8(db, limit)));
    dc = vmaxq_u8(dc, vrev16q_u8(dc));
    c = pianoBlend16(c, pc, vandq_u8(ac, vcltq_u8(dc, vdupq_n_u8(job->uvTempThresh))));
  }
  a = vmaxq_u8(vdupq_n_u8(16), vminq_u8(a, vdupq_n_u8(235)));
  b = vmaxq_u8(vdupq_n_u8(16), vminq_u8(b, vdupq_n_u8(235)));
  c = vmaxq_u8(vdupq_n_u8(16), vminq_u8(c, vdupq_n_u8(240)));
  vst1q_u8(prev, a);
  vst1q_u8(prev + w, b);
  vst1q_u8(prevUv, c);
  vst1q_u8(dst, a);
  vst1q_u8(dst + job->strideY, b);
  vst1q_u8(dstUv, c);
}
#endif

// The radius-two diamond leaves the outer two samples of each plane unfiltered.
// For a chroma byte, mate is +1 for Cb and -1 for Cr. Both share the same Y gate.
static inline int pianoSigma(const uint8_t *p, ptrdiff_t w, int threshold, const uint8_t *y, int mate, int gate)
{
  const ptrdiff_t d = y ? 2 : 1;
  int sum = 4 * *p, weights = 4;
  for (int j = -2; j <= 2; ++j)
    for (int i = abs(j) - 2; i <= 2 - abs(j); ++i) {
      if (!i && !j) continue;
      const ptrdiff_t off = j * w + i * d;
      if (abs(*p - p[off]) > threshold) continue;
      if (y && (abs(p[mate] - p[off + mate]) > threshold || abs(*y - y[off + j * w]) > gate)) continue;
      const int weight = abs(i) + abs(j) == 1 ? 2 : 1;
      sum += weight * p[off];
      weights += weight;
    }
  return (sum * pianoRecip[weights] + 16384) >> 15;
}

static inline void pianoDenoiseStrip(void *context, size_t strip)
{
  const PianoDenoiseJob *job = context;
  const uint32_t w = job->dstW, h = job->dstH;
  const size_t area = (size_t)w * h;
  const uint32_t end = (uint32_t)((strip + 1) * (h / 2) / 4);
  for (uint32_t row = (uint32_t)(strip * (h / 2) / 4); row < end; ++row) {
    for (uint32_t x = 0; x < w; x += 2) {
      const size_t offset = (size_t)row * 2 * w + x, chroma = area + (size_t)row * w + x;
      const uint8_t *y = job->src + offset, *uv = job->src + chroma;
      uint8_t *py = job->previous + offset, *pc = job->previous + chroma;
      uint8_t *dy = job->y + row * 2 * job->strideY + x, *dc = job->uv + row * job->strideUV + x;
      const int inner = row >= 2 && row + 2 < h / 2 && x >= 4 && w - x >= 6;
#if defined(__aarch64__)
      if (!job->scalar && inner && w - x >= 20) {
        pianoDenoise8(job, y, uv, py, pc, dy, dc, pianoRecip);
        x += 14;
        continue;
      }
#endif
      int current[6], diff = 0, sad = 0;
      for (int k = 0; k < 4; ++k) {
        const size_t i = (k / 2) * w + k % 2;
        current[k] = row && row + 1 < h / 2 && x >= 2 && w - x >= 4
            ? pianoSigma(y + i, w, job->ySpatialThresh, NULL, 0, 0) : y[i];
        if (job->prevValid) {
          diff += current[k] - py[i];
          sad += abs(current[k] - py[i]);
        }
      }
      for (int k = 0; k < 2; ++k)
        current[k + 4] = inner ? pianoSigma(uv + k, w, job->uvSpatialThresh, y, 1 - 2 * k, job->uvLumaGate) : uv[k];
      diff = abs(diff);
      const int motionOK = job->prevValid && diff < job->blkThresh && sad < job->sadThresh;
      const int uvOK = motionOK && abs(current[4] - pc[0]) < job->uvTempThresh && abs(current[5] - pc[1]) < job->uvTempThresh;
      for (int k = 0; k < 6; ++k) {
        const int color = k >= 4, max = color ? 240 : 235;
        uint8_t *prev = color ? pc + (k - 4) : py + (k / 2) * w + k % 2;
        uint8_t *out = color ? dc + (k - 4) : dy + (k / 2) * job->strideY + k % 2;
        int v = current[k];
        if (color ? uvOK : (motionOK && abs(v - *prev) < job->pixThresh)) {
          const int slope = color ? job->uvBlkSlope : job->yBlkSlope;
          const int alpha = diff <= job->blkKnee ? (color ? job->uvMaxAlpha : job->yMaxAlpha)
                                                 : ((job->blkThresh - diff) * slope) >> 8;
          v = ((256 - alpha) * v + alpha * *prev + 128) >> 8;
        }
        *prev = *out = (uint8_t)(v < 16 ? 16 : v > max ? max : v);
      }
    }
  }
}

// Call on the serial output queue after conversion. On allocation failure keep the original frame.
static inline void pianoDenoise420v(PianoDenoise *state, uint8_t *y, size_t ys, uint8_t *uv, size_t cs,
                                    uint32_t w, uint32_t h, int level, int scalar)
{
  if (!y || !uv || !w || !h || ((w | h) & 1) || ys < w || cs < w || ys > SIZE_MAX / h ||
      cs > SIZE_MAX / (h / 2) || w > SIZE_MAX / 3 / h || level <= 0 || level > 256) {
    state->valid = 0;
    return;
  }
  const size_t area = (size_t)w * h;
  if (!state->storage || w != state->width || h != state->height) {
    state->valid = 0;
    uint8_t *storage = realloc(state->storage, 3 * area);
    if (!storage) return;
    *state = (PianoDenoise){storage, w, h, 0};
  }
  for (uint32_t i = 0; i < h; ++i) memcpy(state->storage + (size_t)i * w, y + i * ys, w);
  for (uint32_t i = 0; i < h / 2; ++i) memcpy(state->storage + area + (size_t)i * w, uv + i * cs, w);
  const int block = 16 + (20 * level >> 8), knee = block / 3;
  const int ay = 128 * level >> 8, ac = 144 * level >> 8;
  PianoDenoiseJob job = {
    w, h, state->storage, state->storage + area + area / 2, y, uv, ys, cs, state->valid, scalar,
    6 + (18 * level >> 8), 10 + (26 * level >> 8), 16 + (24 * level >> 8), block, knee,
    20 + (28 * level >> 8), 10 + (8 * level >> 8), 10 + (10 * level >> 8),
    ay, ac, (ay << 8) / (block - knee), (ac << 8) / (block - knee)
  };
  dispatch_apply_f(4, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &job, pianoDenoiseStrip);
  state->valid = 1;
}
