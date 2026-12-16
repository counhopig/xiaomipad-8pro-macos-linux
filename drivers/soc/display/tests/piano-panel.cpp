// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for piano (Xiaomi Pad 8 Pro, NT36532 P81) display support:
//   - panel ID GPIO100 selection (0 -> CSOT 42-02-0a, 1 -> BOE 35-02-0b);
//   - BOE vs CSOT on-commands and b2/b3 rate-group register ordering across 144/120/90/60 Hz;
//   - 4-edge piano_reset (0/10 ms, 1/3 ms, 0/3 ms, 1/15 ms) and VSP/VSN GPIO117/118;
//   - 128-byte MIPI DSI DSC 1.1 PPS (0x0A) emission after display-on;
//   - 10 bpc RGB101010 DpuColdLink timing and link clock rates (1197.5 Mbit/s at 120 Hz).
#include "DpuCold.h"
#include "DpuColdLink.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace sm8750dpu;
using namespace sm8750dpu::cold;

static unsigned gChecks, gFailures;
#define CHECK(cond)                                                                                              \
  do {                                                                                                           \
    ++gChecks;                                                                                                   \
    if (!(cond)) {                                                                                               \
      ++gFailures;                                                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
    }                                                                                                            \
  } while (0)

using Bytes = std::vector<uint8_t>;

struct PacketRec {
  uint8_t type;
  Bytes payload;
};

struct PanelModel {
  std::map<uint64_t, uint32_t> reg;
  uint64_t now = 0;
  bool vddioOn = true;
  std::vector<uint32_t> fifo[2];
  std::vector<PacketRec> packets[2];
  struct Event {
    uint64_t us;
    int what;
    bool on;
  };
  std::vector<Event> events;
  std::vector<std::string> violations;

  uint32_t get(uint64_t pa) const
  {
    const auto it = reg.find(pa);
    return it == reg.end() ? 0 : it->second;
  }
  uint32_t rd(uint64_t pa) { return get(pa); }
  bool wr(uint64_t pa, uint32_t v, int = -1)
  {
    if (!storeAllowed(pa)) {
      violations.push_back("store outside cold guard");
      return false;
    }
    for (unsigned g : kPins)
      if (pa == pinIo(g)) events.push_back({now, int(g), (v & kPinOut) != 0});
    for (unsigned l = 0; l < 2; ++l) {
      const uint64_t d = kDsi[l];
      if (pa == d + kDsiIntrCtrl) {
        reg[pa] = (get(pa) & 0x55555555u & ~v) | (v & 0xaaaaaaaau);
        return true;
      }
      if (pa == d + slices::kDsiTpgFifo) {
        fifo[l].push_back(v);
        return true;
      }
      if (pa == d + slices::kDsiTrigDma && (v & 1u)) {
        trigger(l);
        return true;
      }
    }
    reg[pa] = v;
    return true;
  }
  void trigger(unsigned l)
  {
    const uint64_t d = kDsi[l];
    std::vector<uint32_t> words;
    words.swap(fifo[l]);
    if (words.empty()) return;
    const uint32_t w0 = words[0];
    const uint8_t type = uint8_t((w0 >> 16) & 0x3fu);
    Bytes b;
    if (type == 0x05 || type == 0x15) {
      b.push_back(uint8_t(w0));
      if (type == 0x15) b.push_back(uint8_t(w0 >> 8));
    } else if ((type == 0x39 || type == 0x0a) && (w0 & 0x40000000u)) {
      const unsigned wc = w0 & 0xffffu;
      for (unsigned i = 0; i < wc; ++i)
        b.push_back(1 + i / 4 < words.size() ? uint8_t(words[1 + i / 4] >> (8 * (i % 4))) : 0);
      const uint32_t wantLen = 4u + 4u * ((wc + 3u) / 4u);
      if (get(d + slices::kDsiDmaLength) != wantLen) violations.push_back("bad DMA length");
    } else {
      violations.push_back("unexpected DSI packet type");
      return;
    }
    packets[l].push_back({type, b});
    reg[d + kDsiIntrCtrl] |= 1u;
  }
  void delayUs(uint32_t us) { now += us; }
  void sleepMs(uint32_t ms) { now += 1000ull * ms; }
  uint64_t nowUs() { return now; }
  uintptr_t irqOff() { return 0; }
  void irqRestore(uintptr_t) {}
  bool vddio(bool on)
  {
    events.push_back({now, -1, on});
    vddioOn = on;
    return true;
  }
};

