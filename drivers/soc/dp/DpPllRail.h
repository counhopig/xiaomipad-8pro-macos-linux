// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from yzddmr6/onepluspad-2pro-macos c23b2ad196.
#pragma once
#include "../../common/include/Sm8750MmVotes.h"

namespace sm8750dp {

// Use the MX command database entry, independent of the panel's MMCX floor.
// The caller serializes transitions with the shared PHY owner.
struct DpPllRail {
  Sm8750MmArc mx{};
  uint32_t vote = 0;

  template <class Proxy>
  bool set(bool turbo, Proxy proxy)
  {
    constexpr uint32_t tag = 0x44505458; // DPTX
    constexpr uint32_t level = 0x180;    // TURBO, qcom,pll-supply-entries
    uint32_t next = 0;
    if (turbo && sm8750_mm_arc_level(&mx, level, &next)) return false;
    if (next != vote && proxy(tag, mx.addr, next)) return false;
    vote = next;
    return true;
  }
};

} // namespace sm8750dp
