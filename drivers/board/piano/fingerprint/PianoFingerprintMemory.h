// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprintMemory.h
#pragma once

#include <stdint.h>
#include <Sm8750ExtraRam.h>

namespace pianofp {

enum class Usage { Shared, TaImage, Payload };

// Applies only to wired, descriptor-owned pages. DarwinLoader.c:479 can
// return the old PR 18 fixed payload slots to XNU via memory-outside.
constexpr bool safeRegion(uint64_t pa, uint64_t bytes, uint64_t base, uint64_t size, bool low) {
    if (!pa || !bytes || !base || !size || pa > UINT64_MAX - bytes || base > UINT64_MAX - size)
        return false;
    // Sm8750ExtraRam.h kNever covers CDSP, CVP/pstore, ADSP and ramoops.
    for (auto &range : sm8750xram::kNever)
        if (pa < range.end && range.base < pa + bytes) return false;
    if (!low) return pa >= base && pa + bytes <= base + size;
    if (pa < base + size && base < pa + bytes) return false;
    for (auto &range : sm8750xram::kAllowed)
        if (range.bank == sm8750xram::Region0 && pa >= range.base && pa + bytes <= range.end)
            return true;
    return false;
}

} // namespace pianofp
