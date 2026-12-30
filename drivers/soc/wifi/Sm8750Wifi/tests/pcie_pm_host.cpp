// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for Sm8750Wifi's read-only PCIe PM probe and controller-local transition-counter sampler (WifiBringup.h).
#include "WifiBringup.h"
#include "WifiIrq.h"
#include "WifiRuntimePm.h"
#include "../../../../common/irq/Sm8750Irq.h"
#include <cstdio>
#include <map>
#include <vector>

using namespace sm8750wifi;

static int failures;
#define CHECK(c)                                                                               \
  do {                                                                                         \
    if (!(c)) {                                                                                \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                 \
      ++failures;                                                                              \
    }                                                                                          \
  } while (0)

namespace {

struct Access {
  unsigned win;
  uint32_t off;
};

struct RegModel {
  unsigned elapsed = 0;
  std::map<uint64_t, uint32_t> regs;
  std::vector<Access> reads, writes;

  static uint64_t key(unsigned win, uint32_t off) { return (uint64_t(win) << 32) | off; }
  void set(unsigned win, uint32_t off, uint32_t v) { regs[key(win, off)] = v; }
  uint32_t read(unsigned win, uint32_t off)
  {
    reads.push_back({win, off});
    auto it = regs.find(key(win, off));
    return it == regs.end() ? 0u : it->second;
  }
  void write(unsigned win, uint32_t off, uint32_t v, const char *)
  {
    writes.push_back({win, off});
    regs[key(win, off)] = v;
  }
  Hw hw()
  {
    Hw h;
    h.ctx = this;
    h.read = [](void *p, unsigned w, uint32_t o) { return static_cast<RegModel *>(p)->read(w, o); };
    h.write = [](void *p, unsigned w, uint32_t o, uint32_t v, const char *s) {
      static_cast<RegModel *>(p)->write(w, o, v, s);
    };
    return h;
  }
  bool readAtOrAbove(unsigned win, uint32_t minOff) const
  {
    for (const Access &a : reads)
      if (a.win == win && a.off >= minOff) return true;
    return false;
  }
  bool readWindow(unsigned win) const
  {
    for (const Access &a : reads)
      if (a.win == win) return true;
    return false;
  }
  bool readOffset(unsigned win, uint32_t off) const
  {
    for (const Access &a : reads)
      if (a.win == win && a.off == off) return true;
    return false;
  }
};

constexpr uint32_t extHeader(uint16_t id, uint8_t ver, uint16_t next)
{
  return uint32_t(id) | (uint32_t(ver) << 16) | (uint32_t(next) << 20);
}

constexpr uint32_t pcieCapHeader(uint8_t ver)
{
  return 0x10u | (uint32_t(ver) << 16);
}

static void testProbeAndLiveSample()
{
  RegModel m;
  LinkState link;
  link.expCap = 0x70;
  link.endpointCap = 0x70;

  // Root port: PCIe Cap v2 (0x70), AER (0x100) -> VSEC (0x148) -> L1SS (0x1c0).
  m.set(kWinDbi, 0x70, pcieCapHeader(2));
  m.set(kWinDbi, 0x70 + kExpLinkCap, 0x00434c12u);
  m.set(kWinDbi, 0x70 + kExpLinkCtlSta, 0x10220040u);
  m.set(kWinDbi, 0x70 + kExpDevCap2, 0x00000810u);
  m.set(kWinDbi, 0x70 + kExpDevCtl2, 0x00000400u);
  m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0x148));
  m.set(kWinDbi, 0x148, extHeader(kExtCapVendor, 1, 0x1c0));
  m.set(kWinDbi, 0x1c0, extHeader(kExtCapL1ss, 1, 0));
  m.set(kWinDbi, 0x1c0 + kL1ssCap, 0x00280a1fu);
  m.set(kWinDbi, 0x1c0 + kL1ssCtl1, 0x400a0000u);
  m.set(kWinDbi, 0x1c0 + kL1ssCtl2, 0x00000028u);

  // Endpoint: PCIe Cap v2 (0x70), AER (0x100) -> VSEC (0x160) -> L1SS (0x240).
  m.set(kWinCfg, 0x70, pcieCapHeader(2));
  m.set(kWinCfg, 0x70 + kExpLinkCap, 0x00474c22u);
  m.set(kWinCfg, 0x70 + kExpLinkCtlSta, 0x10220142u);
  m.set(kWinCfg, 0x70 + kExpDevCap2, 0x00000800u);
  m.set(kWinCfg, 0x70 + kExpDevCtl2, 0x00000400u);
  m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 2, 0x160));
  m.set(kWinCfg, 0x160, extHeader(kExtCapVendor, 1, 0x240));
  m.set(kWinCfg, 0x240, extHeader(kExtCapL1ss, 1, 0));
  m.set(kWinCfg, 0x240 + kL1ssCap, 0x003c141fu);
  m.set(kWinCfg, 0x240 + kL1ssCtl1, 0x4014000fu);
  m.set(kWinCfg, 0x240 + kL1ssCtl2, 0x0000003cu);

  m.set(kWinParf, kParfPmCtrl, 0x00000010u);
  m.set(kWinParf, kParfPmStts, 0x00000001u);

  const Hw hw = m.hw();
  PciePmState caps;
  pciePmProbe(hw, link, caps);
  CHECK(caps.valid);
  CHECK(caps.parfPmCtrl == 0x00000010u && caps.parfPmStts == 0x00000001u);
  CHECK(caps.root.expCap == 0x70 && caps.root.expVer == 2 && caps.root.hasDev2);
  CHECK(caps.root.linkCap == 0x00434c12u && caps.root.linkCtlSta == 0x10220040u);
  CHECK(caps.root.devCap2 == 0x00000810u && caps.root.devCtl2 == 0x00000400u);
  CHECK(caps.root.l1ssCapOff == 0x1c0 && caps.root.l1ssCap == 0x00280a1fu);
  CHECK(caps.root.l1ssCtl1 == 0x400a0000u && caps.root.l1ssCtl2 == 0x00000028u);
  CHECK(caps.endpoint.expCap == 0x70 && caps.endpoint.expVer == 2 && caps.endpoint.hasDev2 &&
        caps.endpoint.linkCap == 0x00474c22u);
  CHECK(caps.endpoint.linkCtlSta == 0x10220142u && caps.endpoint.devCap2 == 0x00000800u);
  CHECK(caps.endpoint.l1ssCapOff == 0x240 && caps.endpoint.l1ssCap == 0x003c141fu);
  CHECK(caps.endpoint.l1ssCtl1 == 0x4014000fu && caps.endpoint.l1ssCtl2 == 0x0000003cu);
  CHECK(m.writes.empty());

  // Controller-local counter sampling must touch only kWinMhi at the 5 counter offsets.
  m.reads.clear();
  m.set(kWinMhi, kParfDebugCntL0s, 11u);
  m.set(kWinMhi, kParfDebugCntL1, 22u);
  m.set(kWinMhi, kParfDebugCntL1SubL1, 33u);
  m.set(kWinMhi, kParfDebugCntL1SubL2, 44u);
  m.set(kWinMhi, kParfDebugCntL2, 55u);

  PciePmCounters cnt;
  pciePmSampleCounters(hw, cnt, true);
  CHECK(cnt.live);
  CHECK(cnt.cntL0s == 11u && cnt.cntL1 == 22u && cnt.cntL1Sub1 == 33u && cnt.cntL1Sub2 == 44u && cnt.cntL2 == 55u);
  m.reads.clear();
  const PciePmCounters base{true, UINT32_MAX, 21, 31, 41, 51};
  const auto delta = pciePmDelta(base, cnt);
  CHECK(delta.live && delta.cntL0s == 12 && delta.cntL1 == 1 && delta.cntL1Sub1 == 2 &&
        delta.cntL1Sub2 == 3 && delta.cntL2 == 4);
  CHECK(!pciePmDelta({}, cnt).live && !pciePmDelta(base, {}).live);
  CHECK(m.reads.empty() && m.writes.empty());
  pciePmSampleCounters(hw, cnt, true);
  CHECK(m.reads.size() == 5);
  for (const Access &a : m.reads) CHECK(a.win == kWinMhi);
  CHECK(m.readOffset(kWinMhi, kParfDebugCntL0s) && m.readOffset(kWinMhi, kParfDebugCntL1) &&
        m.readOffset(kWinMhi, kParfDebugCntL1SubL1) && m.readOffset(kWinMhi, kParfDebugCntL1SubL2) &&
        m.readOffset(kWinMhi, kParfDebugCntL2));
  CHECK(!m.readWindow(kWinCfg) && !m.readWindow(kWinDbi) && !m.readWindow(kWinParf));
  CHECK(m.writes.empty());
}

