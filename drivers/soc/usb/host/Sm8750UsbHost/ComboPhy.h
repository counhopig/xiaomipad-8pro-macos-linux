// SPDX-License-Identifier: GPL-2.0-only
// The USB-C port's QMP combo PHY: what the display and USB 3 share, and the USB 3 half; the display driver runs the other half
// (drivers/soc/dp/DpSource.h). Registers, order and bounds are Linux's (drivers/phy/qualcomm/phy-qcom-qmp-combo.c with
// sm8750_usb3dpphy_cfg, in yzddmr6/linux-sm8750@erhai-v1.0.2). Portable: the Hal is XhciHost.h's plus rails().
// Copyright (c) 2017, The Linux Foundation. All rights reserved.
#pragma once
#include "ComboPhyTables.h"
#include "XhciHost.h"

namespace sm8750usbhost {

enum PhyHalf : uint8_t { kPhyDisplay = 1, kPhyUsb3 = 2 };

constexpr uint32_t kGccPhyBcr = 0x50000, kGccPhyCommonBcr = 0x50008, kGccPhyPipeSource = 0x39070;
constexpr uint32_t kGdscHwControl = 1u << 1, kGdscSwOverride = 1u << 2;
// qmp_combo_offsets_v8 and the registers the tables leave out.
constexpr uint32_t kComMode = 0x00, kComSwReset = 0x04, kComPowerDown = 0x08, kComSwi = 0x0c, kComTypec = 0x10, kComResetOverride = 0x1c;
constexpr uint32_t kUsb3SerdesAt = 0x1000, kUsb3TxAt[] = {0x1400, 0x1800}, kUsb3RxAt[] = {0x1600, 0x1a00}, kUsb3PcsAt = 0x1e00,
                   kUsb3PcsUsbAt = 0x2100;
constexpr uint32_t kUsbPcsSwReset = kUsb3PcsAt + 0x00, kPcsStatus = kUsb3PcsAt + 0x14, kUsbPcsPowerDown = kUsb3PcsAt + 0x40,
                   kUsbPcsStart = kUsb3PcsAt + 0x44;
constexpr uint32_t kDpPowerDown = 0x3c18, kDpPowerDownPsr = 1u << 1;
constexpr uint32_t kModeUsb3 = 1, kModeDp = 2, kResetsDp = 3u << 0, kResetsUsb3 = 3u << 2, kResets = 0x3f;   // USB4's as well
constexpr uint32_t kPhyResets[] = {kGccPhyBcr, kGccPhyCommonBcr}, kPhyClocks[] = {sm8750hw::kGccUsb3PhyAux, sm8750hw::kGccUsb3PhyComAux};

inline bool railFloor(uint32_t mv, unsigned minimum, uint8_t status)
{
  return (status & 0x80) && mv >= minimum;
}

template <class Hal>
class ComboPhy {
 public:
  constexpr explicit ComboPhy(Hal &hal) : h_(hal) {}
  ComboPhy(const ComboPhy &) = delete;
  ComboPhy &operator=(const ComboPhy &) = delete;

  const char *failure = nullptr;   // of the last on()

  // Whether a half may come on with these pins: the other one cannot be on with others. four: all lanes are the display's.
  bool fits(bool four, bool reverse) const { return !users_ || (four == four_ && reverse == reverse_); }
  // Linux has a mode of USB 3 alone. It is not used: a display that joins a USB 3 session would need the reset of both halves.
  bool on(PhyHalf half, bool four, bool reverse)
  {
    failure = nullptr;
    if (half == kPhyUsb3 && four) return fail("the display has all lanes");
    if (users_ && !clocked()) return fail("shared PHY clocks");
    if (!fits(four, reverse)) return fail("the other half has other pins");
    if (users_ & half) return true;
    if (!users_ && !common(four, reverse)) {
      release();
      return false;
    }
    users_ |= half;
    if (half != kPhyUsb3 || usb3On()) return true;
    off(half);
    return false;
  }
  // Only the last half can give back the shared supplies.
  void off(PhyHalf half)
  {
    if (!(users_ & half)) return;
    users_ &= uint8_t(~half);
    // The system's sleep may have stopped the PHY's clocks first, and a write to it hangs then.
    if (clocked()) {
      if (half == kPhyDisplay) h_.wr(kQmp + kDpPowerDown, kDpPowerDownPsr);
      else {
        set(kUsbPcsSwReset, 0, 1);
        set(kUsbPcsStart, 3, 0);
        set(kUsbPcsPowerDown, 1, 0);
      }
    }
    if (!users_) release();
  }

 private:
  Hal &h_;
  uint8_t users_ = 0;
  bool four_ = false, reverse_ = false;   // while it has users

