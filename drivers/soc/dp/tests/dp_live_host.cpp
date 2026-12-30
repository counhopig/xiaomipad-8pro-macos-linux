// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// DpRuntime and DpSource against the register model: what each step needs has to be on when it runs, the words of a stream are
// Linux's, and whatever ends a plug leaves everything off.
#include "DpLiveModel.h"

namespace {
using namespace sm8750dp;
using namespace sm8750dp::test;

void testModeRollback()
{
  for (bool reject : {true, false}) {
    Rig rig;
    rig.d.confirm = true;
    rig.port(true);
    rig.run();
    auto &m = rig.m;
    const auto uhd = m.scanned;
    const auto epoch = m.selections.epoch;
    rig.d.mode = m.shown.modes[1].timing;
    ++rig.d.token;
    rig.run();
    const auto prior = m.shown;
    CHECK(prior.count == 3 && m.scanned.width == 2560);
    rig.d.mode = uhd;
    ++rig.d.token;
    if (reject) m.rejectWidth = 3840;
    else m.goodRate = kDpHbr2Khz;
    rig.run();
    CHECK(m.shown == prior && m.scanned.width == 2560);
    CHECK(m.selections.epoch == epoch && std::find(m.log.begin(), m.log.end(), "unplugged") == m.log.end());
    m.rejectWidth = 0;
    m.goodRate = kDpHbr3Khz;
    ++rig.d.token;
    rig.run();
    CHECK(m.scanned == uhd && m.selections.epoch == epoch);
  }

  Rig r;
  r.port(true);
  CHECK(r.run() == kUp);
  r.d.confirm = true;
  const auto previous = r.m.scanned;
  r.d.mode = r.m.shown.modes[1].timing;
  r.m.rejectWidth = r.d.mode.width;
  r.run();
  CHECK(r.m.announced && r.m.scanning && r.m.scanned == previous);
  CHECK(std::find(r.m.log.begin(), r.m.log.end(), "unplugged") == r.m.log.end());
}

void testFailedChoice()
{
  for (bool unplug : {false, true}) {
    Rig r;
    r.d.confirm = true;
    r.port(true);
    r.run();
    const auto prior = r.m.scanned;
    r.d.mode = r.m.shown.modes[1].timing;
    r.m.rejectWidth = r.d.mode.width;
    r.m.lateStop = true;
    r.pass();
    CHECK(r.out.quarantined() && r.m.held && r.m.announced && r.m.retryMs);
    if (unplug) r.port(false);
    r.m.stopFails = false;
    r.run();
    CHECK(!r.out.quarantined() && r.m.announced != unplug);
    if (!unplug) CHECK(r.m.scanning && r.m.scanned == prior);
    else r.m.off();
  }
  Rig r;
  r.d.confirm = true;
  r.port(true);
  r.run();
  r.d.mode = r.m.shown.modes[1].timing;
  r.m.startFails = true;
  r.run();
  CHECK(!r.m.announced && !r.m.scanning && !r.m.held);
}

void testConfirmedModes()
{
  for (bool simulated : {false, true}) {
    Rig r;
    if (simulated) r.out.test = &kTest2160p60;
    r.d.confirm = true;
    r.port(true);
    r.run();
    const auto initial = r.m.scanned;
    const auto next = r.m.shown.modes[1].timing;
    ++r.d.token;
    r.d.mode = next;
    r.m.current = false;
    CHECK(r.run().empty() && r.m.scanned == initial);
    r.m.current = true;
    r.run();
    CHECK(r.m.scanned == next && r.m.freezes == 1 && r.m.announced);
    r.d.mode = initial;
    r.run();
    CHECK(r.m.scanned == initial && r.m.freezes == 2);
    r.m.refuse = true;
    CHECK(r.run() == Log{"plugged"});
    r.d.token = 0;
    r.m.refuse = false;
    CHECK(r.run() == Log{"plugged"} && r.run().empty());
    r.d.on = false;
    r.m.stopFails = true;
    r.pass();
    CHECK(r.out.quarantined() && r.m.held && r.m.scanning);
    r.m.stopFails = false;
    r.run();
    CHECK(!r.m.scanning && r.m.announced && r.m.log.back() == "resting");
    ++r.d.token;
    r.d.mode = next;
    CHECK(r.run() == Log{"resting"} && r.m.shown.current == 1 && !r.m.scanning);
    r.d.token = 0;
    r.d.on = true;
    r.m.rejectWidth = next.width;
    r.pass();
    CHECK(!r.m.scanning && r.m.announced && r.m.retryMs);
    r.run();
    CHECK(r.m.scanning && r.m.scanned == initial && r.m.shown.current == 0);
    r.d.mode = initial;
    r.port(false);
    r.run();
    r.m.off();
  }
}

void testDeferredUnplug()
{
  for (bool replaced : {false, true}) {
    Rig r;
    r.m.edid = makeEdid(kUhd60Rb, {Block{2, 3, 4, 0x40}});
    r.port(true);
    r.run();
    r.m.soundAskedFor = true;
    CHECK(r.run() == Log{"sound on"});
    r.m.stopFails = true;
    r.port(false);
    CHECK((r.run() == Log{"sound none", "stop"}));
    CHECK(r.out.quarantined() && r.m.scanning && r.m.announced && r.m.linkClocks());
    r.port(true);
    CHECK(r.run() == Log{"stop"} && r.m.announced);
    if (replaced) {
      r.out.clientChanged();
      r.m.announced = false;
    }
    r.m.stopFails = false;
    Log expected = kDown;
    if (replaced) expected.pop_back();
    expected.insert(expected.end(), kUp.begin(), kUp.end());
    expected.push_back("sound ready");
    CHECK(r.run() == expected && r.run().empty());
  }
}

void testHbr3Training()
{
  Rig fast;
  fast.m.caps[3] |= 0x80;
  fast.port(true);
  CHECK(fast.run() == kUp && fast.m.turbo && fast.m.trained && !fast.m.sinkPattern);
  CHECK(fast.m.sinkLink[0] == 0x1e && fast.out.link().rateKhz == 810000);
  bool scrambled = false;
  for (auto [block, offset, value] : fast.m.writes)
    if (block == 3 && offset == 0x102 && value == 7) scrambled = true;
  CHECK(scrambled);
  fast.port(false);
  CHECK(fast.run() == kDown);
  fast.m.off();

  // Force the preferred 500 MHz mode down the complete two-lane rate ladder.
  // Observe actual DPCD writes and mainlink states, including scrambled TPS4.
  for (uint8_t revision : {0x13, 0x14}) {
    for (uint8_t support : {0, 0x80}) {
      Rig r;
      r.m.caps[0] = revision;
      r.m.caps[2] |= 0x40;
      r.m.caps[3] |= support;
      r.m.goodRate = kDpRbrKhz;
      r.port(true);
      r.run();
      std::vector<uint32_t> rates, patterns, source;
      for (auto [block, offset, value] : r.m.writes) {
        if (block == 3 && offset == 0x100) rates.push_back(value);
        if (block == 3 && offset == 0x102) patterns.push_back(value);
        if (block == uint32_t(DpBlock::Dp) && offset == kLink + kLinkStateCtrl && (value & 0xf))
          source.push_back(value);
      }
      const bool tps4 = revision >= 0x14 && support;
      CHECK((rates == std::vector<uint32_t>{0x1e, 0x14, 0x0a, 0x06}));
      CHECK((patterns == std::vector<uint32_t>{0x21, 0, 0x21, 0, 0x21, 0, 0x21, tps4 ? 7u : 0x23u, 0}));
      CHECK((source == std::vector<uint32_t>{1, 1, 1, 1, tps4 ? 8u : 4u}));
      CHECK(!r.m.turbo && !r.m.sinkPattern);
      r.port(false);
      r.run();
      r.m.off();
    }
  }
}

void testPlug()
{
  Rig r;
  CHECK(r.run().empty());
  r.port(true);
  CHECK(r.run() == kUp && r.out.status() == Hotplug::Active);
  CHECK(r.out.link().rateKhz == kDpHbr3Khz && r.out.link().lanes == 2 && r.usb3() && r.m.trained && !r.m.sinkPattern);
  // 500 MHz UHD fits the piano two-lane TU budget with FS/FE reserved.
  CHECK(r.link(kLinkConfigCtrl) == 0x4157 && r.link(kLinkTotalHorVer) == (2222u << 16 | 4000) && r.link(kLinkStart) == (59u << 16 | 112));
  CHECK(r.link(kLinkSync) == (0x80000000u | 5u << 16 | 32) && r.link(kLinkActiveHorVer) == (2160u << 16 | 3840));
  CHECK(uint64_t(r.link(kLinkMvid)) * kDpHbr3Khz == uint64_t(500000) * r.link(kLinkNvid));
  CHECK(r.link(kLinkMisc) == 0x21 && r.link(kLinkLaneMap) == 0xe4 && r.link(kLinkMainlinkCtrl) == 0x3800001);
  CHECK(r.m.reg(DpBlock::Dp, kP0 + kP0IntfConfig) & 0x10);
  CHECK(r.m.reg(DpBlock::DispCc, kCcDpPixel0Rcg + kRcgCfg) == 0x2200);
  // Two lanes the plain way round: the pair away from USB.
  CHECK(r.m.reg(DpBlock::Qmp, kQmpDpPhy + kDpPhyPdCtl) == 0x75 && r.m.reg(DpBlock::Qmp, kQmpDpPhy + kDpPhyMode) == 0x5c);
  CHECK(r.m.reg(DpBlock::Qmp, kComMode) == 3);

  const Sm8750DpDisplay &s = r.m.shown;
  CHECK(std::string(s.vendor) == "TST" && std::string(s.name) == "UHD 60" && s.serial == 7 && s.widthMm == 600 && s.heightMm == 340);
  CHECK(s.count == 3 && !s.current && s.modes[0].timing.pixelKhz == 500000);
  CHECK(s.modes[1].timing == dpuTiming(kTest1440p60) && s.modes[1].refresh == kTest1440p60.refresh16_16 && s.modes[2].timing.width == 1920);
  CHECK(s.modes[0].id == 1000 && s.modes[2].id == 1002);

  CHECK(r.run().empty());
  r.port(false);
  CHECK(r.run() == kDown);
  r.m.off();
  const unsigned quiet = r.m.transfers;
  CHECK(r.run().empty() && r.m.transfers == quiet);
}

// 5120x2880 at 60 Hz and the VICs at 594 MHz are beyond two lanes.
std::vector<uint8_t> wideMonitor()
{
  Block block{0x70, 0x12, 23, 3, 0, 3, 1, 20, 0xdc, 0x79, 1, 0x84, 0xff, 19, 103, 1, 23, 128, 95, 0, 63, 11, 61, 0, 47, 0, 7, 0};
  checksum(block, 1, 28);
  return makeEdid(kUhd60Rb, {kCta, block});
}
constexpr std::array<uint8_t, 16> kDsc12{1, 0x21, 0, 0, 0x0a, 0, 1, 0, 0, 1, 2, 1, 8};   // two or four slices of 340 MHz

void testCompressionStepDown()
{
  // EDID DTD: 3920 x 2222 at 522.61 MHz, just below two-lane HBR3's RGB limit.
  constexpr Descriptor reduced{0x25, 0xcc, 0, 80, 0xf0, 0x70, 62, 0x80, 8, 32, 0x35, 0, 0, 0, 0, 0, 0, 0x1a};
  static_assert(dpCarries({kDpHbr3Khz, 2}, 522610) && !dpCarries({kDpHbr2Khz, 2}, 522610));
  for (bool corrects : {true, false}) {
    Rig r;
    r.m.edid = makeEdid(reduced, {Block{2, 3, 7, 0, 0x42, 16, 97}});
    r.m.dsc = kDsc12;
    r.m.goodRate = kDpHbr2Khz;
    r.m.corrects = corrects;
    r.port(true);
    r.run();
    CHECK(r.out.status() == Hotplug::Active && r.out.link().lanes == 2);
    std::vector<unsigned> rates;
    for (auto [block, address, value] : r.m.writes)
      if (block == 3 && address == 0x100) rates.push_back(value);
    CHECK(rates.size() == (corrects ? 3u : 4u) && rates[0] == 0x1e && rates[1] == 0x14 && rates[2] == 0x0a);
    CHECK(r.out.link().rateKhz == kDpHbrKhz && !dpCarries(r.out.link(), 594000, {3840, 2}));
    CHECK(r.m.shown.count == (corrects ? 2u : 1u) && r.m.shown.modes[0].timing.pixelKhz == 148500);
    CHECK(r.m.scanned.pixelKhz == (corrects ? 522610u : 148500u));
    CHECK(bool(r.m.scannedDsc.slices) == corrects && r.m.dscOn == corrects && r.m.fecReady == corrects);
    CHECK(bool(r.link(kLinkMainlinkCtrl) & kMainlinkFec) == corrects && bool(r.link(kLinkCompressionCtrl)) == corrects);
    CHECK(r.run().empty());
    r.port(false);
    r.run();
    r.m.off();
  }
}

void testCompressed()
{
  for (unsigned offset : {2u, 1u}) {
    Rig rig;
    auto &m = rig.m;
    rig.d.confirm = true;
    m.edid = wideMonitor();
    m.dsc = kDsc12;
    rig.port(true);
    rig.run();
    auto expected = m.shown;
    const auto epoch = m.selections.epoch;
    CHECK(expected.count == 6 && expected.modes[1].timing.width == 1920);
    const auto target = expected.count - offset;
    const auto timing = expected.modes[target].timing;
    CHECK(offset == 2 ? timing.width == 5120 : timing.width == 3840 && timing.pixelKhz == 594000);
    auto select = [&](unsigned index) {
      expected.current = index;
      rig.d.mode = expected.modes[index].timing;
      ++rig.d.token;
      rig.run();
      CHECK(m.scanning && m.scanned == expected.modes[index].timing);
      CHECK(m.shown == expected && m.selections.epoch == epoch);
      CHECK(m.dscOn == (index == target) && m.fecReady == m.dscOn);
      CHECK(rig.out.link().rateKhz == (index == target ? kDpHbr2Khz : kDpHbrKhz));
    };
    select(target);
    select(1);
    select(target);
  }
  {
    Rig strict;
    strict.d.confirm = true;
    strict.m.edid = wideMonitor();
    strict.m.dsc = kDsc12;
    strict.port(true);
    strict.run();
    const auto prior = strict.m.scanned;
    strict.d.mode = strict.m.shown.modes[strict.m.shown.count - 2].timing;
    strict.m.corrects = false;
    strict.run();
    CHECK(strict.m.scanning && strict.m.scanned == prior && !strict.m.dscOn);
    CHECK(std::find(strict.m.log.begin(), strict.m.log.end(), "unplugged") == strict.m.log.end());
  }
  Rig r;
  r.m.edid = wideMonitor();
  r.m.dsc = kDsc12;
  r.port(true);
  CHECK(r.run() == kUp && r.m.scanned.width == 3840 && !r.m.scannedDsc.slices);
  const unsigned plain = r.m.shown.count - 2;   // 594 MHz and 5K follow
  const auto uhd = r.m.scanned, wide = r.m.shown.modes[plain].timing;
  CHECK(wide.width == 5120 && r.m.shown.modes[plain + 1].timing.pixelKhz == 594000);
  r.d.mode = wide;
  CHECK((r.run() == Log{"stop", "start 5120", "unplugged", "plugged"}) && r.run().empty());
  CHECK(r.m.scanned == wide && r.m.scannedDsc.slices == 4 && r.m.scannedDsc.sliceHeight == 16 && r.m.fecReady && r.m.dscOn);
  CHECK(r.out.link().rateKhz == kDpHbr2Khz);   // 967.33 MHz at 8 bits
  CHECK(r.link(kLinkCompressionCtrl) == (1280u << 16 | 10 << 10 | 3 << 5 | 1 << 3 | 1) && r.link(kLinkFlush) == 1);
  CHECK(r.m.reg(DpBlock::Dp, kP0 + kP0DscDtoCount) == 853 && r.m.reg(DpBlock::Dp, kP0 + kP0DscDto) == 0x30109);
  CHECK(r.link(kLinkPps) == 0x89000012 && r.link(kLinkPps + 84) == 0x7463344b);
  r.awake = false;
  r.run();
  r.m.off();
  r.awake = true;
  CHECK((r.run() == Log{"hold", "power", "start 5120", "plugged"}));
  r.port(false);
  CHECK(r.run() == kDown);
  r.m.off();

  // Fallback stays within the trained link, even when the cable could carry more.
  for (const bool cable : {false, true}) {
    r.d.mode = {};
    r.m.corrects = true;
    r.m.goodRate = kDpHbr3Khz;
    r.port(true);
    CHECK(r.run() == kUp && r.m.scanned == uhd);
    r.d.mode = wide;
    r.m.corrects = cable;
    r.m.goodRate = cable ? kDpHbrKhz : kDpHbr3Khz;
    r.run();
    CHECK(r.out.status() == Hotplug::Active && !r.m.scannedDsc.slices && !r.m.fecReady && !r.m.dscOn && r.run().empty());
    CHECK(cable ? r.m.scanned.width == 1920 : r.m.scanned.pixelKhz == 297000 && r.m.shown.count == plain - 1);
    r.port(false);
    CHECK(r.run() == kDown);
    r.m.off();
  }
}
void testSidesAndLanes()
{
  Rig r;
  r.port(true, false, 3, 1);   // four lanes, turned over
  CHECK(r.run() == kUp && r.out.link().lanes == 4 && !r.usb3() && r.m.port.orientation == 1);
  CHECK(r.m.reg(DpBlock::Qmp, kComMode) == 2 && r.m.reg(DpBlock::Qmp, kQmpDpPhy + kDpPhyPdCtl) == 0x7d &&
        r.m.reg(DpBlock::Qmp, kQmpDpPhy + kDpPhyMode) == 0x4c);
  // Turned round and changed to two lanes between two passes: another plug.
  r.port(false, false, 3, 1);
  r.port(true, false, 4, 0);
  Log both = kDown;
  both.insert(both.end(), kUp.begin(), kUp.end());
  CHECK(r.run() == both && r.out.link().lanes == 2 && r.m.port.orientation == 0);
  // A cable that carries less: the next rate down, and the modes that fit it.
  CHECK(r.m.turbo);
  r.port(false);
  r.run();
  CHECK(!r.m.turbo);
  r.m.goodRate = kDpHbr2Khz;
  r.port(true);
  CHECK((r.run() == Log{"hold", "power", "start 2560", "plugged"}) && r.out.link().rateKhz == kDpHbr2Khz && r.m.shown.count == 2);
}
void testBesideUsb3()
{
  for (const uint8_t side : {0, 1})
    for (const bool usbFirst : {true, false}) {
      Rig r;
      auto usb3 = [&] { CHECK(r.m.combo.on(kPhyUsb3, false, side) && r.m.usb3Runs()); };
      if (usbFirst) usb3();
      r.port(true, false, 4, side);
      CHECK(r.run() == kUp && r.out.link().lanes == 2);
      if (!usbFirst) usb3();
      CHECK(r.m.resets == 1 && r.m.usb3Runs() && r.m.lock());
      if (usbFirst) {
        r.port(false, false, 4, side);
        CHECK(r.run() == kDown && r.m.usb3Runs());
        r.port(true, false, 4, side);
        CHECK(r.run() == kUp && r.m.usb3Runs() && r.m.resets == 1);
      }
      r.m.combo.off(kPhyUsb3);
      CHECK(!r.m.usb3Runs() && r.m.lock());
      r.port(true, true, 4, side);
      CHECK(r.run().empty() && r.out.status() == Hotplug::Active);
      r.port(false, false, 4, side);
      CHECK(r.run() == kDown);
      r.m.off();
    }

  Rig r;   // all four lanes, and a plug the other way round
  CHECK(r.m.combo.on(kPhyUsb3, false, false) && !r.m.combo.fits(true, false) && !r.m.combo.fits(false, true) && r.m.combo.fits(false, false));
  r.port(true, false, 3);
  CHECK((r.run() == Log{"hold", "power", "power off", "release"}) && r.m.usb3Runs() && r.m.resets == 1);
  r.m.combo.off(kPhyUsb3);
  r.port(false);
  r.port(true, false, 3);
  CHECK(r.run() == kUp && r.out.link().lanes == 4);
  CHECK(!r.m.combo.on(kPhyUsb3, false, false) && !r.m.combo.on(kPhyUsb3, true, false) && r.m.combo.failure && r.m.lock());

  Rig stuck;   // a USB 3 half that does not start leaves the display alone, and the next session tries again
  stuck.port(true);
  CHECK(stuck.run() == kUp);
  stuck.m.usb3Stuck = true;
  CHECK(!stuck.m.combo.on(kPhyUsb3, false, false) && stuck.m.combo.failure && stuck.m.lock() && stuck.m.resets == 1);
  stuck.m.usb3Stuck = false;
  CHECK(stuck.m.combo.on(kPhyUsb3, false, false) && stuck.m.usb3Runs() && stuck.m.lock());
}
void testUhd120Dock()
{
  // DisplayID Type I, 4000 x 2196 total at 120 Hz, 10 kHz units.
  constexpr unsigned clk = 105408 - 1;
  Block block{0x70, 0x12, 23, 3, 0, 3, 1, 20, uint8_t(clk), uint8_t(clk >> 8), uint8_t(clk >> 16), 4,
              0xff, 14, 159, 0, 47, 128, 31, 0, 111, 8, 35, 0, 2, 0, 4, 0};
  checksum(block, 1, 28);
  // The HD default trains at HBR. UHD120 cannot be offered on that link.
  Rig hd;
  hd.m.edid = makeEdid(kHd60, {block});
  hd.m.dsc = kDsc12;
  hd.port(true);
  hd.run();
  CHECK(hd.out.link().rateKhz == kDpHbrKhz && hd.m.shown.count == 1 && hd.m.scanned.width == 1920);
  hd.port(false);
  hd.run();
  hd.m.off();

  Rig r;
  r.m.edid = makeEdid(kUhd60Rb, {block});
  r.m.dsc = kDsc12;
  CHECK(r.m.combo.on(kPhyUsb3, false, true));
  r.port(true, false, 4, 1);
  r.run();
  CHECK(r.m.shown.count == 2 && r.m.shown.modes[1].refresh == (120u << 16));
  r.d.mode = r.m.shown.modes[1].timing;
  r.run();
  CHECK(r.out.link().rateKhz == kDpHbr3Khz && r.out.link().lanes == 2);
  CHECK(r.m.scannedDsc.slices == 4 && r.m.scanned.width == 3840 && r.m.usb3Runs());
  r.awake = false;
  r.run();
  r.m.off();
  CHECK(r.m.usb3Runs());
  r.m.combo.off(kPhyUsb3);
  r.m.usbSleeps();
  r.m.usbWakes();
  r.awake = true;
  r.run();
  CHECK(r.m.scanned == r.d.mode && r.m.scannedDsc.slices == 4);
  r.port(false, false, 4, 1);
  r.run();
  r.m.off();
}

void testOpenLink()
{
  Rig r;
  r.out.test = &kTest2160p60;
  r.d.testPlug(true);
  r.pins.display = r.d.port;
  CHECK((r.run() == Log{"hold", "power", "start 3840", "plugged", "sound ready"}));
  const auto &s = r.m.shown;
  CHECK(!r.m.transfers && s.count == 2 && !s.current && r.out.status() == Hotplug::Active);
  CHECK(s.modes[1].timing == dpuTiming(kTest1440p60));
  CHECK(r.run().empty());
  r.d.mode = s.modes[1].timing;
  CHECK((r.run() == Log{"sound silent", "stop", "power off", "release", "hold", "power", "start 2560", "plugged", "sound ready"}));
  CHECK(s.current == 1 && r.m.scanned == r.d.mode);
  CHECK(s.modes[0].timing == dpuTiming(kTest2160p60) && s.modes[0].id != s.modes[1].id);
  CHECK(r.run().empty());
  ++r.d.mode.width;
  CHECK(r.run().empty() && s.current == 1);
  r.d.mode = s.modes[0].timing;
  CHECK((r.run() == Log{"sound silent", "stop", "power off", "release", "hold", "power", "start 3840", "plugged", "sound ready"}));
  CHECK(!s.current && !r.m.transfers);
  r.d.on = false;
  CHECK((r.run() == Log{"sound silent", "stop", "power off", "release"}));
  r.m.off();
  r.d.on = true;
  CHECK(r.run().size() == 5);
}

void testPortPresence()
{
  Rig normal;
  normal.m.presence = UsbcPresence::next(0, true, false);
  normal.port(true);
  normal.pass();
  CHECK(!normal.m.wanted() && !normal.m.scanning && !normal.m.announced);
  CHECK(!normal.m.phy(true, 4, false));

  for (auto timing : {&kTest1440p60, &kTest2160p60}) {
    for (bool partner : {true, false}) {
      Rig r;
      r.out.test = timing;
      r.m.presence = UsbcPresence::next(0, true, partner);
      for (unsigned plug = 1; plug <= 2; ++plug) {
        r.d.testPlug(true);
        r.pins.display = r.d.port;
        r.pass();
        CHECK(r.m.wanted() && r.m.scanning && r.m.announced && r.m.scanned == dpuTiming(*timing));
        CHECK(r.d.port.plugs == plug);
        r.d.testPlug(false);
        r.pins.display = r.d.port;
        r.pass();
        r.m.off();
      }
      // A detach and return to the same state still invalidates the pass.
      r.m.presence = UsbcPresence::next(r.m.presence, true, !partner);
      CHECK(!r.m.wanted() && !r.m.phy(true, 4, false));
      r.m.presence = UsbcPresence::next(r.m.presence, true, partner);
      CHECK(!r.m.wanted() && !r.m.phy(true, 4, false));
    }
  }
}

void testOpenLinkHotplug()
{
  for (bool coalesced : {false, true}) {
    Rig r;
    r.out.test = &kTest1440p60;
    auto plug = [&](bool high) {
      r.d.testPlug(high);
      r.pins.display = r.d.port;
    };
    plug(false);
    CHECK(r.run().empty() && !r.d.port.plugs);
    plug(true);
    CHECK((r.run() == Log{"hold", "power", "start 2560", "plugged", "sound ready"}));
    plug(true);
    CHECK(r.run().empty() && r.d.port.plugs == 1 && r.m.shown.current == 1);

    // The old scanout has not drained when the test display is pulled.
    r.d.mode = r.m.shown.modes[0].timing;
    r.m.stopFails = true;
    CHECK((r.run() == Log{"sound silent", "stop"}));
    CHECK(r.out.quarantined() && r.m.scanning && r.m.announced && r.m.linkClocks());
    plug(false);
    if (coalesced) plug(true);
    CHECK((r.run() == Log{"sound none", "stop"}));
    CHECK(r.out.quarantined() && r.m.scanning && r.m.announced);
    r.m.stopFails = false;
    Log expected = kDown;
    const Log up{"hold", "power", "start 2560", "plugged", "sound ready"};
    if (coalesced) expected.insert(expected.end(), up.begin(), up.end());
    CHECK(r.run() == expected);
    r.d.mode = {};   // Sm8750Dp::withdrawn clears the old request
    if (!coalesced) {
      r.m.off();
      plug(true);
      CHECK(r.run() == up);
    }
    CHECK(r.d.port.plugs == 2 && !r.out.quarantined() && r.run().empty());
    CHECK(r.m.shown.current == 1 && r.m.scanned == dpuTiming(kTest1440p60));
    plug(false);
    CHECK((r.run() == Log{"sound none", "stop", "power off", "release", "unplugged"}));
    CHECK(!r.m.transfers && r.run().empty());
    r.m.off();
  }

  // HPD drops while the new timing waits for video ready. Do not announce it.
  Rig r;
  r.out.test = &kTest2160p60;
  r.port(true);
  r.run();
  r.d.mode = r.m.shown.modes[1].timing;
  r.m.detachOnReady = true;
  r.m.log.clear();
  r.pass();
  CHECK(r.m.stale && !r.m.scanning && r.m.shown.current == 0);
  CHECK(std::find(r.m.log.begin(), r.m.log.end(), "plugged") == r.m.log.end());
  r.port(false);
  CHECK((r.run() == Log{"sound none", "unplugged"}));
  r.m.off();
}

void testSinkDisable()
{
  Rig r;
  r.m.edid = wideMonitor();
  r.m.dsc = kDsc12;
  r.port(true);
  CHECK(r.run() == kUp);
  const auto plain = r.m.scanned;
  r.d.mode = r.m.shown.modes[r.m.shown.count - 2].timing;
  r.run();
  CHECK(r.m.scanned.width == 5120 && r.m.dscOn && r.m.fecReady);
  r.d.mode = plain;
  r.m.faults.assign(4, kIntTimeout);
  r.pass();
  CHECK(r.m.faults.empty() && r.m.dscOn && r.m.fecReady && r.m.retryMs && !r.m.turbo);
  r.m.off();
  r.m.timeoutFecOff = true;
  r.pass();
  CHECK(!r.m.dscOn && r.m.fecReady && r.m.retryMs && !r.m.turbo);
  r.m.off();
  r.m.timeoutFecOff = false;
  r.pass();
  CHECK(r.m.scanning && r.m.scanned == plain && !r.m.scannedDsc.slices && !r.m.dscOn && !r.m.fecReady);
  r.port(false);
  r.pass();
  r.m.off();
}

void testDetachAtVideo()
{
  for (bool suppressed : {true, false}) {
    Rig r;
    r.port(true);
    r.m.detachOnSend = suppressed;
    r.m.detachOnReady = !suppressed;
    r.pass();
    CHECK(r.m.stale && r.m.sentAt && r.m.us - r.m.sentAt <= 1000);
    CHECK(!r.m.scanned.width && !r.m.turbo);
    r.m.off();
  }
}

void testUnwind()
{
  // A requested DSC mode has not programmed P0 until its clock is ready.
  {
    Rig r;
    r.m.edid = wideMonitor();
    r.m.dsc = kDsc12;
    r.port(true);
    CHECK(r.run() == kUp);
    r.d.mode = r.m.shown.modes[r.m.shown.count - 2].timing;
    r.m.p0 = 0;
    r.m.stuckClock = kCcDpPixel0Rcg;
    r.run();
    CHECK(!r.m.p0 && !r.m.turbo);
    r.m.off();
  }
  for (auto stuck : {kCcDpPixel0Rcg, kCcDpPixel0, kCcDpAuxRcg, kCcDpAux, kCcDpLinkRcg, kCcDpLink, kCcDpLinkIntf}) {
    Rig r;
    r.m.stuckClock = stuck;
    r.port(true);
    r.run();
    CHECK(!r.m.p0 && !r.m.turbo);
    r.m.off();
  }
  for (unsigned fault = 0; fault < 5; ++fault) {
    Rig r;
    if (!fault) r.m.edid[127] ^= 1;
    if (fault == 1) r.m.goodRate = 0;
    if (fault == 2) r.m.startFails = true;
    if (fault > 2) {
      r.m.caps[5] = 1;
      r.m.sinks = fault == 3 ? 0 : 2;
    }
    r.port(true);
    r.run();
    CHECK(!r.m.turbo && r.out.status() != Hotplug::Active && r.out.status() != Hotplug::Disconnected);
    r.m.off();
    CHECK(r.run().empty());
    r.m.edid = uhdMonitor();
    r.m.goodRate = kDpHbr3Khz;
    r.m.startFails = false;
    r.m.sinks = 1;
    r.port(true, true);
    r.run();
    CHECK(r.m.scanning);
    r.port(false);
    r.run();
    r.m.off();
  }
  Rig r;
  r.port(true);
  r.run();
  r.m.stopFails = true;
  r.d.mode = r.m.shown.modes[1].timing;
  r.pass();
  CHECK(r.out.quarantined() && r.m.scanning && r.m.held && r.m.powered && r.m.turbo && r.m.retryMs);
  r.port(false);
  r.pass();
  CHECK(r.m.scanning && r.m.linkClocks());
  r.m.stopFails = false;
  r.m.mxFails = r.m.mmFails = true;
  r.pass();
  CHECK(!r.m.scanning && r.m.powered && r.m.turbo && r.m.retryMs);
  r.m.mxFails = false;
  r.pass();
  CHECK(!r.m.turbo && r.m.powered && r.m.retryMs);
  r.m.mmFails = false;
  r.pass();
  r.m.off();
  r.port(true);
  r.run();
  CHECK(r.m.scanning && r.m.turbo);
}

void testLiveQuarantine()
{
  for (bool stuck : {false, true}) {
    Rig r;
    r.port(true);
    CHECK(r.run() == kUp);
    r.m.liveQuarantine = r.m.stopFails = true;
    unsigned attempts = 0;
    do {
      CHECK(r.run() == Log{"stop"});
      CHECK(r.out.quarantined() && r.m.held && r.m.powered && r.m.turbo && r.m.linkClocks());
      ++attempts;
    } while (stuck && r.m.retryMs && attempts < 20);
    if (stuck) {
      CHECK(attempts == 8 && !r.m.retryMs);
      r.awake = false;
      CHECK(r.run() == Log{"stop"} && !r.m.retryMs);
      r.port(false);
      r.run();
      CHECK(!r.m.retryMs && r.m.held && r.m.powered && r.m.turbo && r.m.scanning);
    } else CHECK(r.m.retryMs);
    r.m.stopFails = false;
    r.run();
    CHECK(!r.out.quarantined() && !r.m.liveQuarantine);
    if (!stuck) {
      CHECK(r.m.scanning && r.m.announced && r.m.scanned.width == 3840);
      r.port(false);
      r.run();
    }
    r.m.off();
  }
}

void testAuxSlices()
{
  Rig r;
  r.port(true);
  r.m.silent = true;
  r.pass();
  CHECK(r.m.transfers == 4 && r.m.us < 15000 && r.m.retryMs == 150);
  r.m.silent = false;
  r.m.starting = 1;
  r.pass();
  CHECK(r.m.retryMs && !r.m.scanning);
  r.pass();
  CHECK(r.m.scanning && !r.m.retryMs);
  for (bool detach : {false, true}) {
    Rig slow;
    slow.port(true);
    slow.m.faults = {0};
    if (detach) slow.m.dropAt = 1;
    slow.pass();
    CHECK(slow.m.transfers == 1 && slow.m.us < (detach ? 4000 : 15000));
    CHECK(detach ? !slow.m.retryMs : slow.m.retryMs != 0);
    slow.port(false);
    slow.pass();
    CHECK(slow.m.transfers == 1 && !slow.m.retryMs);
    slow.m.off();
  }
  Rig sleeping;
  sleeping.port(true);
  sleeping.m.silent = true;
  sleeping.pass();
  sleeping.awake = false;
  sleeping.pass();
  sleeping.m.off();
  CHECK(!sleeping.m.retryMs);
}

}  // namespace
int main()
{
  testModeRollback();
  testConfirmedModes();
  testFailedChoice();
  testCompressionStepDown();
  testSinkDisable();
  testDetachAtVideo();
  testUnwind();
  testLiveQuarantine();
  testAuxSlices();
  testDeferredUnplug();
  testHbr3Training();
  testPlug();
  testSidesAndLanes();
  testBesideUsb3();
  testOpenLink();
  testPortPresence();
  testOpenLinkHotplug();
  testCompressed();
  testUhd120Dock();
}
