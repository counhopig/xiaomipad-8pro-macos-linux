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

    // Hardware-timed 400 mA (<=300 ms) photo flash pulse tests.
    {
        Fake fl;
        fl.reg[kRegType] = kTypeFlash;
        fl.reg[kRegSubtype] = kSubtype4ch;
        fl.reg[kRegIres] = 0xcf;   // torch bits initially set on ch0/ch1, unrelated ch2/ch3 preserved
        Controller fc(fl.bus());
        assert(!fc.flashPulse(1, 0).ok && !fc.flashPulse(1, 31).ok && !fl.writes);
        for (unsigned ma = 25; ma <= 400; ma += 25) {
            auto r = fc.flashPulse(flashItargetForMa(ma), flashTimerTicksForMs(100));
            assert(r.ok && r.writes == r.readbacks && fl.reg[kRegChanEn] == 3);
            assert(fl.reg[kRegIres] == 0xcc);   // ch0/ch1 cleared to 12.5 mA flash steps, ch2/ch3 preserved
            assert(fl.reg[kRegItarget0] == ma / 25 - 1 && fl.reg[kRegItarget0 + 1] == ma / 25 - 1);
            assert(fl.reg[kRegTimer0] == (kTimerEnable | 10) && fl.reg[kRegTimer0 + 1] == (kTimerEnable | 10));
            assert(flashMaForItarget(flashItargetForMa(ma)) == ma);
        }
        // Oversized itarget clamps to 400 mA (itarget 15); off() clears timers and enables.
        assert(fc.flashPulse(127, 30).ok && fl.reg[kRegItarget0] == 15 && fl.reg[kRegTimer0] == (kTimerEnable | 30));
        assert(fc.off().ok && !fl.reg[kRegChanEn] && !fl.reg[kRegModuleEn] && !fl.reg[kRegTimer0] && !fl.reg[kRegTimer0 + 1]);

        Torch ft(fl.bus());
        // Full 400 mA / 300 ms pulse, clamped even if caller asks more.
        auto p1 = ft.flash(1000, 900, 900);
        assert(p1.lit && ft.flashActive() && p1.ma == 400 && ft.deadlineMs() == 1300);
        assert(fl.reg[kRegIres] == 0xcc && fl.reg[kRegTimer0] == (kTimerEnable | 30));
        // While flash is active, continuous ON and overlapping flash are refused without writes.
        const unsigned writesBefore = fl.writes;
        assert(ft.request(1100, 50, 10).reason == Reason::flashActive && ft.flashActive() && fl.writes == writesBefore);
        assert(ft.flash(1100, 200, 50).reason == Reason::flashActive && ft.flashActive() && fl.writes == writesBefore);
        // Poll before expiry stays lit; poll at deadline turns off cleanly.
        assert(ft.poll(1299).lit && ft.flashActive());
        auto done = ft.poll(1300);
        assert(!done.lit && !ft.lit() && !ft.flashActive() && done.reason == Reason::flashDone);
        assert(!fl.reg[kRegChanEn] && !fl.reg[kRegModuleEn] && !fl.reg[kRegTimer0]);
        // Cooldown enforced for 1000 ms after pulse end (1300 + 1000 = 2300).
        const unsigned writesCooldown = fl.writes;
        assert(ft.flash(2299, 100, 50).reason == Reason::flashCooldown && fl.writes == writesCooldown);
        // Hardware safety timer expiry reported in STATUS3 ends the pulse early and cleans up.
        auto p2 = ft.flash(2300, 200, 100);
        assert(p2.lit && p2.ma == 200 && ft.deadlineMs() == 2400);
        fl.reg[kRegStatus3] = 0x05;   // ch0+ch1 safety timer expired
        fl.reg[kRegChanEn] = 0;
        auto hwDone = ft.poll(2350);
        assert(!hwDone.lit && hwDone.reason == Reason::flashDone && !fl.reg[kRegModuleEn] && !fl.reg[kRegTimer0]);
        fl.reg[kRegStatus3] = 0;
        // Sleep quiesce cancels an active flash pulse immediately.
        auto p3 = ft.flash(4000, 400, 200);
        assert(p3.lit && ft.flashActive());
        auto q = ft.quiesce(4050, Reason::sleep);
        assert(!q.lit && !ft.lit() && !ft.flashActive() && !fl.reg[kRegChanEn] && !fl.reg[kRegTimer0]);
        assert(ft.flash(4100, 100, 50).reason == Reason::sleep);
    }
    puts("piano torch survey, wiring, current, deadline, flash pulse, cooldown, faults and power passed");
}
