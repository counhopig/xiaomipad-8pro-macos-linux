// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple IOUSBHostFamily / AppleUSBXHCI nub power-budget and LPM property policy for Sm8750UsbHost.
#pragma once
#ifndef SM8750_USBHOST_NUB_POWER_POLICY_H
#define SM8750_USBHOST_NUB_POWER_POLICY_H

#include <stdint.h>

namespace sm8750usbhost {

enum class UsbPowerSource : uint8_t {
  otgReverseBoost = 0,
  selfPoweredDock = 1,
  busPoweredSinkHost = 2,
  diagnostic = 3,
};

inline const char *usbPowerSourceName(UsbPowerSource s)
{
  switch (s) {
  case UsbPowerSource::otgReverseBoost: return "otg-boost";
  case UsbPowerSource::selfPoweredDock: return "self-powered-dock";
  case UsbPowerSource::busPoweredSinkHost: return "sink-host";
  case UsbPowerSource::diagnostic: return "diagnostic";
  }
  return "unknown";
}

struct UsbPowerInputs {
  int vbusDirection = -1;          // 1 = OTG source, 0 = sinking VBUS (dock/hub), -1 = unknown/diagnostic
  bool sinkHost = false;           // PD/dock host while sinking VBUS
  bool superSpeedActive = false;   // true when QMP SuperSpeed PIPE is active, false for UTMI HS-only
  uint16_t pdPartnerSourceMa = 0;  // negotiated PD/Type-C partner current in mA (0 if unknown)
  uint16_t otgBoostLimitMa = 1250; // board hardware 5V OTG boost limit in mA (from board.toml)
  bool externalPowerPresent = false;
  bool diagnostic = false;
};

struct NubPowerProfile {
  UsbPowerSource source = UsbPowerSource::diagnostic;
  uint32_t currentAvailableMa = 500;      // "AAPL,current-available"
  uint32_t currentExtraMa = 0;            // "AAPL,current-extra"
  uint32_t maxCurrentPerPortMa = 500;     // "AAPL,max-port-current"
  uint32_t sleepCurrentAvailableMa = 0;   // "AAPL,current-in-sleep" / "AAPL,current-available-in-sleep"
  uint32_t sleepMaxPortCurrentMa = 0;     // "AAPL,max-port-current-in-sleep"
  bool builtIn = false;                   // "built-in" 1-byte OSData {0} for removable Type-C root port
  bool disableU1Init = true;              // "u1-init-disable"
  bool disableU2Init = true;              // "u2-init-disable"

  constexpr uint32_t totalPoolMa() const { return currentAvailableMa + currentExtraMa; }
  constexpr bool admitsDrawMa(uint32_t requestedMa) const
  {
    const uint32_t pool = totalPoolMa();
    return requestedMa <= maxCurrentPerPortMa && requestedMa <= pool;
  }
};

constexpr uint32_t clampPowerU32(uint32_t v, uint32_t lo, uint32_t hi)
{
  return v < lo ? lo : (v > hi ? hi : v);
}

constexpr NubPowerProfile selectNubPowerProfile(const UsbPowerInputs &in)
{
  NubPowerProfile out;
  out.sleepCurrentAvailableMa = 0;
  out.sleepMaxPortCurrentMa = 0;
  out.builtIn = false;
  out.disableU1Init = true;
  out.disableU2Init = true;

  if (in.diagnostic || (in.vbusDirection != 0 && in.vbusDirection != 1)) {
    out.source = UsbPowerSource::diagnostic;
    out.currentAvailableMa = in.superSpeedActive ? 900u : 500u;
    out.currentExtraMa = 0u;
    out.maxCurrentPerPortMa = out.currentAvailableMa;
    return out;
  }

  if (in.vbusDirection == 1) {
    out.source = UsbPowerSource::otgReverseBoost;
    const uint32_t cap = clampPowerU32(in.otgBoostLimitMa, 500u, 1500u);
    const uint32_t baseWanted = in.superSpeedActive ? 900u : 500u;
    out.currentAvailableMa = baseWanted <= cap ? baseWanted : cap;
    out.currentExtraMa = cap - out.currentAvailableMa;
    out.maxCurrentPerPortMa = cap;
    return out;
  }

  if (in.externalPowerPresent || in.pdPartnerSourceMa >= 1500u) {
    out.source = UsbPowerSource::selfPoweredDock;
    const uint32_t ceiling = in.pdPartnerSourceMa >= 3000u ? 3000u : 2100u;
    out.currentAvailableMa = in.superSpeedActive ? 1500u : 900u;
    out.currentExtraMa = ceiling - out.currentAvailableMa;
    out.maxCurrentPerPortMa = ceiling;
    return out;
  }

  out.source = UsbPowerSource::busPoweredSinkHost;
  out.currentAvailableMa = in.superSpeedActive ? 900u : 500u;
  out.currentExtraMa = in.sinkHost ? (1500u - out.currentAvailableMa) : 0u;
  out.maxCurrentPerPortMa = in.sinkHost ? 1500u : out.currentAvailableMa;
  return out;
}

}  // namespace sm8750usbhost

#endif