static void testInvalidPcieHeaders()
{
  for (uint32_t header : {1u, 0x0000ffffu, 0x00020000u, 0x00020001u, pcieCapHeader(0), 0xffff0010u}) {
    RegModel m;
    m.set(kWinCfg, 0x70, header);
    PciePmEnd end;
    pciePmProbeEnd(m.hw(), kWinCfg, 0x70, kCfgExtCapLimit, end);
    CHECK(!end.expCap && !end.expVer && !end.hasDev2);
    CHECK(!m.readOffset(kWinCfg, 0x70 + kExpLinkCap) && !m.readOffset(kWinCfg, 0x70 + kExpLinkCtlSta));
    CHECK(!m.readOffset(kWinCfg, 0x70 + kExpDevCap2) && !m.readOffset(kWinCfg, 0x70 + kExpDevCtl2));
  }
}

static void testPcieCapVersion1SkipsDev2()
{
  RegModel m;
  m.set(kWinDbi, 0x70, pcieCapHeader(1));
  m.set(kWinDbi, 0x70 + kExpLinkCap, 0x00434c12u);
  m.set(kWinDbi, 0x70 + kExpLinkCtlSta, 0x10220040u);
  m.set(kWinDbi, 0x70 + kExpDevCap2, 0xdeadbeefu);
  m.set(kWinDbi, 0x70 + kExpDevCtl2, 0xdeadbeefu);

  PciePmEnd end;
  pciePmProbeEnd(m.hw(), kWinDbi, 0x70, kDbiExtCapLimit, end);
  CHECK(end.expCap == 0x70 && end.expVer == 1 && !end.hasDev2);
  CHECK(end.devCap2 == 0 && end.devCtl2 == 0);
  CHECK(!m.readOffset(kWinDbi, 0x70 + kExpDevCap2) && !m.readOffset(kWinDbi, 0x70 + kExpDevCtl2));
}

