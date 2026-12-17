// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "TorchCore.h"
#include <assert.h>
#include <initializer_list>
#include <stdio.h>
using namespace sm8750torch;

struct Fake {
    uint8_t reg[256] = {};
    unsigned writes = 0;
    bool corrupt = false, failStatus = false;
    static bool read(void *p, uint8_t r, uint8_t *v, unsigned n) {
        auto &f = *static_cast<Fake *>(p);
        if (f.failStatus && r == kRegStatus1) return false;
        memcpy(v, f.reg + r, n);
        if (f.corrupt && r == kRegItarget0) *v ^= 1;
        return true;
    }
    static bool write(void *p, uint8_t r, uint8_t v) {
        auto &f = *static_cast<Fake *>(p);
        for (unsigned base : {kRegTimer0, kRegItarget0, kRegStrobe0})
            assert(r != base + 2 && r != base + 3);
        assert(r != kRegThermThrsh1 && r != kRegThermThrsh2);
        if (r == kRegIres || r == kRegChanEn) assert(((v ^ f.reg[r]) & ~3u) == 0);
        ++f.writes;
        f.reg[r] = v;
        return true;
    }
    Bus bus() { return {this, read, write}; }
};

int main() {
    static_assert(kDefaultLevel == 0 && kHardMaxMa == 100 && kSm8750ChannelMask == 3);
    Fake f;
    f.reg[kRegType] = kTypeFlash;
    f.reg[kRegSubtype] = kSubtype4ch;
    f.reg[kRegIres] = 0xcc;
    auto s = survey(f.bus());
    assert(!f.writes && !writeRefusal(s, 7, 0));
    assert(writeRefusal(s, -1, 0) && writeRefusal(s, 7, 1));
    s.reg[kRegChanEn] = 4;
    assert(writeRefusal(s, 7, 0));
    Controller c(f.bus());
    assert(!c.on(1, 1, 0xf).ok && !c.on(1, 1, 1).ok && !f.writes);
    for (unsigned ma = 10; ma <= 100; ma += 10) {
        auto r = c.on(itargetForMa(ma), clampForMa(100));
        assert(r.ok && r.writes == r.readbacks && f.reg[kRegChanEn] == 3);
        assert(f.reg[kRegIres] == 0xcf && f.reg[kRegTorchClamp] == 9);
        assert(f.reg[kRegItarget0] == ma / 10 - 1 && f.reg[kRegItarget0 + 1] == ma / 10 - 1);
        assert(maForItarget(itargetForMa(ma)) == ma);
    }
    assert(c.on(127, 127).ok && f.reg[kRegItarget0] == 9 && f.reg[kRegTorchClamp] == 9);
    f.corrupt = true;
    assert(!c.on(4, 9).ok);
    f.corrupt = false;
    auto off = c.off();
    assert(off.ok && off.writes == off.readbacks && !f.reg[kRegChanEn]);

    // The photo-flash current is never available in continuous mode.
    Torch t(f.bus());
    assert(t.request(1, 400, 0).ma == 100 && t.deadlineMs() == 300001);
    assert(t.request(1000, 10, UINT32_MAX).ma == 10 && t.deadlineMs() == 300001);
    assert(t.request(2000, 50, 1).ma == 50 && t.deadlineMs() == 3000);
    assert(t.request(2999, 80, 1).lit && t.deadlineMs() == 3000);
    assert(t.request(3000, 80, 1).reason == Reason::timeout && !t.lit() && !f.reg[kRegChanEn]);
    assert(t.request(4000, 100, UINT32_MAX).lit && t.poll(303999).lit);
    assert(!t.poll(304000).lit && !f.reg[kRegChanEn]);
    assert(t.request(305000, 100, 1).lit);
    t.quiesce(305001, Reason::sleep);
    assert(!t.lit() && !f.reg[kRegChanEn] && !t.request(305002, 10, 0).lit);
    t.resume();
    assert(t.request(305003, 10, 1).lit && !t.quiesce(305004, Reason::shutdown).lit);
    assert(!t.request(305005, 10, 1).lit && !f.reg[kRegChanEn]);

    for (int fault = 0; fault < 6; ++fault) {
        for (bool active : {false, true}) {
            Fake x;
            Torch lamp(x.bus());
            if (active) assert(lamp.request(0, 50, 2).lit);
            if (fault == 0) x.reg[kRegStatus1] = 1;
            if (fault == 1) x.reg[kRegStatus1] = 8;
            if (fault == 2) x.reg[kRegStatus2] = kSts2Otst2;
            if (fault == 3) x.reg[kRegStatus2] = kSts2VphLow;
            if (fault == 4) x.reg[kRegStatus2] = kSts2BclIbat;
            if (fault == 5) x.failStatus = true;
            assert(!lamp.request(100, 80, 1).lit && !lamp.lit() && !x.reg[kRegChanEn]);
            if (!active) assert(!x.writes);
        }
    }
    Fake live;
    live.reg[kRegStatus1] = 0xf0;
    Torch lamp(live.bus());
    assert(lamp.request(1, 90, 1).lit);
    live.reg[kRegStatus2] = kSts2Otst1;
    assert(!lamp.poll(2).lit && !live.reg[kRegChanEn]);
    puts("piano torch survey, wiring, current, deadline, faults and power passed");
}
