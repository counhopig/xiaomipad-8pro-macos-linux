// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprintMemory.h
#pragma once

#include <stdint.h>
#include <Sm8750ExtraRam.h>

namespace pianofp {

enum class Usage { Shared, TaImage, Payload };

struct AddrSpan {
    uint64_t base, end;
};

enum class RegionCheck : uint8_t {
    Ok,
    Invalid,
    Carveout,
    AboveLow32,
    InsideXnuWindow,
    OutsideXnuWindow,
    NotAllowed,
    NotAdopted,
};

constexpr bool spanOverlaps(uint64_t a, uint64_t aEnd, uint64_t b, uint64_t bEnd) {
    return a < bEnd && b < aEnd;
}

// Verified sub-4 GiB (Region0) physical spans that XNU may adopt via
// ml_adopt_outside_memory() and hand back through IOBufferMemoryDescriptor
// for a wired, descriptor-owned, DMA-safe payload buffer.
//
// Unlike Sm8750ExtraRam.h (which restricts unmanaged HLOS pools to 2 MiB-aligned
// slabs and conservatively bundles Kernel/DXE_Heap inside kNever), XNU owns and
// page-probes these pages post-ExitBootServices:
//   - [0x89d80000, 0x9b000000) 274.500 MiB: after dsm-partition-2 (ends 0x89d80000),
//     before q6-mpss-dtb (starts 0x9b000000); contains sm8750xram modem plus its
//     512 KiB ABL-granted leading edge (tests/linux_uefi/fixtures/abl.dts).
//   - [0x9ee00000, 0xa3400000)  70.000 MiB: pil-tail (exact sm8750xram Region0 span),
//     after q6-adsp-dtb (ends 0x9ee00000), before ramoops (starts 0xa3400000).
//   - [0xa8000000, 0xb8000000) 256.000 MiB: Kernel (uefi-piano.patch EM_BASE_SPLIT_BOOT,
//     freed post-EBS; macOS loads above 4 GiB), after UEFI FD/RtData (ends 0xa8000000),
//     before xbl-ramdump (starts 0xb8000000).
//   - [0xbd980000, 0xd4e23000) 372.637 MiB: DXE_Heap lower (Conv), after adspslpi
//     (board.toml:686 ends 0xbd980000, trimming the 320 KiB uefi-piano.patch overlap),
//     before hwfence-shbuf (board.toml:687 starts 0xd4e23000).
//   - [0xd5100000, 0xd7f00000)  46.000 MiB: DXE_Heap upper (Conv), after hwfence-shbuf
//     (ends 0xd5100000), before Piano_Log (uefi-piano.patch starts 0xd7f00000).
//   - [0xe3720000, 0xf3800000) 256.875 MiB: after tz-merged + undeclared hole (kNever
//     ends 0xe3720000), before trust-ui-vm (starts 0xf3800000); contains sm8750xram
//     cma-block plus its 896 KiB ABL-granted leading edge (abl.dts).
// Total: 1276.012 MiB. Zero overlap with all boards/piano/board.toml, piano.dts,
// ramoops, and uefi-piano.patch fixed/BS/RT regions. Qtee::reserve() additionally
// verifies arm_vm_outside_range() containment and pmap_valid_page() per 4 KiB page.
inline constexpr AddrSpan kLow32Adopted[] = {
    {0x89d80000ULL, 0x9b000000ULL},
    {0x9ee00000ULL, 0xa3400000ULL},
    {0xa8000000ULL, 0xb8000000ULL},
    {0xbd980000ULL, 0xd4e23000ULL},
    {0xd5100000ULL, 0xd7f00000ULL},
    {0xe3720000ULL, 0xf3800000ULL},
};

// Defense-in-depth sub-4 GiB denylist: SoC MMIO, Gunyah, TZ/QTEE, MPSS/IPA/SPSS/SPU,
// camera/video/CVP/pstore/mailbox, CDSP/SOCCP/ADSP/SLPI, ramoops, Display_Demura,
// UEFI FD/stacks/Info_Blk/Log_Buffer (RtData), xbl-ramdump/DBI_Dump, hwfence-shbuf,
// Piano_Log, tz-merged, undeclared holes, VMs, splash framebuffer, and llcc-lpi.
inline constexpr AddrSpan kLow32Carveouts[] = {
    {0x00000000ULL, 0x80000000ULL}, // SoC MMIO (QUP, TLMM, SMMU, IMEM, APSS)
    {0x80000000ULL, 0x82800000ULL}, // gunyah/cpucp/RSRV0/xbl-dtlog/aop/smem/pdp/pvmfw/tz-stat
    {0x82800000ULL, 0x84a00000ULL}, // qdss
    {0x84a00000ULL, 0x89d80000ULL}, // dsm-partition-1/2
    {0x9b000000ULL, 0x9ee00000ULL}, // q6-mpss-dtb/ipa/spss/spu/cam/video/cvp/cdsp/soccp/adsp-dtb
    {0xa3400000ULL, 0xa8000000ULL}, // ramoops + Display_Demura + UEFI FD/BsData/RtData
    {0xb8000000ULL, 0xbd980000ULL}, // xbl-ramdump + DBI_Dump + adspslpi
    {0xd4e23000ULL, 0xd5100000ULL}, // hwfence-shbuf
    {0xd7f00000ULL, 0xe3720000ULL}, // Piano_Log + tz-merged + undeclared hole
    {0xf3800000ULL, 0x100000000ULL}, // trust-ui-vm + oem-vm + vm-shared + splash + llcc-lpi
};

constexpr bool low32TablesConsistent() {
    constexpr uint64_t kPage = 0x1000ULL;
    constexpr size_t na = sizeof(kLow32Adopted) / sizeof(kLow32Adopted[0]);
    constexpr size_t nc = sizeof(kLow32Carveouts) / sizeof(kLow32Carveouts[0]);
    for (size_t i = 0; i < na; ++i) {
        const auto &a = kLow32Adopted[i];
        if (a.base < 0x80000000ULL || a.base >= a.end || a.end > 0x100000000ULL ||
            (a.base & (kPage - 1)) || (a.end & (kPage - 1))) return false;
        for (size_t j = i + 1; j < na; ++j)
            if (spanOverlaps(a.base, a.end, kLow32Adopted[j].base, kLow32Adopted[j].end)) return false;
        for (size_t k = 0; k < nc; ++k)
            if (spanOverlaps(a.base, a.end, kLow32Carveouts[k].base, kLow32Carveouts[k].end)) return false;
    }
    for (size_t i = 0; i < nc; ++i) {
        const auto &c = kLow32Carveouts[i];
        if (c.base >= c.end || c.end > 0x100000000ULL) return false;
        for (size_t j = i + 1; j < nc; ++j)
            if (spanOverlaps(c.base, c.end, kLow32Carveouts[j].base, kLow32Carveouts[j].end)) return false;
    }
    for (const auto &r : sm8750xram::kAllowed) {
        if (r.bank != sm8750xram::Region0) continue;
        bool inside = false;
        for (const auto &a : kLow32Adopted)
            if (r.base >= a.base && r.end <= a.end) inside = true;
        if (!inside) return false;
    }
    return true;
}

static_assert(low32TablesConsistent(), "low32 adopted/carveout tables must be disjoint and cover Region0");

// Applies only to wired, descriptor-owned pages. High64 retains the full
// Sm8750ExtraRam.h kNever check; low32 uses the verified Region0 adopted spans.
constexpr RegionCheck checkRegion(uint64_t pa, uint64_t bytes, uint64_t base, uint64_t size, bool low) {
    if (!pa || !bytes || !base || !size || pa > UINT64_MAX - bytes || base > UINT64_MAX - size)
        return RegionCheck::Invalid;
    const uint64_t end = pa + bytes;
    const uint64_t winEnd = base + size;
    if (!low) {
        // Sm8750ExtraRam.h kNever covers CDSP, CVP/pstore, ADSP, ramoops, and Region0 holes.
        for (auto &range : sm8750xram::kNever)
            if (spanOverlaps(pa, end, range.base, range.end)) return RegionCheck::Carveout;
        return (pa >= base && end <= winEnd) ? RegionCheck::Ok : RegionCheck::OutsideXnuWindow;
    }
    if (pa > UINT32_MAX || bytes > (UINT64_C(1) << 32) - pa) return RegionCheck::AboveLow32;
    if (spanOverlaps(pa, end, base, winEnd)) return RegionCheck::InsideXnuWindow;
    for (auto &range : kLow32Carveouts)
        if (spanOverlaps(pa, end, range.base, range.end)) return RegionCheck::Carveout;
    for (auto &range : kLow32Adopted)
        if (pa >= range.base && end <= range.end) return RegionCheck::Ok;
    return RegionCheck::NotAllowed;
}

constexpr bool safeRegion(uint64_t pa, uint64_t bytes, uint64_t base, uint64_t size, bool low) {
    return checkRegion(pa, bytes, base, size, low) == RegionCheck::Ok;
}

// Confirm that [pa, pa + bytes) lies wholly inside a single XNU adopted outside
// span (arm_vm_outside_range) and that every 4 KiB page passes pmap_valid_page.
template <class Outside, class Valid>
constexpr bool isAdoptedOutside(uint64_t pa, uint64_t bytes, Outside outside, Valid valid) {
    constexpr uint64_t kPage = 0x1000ULL;
    constexpr unsigned kMaxOutside = 128u; // ARM_VM_OUTSIDE_RANGES in arm_vm_init.c
    if (!pa || !bytes || pa > UINT64_MAX - bytes || (pa & (kPage - 1))) return false;
    const uint64_t end = pa + bytes;
    bool covered = false;
    for (unsigned i = 0; i < kMaxOutside; ++i) {
        uint64_t from = 0, to = 0;
        if (!outside(i, &from, &to)) break;
        if (from < to && pa >= from && end <= to) {
            covered = true;
            break;
        }
    }
    if (!covered) return false;
    for (uint64_t page = pa; page < end; page += kPage) {
        if (!valid(page)) return false;
        if (page > UINT64_MAX - kPage) break;
    }
    return true;
}

} // namespace pianofp