static void testCountersZeroHazardWindows()
{
  // Poisoned/link-down CFG/DBI/PARF/ATU/PHY windows must never be touched by runtime sampling.
  {
    RegModel m;
    m.set(kWinDbi, kPortDebug1, 0);
    m.set(kWinCfg, 0x70 + kExpLinkCtlSta, 0xffffffffu);
    m.set(kWinMhi, kParfDebugCntL0s, 1u);
    m.set(kWinMhi, kParfDebugCntL1, 2u);
    m.set(kWinMhi, kParfDebugCntL1SubL1, 3u);
    m.set(kWinMhi, kParfDebugCntL1SubL2, 4u);
    m.set(kWinMhi, kParfDebugCntL2, 5u);
    PciePmCounters cnt{};
    pciePmSampleCounters(m.hw(), cnt, true);
    CHECK(cnt.live);
    CHECK(cnt.cntL0s == 1u && cnt.cntL1 == 2u && cnt.cntL1Sub1 == 3u && cnt.cntL1Sub2 == 4u && cnt.cntL2 == 5u);
    CHECK(m.reads.size() == 5);
    CHECK(!m.readWindow(kWinCfg) && !m.readWindow(kWinDbi) && !m.readWindow(kWinParf) &&
          !m.readWindow(kWinAtu) && !m.readWindow(kWinPhy));
    CHECK(m.writes.empty());
  }
  // Absent MHI window: must perform zero reads and clear reused state.
  {
    RegModel m;
    PciePmCounters cnt{true, 1, 2, 3, 4, 5};
    pciePmSampleCounters(m.hw(), cnt, false);
    CHECK(!cnt.live);
    CHECK(cnt.cntL0s == 0 && cnt.cntL1 == 0 && cnt.cntL1Sub1 == 0 && cnt.cntL1Sub2 == 0 && cnt.cntL2 == 0);
    CHECK(m.reads.empty() && m.writes.empty());
  }
  // Null read callback: must perform zero reads and leave live=false.
  {
    Hw hw;
    PciePmCounters cnt{true, 1, 2, 3, 4, 5};
    pciePmSampleCounters(hw, cnt, true);
    CHECK(!cnt.live);
    CHECK(cnt.cntL0s == 0 && cnt.cntL1 == 0 && cnt.cntL1Sub1 == 0 && cnt.cntL1Sub2 == 0 && cnt.cntL2 == 0);
  }
}

static void testRootPortDbiBoundary()
{
  // 0xf0c + 16 = 0xf1c <= 0xf1d (accepted); 0xf10 + 16 = 0xf20 > 0xf1d (rejected); 0xf20 rejected on DBI, accepted on CFG.
  {
    RegModel m;
    m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0xf0c));
    m.set(kWinDbi, 0xf0c, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinDbi, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kDbiExtCapLimit) == 0xf0c);
  }
  {
    RegModel m;
    m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0xf10));
    m.set(kWinDbi, 0xf10, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinDbi, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kDbiExtCapLimit) == 0);
  }
  {
    RegModel m;
    m.set(kWinDbi, 0x100, extHeader(kExtCapAer, 2, 0xf20));
    m.set(kWinDbi, 0xf20, extHeader(kExtCapL1ss, 1, 0));
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 2, 0xf20));
    m.set(kWinCfg, 0xf20, extHeader(kExtCapL1ss, 1, 0));
    const Hw hw = m.hw();
    CHECK(findExtCap(hw, kWinDbi, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kDbiExtCapLimit) == 0);
    CHECK(!m.readAtOrAbove(kWinDbi, kDbiExtCapLimit));
    CHECK(findExtCap(hw, kWinCfg, uint16_t(kExtCapL1ss), kL1ssCtl2 + 4, kCfgExtCapLimit) == 0xf20);
  }
}

