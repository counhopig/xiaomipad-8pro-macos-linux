// SPDX-License-Identifier: BSD-2-Clause-Patent
// A single, complete Adreno 830 set is published after validation.
#pragma once
#include "Adreno830Board.h"
#include "A830GmuFirmware.h"
#include "A830Regs.h"
#include "A830Zap.h"
#include <IOKit/IOLib.h>
#include "piano/StockFirmware.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum VendorFirmwareBoard : unsigned {
    kVendorFirmwareNone = 0,
    kVendorFirmwarePiano = 2,
};

inline const char *vendorFirmwareLabel(VendorFirmwareBoard board)
{
    switch (board) {
    case kVendorFirmwarePiano: return "piano";
    default: return "none";
    }
}

inline bool firmwarePayload(const uint8_t *bytes, size_t len)
{
    for (size_t i = 0; i < len; ++i)
        if (bytes[i]) return true;
    return false;
}

inline IOReturn checkOwnerFirmware(const Adreno830Firmware files[4])
{
    // The SCM loader still authenticates the ZAP through PAS before execution.
    A830ZapImage zap{};
    if (A830Zap::parseMdt(files[3].bytes, files[3].length, &zap) != kIOReturnSuccess ||
        !zap.load.filesz || zap.metadata_bytes >= files[3].length)
        return kIOReturnBadMedia;

    // The parser's scratch space alone is close to the kernel frame budget.
    auto *blocks = IOMallocType(A830GmuBlocks);
    if (!blocks) return kIOReturnNoMemory;
    bool payload = false;
    if (A830GmuFirmware::parse(files[0].bytes, files[0].length, blocks) == kIOReturnSuccess) {
        for (unsigned i = 0; i < blocks->count; ++i) {
            const auto &block = blocks->block[i];
            if ((block.addr | block.size) & 3) {
                payload = false;
                break;
            }
            payload |= firmwarePayload(files[0].bytes + block.offset, block.size);
        }
    }
    IOFreeType(blocks, A830GmuBlocks);
    return payload ? kIOReturnSuccess : kIOReturnBadMedia;
}

template <class LookupFn, class HashFn>
IOReturn matchVendorFirmwareProfiles(LookupFn lookup, HashFn hashFn, Adreno830Firmware out[4], VendorFirmwareBoard *boardOut)
{
    using namespace piano_stock_firmware;
    static constexpr const StockFirmwareFile *profiles[] = {kFiles, kFilesOS4};
    // Match the piano collection limits and the two actual microcode VA windows.
    constexpr size_t limits[] = {256 * 1024, A830_GPU_VA_SQE_BYTES, A830_GPU_VA_AQE_BYTES, 128 * 1024};
    Adreno830Firmware candidate[4] = {};
    if (!out) return kIOReturnBadArgument;
    for (unsigned i = 0; i < 4; ++i) {
        auto &fw = candidate[i];
        size_t len = 0;
        if (!lookup(kFiles[i].name, &fw.bytes, &len) || !fw.bytes || !len || len > limits[i] || (len & 3))
            return kIOReturnBadArgument;
        if (i == 1 || i == 2) {
            // pins/stock-piano.toml: SQE and AQE both start with a reserved
            // word followed by a nonzero 32-bit version. Read it unaligned.
            const size_t minimum = i == 1 ? 32 * 1024 : 8 * 1024;
            if (len < minimum || !firmwarePayload(fw.bytes + A830_FW_HEADER_BYTES, sizeof(uint32_t)))
                return kIOReturnBadMedia;
        }
        fw.length = len;
        hashFn(fw.bytes, len, fw.sha256);
    }
    bool known = false;
    for (const auto *profile : profiles) {
        unsigned i = 0;
        for (; i < 4; ++i) {
            const auto &fw = candidate[i];
            if (fw.length != profile[i].length || memcmp(fw.sha256, profile[i].digest, sizeof(fw.sha256))) break;
        }
        if (i == 4) {
            known = true;
            break;
        }
    }
    if (!known) {
        const IOReturn rc = checkOwnerFirmware(candidate);
        if (rc != kIOReturnSuccess) return rc;
    }
    memcpy(out, candidate, sizeof(candidate));
    if (boardOut) *boardOut = kVendorFirmwarePiano;
    return kIOReturnSuccess;
}
