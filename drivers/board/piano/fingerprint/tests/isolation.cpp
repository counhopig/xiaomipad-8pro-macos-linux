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
