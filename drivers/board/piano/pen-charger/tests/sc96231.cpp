// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Xiaomi Pad 8 Pro (piano) SC96231 read-only probe and Hall docking logic.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "Sc96231Logic.h"
#include "PianoPenChargerBoard.h"

namespace {

using namespace pianopencharger;

struct FakeSc96231 {
    bool powered = false;
    uint32_t fwVersion = 0;
    uint32_t irqStatus = 0;
    uint8_t soc[4] = {};
    uint8_t mac[8] = {};
    unsigned readCount = 0;
    bool forbiddenRegRead = false;

    int readReg(uint16_t reg, uint8_t *buf, unsigned len)
    {
        ++readCount;
        if (!isReadOnlyRegister(reg)) {
            forbiddenRegRead = true;
            return -22;
        }
        if (!powered) return -6;  // ENXIO (NACK when pen_boost is off)
        memset(buf, 0, len);
        switch (reg) {
        case kRegFwVersion:
            assert(len == 4);
            buf[0] = uint8_t(fwVersion);
            buf[1] = uint8_t(fwVersion >> 8);
            buf[2] = uint8_t(fwVersion >> 16);
            buf[3] = uint8_t(fwVersion >> 24);
            return 0;
        case kRegIrqStatus:
            assert(len == 4);
            buf[0] = uint8_t(irqStatus);
            buf[1] = uint8_t(irqStatus >> 8);
            buf[2] = uint8_t(irqStatus >> 16);
            buf[3] = uint8_t(irqStatus >> 24);
            return 0;
        case kRegPenSoc:
            assert(len == 4);
            memcpy(buf, soc, 4);
            return 0;
        case kRegPenMac:
            assert(len == 8);
            memcpy(buf, mac, 8);
            return 0;
        default:
            forbiddenRegRead = true;
            return -22;
        }
    }
};

void testBoardHeader()
{
    assert(kTlmm == 0x0f100000ULL);
    assert(kBoardI2cAddress == 0x38u);
    assert(kI2cPins[0] == 20u && kI2cPins[1] == 21u);
    assert(kEnableGpio == 14u);
    assert(kLpEnableGpio == 99u);
    assert(kIrqGpio == 78u);
    const unsigned expectedHall[6] = {200u, 196u, 201u, 197u, 55u, 59u};
    for (unsigned i = 0; i < 6; ++i) assert(kHallGpios[i] == expectedHall[i]);
    assert(kKeyboardGpios[0] == 80u && kKeyboardGpios[1] == 11u);
}

void testHallDockLogic()
{
    const bool noKbd[2] = {false, false};
    const bool kbd0[2] = {true, false};
    const bool kbd1[2] = {false, true};

    // Empty dock
    {
        const bool h[6] = {false, false, false, false, false, false};
        const auto d = evaluateHallDock(h, noKbd);
        assert(!d.docked && !d.misplaced && !d.primaryDetected && d.hallMask == 0u && d.keyboardMask == 0u);
    }
    // Docked on hall[0]
    {
        const bool h[6] = {true, false, false, false, false, false};
        const auto d = evaluateHallDock(h, noKbd);
        assert(d.docked && !d.misplaced && d.primaryDetected && d.hallMask == 0x01u);
    }
    // Docked on hall[1]
    {
        const bool h[6] = {false, true, false, false, false, false};
        const auto d = evaluateHallDock(h, noKbd);
        assert(d.docked && !d.misplaced && d.primaryDetected && d.hallMask == 0x02u);
    }
    // Misplaced by hall[2], hall[4], hall[5]
    const unsigned badIdx[3] = {2u, 4u, 5u};
    for (unsigned bad : badIdx) {
        bool h[6] = {true, false, false, false, false, false};
        h[bad] = true;
        const auto d = evaluateHallDock(h, noKbd);
        assert(!d.docked && d.misplaced && d.primaryDetected);
    }
    // hall[3] (Hall4-S) is misplaced when keyboard is unfolded, ignored when keyboard[0] or keyboard[1] is active
    {
        const bool h[6] = {true, false, false, true, false, false};
        const auto unfolded = evaluateHallDock(h, noKbd);
        assert(!unfolded.docked && unfolded.misplaced);
        const auto folded0 = evaluateHallDock(h, kbd0);
        assert(folded0.docked && !folded0.misplaced && folded0.keyboardMask == 0x01u);
        const auto folded1 = evaluateHallDock(h, kbd1);
        assert(folded1.docked && !folded1.misplaced && folded1.keyboardMask == 0x02u);
    }
}

void testRegisterAllowlist()
{
    assert(isReadOnlyRegister(kRegFwVersion));
    assert(isReadOnlyRegister(kRegIrqStatus));
    assert(isReadOnlyRegister(kRegPenSoc));
    assert(isReadOnlyRegister(kRegPenMac));
    // Command, IRQ clear, and I2C handshake registers must NEVER be in the read-only probe set.
    assert(!isReadOnlyRegister(0x0100u));  // SC_COMMAND (TX_ENABLE / TX_DISABLE)
    assert(!isReadOnlyRegister(0x010cu));  // SC_IRQ_CLEAR
    assert(!isReadOnlyRegister(0x01ccu));  // SC_I2C_CHECK
}

void testProbeUnpowered()
{
    FakeSc96231 dev;
    dev.powered = false;
    const auto snap = probeReadOnly([&](uint16_t reg, uint8_t *buf, unsigned len) {
        return dev.readReg(reg, buf, len);
    });
    assert(!dev.forbiddenRegRead);
    assert(dev.readCount == 1u);
    assert(!snap.i2cAck && !snap.chipPowered && !snap.fwValid && !snap.socValid && !snap.macValid);
    assert(snap.lastError == -6);
    assert(snap.penSoc == -1);
}

void testProbePoweredAndTelemetry()
{
    FakeSc96231 dev;
    dev.powered = true;
    dev.fwVersion = 0x20250401u;
    dev.irqStatus = kIrqRxDetected | kIrqSoc;
    dev.soc[0] = 78u;
    // Bytes 2..7 store BLE MAC LSB-first
    const uint8_t macBytes[8] = {0x00, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    memcpy(dev.mac, macBytes, sizeof macBytes);

    const auto snap = probeReadOnly([&](uint16_t reg, uint8_t *buf, unsigned len) {
        return dev.readReg(reg, buf, len);
    });
    assert(!dev.forbiddenRegRead);
    assert(dev.readCount == 4u);
    assert(snap.i2cAck && snap.chipPowered && snap.fwValid);
    assert(snap.fwVersion == 0x20250401u);
    assert(snap.irqStatus == (kIrqRxDetected | kIrqSoc));
    assert(snap.socValid && snap.penSoc == 78 && !snap.penFull);
    assert(snap.macValid && strcmp(snap.bleMac, "66:55:44:33:22:11") == 0);

    // Full flag (bit 7) + 100%
    dev.soc[0] = 0x80u | 100u;
    const auto fullSnap = probeReadOnly([&](uint16_t reg, uint8_t *buf, unsigned len) {
        return dev.readReg(reg, buf, len);
    });
    assert(fullSnap.socValid && fullSnap.penSoc == 100 && fullSnap.penFull);

    // Reject invalid firmware, out-of-range SOC, and all-0xff MAC
    dev.fwVersion = 0xffffffffu;
    dev.irqStatus = 0;
    dev.soc[0] = 105u;
    memset(dev.mac, 0xff, sizeof dev.mac);
    const auto badSnap = probeReadOnly([&](uint16_t reg, uint8_t *buf, unsigned len) {
        return dev.readReg(reg, buf, len);
    });
    assert(badSnap.i2cAck && !badSnap.fwValid && !badSnap.socValid && !badSnap.macValid);
}

}  // namespace

int main()
{
    testBoardHeader();
    testHallDockLogic();
    testRegisterAllowlist();
    testProbeUnpowered();
    testProbePoweredAndTelemetry();
    printf("SC96231 pen charger host tests passed\n");
    return 0;
}
