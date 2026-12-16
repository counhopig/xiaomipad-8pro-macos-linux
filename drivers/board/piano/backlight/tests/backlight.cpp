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
        if (i >= 2 || reg >= 0x16) return false;
        val = regs[i][reg];
        return true;
    }
    bool write(unsigned i, uint8_t reg, uint8_t val) {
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

    printf("KTZ8866 host tests passed\n");
    return 0;
}
