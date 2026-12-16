// SPDX-License-Identifier: BSD-2-Clause-Patent
// Require all four Xiaomi GPU firmware lengths and digests to match.
#pragma once
#include "Adreno830Board.h"
#include "piano/StockFirmware.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum VendorFirmwareBoard : unsigned {
    kVendorFirmwareNone = 0,
    kVendorFirmwarePiano = 2,
};

struct VendorFirmwareSpec {
    const char *name;
    size_t length;
    const uint8_t *digest;
};

struct VendorFirmwareProfile {
    VendorFirmwareBoard board;
    const char *label;
    VendorFirmwareSpec files[4];
};

inline const char *vendorFirmwareLabel(VendorFirmwareBoard board)
{
    switch (board) {
    case kVendorFirmwarePiano: return "piano";
    default: return "none";
    }
}

template <class LookupFn, class HashFn>
IOReturn matchVendorFirmwareProfiles(LookupFn lookup, HashFn hashFn, Adreno830Firmware out[4], VendorFirmwareBoard *boardOut)
{
    static const VendorFirmwareProfile profiles[] = {
        {kVendorFirmwarePiano, "piano", {
            {piano_stock_firmware::kFiles[0].name, piano_stock_firmware::kFiles[0].length, piano_stock_firmware::kFiles[0].digest},
            {piano_stock_firmware::kFiles[1].name, piano_stock_firmware::kFiles[1].length, piano_stock_firmware::kFiles[1].digest},
            {piano_stock_firmware::kFiles[2].name, piano_stock_firmware::kFiles[2].length, piano_stock_firmware::kFiles[2].digest},
            {piano_stock_firmware::kFiles[3].name, piano_stock_firmware::kFiles[3].length, piano_stock_firmware::kFiles[3].digest},
        }},
    };

    bool anyLengthsMatched = false;
    for (const auto &profile : profiles) {
        Adreno830Firmware candidate[4] = {};
        bool lengthsOk = true;
        for (unsigned i = 0; i < 4; ++i) {
            const uint8_t *bytes = nullptr;
            size_t len = 0;
            if (!lookup(profile.files[i].name, &bytes, &len) || !bytes || len != profile.files[i].length) {
                lengthsOk = false;
                break;
            }
            candidate[i].bytes = bytes;
            candidate[i].length = len;
        }
        if (!lengthsOk) continue;
        anyLengthsMatched = true;
        bool digestsOk = true;
        for (unsigned i = 0; i < 4; ++i) {
            hashFn(candidate[i].bytes, size_t(candidate[i].length), candidate[i].sha256);
            if (memcmp(candidate[i].sha256, profile.files[i].digest, sizeof(candidate[i].sha256)) != 0) {
                digestsOk = false;
                break;
            }
        }
        if (digestsOk) {
            memcpy(out, candidate, sizeof(candidate));
            if (boardOut) *boardOut = profile.board;
            return kIOReturnSuccess;
        }
    }
    return anyLengthsMatched ? kIOReturnBadMedia : kIOReturnBadArgument;
}