static void setupMode(PanelModel &m, unsigned modeIdx, bool boe)
{
  CHECK(kPanelHasIdGpio && kPanelIdGpio == 100u);
  CHECK(kPanelResetGpio == 98u && kPanelVspGpio == 117u && kPanelVsnGpio == 118u);
  CHECK(kPanelVariantCount == 2u);
  CHECK(kPanelSendPps);
  CHECK(kPanelResetSteps == 4u);
  CHECK(kBootModeIndex == 1u && kModes[kBootModeIndex].hz == 120u);

  for (unsigned g : kPins) {
    m.reg[pinCfg(g)] = kPinOe;
    m.reg[pinIo(g)] = kPinOut;
  }
  m.reg[pinCfg(kPanelIdGpio)] = 0;
  m.reg[pinIo(kPanelIdGpio)] = boe ? 1u : 0u;
  for (unsigned l = 0; l < 2; ++l) {
    m.reg[kDispCc + kCcEsc[l]] = kCbcrEnable;
    m.reg[kDispCc + kCcByte[l]] = kCbcrEnable;
    m.reg[kDispCc + kCcPclk[l]] = kCbcrEnable;
  }
  Image im{};
  CHECK(image(kModes[modeIdx], &im));
  for (unsigned l = 0; l < 2; ++l) {
    const uint64_t d = kDsi[l];
    m.reg[d + kDsiCtrl] = 0x1f7u;
    m.reg[d + kDsiActiveH] = im.dsi.activeH;
    m.reg[d + kDsiActiveV] = im.dsi.activeV;
    m.reg[d + kDsiTotal] = im.dsi.total;
    m.reg[d + kDsiActiveHsync] = im.dsi.activeHsync;
    m.reg[d + kDsiVsyncVpos] = im.dsi.vsyncVpos;
    m.reg[d + kDsiVidCompress] = im.dsi.compression;
    m.reg[d + slices::kDsiTrigCtrl] = 4u;
  }
}

static void checkSurveyAndGuard()
{
  CHECK(!storeAllowed(pinIo(kPanelIdGpio)) && !storeAllowed(pinCfg(kPanelIdGpio)));
  CHECK(storeAllowed(pinIo(98)) && storeAllowed(pinIo(117)) && storeAllowed(pinIo(118)));

  for (bool boe : {false, true}) {
    PanelModel m;
    setupMode(m, 1, boe);
    Survey s{};
    surveyPanelId(s, [&](uint64_t pa) { return m.rd(pa); });
    CHECK(s.panelIdRead && s.loads == 2u);
    const unsigned vi = panelVariantIndex(s.panelIdIo);
    CHECK(vi == (boe ? 1u : 0u));
    CHECK(std::strstr(panelVariant(vi).name, boe ? "BOE" : "CSOT") != nullptr);
  }
}

static void checkLinkRates()
{
  CHECK(kDscBpc == 10u && kDscMinor == 1u && kRgbBpp == 30u);
  CHECK(kPanelWidth == 3200u && kPanelHeight == 2136u);
  CHECK(kSliceWidth == 800u && kSliceHeight == 24u && kSlicesPerLink == 2u);

  for (unsigned i = 0; i < sizeof kModes / sizeof kModes[0]; ++i) {
    Image im{};
    CHECK(image(kModes[i], &im));
    CHECK(im.timing.bytesPerLine == 1600u);
    CHECK(im.timing.active == 427u);
    CHECK(im.timing.dataWidth == 267u);
    CHECK(im.dsc.mainConf == 0x101202dau);
    CHECK(im.dsc.picSize == (2136u << 16 | 1600u));
    CHECK(im.dsc.sliceSize == (24u << 16 | 800u));
  }
  Image im120{};
  CHECK(image(kModes[1], &im120));
  // Piano 120 Hz link rate: ~1197.5 Mbit/s per lane.
  CHECK(im120.rate.bitHz >= 1197000000ull && im120.rate.bitHz <= 1198000000ull);
  CHECK(im120.timing.htotal == 576u && im120.timing.vtotal == 2310u);
}