static void testMalformedExtCapLists()
{
  {
    RegModel m;   // self-loop
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0x100));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1);
  }
  {
    RegModel m;   // 2-node loop must terminate within kExtCapMaxSteps
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0x140));
    m.set(kWinCfg, 0x140, extHeader(kExtCapVendor, 1, 0x100));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == kExtCapMaxSteps);
  }
  {
    RegModel m;   // valid capability at hop 50 (> old 48 limit) must be found
    uint32_t at = 0x100;
    for (unsigned i = 0; i < 50; ++i, at += 4) m.set(kWinCfg, at, extHeader(kExtCapVendor, 1, uint16_t(at + 4)));
    m.set(kWinCfg, at, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == at);
  }
  {
    RegModel m;   // misaligned next pointer (0x142) must abort without rounding down to 0x140
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0x142));
    m.set(kWinCfg, 0x140, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1 && !m.readOffset(kWinCfg, 0x140));
  }
  {
    RegModel m;   // all ones terminates on first read
    m.set(kWinCfg, 0x100, 0xffffffffu);
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1);
  }
  {
    RegModel m;   // all zeros terminates on first read
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
    CHECK(m.reads.size() == 1);
  }
  {
    RegModel m;   // intermediate 4-byte header at 0xff8 still chains to valid L1SS at 0x200
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0xff8));
    m.set(kWinCfg, 0xff8, extHeader(kExtCapVendor, 1, 0x200));
    m.set(kWinCfg, 0x200, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0x200);
  }
  {
    RegModel m;   // target L1SS truncated at 0xff4 (only 12 bytes remain) returns 0
    m.set(kWinCfg, 0x100, extHeader(kExtCapAer, 1, 0xff4));
    m.set(kWinCfg, 0xff4, extHeader(kExtCapL1ss, 1, 0));
    CHECK(findExtCap(m.hw(), kWinCfg, uint16_t(kExtCapL1ss), 16, kCfgExtCapLimit) == 0);
  }
  {
    RegModel m;   // unaligned expCap must be rejected without touching conventional cap bytes
    PciePmEnd end;
    m.set(kWinCfg, 0x100, 0xffffffffu);
    pciePmProbeEnd(m.hw(), kWinCfg, 0x72, kCfgExtCapLimit, end);
    CHECK(end.expCap == 0 && !m.readOffset(kWinCfg, 0x72) && !m.readOffset(kWinCfg, 0x72 + kExpLinkCap));
  }
}

static void testMissingCapabilitiesClearReusedState()
{
  RegModel m;
  m.set(kWinDbi, 0x04, 0xdeadbeefu);
  m.set(kWinDbi, 0x08, 0xdeadbeefu);
  m.set(kWinDbi, 0x0c, 0xdeadbeefu);
  m.set(kWinCfg, 0x04, 0xdeadbeefu);
  m.set(kWinCfg, 0x08, 0xdeadbeefu);
  m.set(kWinCfg, 0x0c, 0xdeadbeefu);
  m.set(kWinDbi, 0x100, 0xffffffffu);
  m.set(kWinCfg, 0x100, 0);

  LinkState link;
  PciePmState caps;
  caps.valid = true;
  caps.root = caps.endpoint = PciePmEnd{true, 2, 0x70, 1, 2, 3, 4, 0x100, 5, 6, 7};
  pciePmProbe(m.hw(), link, caps);
  CHECK(!caps.valid);
  CHECK(caps.root.expCap == 0 && !caps.root.hasDev2 && caps.root.l1ssCapOff == 0 && caps.root.l1ssCap == 0 &&
        caps.root.l1ssCtl1 == 0 && caps.root.l1ssCtl2 == 0);
  CHECK(caps.endpoint.expCap == 0 && !caps.endpoint.hasDev2 && caps.endpoint.l1ssCapOff == 0 &&
        caps.endpoint.l1ssCap == 0 && caps.endpoint.l1ssCtl1 == 0 && caps.endpoint.l1ssCtl2 == 0);
  CHECK(!m.readOffset(kWinDbi, 0x04) && !m.readOffset(kWinDbi, 0x08) && !m.readOffset(kWinDbi, 0x0c));
  CHECK(!m.readOffset(kWinCfg, 0x04) && !m.readOffset(kWinCfg, 0x08) && !m.readOffset(kWinCfg, 0x0c));
}

void testPostResetWidth()
{
  RegModel model;
  for (unsigned cap : {0u, 0x41u, 0xfcu, ~0u}) CHECK(!postResetLink(model.hw(), cap).status);
  CHECK(model.reads.empty());
  model.set(kWinDbi, 0x40 + kExpLinkCtlSta, 0x0023abcd);
  PciePmState cache;
  cache.postReset = postResetLink(model.hw(), 0x40);
  model.regs.clear();
  CHECK(cache.postReset.gen() == 3 && cache.postReset.width() == 2);
  CHECK(model.reads.size() == 1 && model.writes.empty());
  model.set(kWinDbi, 0x40 + kExpLinkCtlSta, ~0u);
  CHECK(!postResetLink(model.hw(), 0x40).status);
}

