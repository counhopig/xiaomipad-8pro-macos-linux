// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DpuScale.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <utility>

using namespace sm8750dpu::scale;

struct Hw {
    std::map<unsigned long long, unsigned> r;
    unsigned writes = 0;
    unsigned rd(unsigned long long p) { return r[p]; }
    void wr(unsigned long long p, unsigned v)
    {
        r[p] = v;
        ++writes;
    }
};

// Invert the vendor preload and phase formulas to reconstruct the modeled Q21 sample span.
static std::pair<int64_t, int64_t> sampleSpanFromRegs(Hw &h, unsigned long long b, uint32_t dstCount,
                                                      uint32_t halfSupport, bool vertical)
{
    const uint32_t xy = h.rd(b + 0x008);
    const uint32_t ext = h.rd(b + (vertical ? 0x104 : 0x100));
    const uint32_t preloadReg = h.rd(b + 0xa20);
    const uint32_t step = h.rd(b + (vertical ? 0xa14 : 0xa10));
    const uint32_t phase = h.rd(b + (vertical ? 0xa94 : 0xa90));
    const int64_t roiStart = vertical ? int64_t(xy >> 16) : int64_t(xy & 0xffff);
    const int64_t leftFtch = int64_t((ext >> 8) & 0xff);
    const int64_t preload = vertical ? int64_t((preloadReg >> 8) & 0x7f) : int64_t(preloadReg & 0x7f);
    const int64_t sampleBase = roiStart - leftFtch + preload - int64_t(halfSupport + 2);
    const int64_t first = (sampleBase * kUnitStep) + int64_t(phase);
    const int64_t last = first + int64_t(dstCount - 1) * int64_t(step);
    return {first, last};
}

