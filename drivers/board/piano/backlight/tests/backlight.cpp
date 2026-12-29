// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../Ktz8866Logic.h"

namespace {
struct FakeKtz8866 {
    uint8_t regs[2][0x16]{};
    unsigned writeCount = 0;
    bool forbiddenWrite = false;
    bool softResetWrite = false;
    unsigned sleeps = 0;
    bool muxed = false;
    void finishBurst() { muxed = false; }

    FakeKtz8866() {
        for (unsigned i = 0; i < 2; ++i) {
            regs[i][0x01] = 0x20;  // KTZ8866 device ID
            regs[i][0x04] = 0x07;
            regs[i][0x05] = 0xbf;  // code = (0xbf << 3) | 7 = 1535
            regs[i][0x08] = 0x7f;  // BL_EN + 6 sinks
            regs[i][0x09] = 0x99;  // LCD bias sentinel
        }
    }
    bool read(unsigned i, uint8_t reg, uint8_t &val) {
        muxed = true;
        if (i >= 2 || reg >= 0x16) return false;
        val = regs[i][reg];
        return true;
    }
    bool write(unsigned i, uint8_t reg, uint8_t val) {
        muxed = true;
        if (i >= 2 || reg >= 0x16) return false;
        ++writeCount;
        if (reg != 0x04 && reg != 0x05 && reg != 0x08) {
            forbiddenWrite = true;
            return false;
        }
        if (reg == 0x08 && (val & 0x80)) {
            softResetWrite = true;
            return false;
        }
        regs[i][reg] = val;
        return true;
    }
};
}  // namespace