void testGlobalSpi()
{
  // f51fb109 after training to L0. PARF status is write-one-to-clear.
  struct Parf {
    mutable uint32_t mask = 0x7fc0bb2c, status = 0x2000, ctrl = 0;
    mutable std::vector<uint32_t> masks;
    uint32_t read(uint32_t off) const
    {
      return off == kParfIntAllMask ? mask : off == kParfIntAllStatus ? status : ctrl;
    }
    void write(uint32_t off, uint32_t v) const
    {
      if (off == kParfIntAllMask) masks.push_back(mask = v);
      if (off == kParfIntAllClear) status &= ~v;
      if (off == kParfSysCtrl) ctrl = v;
    }
  } io;
  LinkDownIrq irq;
  auto guard = sm8750irq::stormGuard(100, 2000);  // SpiLine, ticks in ms
  unsigned kicks = 0;
  auto deliver = [&] {
    unsigned entries = 0;
    while ((io.status & io.mask & ~kParfIntMsiLines) && !guard.tripped && entries++ <= guard.limit) {
      bool stray;
      if (irq.take(io, &stray)) ++kicks;
      if (stray) guard.stray(1);
    }
  };
  CHECK(irq.arm(io));
  CHECK(io.masks.size() == 2 && io.masks[0] == kParfIntMsiLines);
  CHECK(io.mask == 0x7f800002 && !io.status);
  deliver();
  std::printf("mask %08x status %08x strays %u tripped %u down %u\n", io.mask, io.status, guard.count, guard.tripped, irq.down());
  CHECK(!guard.count && !guard.tripped && !irq.down());
  io.mask |= 0x2000;
  io.status = 0x2000;
  deliver();
  CHECK(!io.status && io.mask == 0x7f800002 && !irq.down() && !guard.count && !kicks);
  bool stray;
  CHECK(!irq.take(io, &stray) && stray);
  io.status = 2;
  deliver();
  CHECK(irq.down() && io.ctrl == kParfOutboundBlocker && kicks == 1);
  CHECK(!io.status && io.mask == kParfIntMsiLines);
  unsigned reads = 0, writes = 0;
  CHECK(irq.readBar([&] { return ++reads; }) == ~0u);
  irq.writeBar([&] { ++writes; });
  CHECK(!reads && !writes);
  CHECK(!irq.take(io, &stray) && !stray && irq.losses() == 1);
  irq.reset();
  io.ctrl = 0;
  io.status = 0x2002;  // genuine loss already pending alongside LINK_UP
  CHECK(!irq.arm(io) && irq.down() && !io.status && io.ctrl == kParfOutboundBlocker);
}

void testLinkLoss()
{
  static_assert(kGlobalSpi == 140 && kMsiSpi == 141);
  RegModel m;
  struct Parf {
    RegModel &m;
    uint32_t read(uint32_t off) const { return m.read(kWinParf, off); }
    void write(uint32_t off, uint32_t v) const { m.write(kWinParf, off, v, ""); }
  } io{m};
  io.write(0, (1u << 26) | 16);
  io.write(0x22c, 8);
  pcieInitOutboundBlocker(m.hw());
  CHECK(io.read(0) == 16);
  CHECK(io.read(0x380) == 0x40000000 && io.read(0x384) == 0);
  for (uint32_t off = 0x360; off < 0x380; off += 4) {
    CHECK(m.regs.count(RegModel::key(kWinParf, off)) == 1);
    CHECK(io.read(off) == ((off & 8) ? ~0u : 0u));
  }
  CHECK(io.read(0x228) == 2);
  LinkDownIrq irq;
  unsigned loads = 0, stores = 0;
  auto load = [&] { return ++loads; };
  auto store = [&] { ++stores; };
  CHECK(irq.arm(io));
  CHECK(irq.readBar(load) == 1);
  irq.writeBar(store);
  CHECK(io.read(0x22c) == (kParfIntMsiLines | 2));
  io.write(0x224, 8);
  CHECK(!irq.take(io) && !irq.down());
  io.write(0x224, 10);
  CHECK(irq.take(io) && irq.down() && irq.losses() == 1);
  CHECK(irq.readBar(load) == ~0u);
  irq.writeBar(store);
  CHECK(loads == 1 && stores == 1);
  CHECK(io.read(0) == ((1u << 26) | 16));
  CHECK(io.read(0x228) == 10 && io.read(0x22c) == kParfIntMsiLines);
  for (auto a : m.reads) CHECK(a.win == kWinParf);
  for (auto a : m.writes) CHECK(a.win == kWinParf);
  m.reads.clear();
  m.writes.clear();
  irq.close(io);
  CHECK(!irq.take(io) && !irq.arm(io));
  CHECK(m.reads.empty() && m.writes.empty());
  irq.reset();
  CHECK(!irq.arm(io) && irq.down());  // pending loss before the first BAR access
  irq.reset();
  io.write(0x224, 0);
  pcieInitOutboundBlocker(m.hw());
  CHECK(irq.arm(io) && !irq.down() && io.read(0) == 16 && irq.losses() == 2);
  CHECK(irq.readBar(load) == 2);
  irq.writeBar(store);
  CHECK(stores == 2);
  irq.close(io);
  CHECK(!irq.open && io.read(0x22c) == kParfIntMsiLines);
}

