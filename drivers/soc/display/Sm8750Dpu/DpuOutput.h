// SPDX-License-Identifier: BSD-2-Clause-Patent
// External INTF0 only, adapted from yzddmr6/onepluspad-2pro-macos 94d3ce3d8e.
// The caller must hold the path and reserve the mixer pair and DSC block.
#pragma once
#include "DpuDsc.h"

namespace sm8750dpu::output {

constexpr unsigned kIntf = 0;
constexpr uint32_t kConfigActive = 1u << 29 | 1u << 30, kConfigFetch = 1u << 31;
constexpr uint32_t kConfig2Wide = 1u << 0, kConfig2DataHctl = 1u << 4, kConfig2Compressed = 1u << 12;
constexpr uint32_t kPanelFormat8 = 0x213f, kUnderflow = 0xff;

constexpr uint64_t intf(uint32_t off) { return kMdp + kIntfBase + kIntfStride * kIntf + off; }
template <class Hw>
void timing(Hw &hw, const Sm8750DpuTiming &t, const Sm8750DpuDscConfig &dsc)
{
  // INTF0 counts pairs of pixels, and Linux gives DP's front porches to the back ones. The blanking is halved as a whole: a line of
  // DMT's 1366x768, whose sync is 143 pixels, would lose a pair otherwise.
  const uint32_t left = (t.htotal() - t.width) / 2, htotal = left + t.width / 2;
  const uint32_t vtotal = t.vtotal(), above = vtotal - t.height;
  const uint32_t across = (htotal - 1) << 16 | left, first = above * htotal + left;
  hw.wr(intf(kIntfHsyncCtl), htotal << 16 | t.hsync / 2);
  hw.wr(intf(kIntfVsyncPeriod), vtotal * htotal);
  hw.wr(intf(kIntfVsyncWidth), t.vsync * htotal);
  hw.wr(intf(kIntfDispHctl), across);
  hw.wr(intf(kIntfDispVStart), first);
  hw.wr(intf(kIntfDispVEnd), vtotal * htotal - 1);
  hw.wr(intf(kIntfActHctl), across);
  hw.wr(intf(kIntfActVStart), first);
  hw.wr(intf(kIntfActVEnd), first + t.height * htotal - 1);
  hw.wr(intf(kIntfBorder), 0);
  hw.wr(intf(kIntfUnderflowColor), kUnderflow);
  hw.wr(intf(kIntfHsyncSkew), 0);
  hw.wr(intf(kIntfPolarity), uint32_t(t.vsyncLow) << 1 | uint32_t(t.hsyncLow));
  hw.wr(intf(kIntfCountEn), 3);
  hw.wr(intf(kIntfPanelFormat), kPanelFormat8);
  const uint32_t data = (left + dsc.lineClocks() - 1) << 16 | left;   // of a compressed line
  hw.wr(intf(kIntfConfig2), kConfig2DataHctl | kConfig2Wide | (dsc.slices ? kConfig2Compressed : 0));
  hw.wr(intf(kIntfDataHctl), dsc.slices ? data : across);
  hw.wr(intf(kIntfActDataHctl), dsc.slices ? data : 0);
  hw.wr(intf(kIntfConfig), (hw.rd(intf(kIntfConfig)) & ~kConfigFetch) | kConfigActive);
}

} // namespace sm8750dpu::output
