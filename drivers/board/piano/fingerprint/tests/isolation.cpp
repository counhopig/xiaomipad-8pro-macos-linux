// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../PianoFingerprintGpio.h"
#include "../PianoFingerprintMemory.h"
#include "../PianoFingerprintWire.h"
#include <cassert>
#include <cstdio>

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
    // boards/piano/board.toml:680-686 and piano.dts CVP/pstore.
    const uint64_t forbidden[] = {0x9cb00000, 0x9cba0000, 0x9d200000, 0x9eafffff,
        0x9eb00000, 0x9ed80000, 0xb8200000, 0xbd97ffff, 0xa3400000};
    for (auto pa : forbidden) {
        assert(!safeRegion(pa, page, base, size, true));
        assert(!safeRegion(pa - page + 1, page, pa - page, page * 2, false));
    }
    assert(!safeRegion(0xa3400000 - page, page + 1, base, size, true));
    // All 6 verified sub-4 GiB adopted spans accept a full 0x7e000 payload at start/end,
    // and reject 1 byte past either boundary.
    constexpr uint64_t payload = wire::sharedBytes(wire::goodixSpan(PIANO_FP_PAYLOAD_MAX));
    static_assert(payload == 0x7e000);
    for (const auto &span : kLow32Adopted) {
        assert(checkRegion(span.base, payload, base, size, true) == RegionCheck::Ok);
        assert(checkRegion(span.end - payload, payload, base, size, true) == RegionCheck::Ok);
        assert(checkRegion(span.base - page, payload, base, size, true) == RegionCheck::Carveout);
        assert(checkRegion(span.end - payload + 1, payload, base, size, true) == RegionCheck::Carveout);
    }
    // High64 window check retains the full Sm8750ExtraRam.h kNever carveout guard.
    assert(checkRegion(0xa8000000ULL, payload, 0xa8000000ULL, 0x10000000ULL, false) == RegionCheck::Carveout);
    assert(checkRegion(0xbd980000ULL, payload, 0xbd980000ULL, 0x10000000ULL, false) == RegionCheck::Carveout);
    // MMIO, TZ/QTEE, firmware, UEFI FD/RT, ramoops, Demura, SLPI, hwfence, Piano_Log, holes, VMs, splash, high64.
    const uint64_t deniedLow[] = {
        0x00001000ULL, 0x00800000ULL, 0x0f000000ULL, 0x15000000ULL, 0x7ffff000ULL,
        0x80000000ULL, 0x81200000ULL, 0x81c60000ULL, 0x81d00000ULL, 0x824a0000ULL,
        0x82800000ULL, 0x84a00000ULL, 0x89d7f000ULL, 0x9b000000ULL, 0x9b09c000ULL,
        0x9c300000ULL, 0x9cb00000ULL, 0x9cba0000ULL, 0x9d200000ULL, 0x9eb00000ULL,
        0x9ec00000ULL, 0x9ed80000ULL, 0xa3400000ULL, 0xa3500000ULL, 0xa7000000ULL,
        0xa7601000ULL, 0xa7605000ULL, 0xa7fff000ULL, 0xb8000000ULL, 0xb81c0000ULL,
        0xb8200000ULL, 0xbd930000ULL, 0xbd97f000ULL, 0xd4e23000ULL, 0xd50ff000ULL,
        0xd7f00000ULL, 0xd8000000ULL, 0xd85ff000ULL, 0xd8600000ULL, 0xe371f000ULL,
        0xf3800000ULL, 0xf8800000ULL, 0xfc000000ULL, 0xfc800000ULL, 0xff800000ULL,
    };
    for (auto pa : deniedLow)
        assert(checkRegion(pa, page, base, size, true) == RegionCheck::Carveout);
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
