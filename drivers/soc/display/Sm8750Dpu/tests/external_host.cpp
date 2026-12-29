// SPDX-License-Identifier: BSD-2-Clause-Patent
// Two-lane dock, controller-to-DPU handoff and external-only register writes.
#include <cassert>
#include <cstdio>
#include <map>
#include "DpuOutput.h"
#include "DpOutput.h"
#include "GopExternal.h"

using namespace sm8750dp;
using namespace sm8750dpu;

struct Registers {
  std::map<uint64_t, uint32_t> values;
  uint32_t rd(uint64_t address) { return values[address]; }
  void wr(uint64_t address, uint32_t word)
  {
    assert((address >= output::intf(0) && address < output::intf(kIntfStride)) ||
           (address >= dsc::kBlock && address < dsc::kBlock + kDscStride));
    values[address] = word;
  }
};

struct Source {
  Sm8750DpuDscConfig cfg{};
  bool running = false, idle = false;
  const auto &dsc() const { return cfg; }
  bool compress(const Sm8750DpuDscConfig &config) { cfg = config; return cfg.slices; }
  bool videoOn(DpLink link, const DpExternalTiming &mode)
  {
    assert(link.lanes == 2 && !running && dpCarries(link, mode.pixelHz / 1000, {mode.horizontal.active, cfg.slices}));
    running = true;
    idle = false;
    return true;
  }
  void videoIdle() { idle = true; }
  void linkOff() { assert(idle); running = false; cfg = {}; }
};

int main()
{
  const uint8_t support[16]{1, 0x21, 0, 0, 0x0a, 0, 1, 0, 0, 1, 2, 1, 8};
  const auto caps = dpDscSinkCaps(support);
  EdidInfo info{};
  info.modes[0].timing = edid_detail::vicTiming(16);
  info.modes[1].timing = edid_detail::vicTiming(118);
  info.modes[2].timing = {967330, 5120, 360, 24, 96, 2880, 62, 48, 8, true, false};
  info.modeCount = 3;
  static_assert(kPanelLinks == 2 && kExternal && kExternalMixer == 4);
  static_assert(output::kCtl == 1 && output::kIntf == 0);
  static_assert(output::kPipe[0] == 4 && output::kPipe[1] == 5 && output::kCursorPipe == 6);
  Survey boot{};
  auto &panel = boot.ctls[0];
  panel.intfActive = 6;
  panel.layerActive = 15;
  panel.dscActive = 15;
  panel.pipeActive = (3u << 16) | (3u << 4);
  assert(output::available(boot));
  for (auto field : {&panel.layerActive, &panel.dscActive}) {
    *field |= 16;
    assert(!output::available(boot));
    *field &= ~16u;
  }
  for (unsigned bit : {1u, 2u, 4u}) {
    panel.fetchActive = bit;
    assert(!output::available(boot));
  }
  panel.fetchActive = 0;
  boot.ctls[1].wbActive = 1;
  assert(!output::available(boot));
  boot.ctls[1].wbActive = 0;
  assert(output::available(boot));
  constexpr DpLink dock{kDpHbr3Khz, 2};
  auto table = buildDpExternalModes(info, dock, DpPixelFormat::Rgb8);
  assert(table.count == 1);
  const auto original = table.modes[0];
  addCompressedModes(table, info, dock, {});
  assert(table.count == 1);
  addCompressedModes(table, info, dock, caps);
  addCompressedModes(table, info, dock, caps);
  assert(table.count == 3 && table.modes[0] == original && table.modes[1].dsc && table.modes[2].dsc);
  assert(buildDpExternalModes(info, {kDpHbr3Khz, 4}, DpPixelFormat::Rgb8).count == 2);
  Sm8750DpDisplay display{};
  assert(publishModes(table, 1, display) && display.current == 1);
  assert(gopexternal::largest(display).width == 5120 && gopexternal::largest(display).height == 2880);
  assert(gopexternal::hertz(*gopexternal::findMode(display, 1001)) == 120);
  assert(gopexternal::hertz(*gopexternal::findMode(display, 1002)) == 60);
  assert(!gopexternal::findMode(display, 1003));
  Registers hw;
  Source source;
  auto scanout = [&](const Sm8750DpuOutputRequest &r) {
    assert(source.running && r.size == sizeof r && r.version == kSm8750DpuOutputVersion);
    if (r.op == kSm8750DpuOutputStop) {
      assert(source.idle);
      if (source.cfg.slices)
        for (unsigned i = 0; i < 2; ++i) dsc::stop(hw, i);
      return true;
    }
    assert(!source.idle && r.op == kSm8750DpuOutputStart);
    output::timing(hw, r.timing, r.dsc);
    if (r.dsc.slices)
      for (unsigned i = 0; i < 2; ++i) dsc::start(hw, i, r.dsc, 4 + i);
    return true;
  };
  DpOutput out{source, scanout};
  for (unsigned i : {1u, 2u, 0u}) {
    const auto &m = table.modes[i];
    if (m.dsc) {
      assert(!out.startStream(dock, m));
      assert(out.compress(dpDscConfig(m.horizontal.active, m.vertical.active, m.pixelHz / 1000, caps)));
      assert(source.cfg.slices == 4);
    }
    assert(out.startStream(dock, m));
    assert((hw.rd(output::intf(kIntfHsyncCtl)) >> 16) == m.horizontal.total / 2u);
    assert(bool(hw.rd(output::intf(kIntfConfig2)) & output::kConfig2Compressed) == m.dsc);
    if (m.dsc) {
      const auto data = hw.rd(output::intf(kIntfDataHctl));
      assert((data >> 16) + 1 - (data & 0xffff) == source.cfg.lineClocks());
      for (unsigned n = 0; n < 2; ++n) assert(hw.rd(dsc::kBlock + kDscCtl[n] + dsc::kCfg));
    }
    out.teardown();
    assert(!source.running);
    for (unsigned n = 0; n < 2; ++n) assert(!hw.rd(dsc::kBlock + kDscCtl[n] + dsc::kCfg));
  }
  puts("external_host: UHD120 and 5K60 on two lanes, uncompressed restore and isolated writes passed");
}
