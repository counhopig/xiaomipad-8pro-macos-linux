// SPDX-License-Identifier: BSD-2-Clause-Patent
// WCN7860 policy and register definitions adapted from yzddmr6/onepluspad-2pro-macos
// PR #1164, b426ffda6bc8c50d0e9576190745d258f6f4f310. All three requests default off.
#pragma once
#include "WifiAssoc.h"
#include "WifiBringup.h"
#include "WifiHtc.h"
#include "WifiMhi.h"

namespace sm8750wifi {

// PCI Express Link Capabilities bits 17:15 and Device Capabilities bits 11:9
// encode increasing exit and acceptable latencies. 7 accepts unlimited latency.
inline bool runtimeL1(const Hw &hw, const PciePmState &caps, bool on)
{
  using namespace detail;
  const auto &rp = caps.root;
  const auto &ep = caps.endpoint;
  if (!hw.read || !hw.write || !caps.valid || !rp.expCap || !ep.expCap || caps.msiVectors < 2) return false;
  if (!rp.extValid || !ep.extValid) return false;
  // Fetch the endpoint latency budget only on an explicit enable request.
  const uint32_t devCap = on ? rd(hw, kWinCfg, ep.expCap + 4) : 0;
  if (devCap == ~0u) return false;
  const unsigned limit = (devCap >> 9) & 7;
  const PciePmEnd *ends[] = {&rp, &ep};
  for (const auto *end : ends) {
    if (end->linkCap == ~0u || end->linkCtlSta == ~0u ||
        !(end->linkCap & (1u << 11)) || (on && ((end->linkCap >> 15) & 7) > limit) ||
        (end->l1ssCtl1 & 15u)) return false;
  }
  // LinkCtl only. Keep RW1C status zero. No retrain, Clock PM, L0s or L1SS.
  auto set = [&](unsigned win, const PciePmEnd &end, unsigned mode) {
    const unsigned at = end.expCap + kExpLinkCtlSta;
    const uint32_t old = rd(hw, win, at);
    if (old == ~0u) return false;
    wr(hw, win, at, (old & 0xfffcu) | mode, "PCIe LinkCtl ASPM");
    const uint32_t check = rd(hw, win, at);
    return check != ~0u && (check & 3u) == mode;
  };
  if (on) {
    if (!set(kWinDbi, rp, 2)) {
      set(kWinDbi, rp, 0);
      return false;
    }
    if (set(kWinCfg, ep, 2)) return true;
  }
  const bool restored = set(kWinCfg, ep, 0);
  return set(kWinDbi, rp, 0) && restored && !on;
}

struct RuntimeIdle {
  bool awdl, traffic, scan, roam, sleep, rddm, down;
  bool allowed() const { return !awdl && !traffic && !scan && !roam && !sleep && !rddm && !down; }
};

constexpr uint32_t kWmiPdevIdlePsConfig = 0x2c; // WCN7860 PDEV_PARAM_IDLE_PS_CONFIG

// Only the ladder thread changes refs. Adopt level 4's existing DEV_WAKE vote.
// With refs zero or M2 pending, ordinary BAR callbacks are closed. Only the
// private control transport may request M2 and assert the always-on wake DB.
struct RuntimeMhi {
  uint32_t wake = 0, refs = 0;
  bool m2 = false, failed = false, asserted = false;
  bool blocked() const { return failed || (wake && (!refs || m2)); }

  // Before adoption the level 4 vote covers IMPS. After adoption only a
  // held M0 reference with the doorbell asserted covers a command.
  template <class Send>
  bool sendImps(bool level4Wake, bool enter, const Htc &htc, int endpoint, Send send) const
  {
    if (!level4Wake || blocked() || (wake && !asserted)) return false;
    if (endpoint <= 0 || unsigned(endpoint) >= kHtcEndpoints) return false;
    uint8_t cmd[32];
    WmiWriter w;
    const unsigned n = assocBuildPdevSetParam(w, cmd, sizeof cmd, kWmiPdevIdlePsConfig, enter);
    const auto &ep = htc.ep[endpoint];
    if (enter && ep.creditFlow && ep.credits < int32_t(2 * htcCreditsFor(htc, n + kHtcHeaderBytes))) return false;
    return n && send(cmd, n) == 1;
  }

  bool start(uint32_t base, uint32_t length)
  {
    const uint64_t at = uint64_t(base) + 8 * kMhiDevWakeChannel;
    if (wake || failed || base < 0x100 || (base & 3) || at + 8 > length || at + 8 > 0xfe0) return false;
    wake = uint32_t(at);
    asserted = true;
    refs = 1;
    return true;
  }

  void vote(const MhiIo &io, bool on)
  {
    io.write(io.ctx, wake + 4, 0);
    io.write(io.ctx, wake, on);
    asserted = on;
  }

  bool release(const MhiIo &io)
  {
    if (!refs || failed || m2) return false;
    if (!--refs) vote(io, false);
    return true;
  }

  void idle(const MhiIo &io)
  {
    if (failed || m2) return;
    m2 = mhiSetState(io, kStateM2, [&] { if (asserted) vote(io, false); });
    if (!m2) failed = true;
  }

  // Consume ER0 from DMA first, including M1 racing the wake. After M2 only
  // an M0 event permits MHISTATUS readback. #1164 bounds this wait at 200 ms.
  template <class Drain, class Stop, class Now, class Pause>
  bool hold(const MhiIo &io, Drain drain, Stop stop, Now now, Pause pause)
  {
    if (!wake || failed || refs == ~0u || stop()) return false;
    if (refs && !m2) { ++refs; return true; }
    const auto startMs = now();
    for (;;) {
      if (stop() || !drain() || stop()) break;
      if (!asserted) vote(io, true);
      if (!m2) {
        const auto health = mhiHealth(io, 0);
        if (health.dead()) break;
        if (health.state == kStateM0 && !stop()) { ++refs; return true; }
        if (health.state != kStateM1) break;
      }
      if (now() - startMs >= 200) break;
      pause();
    }
    failed = true;
    return false;
  }
};

} // namespace sm8750wifi
