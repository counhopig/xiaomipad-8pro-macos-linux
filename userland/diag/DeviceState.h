// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stdint.h>

// NativeUfs::rootDecide publishes both outcomes, including false.
static inline bool diagUfs(bool registered, int root, bool storeError) {
    return !storeError && (root < 0 ? registered : root == 1);
}

// Missing host evidence can be corroborated by the initialized stack and HCI.
// A sleeping transport can explicitly clear host-ready.
static inline bool diagH4(int ready, bool stack, bool hci) {
    return ready < 0 ? stack && hci : ready == 1;
}

static inline bool diagLiquidWarning(int64_t enable, int64_t status) {
    return status != 0 || (enable != 0 && enable != 1);
}

static inline bool diagPowerWarning(bool warn, bool critical, int64_t limit, int64_t stage) {
    // ThermalEnvelope.h Stage::Serious (2) can precede any CPU throttling.
    return warn || critical || stage >= 2 || (limit >= 0 && limit < 100);
}
