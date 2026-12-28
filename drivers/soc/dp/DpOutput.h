// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stream handoff adapted from yzddmr6/onepluspad-2pro-macos 94d3ce3d8e.
// The owner supplies an open source and a reserved output. No port ownership here.
#pragma once
#include "DpHotplug.h"
#include "../../common/include/Sm8750DpClient.h"

namespace sm8750dp {

template <class Source, class Scanout>
struct DpOutput {
  Source &source;
  Scanout &scanout;
  bool scanning = false;

  DpAuxStatus auxRead(uint32_t address, uint8_t *bytes, size_t size) { return source.auxRead(address, bytes, size); }
  DpAuxStatus auxWrite(uint32_t address, const uint8_t *bytes, size_t size) { return source.auxWrite(address, bytes, size); }
  DpAuxStatus readEdid(size_t offset, uint8_t *bytes, size_t size) { return source.readEdid(offset, bytes, size); }
  bool setPhy(uint32_t rate, unsigned lanes, bool enhanced, unsigned swing, unsigned pre)
  {
    return source.setPhy(rate, lanes, enhanced, swing, pre);
  }
  void setPattern(DpTrainingPattern pattern) { source.setPattern(pattern); }
  void delayUs(unsigned us) { source.delayUs(us); }
  bool compress(const Sm8750DpuDscConfig &config) { return source.compress(config); }
  bool startStream(DpLink link, const DpExternalTiming &mode)
  {
    if (mode.dsc != bool(source.dsc().slices) || !source.videoOn(link, mode)) return false;
    scanning = scanout(Sm8750DpuOutputRequest{sizeof(Sm8750DpuOutputRequest), kSm8750DpuOutputVersion,
                                              kSm8750DpuOutputStart, dpuTiming(mode), source.dsc()});
    return scanning;
  }
  void teardown()
  {
    source.videoIdle();
    if (scanning)
      scanout(Sm8750DpuOutputRequest{sizeof(Sm8750DpuOutputRequest), kSm8750DpuOutputVersion, kSm8750DpuOutputStop, {}, {}});
    scanning = false;
    source.linkOff();
  }
};

inline bool publishModes(const DpExternalModes &table, size_t current, Sm8750DpDisplay &display)
{
  static_assert(DpExternalModes::kMaxModes == Sm8750DpDisplay::kModes);
  if (current >= table.count || table.count > display.kModes) return false;
  display.count = uint32_t(table.count);
  display.current = uint32_t(current);
  for (size_t i = 0; i < table.count; ++i)
    display.modes[i] = {dpuTiming(table.modes[i]), table.timingId(i), table.modes[i].refresh16_16};
  return true;
}

} // namespace sm8750dp
