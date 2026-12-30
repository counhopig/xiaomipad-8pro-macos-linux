// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DisplayRefreshPolicy.h"
#include <assert.h>
#include <stdio.h>

static RefreshMode mode(double hz) {
    return (RefreshMode){3840, 2160, 1920, 1080, hz, true, 3};
}

int main(void) {
    RefreshMode panel = {3200, 2136, 1600, 1068, 120, true, 3};
    RefreshPolicy p = refreshPolicy(panel, &panel, 1);
    assert(!p.available && p.count == 1 && p.choices[0].selected);
    assert(!refreshPolicy(panel, NULL, 0).available);

    RefreshMode hd[] = {
        {1920, 1080, 1920, 1080, 60, true, 0x03},
        {1920, 1080, 1920, 1080, 50, true, 0x43}, // Interlaced
    };
    p = refreshPolicy(hd[0], hd, 2);
    assert(!p.available && p.count == 1 && p.choices[0].selected);
    hd[1].flags = 0x03;
    p = refreshPolicy(hd[0], hd, 2);
    assert(p.available && p.count == 2 && p.choices[0].hz == 50 && p.choices[1].selected);

    RefreshMode external[] = {
        mode(144), mode(59.94), mode(120), mode(60), mode(119.88),
        mode(0), mode(NAN), mode(INFINITY), mode(-10), mode(0.3),
        mode(70), mode(71), mode(72), mode(73), mode(74), mode(75), mode(76)
    };
    external[1].flags = 1;
    external[2].flags = 2;
    external[10].pixelsWide = 1920;
    external[11].pixelsHigh = 1080;
    external[12].width = 3840;
    external[13].height = 2160;
    external[14].usable = false;
    external[15].width = 3840;
    external[15].height = 2160;
    external[16].pixelsWide = 1920;
    external[16].pixelsHigh = 1080;
    size_t n = sizeof(external) / sizeof(*external);
    p = refreshPolicy(mode(119.9), external, n);
    assert(p.available && p.count == 3);
    assert(p.choices[0].hz == 60 && p.choices[0].index == 3 && !p.choices[0].selected);
    assert(p.choices[1].hz == 120 && p.choices[1].index == 4 && p.choices[1].selected);
    assert(p.choices[2].hz == 144 && p.choices[2].index == 0 && !p.choices[2].selected);
    external[1].flags = 3;
    p = refreshPolicy(mode(60), external, 2);
    assert(p.available && p.choices[0].selected);
    p = refreshPolicy(mode(NAN), external, 2);
    assert(p.available && !p.choices[0].selected && !p.choices[1].selected);
    RefreshMode fixed[] = {mode(120), mode(119.88), mode(0)};
    assert(!refreshPolicy(mode(60), fixed, 3).available);

    RefreshMode many[RefreshLimit + 10];
    for (int direction = 0; direction < 2; ++direction) {
        for (int i = 0; i < RefreshLimit + 10; ++i)
            many[i] = mode(30 + (direction ? RefreshLimit + 9 - i : i));
        p = refreshPolicy(mode(RefreshLimit + 38), many, RefreshLimit + 10);
        assert(p.available && p.count == RefreshLimit);
        for (int i = 0; i < RefreshLimit - 1; ++i)
            assert(p.choices[i].hz == 30 + i && !p.choices[i].selected);
        assert(p.choices[RefreshLimit - 1].selected);
    }
    puts("display refresh policy passed");
}