struct SoftwareLoss {
  LinkDownIrq irq;
  unsigned resets = 0, reads = 0, writes = 0, kicks = 0;
  mutable uint32_t ctrl = 0;
  bool detected = false, loseCtrl = false;
  uint32_t read(uint32_t off) const { return off == kParfSysCtrl ? ctrl : 0; }
  void write(uint32_t off, uint32_t value) const { if (off == kParfSysCtrl) ctrl = value; }
  static uint32_t load(void *ctx, uint32_t off)
  {
    auto &m = *static_cast<SoftwareLoss *>(ctx);
    return m.irq.readBar([&] {
      if (m.detected) ++m.reads;
      if ((m.loseCtrl && off == kMhiCtrl) || off == kMhiStatus || (off == kChipSocGlobalReset && ++m.resets == 4)) m.detected = true;
      return m.detected ? ~0u : 0u;
    });
  }
  static void store(void *ctx, uint32_t, uint32_t)
  {
    auto &m = *static_cast<SoftwareLoss *>(ctx);
    m.irq.writeBar([&] { if (m.detected) ++m.writes; });
  }
  static void lost(void *ctx)
  {
    auto &m = *static_cast<SoftwareLoss *>(ctx);
    if (m.irq.latch(m)) ++m.kicks;
  }
};

void testSoftwareLoss()
{
  SoftwareLoss p, m;
  CHECK(p.irq.arm(p) && m.irq.arm(m));
  ChipReset r;
  chipSwReset({&p, p.load, p.store, p.lost}, [](unsigned) {}, r);
  CHECK(r.linkLost && p.irq.down() && !p.reads && !p.writes);
  const MhiHealth h = mhiHealth({&m, m.load, m.store, m.lost}, 0x100);
  CHECK(h.gone && h.dead() && m.irq.down());
  for (unsigned i = 0; i < 5; ++i) m.load(&m, 0x100 + i * 4);
  CHECK(!m.reads && !m.writes);
  for (auto *s : {&p, &m}) {
    CHECK(s->ctrl & kParfOutboundBlocker);
    CHECK(s->kicks == 1 && s->irq.losses() == 1);
    s->lost(s);
    CHECK(s->kicks == 1 && s->irq.losses() == 1);
  }
}

void testIdleLoss()
{
  const uint64_t loss = 3600000; // idle for an hour before the fault
  bool untilWake = true;
  uint64_t until = 0;
  auto ready = [&](uint64_t now) { return !untilWake && now >= until; };
  CHECK(!ready(loss));
  CHECK(scheduleRestart(loss, 0, 2, untilWake, until) == 1000);
  CHECK(!ready(loss + 999) && ready(loss + 1000));
  CHECK(scheduleRestart(loss, 1, 2, untilWake, until) == 5000);
  CHECK(!ready(loss + 4999) && ready(loss + 5000));
  CHECK(!scheduleRestart(loss, 2, 2, untilWake, until) && !ready(UINT64_MAX));
  CHECK(!scheduleRestart(loss, 0, 0, untilWake, until) && !ready(UINT64_MAX));
  CHECK(scheduleRestart(loss, 8, 9, untilWake, until) == 120000);
}

void testFlush()
{
  RegModel m;
  Hw hw = m.hw();
  hw.udelay = [](void *ctx, unsigned us) { static_cast<RegModel *>(ctx)->elapsed += us; };
  CHECK(pcieFlushClear(hw) && m.writes.empty());
  m.set(kWinParf, 0x1b0, 0x900);
  CHECK(!pcieFlushClear(hw) && m.elapsed == 100 && m.writes.empty());
  m.set(kWinParf, 0x230, 0x100);
  CHECK(!pcieFlushClear(hw) && m.elapsed == 200);
  CHECK(m.read(kWinParf, 0x1b0) == 0xd00);
  m.set(kWinParf, 0x1b0, 0x900);
  hw.udelay = [](void *ctx, unsigned) { static_cast<RegModel *>(ctx)->set(kWinParf, 0x1b0, 0x100); };
  CHECK(pcieFlushClear(hw));
  for (auto a : m.reads) CHECK(a.win == kWinParf);
  for (auto a : m.writes) CHECK(a.win == kWinParf);
}

