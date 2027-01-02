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

struct CarveoutSpan {
    uint64_t base, end;
    const char *tag;
    bool skippable;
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
// slabs and conservatively bundles Kernel/UEFI BsData/DXE_Heap inside kNever),
// XNU owns and page-probes these post-ExitBootServices pages:
//   - [0x89d80000, 0x9b000000) 274.500 MiB: after dsm-partition-2 (ends 0x89d80000),
//     before q6-mpss-dtb (starts 0x9b000000); contains sm8750xram modem plus its
//     512 KiB ABL-granted leading edge (tests/linux_uefi/fixtures/abl.dts).
//   - [0x9ee00000, 0xa3400000)  70.000 MiB: pil-tail (exact sm8750xram Region0 span),
//     after q6-adsp-dtb (ends 0x9ee00000), before legacy ramoops guard (0xa3400000).
//   - [0xa6180000, 0xa7600000)  20.500 MiB: 14.5 MiB unreserved ABL-granted gap after
//     Display_Demura (MemoryMapLib.c ends 0xa6180000) plus 6.0 MiB UEFI BsData
//     (FD_Reserved, UEFI_FD, UEFI_FD_Reserved), freed post-ExitBootServices and
//     before CPU_Vectors/Info_Blk/MMU_PageTables/Log_Buffer (0xa7600000).
//   - [0xa760d000, 0xb8000000) 265.949 MiB: 9.949 MiB UEFI BsData (UEFI_Stack,
//     SEC_Heap, Sched_Heap, FV_Region, UEFI_RESV, freed post-ExitBootServices) plus
//     256.0 MiB Kernel (uefi-piano.patch EM_BASE_SPLIT_BOOT; macOS loads above 4 GiB),
//     after Log_Buffer (RtData ends 0xa760d000), before xbl-ramdump (0xb8000000).
//   - [0xbd980000, 0xd4e23000) 372.637 MiB: DXE_Heap lower (Conv), after adspslpi
//     (board.toml ends 0xbd980000, trimming the 320 KiB uefi-piano.patch overlap),
//     before hwfence-shbuf (board.toml starts 0xd4e23000).
//   - [0xd5100000, 0xd7f00000)  46.000 MiB: DXE_Heap upper (Conv), after hwfence-shbuf
//     (ends 0xd5100000), before Piano_Log (uefi-piano.patch starts 0xd7f00000).
//   - [0xe3720000, 0xf3800000) 256.875 MiB: after tz-merged + undeclared hole (kNever
//     ends 0xe3720000), before trust-ui-vm (starts 0xf3800000); contains sm8750xram
//     cma-block plus its 896 KiB ABL-granted leading edge (abl.dts).
// Total: 1306.461 MiB. Zero overlap with all boards/piano/board.toml, piano.dts,
// Sm8750ExtraRam.h legacy ramoops, Display_Demura, CPU_Vectors/Info_Blk/MMU_PageTables/
// Log_Buffer, xbl-ramdump/DBI_Dump/adspslpi, hwfence-shbuf, Piano_Log, tz-merged,
// VMs, splash, and llcc-lpi. Qtee::reserve() additionally verifies arm_vm_outside_range()
// containment and pmap_valid_page() per 4 KiB page.
inline constexpr AddrSpan kLow32Adopted[] = {
    {0x89d80000ULL, 0x9b000000ULL},
    {0x9ee00000ULL, 0xa3400000ULL},
    {0xa6180000ULL, 0xa7600000ULL},
    {0xa760d000ULL, 0xb8000000ULL},
    {0xbd980000ULL, 0xd4e23000ULL},
    {0xd5100000ULL, 0xd7f00000ULL},
    {0xe3720000ULL, 0xf3800000ULL},
};

// Defense-in-depth sub-4 GiB denylist partitioning the complement of kLow32Adopted.
// Tags are redacted static identifiers (no raw addresses). skippable=true marks only
// live-adopted unreserved/legacy/unconfirmed gaps (low-gap, qdss-gap, ramoops, eva-lo,
// eva-hi; 1035 pages = 0x40b000 B across the 4 gaps below 0x89d80000) so
// Qtee::reserve() keeps them strictly denied while holding-and-skipping past them
// untouched without writing a byte. All permanent hardware/firmware/RT carveouts
// have skippable=false and fail fast immediately.
inline constexpr CarveoutSpan kLow32Carveouts[] = {
    {0x00000000ULL, 0x80000000ULL, "mmio", false},       // SoC MMIO (QUP, TLMM, SMMU, IMEM, APSS)
    {0x80000000ULL, 0x81a40000ULL, "gunyah-tz", false},  // gunyah-hyp, cpucp, ungranted gap, RSRV0 (Reserv), xbl-dtlog
    {0x81a40000ULL, 0x81c00000ULL, "low-gap", true},     // 448 p ABL-granted gap (xbl-dtlog..aop-image; ABL_Boot0 BsData)
    {0x81c00000ULL, 0x81cf5000ULL, "gunyah-tz", false},  // aop-image/cmd-db/tme-uefi-merged (UEFI_Log), display-dump (aligned)
    {0x81cf5000ULL, 0x81d00000ULL, "low-gap", true},     // 11 p ABL-granted gap (display-dump..smem)
    {0x81d00000ULL, 0x82460000ULL, "gunyah-tz", false},  // smem, pdp-ns-shared, cpucp-scandump, adsp-mhi, soccp-sdi, pmic-minii-dump
    {0x82460000ULL, 0x824a0000ULL, "low-gap", true},     // 64 p ABL-granted gap (pmic-minii-dump..pvmfw; ABL_Boot3 BsData)
    {0x824a0000ULL, 0x82800000ULL, "gunyah-tz", false},  // pvmfw, ungranted gap, global-sync, tz-stat
    {0x82800000ULL, 0x84800000ULL, "qdss", false},       // qdss (board.toml 32 MiB)
    {0x84800000ULL, 0x84a00000ULL, "qdss-gap", true},    // 512 p ABL-granted gap (qdss..dsm-partition-1)
    {0x84a00000ULL, 0x89d80000ULL, "dsm", false},        // dsm-partition-1/2
    {0x9b000000ULL, 0x9ee00000ULL, "pil-subsys", false}, // q6-mpss-dtb/ipa/spss/spu/cam/video/cvp/cdsp/soccp/adsp-dtb
    {0xa3400000ULL, 0xa3500000ULL, "ramoops", true},     // legacy Sm8750ExtraRam ramoops guard (piano uses cvp@9cb00000)
    {0xa3500000ULL, 0xa6180000ULL, "demura", false},     // Display_Demura (MEM_RES, Reserv)
    {0xa7600000ULL, 0xa760d000ULL, "uefi-rt", false},    // CPU_Vectors + Info_Blk (RtData) + MMU_PageTables + Log_Buffer (RtData)
    {0xb8000000ULL, 0xbd980000ULL, "xbl-slpi", false},   // xbl-ramdump + DBI_Dump + adspslpi
    {0xd4e23000ULL, 0xd5100000ULL, "hwfence", false},    // hwfence-shbuf
    {0xd7f00000ULL, 0xd8000000ULL, "piano-log", false},  // Piano_Log (Reserv)
    {0xd8000000ULL, 0xe3720000ULL, "tz-hole", false},    // tz-merged + undeclared hole
    {0xf3800000ULL, 0xfc400000ULL, "vms", false},        // trust-ui-vm + oem-vm + vm-shared
    {0xfc400000ULL, 0xfc800000ULL, "eva-lo", true},      // unconfirmed gap in Sm8750ExtraRam cdsp_eva span
    {0xfc800000ULL, 0xff300000ULL, "splash", false},     // splash-region
    {0xff300000ULL, 0xff800000ULL, "eva-hi", true},      // unconfirmed gap in Sm8750ExtraRam cdsp_eva span
    {0xff800000ULL, 0x100000000ULL, "llcc-lpi", false},  // llcc-lpi
};

constexpr bool validCarveoutTag(const char *tag) {
    if (!tag || !tag[0]) return false;
    for (size_t i = 0; tag[i]; ++i) {
        const char ch = tag[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) return false;
    }
    return true;
}

constexpr bool low32TablesConsistent() {
    constexpr uint64_t kPage = 0x1000ULL;
    constexpr uint64_t kLow32End = 0x100000000ULL;
    constexpr size_t na = sizeof(kLow32Adopted) / sizeof(kLow32Adopted[0]);
    constexpr size_t nc = sizeof(kLow32Carveouts) / sizeof(kLow32Carveouts[0]);
    uint64_t covered = 0;
    for (size_t i = 0; i < na; ++i) {
        const auto &a = kLow32Adopted[i];
        if (a.base < 0x80000000ULL || a.base >= a.end || a.end > kLow32End ||
            (a.base & (kPage - 1)) || (a.end & (kPage - 1))) return false;
        covered += a.end - a.base;
        for (size_t j = i + 1; j < na; ++j)
            if (spanOverlaps(a.base, a.end, kLow32Adopted[j].base, kLow32Adopted[j].end)) return false;
        for (size_t k = 0; k < nc; ++k)
            if (spanOverlaps(a.base, a.end, kLow32Carveouts[k].base, kLow32Carveouts[k].end)) return false;
    }
    for (size_t i = 0; i < nc; ++i) {
        const auto &c = kLow32Carveouts[i];
        if (c.base >= c.end || c.end > kLow32End || !validCarveoutTag(c.tag)) return false;
        covered += c.end - c.base;
        for (size_t j = i + 1; j < nc; ++j)
            if (spanOverlaps(c.base, c.end, kLow32Carveouts[j].base, kLow32Carveouts[j].end)) return false;
    }
    if (covered != kLow32End) return false;
    for (const auto &r : sm8750xram::kAllowed) {
        if (r.bank != sm8750xram::Region0) continue;
        bool inside = false;
        for (const auto &a : kLow32Adopted)
            if (r.base >= a.base && r.end <= a.end) inside = true;
        if (!inside) return false;
    }
    return true;
}

static_assert(low32TablesConsistent(), "low32 tables must partition [0,4GiB) disjointly and cover Region0");

// Returns the overlapping low32 carveout, preferring any non-skippable permanent
// carveout over a skippable neighbor so permanent entries are never masked.
constexpr const CarveoutSpan *low32CarveoutHit(uint64_t pa, uint64_t bytes) {
    if (!bytes || pa > UINT64_MAX - bytes) return nullptr;
    const uint64_t end = pa + bytes;
    const CarveoutSpan *first = nullptr;
    for (const auto &range : kLow32Carveouts) {
        if (!spanOverlaps(pa, end, range.base, range.end)) continue;
        if (!range.skippable) return &range;
        if (!first) first = &range;
    }
    return first;
}

// Applies only to wired, descriptor-owned pages. High64 retains the full
// Sm8750ExtraRam.h kNever check; low32 uses the verified Region0 adopted spans.
constexpr RegionCheck checkRegion(uint64_t pa, uint64_t bytes, uint64_t base, uint64_t size, bool low,
                                  const char **carveoutTag = nullptr) {
    if (carveoutTag) *carveoutTag = nullptr;
    if (!pa || !bytes || !base || !size || pa > UINT64_MAX - bytes || base > UINT64_MAX - size)
        return RegionCheck::Invalid;
    const uint64_t end = pa + bytes;
    const uint64_t winEnd = base + size;
    if (!low) {
        // Sm8750ExtraRam.h kNever covers CDSP, CVP/pstore, ADSP, ramoops, and Region0 holes.
        for (auto &range : sm8750xram::kNever) {
            if (spanOverlaps(pa, end, range.base, range.end)) {
                if (carveoutTag) *carveoutTag = "high64-never";
                return RegionCheck::Carveout;
            }
        }
        return (pa >= base && end <= winEnd) ? RegionCheck::Ok : RegionCheck::OutsideXnuWindow;
    }
    if (pa > UINT32_MAX || bytes > (UINT64_C(1) << 32) - pa) return RegionCheck::AboveLow32;
    if (spanOverlaps(pa, end, base, winEnd)) return RegionCheck::InsideXnuWindow;
    if (const auto *hit = low32CarveoutHit(pa, bytes)) {
        if (carveoutTag) *carveoutTag = hit->tag;
        return RegionCheck::Carveout;
    }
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
