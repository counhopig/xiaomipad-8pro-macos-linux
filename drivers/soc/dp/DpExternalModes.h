// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// D6 timings for a future IOAV/WindowServer publisher. No allocation or I/O.
#pragma once
#include "DpLinkTrain.h"
#include "DpDsc.h"

namespace sm8750dp {

enum class DpPixelFormat : uint8_t { Rgb8, Rgb10, Ycbcr420 };

struct DpExternalAxis {
  uint16_t total, active, syncWidth, backPorch, frontPorch;
  bool positiveSync;
  constexpr bool operator==(const DpExternalAxis &) const = default;
};

struct DpExternalTiming {
  DpExternalAxis horizontal, vertical;
  uint32_t pixelHz, refresh16_16;
  bool dsc = false;
  constexpr bool operator==(const DpExternalTiming &) const = default;
};

struct DpExternalModes {
  static constexpr size_t kMaxModes = 16;
  static constexpr uint32_t kFirstTimingId = 1000;
  size_t count = 0;
  DpExternalTiming modes[kMaxModes]{};
  DpLink dscBudget{};

  constexpr uint32_t timingId(size_t index) const { return index < count ? kFirstTimingId + uint32_t(index) : 0; }
};

constexpr uint32_t kDpMaxPixelKhz = 675000;   // dp_display.h DP_MAX_PIXEL_CLK_KHZ, two pixels per INTF clock

constexpr Sm8750DpuTiming dpuTiming(const DpExternalTiming &t)
{
  const DpExternalAxis &h = t.horizontal, &v = t.vertical;
  return {h.active, h.frontPorch, h.syncWidth, h.backPorch, v.active, v.frontPorch, v.syncWidth, v.backPorch,
          t.pixelHz / 1000, !h.positiveSync, !v.positiveSync};
}

// Whether a mode goes over the link and through the DPU, compressed or as it is.
constexpr bool dpCarried(const EdidMode &mode, DpLink link, unsigned slices, DpExternalTiming &timing)
{
  const DpTiming &t = mode.timing;
  if (!mode.rgb || !dpStreamFits(t, link, slices) || t.pixelKhz / 2 > kDpMaxPixelKhz) return false;
  const uint16_t hTotal = uint16_t(t.hActive + t.hBlank), vTotal = uint16_t(t.vActive + t.vBlank);
  const uint32_t pixelHz = t.pixelKhz * 1000;
  const uint32_t framePixels = uint32_t(hTotal) * vTotal;
  const uint64_t refresh = ((uint64_t(pixelHz) << 16) + framePixels / 2) / framePixels;
  if (refresh > UINT32_MAX) return false;  // not representable in 16.16
  timing = {
    {hTotal, t.hActive, t.hSyncWidth, uint16_t(t.hBlank - t.hSyncOffset - t.hSyncWidth), t.hSyncOffset, t.hSyncPositive},
    {vTotal, t.vActive, t.vSyncWidth, uint16_t(t.vBlank - t.vSyncOffset - t.vSyncWidth), t.vSyncOffset, t.vSyncPositive},
    pixelHz, uint32_t(refresh), slices != 0,
  };
  return sm8750DpuMixers(dpuTiming(timing), slices != 0);
}

// Whether only compression brings a mode within the link.
constexpr bool dpNeedsDsc(const EdidMode &mode, DpLink link)
{
  return mode.rgb && !dpStreamFits(mode.timing, link);
}

// Keep detailed timings (including the base preferred timing) before VICs, in EDID
// order within each group. Identical rasters, clocks and syncs share an ID.
inline DpExternalModes buildDpExternalModes(const EdidInfo &edid, DpLink link, DpPixelFormat format)
{
  DpExternalModes table;
  if (format != DpPixelFormat::Rgb8 || !validDpLink(link) || link.rateKhz > kSm8750DpMaxRateKhz ||
      edid.modeCount > EdidInfo::kMaxModes || edid.tile.multiTile()) return table;

  for (unsigned source = 0; source < 2; ++source) {
    for (size_t i = 0; i < edid.modeCount; ++i) {
      const EdidMode &mode = edid.modes[i];
      DpExternalTiming timing;
      if (unsigned(mode.vic != 0) != source || !dpCarried(mode, link, 0, timing)) continue;
      size_t index = 0;
      while (index < table.count && table.modes[index] != timing) ++index;
      if (index != table.count) continue;
      table.modes[table.count++] = timing;
      if (table.count == DpExternalModes::kMaxModes) return table;
    }
  }
  return table;
}

// The modes only compression brings within the link, in the same order after the others, whose places, IDs and default stay.
inline void addCompressedModes(DpExternalModes &table, const EdidInfo &edid, DpLink link, const DpDscSinkCaps &sink)
{
  if (!sink.versionMinor || !validDpLink(link) || link.rateKhz > kSm8750DpMaxRateKhz ||
      edid.modeCount > EdidInfo::kMaxModes || edid.tile.multiTile()) return;
  table.dscBudget = link;
  for (unsigned source = 0; source < 2; ++source) {
    for (size_t i = 0; i < edid.modeCount && table.count < DpExternalModes::kMaxModes; ++i) {
      const EdidMode &mode = edid.modes[i];
      const DpTiming &t = mode.timing;
      DpExternalTiming timing;
      if (unsigned(mode.vic != 0) != source || !dpNeedsDsc(mode, link)) continue;
      const auto config = dpDscConfig(t.hActive, t.vActive, t.pixelKhz, sink);
      if (!config.slices || !dpCarried(mode, link, config.slices, timing)) continue;
      size_t index = 0;
      while (index < table.count && table.modes[index] != timing) ++index;
      if (index == table.count) table.modes[table.count++] = timing;
    }
  }
}

} // namespace sm8750dp