int main() {
    FakeKtz8866 io;
    pianobacklight::LampState rb[2]{};

    {
        using namespace pianobacklight;
        constexpr struct Point { unsigned nits, code; } panel[] = {{0, 0}, {20, 8}, {40, 12}};
        PolicyState state{};
        state.ready = state.displayPower = true;
        auto check = [&](bool power, unsigned value, unsigned expected) {
            const unsigned code = power ? 0 : panel[nearestLevel(panel, 1, 2, value, false)].code;
            state.updateRequest(power, code, power && value);
            assert(state.wantCode() == expected && state.wantOn() == (expected != 0));
            assert(applyLamps(io, [](unsigned) {}, state.wantCode(), state.wantOn(), 0x3fu, rb));
            assert(!io.muxed);
            for (const auto &lamp : rb)
                assert(lamp.code == expected && (expected ? lamp.on() : lamp.fullyOff()));
        };
        check(false, 0, 8);
        check(true, 0, 0);
        check(true, 1, 8);
        check(false, 41, 12);
        check(true, 0, 0);
        check(false, 0, 0);
        check(true, 1, 8);
        assert(!io.forbiddenWrite && !io.softResetWrite);
        io = FakeKtz8866{};
    }

    // 1. Update brightness while on: writes only 0x04/0x05, never 0x01/0x02/0x09..0x0e
    assert(pianobacklight::applyLamps(io, [&](unsigned) { ++io.sleeps; }, 1024u, true, 0x3fu, rb));
    assert(!io.forbiddenWrite && !io.softResetWrite);
    assert(rb[0].code == 1024u && rb[1].code == 1024u);
    assert(rb[0].sinks == 0x7fu && rb[1].sinks == 0x7fu);
    assert(io.regs[0][0x09] == 0x99);  // LCD bias untouched

    // 2. Turn off: clears BL_EN (preserves sinks 0x3f), sleeps, zeroes code
    assert(pianobacklight::applyLamps(io, [&](unsigned) { ++io.sleeps; }, 0u, false, 0x3fu, rb));
    assert(!io.forbiddenWrite && !io.softResetWrite);
    assert(io.sleeps == 1u);
    assert(rb[0].fullyOff() && rb[1].fullyOff());
    assert(rb[0].sinks == 0x3fu && rb[1].sinks == 0x3fu);

    // 3. Turn back on: writes code then sets BL_EN
    assert(pianobacklight::applyLamps(io, [&](unsigned) { ++io.sleeps; }, 1535u, true, 0x3fu, rb));
    assert(!io.forbiddenWrite && !io.softResetWrite);
    assert(rb[0].on() && rb[1].on());
    assert(rb[0].code == 1535u && rb[1].code == 1535u);

    // 4. Already-off chip with sinks=0: !on succeeds without touching 0x08, and turning back on restores defaultSinks
    io.regs[0][0x04] = 0x00;
    io.regs[0][0x05] = 0x00;
    io.regs[0][0x08] = 0x00;
    io.regs[1][0x04] = 0x00;
    io.regs[1][0x05] = 0x00;
    io.regs[1][0x08] = 0x00;
    const unsigned writesBeforeOff = io.writeCount;
    assert(pianobacklight::applyLamps(io, [&](unsigned) { ++io.sleeps; }, 0u, false, 0x3fu, rb));
    assert(!io.forbiddenWrite && !io.softResetWrite);
    assert(io.writeCount == writesBeforeOff);
    assert(rb[0].fullyOff() && rb[1].fullyOff());
    assert(rb[0].sinks == 0x00u && rb[1].sinks == 0x00u);
    assert(pianobacklight::applyLamps(io, [&](unsigned) { ++io.sleeps; }, 1535u, true, 0x3fu, rb));
    assert(!io.forbiddenWrite && !io.softResetWrite);
    assert(rb[0].on() && rb[1].on());
    assert(rb[0].sinks == 0x7fu && rb[1].sinks == 0x7fu);
    assert(rb[0].code == 1535u && rb[1].code == 1535u);

    // 5. Reject invalid device ID
    io.regs[1][0x01] = 0x00;
    assert(!pianobacklight::applyLamps(io, [&](unsigned) {}, 1535u, true, 0x3fu, rb));
    assert(!io.muxed);

    // 6. PolicyState::updateRequest coalesces unchanged effective targets and retries after failures
    {
        pianobacklight::PolicyState st{};
        st.ready = true;
        st.displayPower = true;
        st.systemAwake = true;
        st.target = 1488u;
        st.seq = 0u;
        st.appliedSeq = 0u;
        st.appliedOk = true;
        assert(!st.updateRequest(false, 1488u, false));
        assert(st.seq == 0u);

        assert(st.updateRequest(false, 1489u, false));
        assert(st.seq == 1u && st.wantCode() == 1489u);
        assert(!st.updateRequest(false, 1489u, false));
        assert(st.seq == 1u);

        assert(st.updateRequest(false, 1488u, false));
        assert(st.seq == 2u && st.wantCode() == 1488u);

        // Previous sync failed -> same target retries instead of being coalesced.
        st.appliedSeq = st.seq;
        st.appliedOk = false;
        assert(st.updateRequest(false, 1488u, false));
        assert(st.seq == 3u);
        st.appliedSeq = st.seq;
        st.appliedOk = true;

        // While display is off, target updates do not wake I2C; display-on restores the new target.
        assert(st.updateRequest(true, 0u, false));
        assert(st.seq == 4u && !st.wantOn() && st.wantCode() == 0u);
        st.appliedSeq = st.seq;
        st.appliedOk = true;
        assert(!st.updateRequest(false, 1200u, false));
        assert(st.seq == 4u && st.target == 1200u && !st.wantOn());
        assert(st.updateRequest(true, 0u, true));
        assert(st.seq == 5u && st.wantOn() && st.wantCode() == 1200u);
        st.appliedSeq = st.seq;
        st.appliedOk = true;

        // Forced sync on unchanged state still bumps seq.
        assert(st.updateRequest(true, 0u, true, true));
        assert(st.seq == 6u);

        // End-to-end handshake with syncLamps(): transient failure retries, then coalesces.
        FakeKtz8866 hw;
        hw.regs[1][0x01] = 0x00;  // force read/verify failure on lamp 1
        pianobacklight::PolicyState e2e{};
        e2e.ready = true;
        e2e.displayPower = true;
        e2e.systemAwake = true;
        e2e.target = 1535u;
        e2e.appliedOk = true;
        pianobacklight::LampState e2eRb[2]{};
        auto runSync = [&]() {
            return pianobacklight::syncLamps(
                hw, [&](unsigned) {}, 0x3fu,
                [&](bool &ready, unsigned &code, bool &on, uint64_t &seq) {
                    ready = e2e.ready;
                    code = e2e.wantCode();
                    on = e2e.wantOn();
                    seq = e2e.seq;
                },
                [&](uint64_t seq, bool appliedOk, unsigned, bool, const pianobacklight::LampState[2]) {
                    assert(!hw.muxed);
                    e2e.appliedSeq = seq;
                    e2e.appliedOk = appliedOk;
                },
                e2eRb);
        };
        assert(e2e.updateRequest(false, 1500u, false));
        assert(!runSync());
        assert(e2e.appliedSeq == 1u && !e2e.appliedOk);
        hw.regs[1][0x01] = 0x20;
        const unsigned writesBefore = hw.writeCount;
        assert(e2e.updateRequest(false, 1500u, false));
        assert(e2e.seq == 2u && runSync());
        assert(e2e.appliedSeq == 2u && e2e.appliedOk && hw.writeCount > writesBefore);
        assert(e2eRb[0].code == 1500u && e2eRb[1].code == 1500u);
        const unsigned writesAfter = hw.writeCount;
        assert(!e2e.updateRequest(false, 1500u, false));
        assert(e2e.seq == 2u && hw.writeCount == writesAfter);
    }

    printf("KTZ8866 host tests passed\n");
    return 0;
}