static void checkPanelCycle(bool boe, unsigned modeIdx)
{
  PanelModel m;
  setupMode(m, modeIdx, boe);
  Snapshot s;
  const char *why = "";
  CHECK(capture(m, kPanel, s, &why) && s.valid);
  CHECK(s.panelVariant == (boe ? 1u : 0u));
  CHECK(s.modeIndex == int(modeIdx));

  const Report off = powerOff(m, s);
  CHECK(off.ok && off.reached == kPanel && !off.refused && !m.vddioOn);
  m.packets[0].clear();
  m.packets[1].clear();
  const size_t evStart = m.events.size();

  const Report on = powerOn(m, s, kPanel);
  CHECK(on.ok && !on.refused && !on.dcsFailed);
  CHECK(m.violations.empty());

  // Power-on + 4-edge piano_reset: vddio, VSP, VSN, reset 0/10ms, 1/3ms, 0/3ms, 1/15ms.
  const std::vector<PanelModel::Event> up(m.events.begin() + long(evStart), m.events.end());
  CHECK(up.size() == 7u);
  if (up.size() == 7u) {
    CHECK(up[0].what == -1 && up[0].on);
    CHECK(up[1].what == 117 && up[1].on);
    CHECK(up[2].what == 118 && up[2].on);
    CHECK(up[3].what == 98 && !up[3].on);
    CHECK(up[4].what == 98 && up[4].on && up[4].us - up[3].us >= 10000u);
    CHECK(up[5].what == 98 && !up[5].on && up[5].us - up[4].us >= 3000u);
    CHECK(up[6].what == 98 && up[6].on && up[6].us - up[5].us >= 3000u);
  }

  // Verify both links received identical packets ending in: b2/b3 (ordered by panel), 0x11, 0x29, 0x0a PPS(128B).
  const auto &p0 = m.packets[0];
  const auto &p1 = m.packets[1];
  CHECK(p0.size() == p1.size());
  CHECK(p0.size() >= 10u);
  if (p0.size() >= 10u) {
    // ESD register 0xd1 at index 3 (after ff 27, fb 01, d0 31).
    CHECK(p0[3].payload == Bytes({0xd1, uint8_t(boe ? 0x00 : 0x20)}));

    // Vendor sequence after ff 2a / fb 01.
    bool sawBoeVendor = false, sawCsotVendor = false;
    for (const auto &pk : p0) {
      if (pk.payload == Bytes({0xbc, 0x77, 0x07})) sawBoeVendor = true;
      if (pk.payload == Bytes({0xc4, 0x82})) sawCsotVendor = true;
    }
    CHECK(sawBoeVendor == boe && sawCsotVendor == !boe);

    const size_t n = p0.size();
    const Mode &md = kModes[modeIdx];
    const Bytes wantB2 = {0xb2, md.b2}, wantB3 = {0xb3, md.b3};
    if (boe) {
      CHECK(p0[n - 5].payload == wantB2);
      CHECK(p0[n - 4].payload == wantB3);
    } else {
      CHECK(p0[n - 5].payload == wantB3);
      CHECK(p0[n - 4].payload == wantB2);
    }
    CHECK(p0[n - 3].type == 0x05 && p0[n - 3].payload == Bytes({0x11}));
    CHECK(p0[n - 2].type == 0x05 && p0[n - 2].payload == Bytes({0x29}));
    CHECK(p0[n - 1].type == 0x0a && p0[n - 1].payload.size() == 128u);
    CHECK(std::memcmp(p0[n - 1].payload.data(), kPanelPps, 128u) == 0);
    // Spot-check DSC 1.1 10bpc 3200x2136 800x24 PPS header bytes.
    CHECK(p0[n - 1].payload[0] == 0x11 && p0[n - 1].payload[3] == 0xab && p0[n - 1].payload[27] == 0x0d);
  }
}

int main()
{
  checkSurveyAndGuard();
  checkLinkRates();
  for (unsigned m = 0; m < sizeof kModes / sizeof kModes[0]; ++m) {
    checkPanelCycle(false, m);
    checkPanelCycle(true, m);
  }
  std::printf("piano-panel: %u checks, %u failures\n", gChecks, gFailures);
  return gFailures ? 1 : 0;
}