static void checkSplit(unsigned pipes)
{
    struct ModeExpect {
        uint32_t sw, sh;
        uint32_t stepX, stepY;
        uint32_t phaseX0, phaseY;
        uint8_t left[4], right[4];
        uint32_t req[4], preloadX[4];
        uint32_t preloadY;
        unsigned lut;
    };
    // QSEED3_V1_10_LITE (SM8750 0x3004) reference values for all four scaled HiDPI modes on 4x800 pipes.
    const ModeExpect modes[] = {
        {4266, 2848, 2795765, 2796202, 0x05947a, 0x059555, {0, 5, 5, 5}, {6, 5, 6, 0}, {1072, 1077, 1077, 1072}, {7, 12, 12, 12}, 3, 2},
        {3658, 2442, 2397306, 2397586, 0x028a3d, 0x028ac9, {0, 5, 5, 5}, {6, 5, 6, 0}, {920, 925, 925, 920}, {7, 12, 12, 12}, 3, 1},
        {2844, 1898, 1863843, 1863480, 0x1e7851, 0x1e779c, {0, 6, 6, 6}, {6, 6, 6, 0}, {717, 723, 723, 717}, {6, 12, 12, 12}, 2, 0},
        {2560, 1708, 1677721, 1676936, 0x1d0ccc, 0x1d0b44, {0, 6, 6, 6}, {6, 6, 6, 0}, {646, 652, 652, 646}, {6, 12, 12, 12}, 2, 0},
    };

    const unsigned width = 3200 / pipes;
    const uint32_t cropOrigins[][2] = {{0, 0}, {16, 8}};
    for (const auto &origin : cropOrigins) {
        const uint32_t sx = origin[0], sy = origin[1];
        for (const auto &m : modes) {
            Hw h;
            Saved s[4];
            for (unsigned p = 0; p < pipes; ++p) {
                const unsigned long long b = 0x1000ull + p * 0x2000ull;
                h.r[b + 0xa00] = kQseed4Version;
                h.r[b + 0x000] = (2136u << 16) | width;
                h.r[b + 0x008] = p * width;
                h.r[b + 0x00c] = h.r[b + 0x000];
                for (auto r : kRegs)
                    if (!h.r.count(b + r))
                        h.r[b + r] = 0;
            }
            const auto original = h.r;
            for (unsigned p = 0; p < pipes; ++p) {
                const unsigned long long b = 0x1000ull + p * 0x2000ull;
                assert(capture(h, b, s[p], 3200, 2136));
                assert(supported(s[p], m.sw, m.sh, 3200, 2136));
                assert(program(h, b, s[p], m.sw, m.sh, 3200, 2136, sx, sy) == m.lut);
            }

            std::pair<int64_t, int64_t> spanX[4];
            for (unsigned p = 0; p < pipes; ++p) {
                const unsigned long long b = 0x1000ull + p * 0x2000ull;
                const uint32_t xy = h.rd(b + 0x008), sz = h.rd(b + 0x000);
                const uint32_t roiX = xy & 0xffff, roiY = xy >> 16;
                const uint32_t roiW = sz & 0xffff, roiH = sz >> 16;
                const uint32_t lr = h.rd(b + 0x100), tb = h.rd(b + 0x104);
                const uint32_t req = h.rd(b + 0x108);
                const uint32_t leftF = (lr >> 8) & 0xff, rightF = (lr >> 24) & 0xff;
                const uint32_t topF = (tb >> 8) & 0xff, btmF = (tb >> 24) & 0xff;

                // All three color-plane SW_PIX_EXT blocks agree, repeat fields are 0, REQ_PIXELS == QSEED3_SRC_SIZE.
                for (unsigned c = 0; c < 3; ++c) {
                    const unsigned long long ext = b + 0x100 + c * 0x10;
                    assert(h.rd(ext) == lr && h.rd(ext + 4) == tb && h.rd(ext + 8) == req);
                }
                assert((lr & 0x00ff00ffu) == 0 && (tb & 0x00ff00ffu) == 0);
                // A wider pipe keeps the outer fetches of its constituent 800-pixel slices.
                const unsigned start = p * 4 / pipes, end = (p + 1) * 4 / pipes - 1;
                assert(leftF == m.left[start] && rightF == m.right[end] && topF == 0 && btmF == 0);
                const unsigned expected = pipes == 4 ? m.req[p] : m.sw / pipes + m.left[start] + m.right[end];
                assert((req & 0xffff) == expected && (req >> 16) == m.sh);
                assert((req & 0xffff) == roiW + leftF + rightF && (req >> 16) == roiH + topF + btmF);
                assert(h.rd(b + 0xa40) == req && h.rd(b + 0xa44) == req);
                assert(h.rd(b + 0xa48) == ((2136u << 16) | width));
                assert(h.rd(b + 0x00c) == original.at(b + 0x00c));
                assert(h.rd(b + 0xa10) == m.stepX && h.rd(b + 0xa18) == m.stepX);
                assert(h.rd(b + 0xa14) == m.stepY && h.rd(b + 0xa1c) == m.stepY);
                assert(h.rd(b + 0xa90) == h.rd(b + 0xa98) && h.rd(b + 0xa90) < kUnitStep);
                assert(h.rd(b + 0xa90) == ((m.phaseX0 + uint64_t(p * width) * m.stepX) % kUnitStep));
                assert(h.rd(b + 0xa94) == m.phaseY && h.rd(b + 0xa9c) == m.phaseY);
                const uint32_t wantPreload = (m.preloadY << 24) | (m.preloadX[start] << 16) | (m.preloadY << 8) | m.preloadX[start];
                assert(h.rd(b + 0xa20) == wantPreload);
                assert(h.rd(b + 0xa04) == kOpModeSeparableOpaque && h.rd(b + 0xa4c) == kLutSwap);
                for (unsigned i = 0; i < kSepLutWords; ++i)
                    assert(h.rd(b + 0xb00 + 4 * i) == kSepLut[m.lut][i]);

                // Both ends of the fetched DMA interval on both axes stay strictly inside [sx, sx+sw) x [sy, sy+sh).
                const int64_t fetchX0 = int64_t(roiX) - int64_t(leftF);
                const int64_t fetchX1 = int64_t(roiX) + int64_t(roiW) + int64_t(rightF);
                const int64_t fetchY0 = int64_t(roiY) - int64_t(topF);
                const int64_t fetchY1 = int64_t(roiY) + int64_t(roiH) + int64_t(btmF);
                assert(fetchX0 >= int64_t(sx) && fetchX1 <= int64_t(sx + m.sw));
                assert(fetchY0 >= int64_t(sy) && fetchY1 <= int64_t(sy + m.sh));

                spanX[p] = sampleSpanFromRegs(h, b, width, kHalfSupportH, false);
                const auto spanY = sampleSpanFromRegs(h, b, 2136, kHalfSupportV, true);
                const int64_t wantBaseY = floorShift(int64_t(m.stepY) - int64_t(kUnitStep), 1) + kInitPhaseRound;
                assert(spanY.first == (int64_t(sy) << 21) + wantBaseY);
                // The programmed window covers the separable LUT's four coefficients around the modeled seam sample.
                const int64_t firstPx = floorShift(spanX[p].first, 21);
                const int64_t lastPx = floorShift(spanX[p].second, 21);
                if (p > 0)
                    assert(firstPx - 1 >= fetchX0);
                if (p + 1 < pipes)
                    assert(lastPx + 2 < fetchX1);
            }

            // The reconstructed grid starts at the global phase and is continuous across every seam.
            const int64_t wantBaseX = floorShift(int64_t(m.stepX) - int64_t(kUnitStep), 1) + kInitPhaseRound;
            assert(spanX[0].first == (int64_t(sx) << 21) + wantBaseX);
            for (unsigned p = 0; p + 1 < pipes; ++p)
                assert(spanX[p].second + int64_t(m.stepX) == spanX[p + 1].first);

            if (pipes > 1) {
                // Perturbing pipe 1's preload breaks the modeled seam continuity.
                const unsigned long long p1 = 0x1000ull + 0x2000ull;
                const uint32_t savedPreload = h.rd(p1 + 0xa20);
                h.r[p1 + 0xa20] = (savedPreload & ~0x7fu) | ((savedPreload & 0x7fu) - 1);
                assert(spanX[0].second + int64_t(m.stepX) != sampleSpanFromRegs(h, p1, width, kHalfSupportH, false).first);
                h.r[p1 + 0xa20] = savedPreload;
            }

            // Restoration brings back every saved register in kRegs and leaves nothing outside LUT/ctrl altered.
            for (unsigned p = 0; p < pipes; ++p) {
                const unsigned long long b = 0x1000ull + p * 0x2000ull;
                restore(h, b, s[p]);
                assert((h.rd(b + 0xa04) & 1u) == 0);
            }
            for (const auto &[reg, value] : h.r) {
                const unsigned long long off = (reg - 0x1000ull) % 0x2000ull;
                const bool lut = (off >= 0xb00 && off < 0xb00 + 4 * kSepLutWords) || off == kLutCtrl;
                assert(original.count(reg) ? value == original.at(reg) : lut);
            }
        }
    }
}

