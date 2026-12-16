// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only hardware probe and Hall-array docking logic for the Southchip SC96231
// wireless stylus transmitter on Xiaomi Pad 8 Pro (piano).
// Hardware reference: linux-sm8750 arch/arm64/boot/dts/qcom/sm8750-xiaomi-piano.dts
// (&i2c13 pen-transmitter@38, GPIO 20/21, enable GPIO 14, lp-enable GPIO 99, irq GPIO 78,
// hall GPIOs 200/196/201/197/55/59, keyboard GPIOs 80/11) and drivers/power/supply/sc96231_charger.c.
// Strictly read-only: exposes no register write interface and never drives TX enable or pen_boost.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace pianopencharger {

constexpr uint8_t kI2cAddress = 0x38u;

// 16-bit big-endian register addresses (sc96231_charger.c).
// Only read-only observation registers are defined for safe bring-up.
constexpr uint16_t kRegFwVersion = 0x0004u;  // 4 bytes LE u32
constexpr uint16_t kRegIrqStatus = 0x0108u;  // 4 bytes LE u32
constexpr uint16_t kRegPenSoc = 0x01d0u;     // 4 bytes; byte 0 bit 7 = full, [6:0] = capacity 0..100
constexpr uint16_t kRegPenMac = 0x01dcu;     // 8 bytes; bytes 2..7 = BLE MAC LSB-first

// Status bits in SC_IRQ_STATUS (0x0108).
constexpr uint32_t kIrqRxDetected = 1u << 14;
constexpr uint32_t kIrqEpt = 1u << 15;
constexpr uint32_t kIrqRxFound = 1u << 16;
constexpr uint32_t kIrqFod = 1u << 17;
constexpr uint32_t kIrqCepTimeout = 1u << 19;
constexpr uint32_t kIrqConfig = 1u << 24;
constexpr uint32_t kIrqBleConnect = 1u << 25;
constexpr uint32_t kIrqSoc = 1u << 27;

constexpr unsigned kHallCount = 6u;
constexpr unsigned kKeyboardCount = 2u;

inline bool isReadOnlyRegister(uint16_t reg)
{
    return reg == kRegFwVersion || reg == kRegIrqStatus || reg == kRegPenSoc || reg == kRegPenMac;
}

inline uint32_t readLe32(const uint8_t b[4])
{
    return uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
}

// Formats a 6-byte LSB-first Bluetooth address (as stored at SC_PEN_MAC+2) into "AA:BB:CC:DD:EE:FF".
inline void formatBleMacLsbFirst(const uint8_t raw[6], char out[18])
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < 6; ++i) {
        const uint8_t byte = raw[5u - i];
        out[i * 3u + 0u] = kHex[byte >> 4];
        out[i * 3u + 1u] = kHex[byte & 0x0fu];
        out[i * 3u + 2u] = (i < 5u) ? ':' : '\0';
    }
}

struct HallState {
    // Active-low logical assertions (true = magnet detected / line low).
    bool hall[kHallCount] = {};
    bool keyboard[kKeyboardCount] = {};
    bool enableHigh = false;
    bool lpEnableHigh = false;
    bool irqHigh = true;
};

struct DockEvaluation {
    bool docked = false;
    bool misplaced = false;
    bool primaryDetected = false;
    uint32_t hallMask = 0;
    uint32_t keyboardMask = 0;
};

// Exact Hall-array placement rules from sc96231_charger.c sc96231_hall_docked:
// - hall[0] or hall[1] indicates primary magnetic docking.
// - hall[2], hall[4], hall[5] indicate wrong placement (misplaced).
// - hall[3] (Hall4-S) indicates wrong placement unless the keyboard cover is folded (keyboard[0] || keyboard[1]).
inline DockEvaluation evaluateHallDock(const bool hall[kHallCount], const bool keyboard[kKeyboardCount])
{
    DockEvaluation e;
    for (unsigned i = 0; i < kHallCount; ++i)
        if (hall[i]) e.hallMask |= (1u << i);
    for (unsigned i = 0; i < kKeyboardCount; ++i)
        if (keyboard[i]) e.keyboardMask |= (1u << i);

    e.primaryDetected = hall[0] || hall[1];
    e.misplaced = hall[2] || hall[4] || hall[5] || (hall[3] && !keyboard[0] && !keyboard[1]);
    e.docked = e.primaryDetected && !e.misplaced;
    return e;
}

struct ProbeSnapshot {
    bool i2cAck = false;
    bool chipPowered = false;
    bool fwValid = false;
    bool socValid = false;
    bool penFull = false;
    bool macValid = false;
    int lastError = 0;
    uint32_t fwVersion = 0;
    uint32_t irqStatus = 0;
    int penSoc = -1;
    char bleMac[18] = {};
};

// Strictly read-only SC96231 I2C probe.
// When vin (pen_boost) is off and enable GPIO14 is low, the transmitter is unpowered and
// NACKs on I2C; this is reported cleanly as chipPowered=false rather than a hard fault.
// ReadFn signature: int readReg(uint16_t reg, uint8_t *buf, unsigned len) -> 0 on ACK, negative errno on error.
template <typename ReadFn>
inline ProbeSnapshot probeReadOnly(ReadFn &&readReg)
{
    ProbeSnapshot out;
    uint8_t buf[8] = {};

    int rc = readReg(kRegFwVersion, buf, 4);
    if (rc != 0) {
        out.lastError = rc;
        return out;
    }
    out.i2cAck = true;
    out.chipPowered = true;
    out.fwVersion = readLe32(buf);
    out.fwValid = (out.fwVersion != 0u && out.fwVersion != 0xffffffffu);

    rc = readReg(kRegIrqStatus, buf, 4);
    if (rc != 0) {
        out.lastError = rc;
        return out;
    }
    out.irqStatus = readLe32(buf);

    rc = readReg(kRegPenSoc, buf, 4);
    if (rc != 0) {
        out.lastError = rc;
        return out;
    }
    const uint8_t socByte = buf[0];
    if ((socByte != 0u || (out.irqStatus & kIrqSoc) != 0u) && (socByte & 0x7fu) <= 100u) {
        out.socValid = true;
        out.penSoc = int(socByte & 0x7fu);
        out.penFull = (socByte & 0x80u) != 0u;
    }

    rc = readReg(kRegPenMac, buf, 8);
    if (rc != 0) {
        out.lastError = rc;
        return out;
    }
    bool nonzero = false, notFf = false;
    for (unsigned i = 2; i < 8; ++i) {
        nonzero |= (buf[i] != 0u);
        notFf |= (buf[i] != 0xffu);
    }
    if (nonzero && notFf) {
        formatBleMacLsbFirst(buf + 2, out.bleMac);
        out.macValid = true;
    }
    return out;
}

}  // namespace pianopencharger
