// SPDX-License-Identifier: GPL-2.0-only
// Adapted from Linux drivers/usb/typec/mux/fsa4480.c (e8702034), fsa4480_set.
// Copyright (C) 2021-2022 Linaro Ltd.
// Copyright (C) 2018-2020 The Linux Foundation
#pragma once
#include <stdint.h>

namespace sm8750usbhost {

constexpr uint8_t kDioEnable = 0x04, kDioSelect = 0x05;
constexpr uint8_t kDioDevice = 0x80, kDioSbu = 0x60, kDioUsb = 0x18;
constexpr uint8_t kDioSelSbuReverse = 0x60, kDioSelUsb = 0x18;

// The HS pair stays connected for both C/E and D/F docks. A failed transfer
// may have reached the chip. Never change SELECT again until SBU is off.
template <class Bus>
bool routeAux(Bus &bus, uint8_t lanes, uint8_t orientation)
{
  if ((lanes && lanes != 2 && lanes != 4) || (lanes && orientation > 1)) return false;
  uint8_t enable, select;
  if (!bus.read(kDioEnable, enable) || !bus.read(kDioSelect, select)) return false;
  const uint8_t usb = (enable & ~kDioSbu) | kDioDevice | kDioUsb;
  const uint8_t straight = (select & ~kDioSelSbuReverse) | kDioSelUsb;
  const uint8_t target = straight | (lanes && orientation ? kDioSelSbuReverse : 0);
  const uint8_t active = usb | (lanes ? kDioSbu : 0);
  if (enable == active && select == target) return true;
  auto rollback = [&]() {
    // A NACK may follow delivery, even on the very first disable.
    uint8_t value;
    if (bus.write(kDioEnable, usb)) {
      bus.delayUs(35);
      if (bus.read(kDioEnable, value) && value == usb) bus.write(kDioSelect, straight);
    }
    return false;  // unknown until the worker verifies USB-only on its next pass
  };
  if (enable & kDioSbu) {
    if (!bus.write(kDioEnable, enable & ~kDioSbu)) return rollback();
    bus.delayUs(35);
  }
  if ((target != select && !bus.write(kDioSelect, target)) || !bus.write(kDioEnable, active)) return rollback();
  if (lanes) bus.delayUs(15);
  if (!bus.read(kDioEnable, enable) || enable != active || !bus.read(kDioSelect, select) || select != target)
    return rollback();
  return true;
}

template <class Bus>
bool applyRoute(Bus &bus, int &route, int target, uint8_t lanes, bool awake)
{
  if (route != target && bus.acquire()) {
    if (route < 0) {
      // Even a delivered disable may have lost its ACK and settle interval.
      bus.delayUs(35);
      if (routeAux(bus, 0, 0)) route = 0;
    }
    if (route >= 0 && route != target)
      route = routeAux(bus, target ? lanes : 0, target == 2) ? target : -1;
  }
  if (!awake) bus.release();
  if (route == target) return true;
  route = -1;
  return false;
}

} // namespace sm8750usbhost