static void testRuntimeL1()
{
  RegModel m;
  LinkState link;
  link.expCap = link.endpointCap = 0x70;
  for (auto win : {kWinDbi, kWinCfg}) {
    m.set(win, 0x70, pcieCapHeader(2));
    m.set(win, 0x7c, (1u << 11) | (3u << 15));
    m.set(win, 0x80, 0xc0000140);
  }
  m.set(kWinCfg, 0x74, 2u << 9);
  PciePmState caps;
  const auto hw = m.hw();
  CHECK(!runtimeL1(hw, caps, true));
  pciePmProbe(hw, link, caps);
  // Stage 4 telemetry only. No Device Capabilities read until ASPM enable.
  CHECK(m.reads.size() == 14 && m.writes.empty());
  CHECK(!m.readOffset(kWinDbi, 0x74) && !m.readOffset(kWinCfg, 0x74));
  caps.msiVectors = 16;
  CHECK(!runtimeL1(hw, caps, true)); // exit latency exceeds the endpoint's budget
  m.set(kWinCfg, 0x74, ~0u);
  CHECK(!runtimeL1(hw, caps, true));
  m.set(kWinCfg, 0x74, 3u << 9);
  caps.msiVectors = 1;
  CHECK(!runtimeL1(hw, caps, true));
  caps.msiVectors = 16;
  caps.endpoint.l1ssCtl1 = 1;
  CHECK(!runtimeL1(hw, caps, true));
  caps.endpoint.l1ssCtl1 = 0;
  caps.root.expCap = 0;
  CHECK(!runtimeL1(hw, caps, true));
  caps.root.expCap = 0x70;
  CHECK(m.writes.empty());
  for (unsigned bad = 1; bad <= 3; ++bad) {
    for (auto win : {kWinDbi, kWinCfg}) {
      const bool lost = bad & (win == kWinDbi ? 1 : 2);
      m.set(win, 0x100, bad == 3 ? ~0u : extHeader(kExtCapAer, 2, 0x180));
      m.set(win, 0x180, lost ? ~0u : extHeader(kExtCapVendor, 1, 0));
    }
    pciePmProbe(hw, link, caps);
    caps.msiVectors = 16;
    CHECK(!runtimeL1(hw, caps, true) && m.writes.empty());
  }
  for (auto win : {kWinDbi, kWinCfg}) m.set(win, 0x100, 0);
  pciePmProbe(hw, link, caps);
  caps.msiVectors = 16;
  CHECK(runtimeL1(hw, caps, true));
  CHECK(m.writes.size() == 2 && m.writes[0].win == kWinDbi && m.writes[1].win == kWinCfg);
  for (auto win : {kWinDbi, kWinCfg}) CHECK(m.read(win, 0x80) == 0x142);
  CHECK(runtimeL1(hw, caps, false));
  CHECK(m.writes.size() == 4 && m.writes[2].win == kWinCfg && m.writes[3].win == kWinDbi);
  m.set(kWinCfg, 0x80, ~0u);
  CHECK(!runtimeL1(hw, caps, true));
  CHECK(m.read(kWinDbi, 0x80) == 0x140); // partial enable rolled back
}

struct RuntimeModel {
  RuntimeMhi pm;
  unsigned reads = 0, votes = 0, elapsed = 0, work = 0;
  bool down = false;
  MhiIo io{this, [](void *p, uint32_t off) -> uint32_t {
    auto &m = *static_cast<RuntimeModel *>(p);
    CHECK(!m.down && !m.pm.m2);
    CHECK(off == kMhiCtrl || off == kMhiStatus);
    ++m.reads;
    return kStateM0 << kMhiStateShift;
  }, [](void *p, uint32_t off, uint32_t value) {
    auto &m = *static_cast<RuntimeModel *>(p);
    CHECK(!m.down);
    if (off == m.pm.wake) { ++m.votes; CHECK(!m.pm.m2 || value == 1); }
    else if (off == m.pm.wake + 4) CHECK(!value);
    else CHECK(!m.pm.m2 && off == kMhiCtrl && value == (kStateM2 << kMhiStateShift));
  }};
  bool hold(unsigned delay, bool fatal = false)
  {
    return pm.hold(io, [&] {
      if (elapsed == delay) pm.m2 = false;
      return !fatal;
    }, [&] { return down; }, [&] { return elapsed; }, [&] { ++elapsed; });
  }
  void doorbell() { if (!pm.blocked()) ++work; }
};

static void testIdleCtrlLoss()
{
  for (bool release : {false, true}) {
    SoftwareLoss m;
    CHECK(m.irq.arm(m));
    m.loseCtrl = true;
    RuntimeMhi pm;
    const MhiIo io{&m, m.load, m.store, m.lost};
    CHECK(pm.start(0x100, 4096));
    if (release) CHECK(pm.release(io));
    pm.idle(io);
    CHECK(m.detected && m.irq.down() && m.kicks == 1 && pm.failed && !pm.m2);
    CHECK(!m.reads && !m.writes && pm.asserted == !release);
    CHECK(mhiHealth(io, 0).dead() && m.kicks == 1 && !m.reads);
  }
}

