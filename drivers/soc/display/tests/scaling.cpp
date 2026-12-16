// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DpuScale.h"
#include <cassert>
#include <cstdio>
#include <map>
#include <utility>

using namespace sm8750dpu::scale;

struct Hw {
    std::map<unsigned long long, unsigned> r;
    unsigned rd(unsigned long long p) { return r[p]; }
    void wr(unsigned long long p, unsigned v) { r[p] = v; }
};

int main()
{
    for (auto dims : {std::pair<unsigned, unsigned>{4266, 2848}, {3658, 2442},
                      {3200, 2136}, {2844, 1898}, {2560, 1708}}) {
        unsigned step = 0;
        for (unsigned p = 0; p < 4; ++p) {
            Axis a;
            assert(axis(dims.first, 3200, p * 800, 800, a));
            if (p)
                assert(a.step == step);
            step = a.step;
            assert(a.first + a.count <= dims.first);
            for (unsigned x = 0; x < 800; ++x) {
                auto global = static_cast<unsigned long long>(p * 800 + x) * step;
                auto local = (static_cast<unsigned long long>(a.first) << 21) + a.phase +
                             static_cast<unsigned long long>(x) * step;
                assert(global == local);
            }
        }
        Axis y;
        assert(axis(dims.second, 2136, 0, 2136, y));
        assert(y.first + y.count <= dims.second);
    }

    Hw h;
    const unsigned long long b = 0x1000;
    h.r[b + 0xa00] = kQseed4Version;
    h.r[b] = (2136u << 16) | 800;
    h.r[b + 8] = 1600;
    h.r[b + 12] = h.r[b];
    for (auto r : kRegs)
        if (!h.r.count(b + r))
            h.r[b + r] = 0;
    auto original = h.r;
    Saved s;
    assert(capture(h, b, s, 3200, 2136));
    assert(supported(s, 4266, 2848, 3200, 2136));
    program(h, b, s, 4266, 2848, 3200, 2136, 0, 0);
    assert(h.rd(b + 0xa04) == kOpModeBilinearOpaque);
    assert(h.rd(b + 0xc) == original[b + 0xc]);
    restore(h, b, s);
    assert(h.r == original);

    Axis bad;
    assert(!axis(0, 3200, 0, 800, bad));
    assert(!axis(4266, 3200, 3000, 800, bad));
    h.r[b + 0xa00] = 0x1002;
    assert(!capture(h, b, s, 3200, 2136));
    std::puts("five scales: source bounds, shared split-pipe phases, register restoration and unsupported hardware guards passed");
}
