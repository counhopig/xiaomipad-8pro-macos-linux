// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stream handoff adapted from yzddmr6/onepluspad-2pro-macos 94d3ce3d8e.
// The owner supplies an open source and a reserved output. No port ownership here.
#pragma once
#include "DpHotplug.h"
#include "../../common/include/Sm8750DpClient.h"

namespace sm8750dp {

// Serialized by the port host lock. Only the sleeping caller owns the
// ticket storage. Passes carry the generation and timing by value.
struct DpSelections {
  struct Ticket {
    Sm8750DpuTiming target{}, actual{};
    Sm8750DpState state{};
    int32_t result = 0;
    bool done = false;
  };
  Sm8750DpDisplay table{};
  Sm8750DpuTiming choice{};
  uint64_t epoch = 0, sequence = 0, generation = 0;
  Ticket *pending = nullptr;
  bool admits(const Sm8750DpModeRequest &r) const {
    if (r.epoch == epoch && sm8750DpNewer(r.sequence, sequence))
      for (unsigned i = 0; i < table.count; ++i)
        if (r.timing == table.modes[i].timing) return true;
    return false;
  }
  void begin(Ticket &ticket, const Sm8750DpModeRequest &r) {
    generation = sm8750DpNext(generation);
    sequence = r.sequence;
    ticket.target = r.timing;
    pending = &ticket;
  }
  bool owns(uint64_t token) const { return pending && token == generation; }
  template<class Wake>
  void finish(uint64_t token, int32_t result, Wake wake) {
    if (!owns(token)) return;
    Ticket *t = pending;
    pending = nullptr;
    t->result = result;
    t->done = true;
    wake(t);
  }
  void commit(uint64_t token, const Sm8750DpDisplay &d, Sm8750DpState state) {
    if (!table.count) { epoch = sm8750DpNext(epoch); sequence = 0; }
    table = d;
    const auto actual = d.modes[d.current].timing;
    if (!token || owns(token)) choice = actual;
    if (owns(token)) {
      pending->actual = actual;
      pending->state = state;
    }
  }
};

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