static void testImpsVote()
{
  for (bool wake : {false, true}) {
    for (bool mhipm : {false, true}) {
      RuntimeModel m;
      if (wake && mhipm) CHECK(m.pm.start(0x100, 4096));
      Htc htc{};
      htc.creditSize = 256;
      auto &ep = htc.ep[1];
      ep.creditFlow = true;
      ep.credits = 2;
      // Between joins with IMPS requested. Count actual enter and exit payloads.
      auto send = [&](const uint8_t *cmd, unsigned n) {
        CHECK(n == 20 && cmd[12] == 0x2c && cmd[16] == (ep.credits == 2));
        --ep.credits;
        return 1;
      };
      auto imps = [&](bool enter) { return m.pm.sendImps(wake, enter, htc, 1, send); };
      CHECK(imps(true) == wake);
      CHECK(imps(false) == wake);
      CHECK(ep.credits == (wake ? 0 : 2));
      if (wake && mhipm) {
        ep.credits = 2;
        CHECK(m.pm.release(m.io) && !imps(true));
        m.pm.idle(m.io);
        CHECK(!imps(true) && !imps(false) && ep.credits == 2);
        CHECK(m.hold(1) && imps(true) && !imps(true) && imps(false));
      }
    }
  }
}

static void testWakeLinkLoss()
{
  SoftwareLoss m;
  CHECK(m.irq.arm(m));
  RuntimeMhi pm;
  const MhiIo wake{&m, m.load, m.store, m.lost};
  CHECK(pm.start(0x100, 4096) && pm.release(wake));
  pm.idle(wake);
  CHECK(!pm.hold(wake, [&] { pm.m2 = false; return true; }, [&] { return m.irq.down(); },
                 [] { return 0u; }, [] { CHECK(false); }));
  CHECK(pm.failed && m.detected && m.irq.down() && m.kicks == 1);
  // Even the private DEV_WAKE transport must respect the shared blocker.
  pm.vote(wake, false);
  CHECK(m.load(&m, kMhiStatus) == ~0u && !m.reads && !m.writes);
  RuntimeIdle idle{};
  idle.down = m.irq.down();
  CHECK(!idle.allowed());
}

static void testRuntimeWake()
{
  RuntimeModel m;
  CHECK(!m.pm.blocked() && !m.pm.refs && !m.pm.wake && !m.pm.release(m.io));
  CHECK(!m.pm.start(0, 4096) && !m.pm.start(0x100, 1024) && !m.pm.start(0xc00, 4096));
  CHECK(m.pm.start(0x100, 4096));
  CHECK(m.hold(0) && m.pm.refs == 2);
  CHECK(m.pm.release(m.io) && m.pm.refs == 1 && !m.votes);
  for (unsigned i = 0; i < 1000; ++i) {
    m.elapsed = 0;
    CHECK(m.pm.release(m.io) && !m.pm.release(m.io));
    m.doorbell();
    m.pm.idle(m.io);
    m.doorbell();
    CHECK(m.work == i && m.pm.m2 && !m.pm.refs);
    CHECK(m.hold(3) && m.elapsed == 3 && m.pm.refs == 1 && !m.pm.blocked());
    m.doorbell();
    CHECK(m.work == i + 1 && m.votes == 2 * (i + 1));
  }
  // A late M1 after the initial vote needs a fresh edge and M0 confirmation.
  RuntimeModel race;
  CHECK(race.pm.start(0x100, 4096));
  race.pm.idle(race.io);
  CHECK(!race.pm.release(race.io) && race.pm.blocked());
  CHECK(race.hold(2) && race.pm.release(race.io) && race.pm.refs == 1);
  CHECK(race.votes == 2 && race.pm.asserted);
  for (unsigned failure = 0; failure < 3; ++failure) {
    RuntimeModel bad;
    CHECK(bad.pm.start(0x100, 4096) && bad.pm.release(bad.io));
    bad.pm.idle(bad.io);
    bad.down = failure == 0;
    CHECK(!bad.hold(201, failure == 1));
    bad.doorbell();
    CHECK(!bad.work && !bad.pm.refs && bad.pm.blocked() && bad.reads == 1);
    CHECK(bad.elapsed == (failure == 2 ? 200u : 0u));
  }
}

static void testRuntimeIdle()
{
  RuntimeIdle idle{};
  CHECK(idle.allowed());
  for (bool *gate : {&idle.awdl, &idle.traffic, &idle.scan, &idle.roam, &idle.sleep, &idle.rddm, &idle.down}) {
    *gate = true;
    CHECK(!idle.allowed());
    *gate = false;
  }
}

}  // namespace

int main()
{
  testRuntimeL1();
  testRuntimeWake();
  testIdleCtrlLoss();
  testImpsVote();
  testWakeLinkLoss();
  testRuntimeIdle();
  testGlobalSpi();
  testLinkLoss();
  testSoftwareLoss();
  testIdleLoss();
  testFlush();
  testPostResetWidth();
  testProbeAndLiveSample();
  testInvalidPcieHeaders();
  testPcieCapVersion1SkipsDev2();
  testCountersZeroHazardWindows();
  testRootPortDbiBoundary();
  testMalformedExtCapLists();
  testMissingCapabilitiesClearReusedState();
  if (failures) {
    std::printf("pcie_pm_host: %d failures\n", failures);
    return 1;
  }
  std::printf("pcie_pm_host: all passed\n");
  return 0;
}
