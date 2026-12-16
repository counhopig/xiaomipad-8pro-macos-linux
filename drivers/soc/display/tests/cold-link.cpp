// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host checks against the Xiaomi NT36532 timing in boards/piano/board.toml [display.panel].
// The register words are calculated from the bonded 120 Hz mode and DSC 1.1 geometry.
#include "DpuColdLink.h"

#include <cstdio>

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

static const Mode *modeAt(unsigned hz)
{
  for (const Mode &m : kModes)
    if (m.hz == hz) return &m;
  return nullptr;
}

static void boot120()
{
  const Mode *m = modeAt(120);
  CHECK(m != nullptr);
  if (!m) return;
  Image im{};
  CHECK(image(*m, &im));
  // Each link carries two 800-pixel 8 bpp slices at 30 bits per pixel clock. The compressed
  // active interval is ceil(1600 * 8 / 30) = 427. Sync + back porch is 32 clocks and 106 lines.
  const DsiWords dsi{0x01cb0020, 0x08c2006a, 0x0905023f, 0x00100000, 0x00020000, 0x06400b11};
  const IntfWords intf{0x02400010, 0x00144d80, 0x00000480, 0x0000ee80, 0x0013b47f, 0x01ca0020, 0x012a0020};
  const DscWords dsc{0x101202da, 2136u << 16 | 1600u, 24u << 16 | 800u};
  CHECK(differences(im, dsi, intf, dsc) == 0);
  CHECK(im.timing.htotal == 576 && im.timing.active == 427 && im.timing.vtotal == 2310 && im.timing.dataWidth == 267);
  // Every word is compared: a changed reading names its bit.
  IntfWords off = intf;
  off.dataHctl ^= 1;
  CHECK(differences(im, dsi, off, dsc) == 1u << 12);
  // VIDEO_COMPRESSION_MODE_CTRL: 1600 bytes in one packet, compressed pixel stream, one byte at the line's end, enabled.
  CHECK(im.dsi.compression == (1600u << 16 | 0x0bu << 8 | 1u << 4 | 1u));
}

static void rates120()
{
  const Mode *m = modeAt(120);
  if (!m) return;
  const Rates r = rates(*m);
  CHECK(r.modeKhz == 969645);   // 3498 * 2310 * 120 / 1000, truncated to kHz
  // One link's pixel clock carries htotal 576 by vtotal 2310 at 120 Hz to within the kHz the mode's clock rounds off.
  const uint64_t ideal = uint64_t(576) * 2310 * 120;
  CHECK(r.pclkHz <= ideal && ideal - r.pclkHz < 1000);
  CHECK(r.byteHz == r.pclkHz * 30 / (4 * 8) && r.bitHz == r.byteHz * 8);
  Pll p{};
  CHECK(pll(r.bitHz, r.pclkHz, &p));
  CHECK(p.vcoHz == r.bitHz && p.decimal == 31);
  const uint64_t back = pllRate(p.decimal, p.fraction);
  CHECK(back <= r.bitHz && r.bitHz - back < kPllRefHz * 2 >> kPllFracBits);
  // DSI_PHY_7NM_QUIRK_V7_2 at 1.198 GHz: inverters 0xa0 (0.7-1.3 GHz), VCO_CONFIG_1 0x08 (< 1.557 GHz), the PHY's <= 1.5 GHz set.
  CHECK(p.clockInverters == 0xa0 && p.vcoConfig1 == 0x08 && p.analogFive1 == 0x01 && p.below1500);
  CHECK(p.outdivReg == 0 && p.bitDiv == 1 && p.pixDivBit == 7 && p.pixDivByTwo == 4);
}

static void allModes()
{
  // The driver scans out and publishes kModes[0] (Linux's preferred mode): it is the panel's highest rate.
  for (const Mode &m : kModes) CHECK(m.hz <= kModes[0].hz);
  for (const Mode &m : kModes) {
    Image im{};
    const bool built = image(m, &im);
    CHECK(built);
    if (!built) continue;
    // The INTF frame of the computed words refreshes at the mode's rate from the computed pixel clock (0.1 %).
    const uint64_t frame = uint64_t(im.intf.vsyncPeriod);
    const uint64_t milliHz = im.rate.pclkHz * 1000 / frame;
    CHECK(milliHz <= uint64_t(m.hz) * 1000 && uint64_t(m.hz) * 1000 - milliHz < uint64_t(m.hz));
    CHECK(im.intf.vsyncPeriod == im.timing.htotal * im.timing.vtotal);
    CHECK(im.dsi.total == ((im.timing.vtotal - 1) << 16 | (im.timing.htotal - 1)));
  }
}

static void pllLimits()
{
  Pll p{};
  CHECK(!pll(kPllMinHz - 1, 1, &p));
  CHECK(!pll(kPllMaxHz + 1, 1, &p));
  CHECK(!pll(1000000000, 0, &p));
  CHECK(!pll(1000000000, 1000000000 / 20, &p));   // a pixel divider past CLK_CFG0's four bits
  CHECK(v72ClockInverters(162999999) == 0xa0 && v72ClockInverters(4000000000) == 0x40 && v72ClockInverters(3999999999) == 0x00);
}

int main()
{
  boot120();
  rates120();
  allModes();
  pllLimits();
  std::printf("cold-link: %u checks, %u failures\n", gChecks, gFailures);
  return gFailures ? 1 : 0;
}
