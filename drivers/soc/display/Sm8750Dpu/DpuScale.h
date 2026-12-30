// SPDX-License-Identifier: BSD-2-Clause-Patent
// QSEED register facts: yzddmr6/linux-sm8750 msm/dpu1 at 658c139dd9f3f51acd019545febb65f7a7956be2
// (dpu_hw_util.c, dpu_hw_sspp.c, catalog/dpu_12_0_sm8750.h), OnePlus SM8750 kernel
// (OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750 d50b305f7da9e147,
// sde_plane.c, sde_hw_sspp.c, sde_hw_util.c), and vendor libqseed3.so QSEED3_V1_10_LITE.
// Independent implementation.
#pragma once
#include <stdint.h>
#if !defined(PIANO_PUBLIC_PREBUILT)
#include "DpuScaleLut.h"
#endif

namespace sm8750dpu {
namespace scale {

#if defined(PIANO_PUBLIC_PREBUILT)
// A separable linear kernel needs only the middle two taps. QSEED uses 64
// phases with 8-bit weights, symmetry at phase 32 and zero for unit weight.
constexpr unsigned kSepLuts = 10, kSepLutWords = 33;
struct LinearFilter {
  constexpr uint32_t operator[](unsigned phase) const {
    const unsigned right = 4 * phase;
    return ((256 - right) & 255) << 16 | right << 8;
  }
};
constexpr LinearFilter kSepLut[kSepLuts] = {};
#endif

constexpr uint32_t kUnitStep = 1u << 21;
constexpr uint32_t kMaxPhaseStep = (1u << 24) - 1;
constexpr uint32_t kQseed4Version = 0x3004;
// Support terms (5 H, 1 V) and the Q21 phase bias (0x4000) from libqseed3.so for QSEED3_V1_10_LITE.
constexpr uint32_t kHalfSupportH = 5;
constexpr uint32_t kHalfSupportV = 1;
constexpr int64_t kInitPhaseRound = 0x4000;
// RGB8, separable filter from the coefficient LUT, blend, scaler enabled; base is opaque.
constexpr uint32_t kOpModeSeparableOpaque = (1u << 31) | (2u << 16) | (1u << 14) | 1u;
constexpr uint32_t kPixelExtension = 1u << 31;   // SRC_OP_MODE: the explicit pixel-extension region
constexpr uint32_t kLutY = 0x100, kLutCtrl = 0xa4c, kLutSwap = 1u;

inline int64_t floorShift(int64_t v, unsigned shift)
{
  const int64_t mask = (int64_t(1) << shift) - 1;
  return v >= 0 ? (v >> shift) : -(((-v) + mask) >> shift);
}

// The stock display stack's filter for a phase step (libqseed3.so QSEED3_V1_10_LITE DetFlags): the larger of the
// horizontal and vertical steps picks a table, from the sharpest at 1:1 or upscaling to the widest at 4:1 and beyond.
inline unsigned lutRow(uint32_t stepX, uint32_t stepY)
{
  static constexpr uint32_t kBelow[kSepLuts - 1] = {
    kUnitStep + 1, kUnitStep * 5 / 4, kUnitStep * 3 / 2, kUnitStep * 7 / 4, kUnitStep * 2,
    kUnitStep * 5 / 2, kUnitStep * 3, kUnitStep * 7 / 2, kUnitStep * 4,
  };
  const uint32_t step = stepX > stepY ? stepX : stepY;
  unsigned row = 0;
  while (row < kSepLuts - 1 && step >= kBelow[row])
    ++row;
  return row;
}

struct Axis {
  uint32_t first = 0, count = 0, step = 0, phase = 0, req = 0, preload = 0;
  uint8_t leftFtch = 0, rightFtch = 0;
};

// One global phase progression across source-split pipes, matching libqseed3.so QSEED3_V1_10_LITE
// (cal_phase_step_for_qseed3, cal_init_phase_core, cal_num_extended_pels_for_qseed3, qseed3_calc):
// SSPP_SRC_XY/SRC_SIZE keep the pipe's own ROI [first, first + count), SSPP_SW_PIX_EXT overfetches
// neighbour pixels within the crop with the vendor's zero repeat fields, and preload plus the U0.21
// initial phase encode the pipe's starting sample coordinate.
inline bool axis(uint32_t source, uint32_t panel, uint32_t begin, uint32_t count,
                 uint32_t halfSupport, Axis &a)
{
  if (!source || !panel || !count || begin >= panel || count > panel - begin || source > 8192)
    return false;
  a.first = uint32_t(uint64_t(begin) * source / panel);
  const uint32_t end = uint32_t(uint64_t(begin + count) * source / panel);
  a.count = end - a.first;
  const uint64_t step = (uint64_t(source) << 21) / panel;
  if (!a.count || !step || step > kMaxPhaseStep)
    return false;
  a.step = uint32_t(step);
  const int64_t baseInit = floorShift(int64_t(a.step) - int64_t(kUnitStep), 1) + kInitPhaseRound;
  const int64_t rawIp = baseInit + int64_t(begin) * a.step - (int64_t(a.first) << 21);
  const int64_t numExtLeft = int64_t(halfSupport) - floorShift(rawIp, 21);
  const int64_t diffR = rawIp + int64_t(count - 1) * a.step - (int64_t(a.count - 1) << 21);
  const int64_t numExtRight = floorShift(diffR, 21) + int64_t(halfSupport) + 1;
  if (numExtLeft < 0 || numExtRight < 0)
    return false;
  const int64_t availRight = int64_t(source) - int64_t(a.first) - int64_t(a.count);
  const int64_t left = numExtLeft < int64_t(a.first) ? numExtLeft : int64_t(a.first);
  const int64_t right = numExtRight < availRight ? numExtRight : availRight;
  const int64_t preload = left - numExtLeft + 2 * (int64_t(halfSupport) + 1);
  if (left > 0xff || right > 0xff || preload < 0 || preload > 0x7f)
    return false;
  a.phase = uint32_t(uint64_t(rawIp) & (kUnitStep - 1));
  a.leftFtch = uint8_t(left);
  a.rightFtch = uint8_t(right);
  a.req = a.count + uint32_t(left) + uint32_t(right);
  a.preload = uint32_t(preload);
  return true;
}

// Restore the saved register words. The Y/RGB coefficient LUT only feeds an enabled scaler.
constexpr uint32_t kRegs[] = {
  0x000, 0x008, 0x038, 0x100, 0x104, 0x108, 0x110, 0x114, 0x118, 0x120, 0x124, 0x128,
  0xa04, 0xa10, 0xa14, 0xa18, 0xa1c, 0xa20, 0xa40, 0xa44, 0xa48, 0xa90, 0xa94, 0xa98, 0xa9c,
};
constexpr unsigned kCount = sizeof(kRegs) / sizeof(kRegs[0]);

struct Saved {
  uint32_t value[kCount] = {};
  uint32_t x = 0, y = 0, w = 0, h = 0;
  bool valid = false;
};

template <class Hw>
bool capture(Hw &hw, uint64_t b, Saved &s, uint32_t panelW, uint32_t panelH)
{
  s.valid = false;
  if (hw.rd(b + 0xa00) != kQseed4Version)
    return false;
  for (unsigned i = 0; i < kCount; ++i)
    s.value[i] = hw.rd(b + kRegs[i]);
  const uint32_t src = s.value[0], xy = s.value[1], out = hw.rd(b + 0xc);
  s.x = xy & 0xffff;
  s.y = xy >> 16;
  s.w = src & 0xffff;
  s.h = src >> 16;
  s.valid = s.w > 0 && s.h > 0 && src == out && s.x + s.w <= panelW && s.y + s.h <= panelH && !(s.value[12] & 1);
  return s.valid;
}

// Follow adjacent source rectangles from the left edge. Positive widths ensure
// each step consumes a distinct pipe even when the survey order is reversed.
inline bool coversPanel(const Saved *s, unsigned count, uint32_t panelW, uint32_t panelH)
{
  if (!s || !count || count > 4 || !panelH)
    return false;
  uint32_t x = 0;
  for (unsigned n = 0; n < count; ++n) {
    unsigned i = 0;
    while (i < count && s[i].x != x) ++i;
    if (i == count || !s[i].valid || s[i].y || s[i].h != panelH || !s[i].w || s[i].w > panelW - x)
      return false;
    x += s[i].w;
  }
  return x == panelW;
}

template <class Hw>
void restore(Hw &hw, uint64_t b, const Saved &s)
{
  if (!s.valid)
    return;
  for (unsigned i = 0; i < kCount; ++i)
    hw.wr(b + kRegs[i], s.value[i]);
}

// SSPP_SRC_XY packs two 16-bit coordinates. Every pipe starts inside the crop.
inline bool cropFits(uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh)
{
  constexpr uint32_t limit = 1u << 16;
  return uint64_t(sx) + sw <= limit && uint64_t(sy) + sh <= limit;
}

inline bool supported(const Saved &s, uint32_t sw, uint32_t sh, uint32_t pw, uint32_t ph)
{
  Axis x, y;
  return s.valid && axis(sw, pw, s.x, s.w, kHalfSupportH, x) && axis(sh, ph, s.y, s.h, kHalfSupportV, y);
}

template <class Hw>
void loadLut(Hw &hw, uint64_t b, unsigned row)
{
  // Linux _dpu_hw_setup_scaler3lite_lut: 33 words at COEF_LUT, then LUT_CTRL swap to the new table.
  const auto &lut = kSepLut[row];
  for (unsigned i = 0; i < kSepLutWords; ++i)
    hw.wr(b + 0xa00 + kLutY + 4 * i, lut[i]);
  hw.wr(b + kLutCtrl, kLutSwap);
}

// QSEED3_V1_10_LITE, RGB plane 0 only. Ignore unused chroma/alpha,
// unreliable mode bits 31/14, coefficient RAM and the swap strobe.
// SSPP format/decompression belongs to the independent UBWC path.
constexpr uint32_t stableMask(uint32_t offset)
{
  // Each word packs the same field in its two 16-bit halves.
  constexpr auto pair = [](uint32_t field) { return field | (field << 16); };
  switch (offset) {
  case 0x000: case 0x108: case 0xa40: case 0xa48: return pair(0x3fff); // sizes
  case 0x008: return UINT32_MAX; // packed crop origin
  case 0x038: return kPixelExtension;
  case 0x100: case 0x104: return pair(0xff00); // fetch amounts
  case 0xa04: return (3u << 16) | 1u; // separable filter selection and enable
  case 0xa10: case 0xa14: return kMaxPhaseStep;
  case 0xa20: return 0x7f7f; // horizontal and vertical RGB preload
  case 0xa90: case 0xa94: return kUnitStep - 1;
  default: return 0;
  }
}

// Replay the same split geometry into a read-only sink after CTL_FLUSH
// clears. Confirm a mismatch on the same bits before retiring scaling.
template <class Hw>
struct Readback {
  Hw &hw;
  uint64_t base;
  uint32_t mismatch = 0, offset = 0;
  void wr(uint64_t address, uint32_t expected)
  {
    const uint32_t mask = stableMask(uint32_t(address - base));
    if (!mask || mismatch) return;
    const uint32_t delta = (hw.rd(address) ^ expected) & mask;
    if (delta) {
      mismatch = delta & (hw.rd(address) ^ expected);
      offset = uint32_t(address - base);
    }
  }
};

// Returns the coefficient table written, kSepLuts if nothing was.
template <class Hw>
unsigned program(Hw &hw, uint64_t b, const Saved &s, uint32_t sw, uint32_t sh,
                 uint32_t pw, uint32_t ph, uint32_t sx, uint32_t sy)
{
  Axis x, y;
  if (!s.valid || !cropFits(sx, sy, sw, sh) ||
      !axis(sw, pw, s.x, s.w, kHalfSupportH, x) || !axis(sh, ph, s.y, s.h, kHalfSupportV, y))
    return kSepLuts;
  const uint32_t size = (y.count << 16) | x.count;
  const uint32_t reqSize = (y.req << 16) | x.req;
  const uint32_t lrExt = (uint32_t(x.rightFtch) << 24) | (uint32_t(x.leftFtch) << 8);
  const uint32_t tbExt = (uint32_t(y.rightFtch) << 24) | (uint32_t(y.leftFtch) << 8);
  const uint32_t preload = (y.preload << 24) | (x.preload << 16) | (y.preload << 8) | x.preload;
  hw.wr(b + 0x000, size);
  hw.wr(b + 0x008, ((sy + y.first) << 16) | (sx + x.first));
  hw.wr(b + 0x038, s.value[2] | kPixelExtension);
  for (unsigned c = 0; c < 3; ++c) {
    const uint32_t ext = 0x100 + c * 0x10;
    hw.wr(b + ext, lrExt);
    hw.wr(b + ext + 4, tbExt);
    hw.wr(b + ext + 8, reqSize);
  }
  hw.wr(b + 0xa10, x.step);
  hw.wr(b + 0xa14, y.step);
  hw.wr(b + 0xa18, x.step);
  hw.wr(b + 0xa1c, y.step);
  hw.wr(b + 0xa20, preload);
  hw.wr(b + 0xa40, reqSize);
  hw.wr(b + 0xa44, reqSize);
  hw.wr(b + 0xa48, (s.h << 16) | s.w);
  hw.wr(b + 0xa90, x.phase);
  hw.wr(b + 0xa94, y.phase);
  hw.wr(b + 0xa98, x.phase);
  hw.wr(b + 0xa9c, y.phase);
  const unsigned row = lutRow(x.step, y.step);
  loadLut(hw, b, row);
  hw.wr(b + 0xa04, kOpModeSeparableOpaque);
  return row;
}

} // namespace scale
} // namespace sm8750dpu