  // L3G is already held by UFS and L2D by the M31 parent (UsbCold.h).
  // Check those floors instead of overwriting the one DRV-2 vote. Borrow
  // only while the parent is awake. Restore just the GCC bits we changed.
  struct Delta { uint64_t pa; uint32_t mask, before; };
  Delta changes_[6]{};
  unsigned count_ = 0;
  void update(uint64_t pa, uint32_t mask, uint32_t bits)
  {
    const auto before = h_.rd(pa);
    const auto changed = (before ^ bits) & mask;
    if (!changed) return;
    changes_[count_++] = {pa, changed, before & changed};
    h_.wr(pa, (before & ~mask) | bits);
  }
  void release()
  {
    while (count_) {
      const auto &d = changes_[--count_];
      h_.wr(d.pa, (h_.rd(d.pa) & ~d.mask) | d.before);
    }
  }

  bool clocked()
  {
    using namespace sm8750hw;
    if (!gdscOn(h_.rd(kGcc + kGccUsb3PhyGdsc)) || !(h_.rd(kTcsrUsb3ClkRef) & 1)) return false;
    for (const uint32_t branch : kPhyClocks) {
      const uint32_t v = h_.rd(kGcc + branch);
      if (!(v & kCbcrClkEnable) || !branchOn(v)) return false;
    }
    return true;
  }
  bool fail(const char *step)
  {
    failure = step;
    return false;
  }
  void set(uint32_t offset, uint32_t clear, uint32_t bits) { h_.wr(kQmp + offset, (h_.rd(kQmp + offset) & ~clear) | bits); }
  template <unsigned N> void write(uint32_t at, const PhyWrite (&table)[N])
  {
    for (const PhyWrite &w : table) h_.wr(kQmp + at + w.offset, w.value);
  }
  bool clockOn(uint32_t branch)
  {
    const uint64_t pa = sm8750hw::kGcc + branch;
    update(pa, sm8750hw::kCbcrClkEnable, sm8750hw::kCbcrClkEnable);
    return waitBits(h_, pa, sm8750hw::kCbcrClkOff, 0, 1000, 10, nullptr);
  }

  // qmp_combo_com_init
  bool common(bool four, bool reverse)
  {
    using namespace sm8750hw;
    if (!h_.rails()) return fail("PHY rails");
    update(kTcsrUsb3ClkRef, 1, 1);
    const uint64_t gdsc = kGcc + kGccUsb3PhyGdsc;
    update(gdsc, kGdscHwControl | kGdscSwOverride | kGdscSwCollapse | kGdscRetainFf, kGdscRetainFf);
    if (!waitBits(h_, gdsc + kGdscCfgOff, kGdscPowerUpComplete, kGdscPowerUpComplete, 1500, 1, nullptr)) return fail("PHY power domain");
    for (unsigned asserted = 2; asserted--;)
      for (const uint32_t bcr : kPhyResets) {
        h_.wr(kGcc + bcr, (h_.rd(kGcc + bcr) & ~1u) | asserted);
        (void)h_.rd(kGcc + bcr);
        h_.delayUs(1);
      }
    for (const uint32_t branch : kPhyClocks)
      if (!clockOn(branch)) return fail("PHY clocks");
    update(kGcc + kGccPhyPipeSource, 3, 0);   // the PHY's own
    update(kGcc + kGccUsb3PhyPipe, kCbcrClkEnable, kCbcrClkEnable);

    if (!clocked()) return fail("PHY clock readback");
    set(kComPowerDown, 0, 1);
    set(kComResetOverride, 0, kResets);
    h_.wr(kQmp + kComTypec, 2u | (reverse ? 1 : 0));   // the port select by software
    h_.wr(kQmp + kComMode, four ? kModeDp : kModeDp | kModeUsb3);
    set(kComResetOverride, four ? kResetsDp : kResetsDp | kResetsUsb3, 0);
    set(kComSwi, 3, 0);
    set(kComSwReset, 1, 0);
    set(kUsbPcsPowerDown, 0, 1);
    four_ = four;
    reverse_ = reverse;
    return true;
  }

  // qmp_combo_usb_power_on. Both lane pairs get the tables; the port select says which one USB 3 is on.
  bool usb3On()
  {
    if (four_) return fail("the display has all lanes");
    set(kUsbPcsPowerDown, 0, 1);
    write(kUsb3SerdesAt, kUsb3Serdes);
    for (unsigned lane = 0; lane < 2; ++lane) {
      write(kUsb3TxAt[lane], kUsb3Tx);
      h_.wr(kQmp + kUsb3TxAt[lane] + kUsb3TxPiQec, kUsb3TxPiQecOf[lane]);
    }
    for (const uint32_t rx : kUsb3RxAt) write(rx, kUsb3Rx);
    write(kUsb3PcsAt, kUsb3Pcs);
    write(kUsb3PcsUsbAt, kUsb3PcsUsb);
    set(kUsbPcsSwReset, 1, 0);
    set(kUsbPcsStart, 0, 3);
    return waitBits(h_, kQmp + kPcsStatus, kPcsPhyStatus, 0, 10000, 200, nullptr) || fail("USB 3 PHY start");
  }
};

}  // namespace sm8750usbhost
