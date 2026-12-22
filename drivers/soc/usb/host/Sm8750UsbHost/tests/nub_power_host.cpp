// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Sm8750UsbHost/NubPowerPolicy.h and PianoUsbHostBoard.h otgBoostMa.
#include "PianoUsbHostBoard.h"
#include "NubPowerPolicy.h"
#include <assert.h>
#include <cstdio>

using namespace sm8750usbhost;

int main()
{
  // Board header exports piano's SC8541 OTG boost budget (1250 mA from boards/piano/board.toml).
  static_assert(pianousb::otgBoostMa == 1250u);

  // 1) OTG reverse 5V boost (HS UTMI): 500 mA base + 750 mA extra = 1250 mA cap.
  {
    UsbPowerInputs in{};
    in.vbusDirection = 1;
    in.superSpeedActive = false;
    in.otgBoostLimitMa = pianousb::otgBoostMa;
    const auto p = selectNubPowerProfile(in);
    assert(p.source == UsbPowerSource::otgReverseBoost);
    assert(p.currentAvailableMa == 500u);
    assert(p.currentExtraMa == 750u);
    assert(p.maxCurrentPerPortMa == 1250u);
    assert(p.totalPoolMa() == 1250u);
    assert(p.admitsDrawMa(900u) && p.admitsDrawMa(1250u) && !p.admitsDrawMa(1500u));
    assert(!p.builtIn && p.disableU1Init && p.disableU2Init);
    assert(p.sleepCurrentAvailableMa == 0u && p.sleepMaxPortCurrentMa == 0u);
  }

  // 2) OTG reverse 5V boost (SS): 900 mA base + 350 mA extra = 1250 mA cap; clamping at [500..1500].
  {
    UsbPowerInputs in{};
    in.vbusDirection = 1;
    in.superSpeedActive = true;
    in.otgBoostLimitMa = pianousb::otgBoostMa;
    const auto p = selectNubPowerProfile(in);
    assert(p.currentAvailableMa == 900u && p.currentExtraMa == 350u && p.maxCurrentPerPortMa == 1250u);

    in.otgBoostLimitMa = 200u;
    const auto low = selectNubPowerProfile(in);
    assert(low.currentAvailableMa == 500u && low.currentExtraMa == 0u && low.maxCurrentPerPortMa == 500u);

    in.otgBoostLimitMa = 3000u;
    const auto hi = selectNubPowerProfile(in);
    assert(hi.currentAvailableMa == 900u && hi.currentExtraMa == 600u && hi.maxCurrentPerPortMa == 1500u);
  }

  // 3) Self-powered PD dock (vbus == 0): 2100 mA default, 3000 mA when partner >= 3000 mA.
  {
    UsbPowerInputs in{};
    in.vbusDirection = 0;
    in.sinkHost = true;
    in.externalPowerPresent = true;
    const auto p2100 = selectNubPowerProfile(in);
    assert(p2100.source == UsbPowerSource::selfPoweredDock);
    assert(p2100.currentAvailableMa == 900u && p2100.currentExtraMa == 1200u && p2100.maxCurrentPerPortMa == 2100u);

    in.superSpeedActive = true;
    in.pdPartnerSourceMa = 3000u;
    const auto p3000 = selectNubPowerProfile(in);
    assert(p3000.currentAvailableMa == 1500u && p3000.currentExtraMa == 1500u && p3000.maxCurrentPerPortMa == 3000u);
    assert(p3000.admitsDrawMa(3000u) && !p3000.admitsDrawMa(3001u));
  }

  // 4) Bus-powered sink-host (vbus == 0, no external power confirmed): 1500 mA pool when sinkHost.
  {
    UsbPowerInputs in{};
    in.vbusDirection = 0;
    in.sinkHost = true;
    const auto p = selectNubPowerProfile(in);
    assert(p.source == UsbPowerSource::busPoweredSinkHost);
    assert(p.currentAvailableMa == 500u && p.currentExtraMa == 1000u && p.maxCurrentPerPortMa == 1500u);
  }

  // 5) Diagnostic / unknown VBUS stays conservative (500 mA HS / 900 mA SS, zero extra).
  {
    UsbPowerInputs in{};
    in.vbusDirection = 1;
    in.diagnostic = true;
    const auto p = selectNubPowerProfile(in);
    assert(p.source == UsbPowerSource::diagnostic);
    assert(p.currentAvailableMa == 500u && p.currentExtraMa == 0u && p.maxCurrentPerPortMa == 500u);
  }

  std::printf("PASS usb-host nub_power_host\n");
  return 0;
}
