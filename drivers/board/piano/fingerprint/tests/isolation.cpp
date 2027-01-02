// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PianoFingerprintGpio.h"
#include "../PianoFingerprintMemory.h"
#include "../PianoFingerprintWire.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace pianofp;

int main() {
    unsigned starts = 0;
    const auto start = [&] { ++starts; return true; };
    const char *disabled[] = {nullptr, "", "piano-fp=0", "piano-fp", "piano-fp=01", "piano-fp=2",
        "piano-fp=1 piano-fp=0", "piano-fp=0 piano-fp=1", "piano-fp=1 piano-fp=1",
        "piano-fingerprint=1", "piano-fp=1junk", "x-piano-fp=1"};
    for (auto arg : disabled) assert(!startEnabled(arg, start));
    assert(starts == 0);
    assert(startEnabled("-v\tpiano-fp=1 x", start) && starts == 1);

    unsigned uid = 501;
    const auto root = [&](int) { return uid == 0; };
    assert(!rootCaller(1, 1, root));
    uid = 0;
    assert(!rootCaller(0, 0, root) && !rootCaller(1, 2, root) && rootCaller(1, 1, root));
    uid = 501;
    assert(!rootCaller(1, 1, root));

    constexpr uint64_t base = 0x900000000, size = 0x10000000, low = 0x9f700000, page = 4096;
    assert(safeRegion(base, size, base, size, false));
    assert(!safeRegion(base, size + 1, base, size, false));
    assert(!safeRegion(base - 1, page, base, size, false));
    assert(!safeRegion(base, page, base, size, true));
    assert(safeRegion(low, page, base, size, true));
    assert(!safeRegion(low, page, low + page - 1, page, true));
    assert(!safeRegion(low, page, low - page + 1, page, true));
    assert(safeRegion(low, page, low + page, page, true));
    assert(!safeRegion(low, page, base, 0, true));
    assert(!safeRegion(low, 0, base, size, true));
    assert(!safeRegion(low, page, UINT64_MAX - 1, page, true));
    assert(!safeRegion(UINT64_MAX - 1, page, base, size, true));
    // boards/piano/board.toml and piano.dts CVP/pstore plus legacy ramoops guard.
    const uint64_t forbidden[] = {0x9cb00000, 0x9cba0000, 0x9d200000, 0x9eafffff,
        0x9eb00000, 0x9ed80000, 0xb8200000, 0xbd97ffff, 0xa3400000};
    for (auto pa : forbidden) {
        assert(!safeRegion(pa, page, base, size, true));
        assert(!safeRegion(pa - page + 1, page, pa - page, page * 2, false));
    }
    assert(!safeRegion(0xa3400000 - page, page + 1, base, size, true));

    // All 7 verified sub-4 GiB adopted spans accept a full 0x7e000 payload at start/end,
    // and reject 1 page before start or 1 byte past end with a redacted carveout tag.
    constexpr uint64_t payload = wire::sharedBytes(wire::goodixSpan(PIANO_FP_PAYLOAD_MAX));
    static_assert(payload == 0x7e000);
    for (const auto &span : kLow32Adopted) {
        const char *tag = nullptr;
        assert(checkRegion(span.base, payload, base, size, true, &tag) == RegionCheck::Ok && !tag);
        assert(checkRegion(span.end - payload, payload, base, size, true, &tag) == RegionCheck::Ok && !tag);
        assert(checkRegion(span.base - page, payload, base, size, true, &tag) == RegionCheck::Carveout);
        assert(tag && validCarveoutTag(tag));
        tag = nullptr;
        assert(checkRegion(span.end - payload + 1, payload, base, size, true, &tag) == RegionCheck::Carveout);
        assert(tag && validCarveoutTag(tag));
    }
    // Live-adopted post-ExitBootServices spans including span #1, gap+BsData (#3), and BsData+Kernel (#5).
    for (uint64_t pa : {0x89d80000ULL, 0x9ee00000ULL, 0xa6180000ULL, 0xa7000000ULL,
                        0xa760d000ULL, 0xa8000000ULL, 0xbd980000ULL, 0xd5100000ULL, 0xe3720000ULL}) {
        const char *tag = "stale";
        assert(checkRegion(pa, payload, base, size, true, &tag) == RegionCheck::Ok && !tag);
    }

    // High64 window check retains the full Sm8750ExtraRam.h kNever carveout guard.
    for (uint64_t pa : {0xa6180000ULL, 0xa760d000ULL, 0xa8000000ULL, 0xbd980000ULL}) {
        const char *tag = nullptr;
        assert(checkRegion(pa, payload, pa, 0x10000000ULL, false, &tag) == RegionCheck::Carveout);
        assert(tag && strcmp(tag, "high64-never") == 0);
    }

    // Every permanent and unconfirmed carveout is rejected with its exact redacted tag and skippable flag.
    struct ExpectDeny { uint64_t pa; const char *tag; bool skippable; };
    const ExpectDeny deniedLow[] = {
        {0x00001000ULL, "mmio", false},
        {0x00800000ULL, "mmio", false},
        {0x0f000000ULL, "mmio", false},
        {0x15000000ULL, "mmio", false},
        {0x7ffff000ULL, "mmio", false},
        {0x80000000ULL, "gunyah-tz", false},
        {0x811ff000ULL, "gunyah-tz", false},
        {0x81200000ULL, "gunyah-tz", false},
        {0x81960000ULL, "gunyah-tz", false},
        {0x819ff000ULL, "gunyah-tz", false},
        {0x81a00000ULL, "gunyah-tz", false},
        {0x81a3f000ULL, "gunyah-tz", false},
        {0x81a40000ULL, "low-gap", true},
        {0x81bff000ULL, "low-gap", true},
        {0x81c00000ULL, "gunyah-tz", false},
        {0x81c60000ULL, "gunyah-tz", false},
        {0x81ce4000ULL, "gunyah-tz", false},
        {0x81cf4000ULL, "gunyah-tz", false},
        {0x81cf5000ULL, "low-gap", true},
        {0x81cff000ULL, "low-gap", true},
        {0x81d00000ULL, "gunyah-tz", false},
        {0x81f00000ULL, "gunyah-tz", false},
        {0x82000000ULL, "gunyah-tz", false},
        {0x82380000ULL, "gunyah-tz", false},
        {0x823a0000ULL, "gunyah-tz", false},
        {0x823e0000ULL, "gunyah-tz", false},
        {0x8245f000ULL, "gunyah-tz", false},
        {0x82460000ULL, "low-gap", true},
        {0x8249f000ULL, "low-gap", true},
        {0x824a0000ULL, "gunyah-tz", false},
        {0x82600000ULL, "gunyah-tz", false},
        {0x82700000ULL, "gunyah-tz", false},
        {0x827ff000ULL, "gunyah-tz", false},
        {0x82800000ULL, "qdss", false},
        {0x847ff000ULL, "qdss", false},
        {0x84800000ULL, "qdss-gap", true},
        {0x849ff000ULL, "qdss-gap", true},
        {0x84a00000ULL, "dsm", false},
        {0x89300000ULL, "dsm", false},
        {0x89d7f000ULL, "dsm", false},
        {0x9b000000ULL, "pil-subsys", false},
        {0x9b09c000ULL, "pil-subsys", false},
        {0x9b300000ULL, "pil-subsys", false},
        {0x9c300000ULL, "pil-subsys", false},
        {0x9cb00000ULL, "pil-subsys", false},
        {0x9cba0000ULL, "pil-subsys", false},
        {0x9d200000ULL, "pil-subsys", false},
        {0x9eb00000ULL, "pil-subsys", false},
        {0x9ec00000ULL, "pil-subsys", false},
        {0x9ed80000ULL, "pil-subsys", false},
        {0xa3400000ULL, "ramoops", true},
        {0xa34ff000ULL, "ramoops", true},
        {0xa3500000ULL, "demura", false},
        {0xa617f000ULL, "demura", false},
        {0xa7600000ULL, "uefi-rt", false},
        {0xa7601000ULL, "uefi-rt", false},
        {0xa7602000ULL, "uefi-rt", false},
        {0xa7605000ULL, "uefi-rt", false},
        {0xa760c000ULL, "uefi-rt", false},
        {0xb8000000ULL, "xbl-slpi", false},
        {0xb81c0000ULL, "xbl-slpi", false},
        {0xb8200000ULL, "xbl-slpi", false},
        {0xbd930000ULL, "xbl-slpi", false},
        {0xbd97f000ULL, "xbl-slpi", false},
        {0xd4e23000ULL, "hwfence", false},
        {0xd50ff000ULL, "hwfence", false},
        {0xd7f00000ULL, "piano-log", false},
        {0xd7fff000ULL, "piano-log", false},
        {0xd8000000ULL, "tz-hole", false},
        {0xd85ff000ULL, "tz-hole", false},
        {0xd8600000ULL, "tz-hole", false},
        {0xe371f000ULL, "tz-hole", false},
        {0xf3800000ULL, "vms", false},
        {0xf8800000ULL, "vms", false},
        {0xfc000000ULL, "vms", false},
        {0xfc400000ULL, "eva-lo", true},
        {0xfc7ff000ULL, "eva-lo", true},
        {0xfc800000ULL, "splash", false},
        {0xff2ff000ULL, "splash", false},
        {0xff300000ULL, "eva-hi", true},
        {0xff7ff000ULL, "eva-hi", true},
        {0xff800000ULL, "llcc-lpi", false},
        {0xfffff000ULL, "llcc-lpi", false},
    };
    for (const auto &d : deniedLow) {
        const char *tag = nullptr;
        assert(checkRegion(d.pa, page, base, size, true, &tag) == RegionCheck::Carveout);
        assert(tag && strcmp(tag, d.tag) == 0);
        const auto *hit = low32CarveoutHit(d.pa, page);
        assert(hit && strcmp(hit->tag, d.tag) == 0 && hit->skippable == d.skippable);
    }

    // Permanent carveouts always take priority over adjacent skippable entries when straddling.
    struct ExpectStraddle { uint64_t pa; const char *tag; bool skippable; };
    const ExpectStraddle straddles[] = {
        {0x81a3f000ULL, "gunyah-tz", false},
        {0x81b83000ULL, "gunyah-tz", false},
        {0x81cf4000ULL, "gunyah-tz", false},
        {0x81cf5000ULL, "gunyah-tz", false},
        {0x8245f000ULL, "gunyah-tz", false},
        {0x82460000ULL, "gunyah-tz", false},
        {0x847ff000ULL, "qdss", false},
        {0x84983000ULL, "dsm", false},
        {0xa3383000ULL, "ramoops", true},
        {0xa34ff000ULL, "demura", false},
        {0xa7583000ULL, "uefi-rt", false},
        {0xfc383000ULL, "vms", false},
        {0xff283000ULL, "splash", false},
        {0xff783000ULL, "llcc-lpi", false},
    };
    for (const auto &s : straddles) {
        const char *tag = nullptr;
        assert(checkRegion(s.pa, payload, base, size, true, &tag) == RegionCheck::Carveout);
        assert(tag && strcmp(tag, s.tag) == 0);
        const auto *hit = low32CarveoutHit(s.pa, payload);
        assert(hit && hit->skippable == s.skippable);
    }

    // Exhaustive partition audit: exact [0, 4 GiB) partition, zero overlaps, and only the
    // documented live-adopted unreserved/legacy/unconfirmed gaps are marked skippable.
    std::vector<AddrSpan> parts;
    for (const auto &a : kLow32Adopted) {
        assert(!spanOverlaps(a.base, a.end, 0x80000000ULL, 0x84a00000ULL));
        parts.push_back(a);
    }
    unsigned skippableCount = 0;
    uint64_t newLowGapBytes = 0;
    for (const auto &c : kLow32Carveouts) {
        parts.push_back({c.base, c.end});
        if (c.skippable) {
            ++skippableCount;
            const bool isNewLowGap = strcmp(c.tag, "low-gap") == 0 || strcmp(c.tag, "qdss-gap") == 0;
            assert(isNewLowGap || strcmp(c.tag, "ramoops") == 0 ||
                   strcmp(c.tag, "eva-lo") == 0 || strcmp(c.tag, "eva-hi") == 0);
            if (isNewLowGap) newLowGapBytes += c.end - c.base;
        }
    }
    assert(skippableCount == 7 && newLowGapBytes == 1035ULL * page);
    std::sort(parts.begin(), parts.end(), [](const AddrSpan &l, const AddrSpan &r) { return l.base < r.base; });
    uint64_t cursor = 0;
    for (const auto &p : parts) {
        assert(p.base == cursor && p.base < p.end);
        cursor = p.end;
    }
    assert(cursor == 0x100000000ULL);
    // Every permanent board/UEFI carveout lies wholly inside a non-skippable carveout.
    const AddrSpan permanent[] = {
        {0x00000000ULL, 0x80000000ULL}, {0x80000000ULL, 0x81200000ULL}, {0x81200000ULL, 0x81400000ULL},
        {0x81960000ULL, 0x81a40000ULL}, {0x81c00000ULL, 0x81cf5000ULL}, {0x81d00000ULL, 0x82000000ULL},
        {0x82000000ULL, 0x82460000ULL}, {0x824a0000ULL, 0x825a0000ULL}, {0x82600000ULL, 0x82800000ULL},
        {0x82800000ULL, 0x84800000ULL}, {0x84a00000ULL, 0x89d80000ULL}, {0x9b000000ULL, 0x9ee00000ULL},
        {0xa3500000ULL, 0xa6180000ULL}, {0xa7600000ULL, 0xa760d000ULL}, {0xb8000000ULL, 0xbd980000ULL},
        {0xd4e23000ULL, 0xd5100000ULL}, {0xd7f00000ULL, 0xd8000000ULL}, {0xd8000000ULL, 0xd8600000ULL},
        {0xf3800000ULL, 0xfc400000ULL}, {0xfc800000ULL, 0xff300000ULL}, {0xff800000ULL, 0x100000000ULL},
    };
    for (const auto &perm : permanent) {
        const auto *hit = low32CarveoutHit(perm.base, perm.end - perm.base);
        assert(hit && !hit->skippable && perm.base >= hit->base && perm.end <= hit->end);
        for (const auto &a : kLow32Adopted) assert(!spanOverlaps(perm.base, perm.end, a.base, a.end));
    }

    assert(checkRegion(0x100000000ULL, page, base, size, true) == RegionCheck::AboveLow32);
    assert(checkRegion(0xfffff000ULL, page * 2, base, size, true) == RegionCheck::AboveLow32);
    assert(checkRegion(0xa8000000ULL, page, 0xa8000000ULL, 0x100000ULL, true) == RegionCheck::InsideXnuWindow);
    // isAdoptedOutside() enforces single-span coverage, alignment, overflow safety, and per-page validity.
    const AddrSpan spans[] = {{0xa8000000ULL, 0xa8080000ULL}, {0xa8080000ULL, 0xa8100000ULL}};
    auto lookup = [&](unsigned i, uint64_t *from, uint64_t *to) {
        if (i >= 2) return false;
        *from = spans[i].base; *to = spans[i].end; return true;
    };
    uint64_t badPage = 0;
    auto valid = [&](uint64_t pa) { return pa != badPage; };
    assert(isAdoptedOutside(0xa8000000ULL, payload, lookup, valid));
    assert(!isAdoptedOutside(0xa8000100ULL, payload, lookup, valid));
    assert(!isAdoptedOutside(0xa807f000ULL, 0x2000ULL, lookup, valid)); // split across entries
    assert(!isAdoptedOutside(0xbd980000ULL, payload, lookup, valid));
    badPage = 0xa8000000ULL;
    assert(!isAdoptedOutside(0xa8000000ULL, payload, lookup, valid));
    badPage = 0xa8000000ULL + 0x3f000ULL;
    assert(!isAdoptedOutside(0xa8000000ULL, payload, lookup, valid));
    badPage = 0xa8000000ULL + payload - page;
    assert(!isAdoptedOutside(0xa8000000ULL, payload, lookup, valid));
    auto emptyLookup = [](unsigned, uint64_t *, uint64_t *) { return false; };
    assert(!isAdoptedOutside(0xa8000000ULL, payload, emptyLookup, valid));
    assert(!isAdoptedOutside(UINT64_MAX - 0xfffULL, 0x2000ULL, lookup, valid));
    assert(!wire::goodixSpan(UINT32_MAX) && !wire::sharedBytes(UINT32_MAX));
    assert(!wire::validGoodixPayload(PianoFpIdentify, nullptr, 0x80));
    assert(!wire::validTaImage(nullptr, 0x100));
    uint8_t data[32] = {};
    assert(!wire::asyncReleases(data, UINT32_MAX, 0, [](uint32_t) { assert(false); }));
    wire::put32(data, 1u << 16);
    wire::put32(data + 4, wire::kRelease);
    wire::put32(data + 8, UINT32_MAX);
    assert(!wire::asyncReleases(data, sizeof(data), 0, [](uint32_t) { assert(false); }));
    puts("PianoFingerprint isolation: PASS (boot, caller, DMA, wire overflow)");
}
