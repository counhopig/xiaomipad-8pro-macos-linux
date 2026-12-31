// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

typedef enum { BleWaiting, BleDenied, BleRestricted, BleStarting, BleResetting,
               BleUnsupported, BleOff, BleOn } DiagBleState;

static inline DiagBleState diagBle(CBManagerAuthorization auth, CBManagerState state) {
    if (auth == CBManagerAuthorizationNotDetermined) return BleWaiting;
    if (auth == CBManagerAuthorizationRestricted) return BleRestricted;
    if (auth != CBManagerAuthorizationAllowedAlways || state == CBManagerStateUnauthorized) return BleDenied;
    switch (state) {
        case CBManagerStatePoweredOn: return BleOn;
        case CBManagerStatePoweredOff: return BleOff;
        case CBManagerStateUnsupported: return BleUnsupported;
        case CBManagerStateResetting: return BleResetting;
        default: return BleStarting;
    }
}

// BLE can confirm an unknown controller, but cannot negate passive evidence.
static inline DiagStatus diagBluetoothStatus(DiagStatus passive, DiagBleState ble) {
    return passive == DiagStatusUnavailable && ble == BleOn ? DiagStatusOK : passive;
}