int main()
{
    for (unsigned pipes : {1u, 2u, 4u}) checkSplit(pipes);

    Saved split[4];
    const auto covers = [&](unsigned count) { return coversPanel(split, count, 3200, 2136); };
    assert(!covers(0) && !covers(5));
    for (unsigned n : {1u, 2u, 4u}) {
        for (unsigned i = 0; i < n; ++i) {
            auto &v = split[i];
            v.valid = true;
            v.w = 3200 / n;
            v.x = i * v.w;
            v.h = 2136;
            assert(supported(v, 8192, 8192, 3200, 2136));
            Hw h;
            assert(program(h, 0, v, 3657, 2441, 3200, 2136, 7, 5) == 1);
            const unsigned first = i * 3657 / n, end = (i + 1) * 3657 / n;
            assert(h.rd(8) == ((5u << 16) | (7 + first)) && (h.rd(0) & 0xffff) == end - first);
            assert(((h.rd(0x100) >> 8) & 255) <= first && end + (h.rd(0x100) >> 24) <= 3657);
        }
        assert(covers(n));
        if (n == 1) assert(supported(split[0], 1, 1, 3200, 2136));
        if (n == 2) {
            std::swap(split[0], split[1]);
            assert(covers(n));
        }
    }
    for (auto bad : {Saved{{}, 801, 0, 799, 2136, true}, Saved{{}, 799, 0, 801, 2136, true},
                     Saved{{}, 800, 1, 800, 2136, true}, Saved{{}, 800, 0, 800, 2135, true},
                     Saved{{}, 800, 0, 0, 2136, true}, Saved{{}, 800, 0, 800, 0, true},
                     Saved{{}, 800, 0, 800, 2136, false}}) {
        split[1] = bad;
        assert(!covers(4));
    }
    assert(!covers(1));

    // Same-size crop (3200x2136 at non-zero origin): 1:1 step, exact unit-step phase, continuous seams, DMA inside crop.
    {
        Hw h;
        Saved s[4];
        std::pair<int64_t, int64_t> spanX[4];
        for (unsigned p = 0; p < 4; ++p) {
            const unsigned long long b = 0x1000ull + p * 0x2000ull;
            h.r[b + 0xa00] = kQseed4Version;
            h.r[b + 0x000] = (2136u << 16) | 800u;
            h.r[b + 0x008] = p * 800u;
            h.r[b + 0x00c] = h.r[b + 0x000];
            for (auto r : kRegs)
                if (!h.r.count(b + r))
                    h.r[b + r] = 0;
            assert(capture(h, b, s[p], 3200, 2136));
            assert(supported(s[p], 3200, 2136, 3200, 2136));
            assert(program(h, b, s[p], 3200, 2136, 3200, 2136, 32, 16) == 0);
            assert(h.rd(b + 0xa10) == kUnitStep && h.rd(b + 0xa14) == kUnitStep);
            assert(h.rd(b + 0xa90) == uint32_t(kInitPhaseRound) && h.rd(b + 0xa94) == uint32_t(kInitPhaseRound));
            const uint32_t xy = h.rd(b + 0x008), sz = h.rd(b + 0x000), lr = h.rd(b + 0x100), tb = h.rd(b + 0x104);
            assert(int64_t(xy & 0xffff) - int64_t((lr >> 8) & 0xff) >= 32);
            assert(int64_t(xy & 0xffff) + int64_t(sz & 0xffff) + int64_t((lr >> 24) & 0xff) <= 32 + 3200);
            assert(int64_t(xy >> 16) - int64_t((tb >> 8) & 0xff) >= 16);
            assert(int64_t(xy >> 16) + int64_t(sz >> 16) + int64_t((tb >> 24) & 0xff) <= 16 + 2136);
            spanX[p] = sampleSpanFromRegs(h, b, 800, kHalfSupportH, false);
        }
        assert(spanX[0].first == (int64_t(32) << 21) + kInitPhaseRound);
        for (unsigned p = 0; p < 3; ++p)
            assert(spanX[p].second + int64_t(kUnitStep) == spanX[p + 1].first);
    }

    // Stock filter LUT invariants: sum to 256, linear second table, step thresholds match libqseed3.
    const unsigned edges[][2] = {{kUnitStep, 0}, {kUnitStep + 1, 1}, {kUnitStep * 5 / 4, 2}, {kUnitStep * 2 - 1, 4},
                                 {kUnitStep * 2, 5}, {kUnitStep * 4 - 1, 8}, {kUnitStep * 4, 9}, {kMaxPhaseStep, 9}};
    for (auto e : edges)
        assert(lutRow(e[0], kUnitStep) == e[1] && lutRow(kUnitStep, e[0]) == e[1]);
    for (unsigned t = 0; t < kSepLuts; ++t)
        for (unsigned i = 0; i < kSepLutWords; ++i) {
            const uint32_t w = kSepLut[t][i];
            assert(((w >> 24) + ((w >> 16) & 0xff) + ((w >> 8) & 0xff) + (w & 0xff)) % 256 == 0);
            if (t == 1)
                assert(w == (((256u - 4 * i) & 0xff) << 16 | (4 * i) << 8));
        }

    // Preflight and program agree on invalid inputs (zero source, zero-width pipe slice, step > 24-bit) with zero writes.
    {
        Hw h;
        const unsigned long long b = 0x1000;
        h.r[b + 0xa00] = kQseed4Version;
        h.r[b + 0x000] = (2136u << 16) | 800u;
        h.r[b + 0x008] = 0;
        h.r[b + 0x00c] = h.r[b + 0x000];
        for (auto r : kRegs)
            if (!h.r.count(b + r))
                h.r[b + r] = 0;
        Saved s;
        assert(capture(h, b, s, 3200, 2136));
        h.writes = 0;
        for (auto bad : {std::pair<uint32_t, uint32_t>{0, 2136}, {3, 2136}, {8193, 2136}, {4266, 0}}) {
            assert(!supported(s, bad.first, bad.second, 3200, 2136));
            assert(program(h, b, s, bad.first, bad.second, 3200, 2136, 0, 0) == kSepLuts);
        }
        assert(program(h, b, s, 3200, 2136, 3200, 2136, UINT32_MAX, 0) == kSepLuts);
        assert(program(h, b, s, 3200, 2136, 3200, 2136, 0, 65536) == kSepLuts);
        assert(h.writes == 0);

        Axis badAxis;
        assert(!axis(3200, 3200, 0, 1600, UINT32_MAX, badAxis));
        assert(!axis(8, 1, 0, 1, kHalfSupportH, badAxis));  // 0x1000000 is the first unencodable phase step.
        assert(!axis(4266, 3200, 3000, 800, kHalfSupportH, badAxis));
        for (unsigned size : {2136u << 16, 800u}) {
            h.r[b] = h.r[b + 0xc] = size;
            assert(!capture(h, b, s, 3200, 2136));
        }
        h.r[b + 0xa00] = 0x1002;
        assert(!capture(h, b, s, 3200, 2136));
    }

    std::puts("QSEED3_V1_10_LITE split-pipe overfetch, preload, phase continuity, crop bounds and guards passed");
}
