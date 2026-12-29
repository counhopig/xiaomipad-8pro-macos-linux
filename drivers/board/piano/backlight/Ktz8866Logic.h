// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable KTZ8866 dual-lamp backlight policy for Xiaomi Pad 8 Pro (piano).
// Register safety rules (KTZ8866 datasheet rev 04b, Leo Zhang's PianoBacklight/Ktz8866.h):
//   - 0x01 is read-only DEVICE_ID ((id & 0xf8) == 0x20); NEVER written.
//   - Only 0x04 (BL_BRT_LSB), 0x05 (BL_BRT_MSB), and 0x08 (BL_EN) are ever written.
//   - 0x08 bit 7 (SOFTWARE_RESET) is NEVER set; bits 5:0 (active current sinks) are preserved as read (or kSinks).
//   - 0x09..0x0e (LCD bias VSP/VSN supplies) and 0x02/0x03/0x11/0x15 are NEVER touched.
#pragma once

#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

namespace pianobacklight {

constexpr uint8_t kRegId     = 0x01u;
constexpr uint8_t kRegBrtLsb = 0x04u;
constexpr uint8_t kRegBrtMsb = 0x05u;
constexpr uint8_t kRegEn     = 0x08u;
constexpr uint8_t kRegRamp   = 0x14u;

constexpr uint8_t kEnSoftReset = 0x80u;
constexpr uint8_t kEnBacklight = 0x40u;
constexpr uint8_t kEnSinksMask = 0x3fu;
constexpr unsigned kMaxCode    = 2047u;

inline bool idIsKtz8866(uint8_t id) { return (id & 0xf8u) == 0x20u; }

inline uint8_t safeEnableByte(uint8_t foundSinks, uint8_t defaultSinks, bool on)
{
    const uint8_t sinks = (foundSinks & kEnSinksMask) ? (foundSinks & kEnSinksMask) : (defaultSinks & kEnSinksMask);
    return uint8_t(sinks | (on ? kEnBacklight : 0u));
}

struct LampState {
    unsigned code = 0;
    uint8_t id = 0;
    uint8_t sinks = 0;  // BL_EN (0x08): bit 6 = BL_EN, bits 5:0 = sink enables

    bool validId() const { return idIsKtz8866(id); }
    bool on() const { return (sinks & kEnBacklight) != 0u && (sinks & kEnSinksMask) != 0u && code != 0u; }
    bool fullyOff() const { return code == 0u && (sinks & kEnBacklight) == 0u; }
};

// Only display power can extinguish the lamps. Zero nits selects the first visible point.
template <class Point>
inline unsigned nearestLevel(const Point *kPanel, unsigned kMinLevel, unsigned kLastLevel, uint32_t value, bool byCode) {
    unsigned first = kMinLevel, last = kLastLevel;
    auto at = [byCode, kPanel](unsigned n) -> uint32_t { return byCode ? kPanel[n].code : kPanel[n].nits; };
    if (value <= at(first)) return first;
    if (value >= at(last)) return last;
    while (last - first > 1) {
        unsigned mid = (first + last) / 2;
        if (at(mid) < value) first = mid;
        else last = mid;
    }
    return value - at(first) <= at(last) - value ? first : last;
}

struct PolicyState {
    bool ready = false;
    bool displayPower = false;
    bool systemAwake = true;
    unsigned target = 0;
    uint64_t seq = 0;
    uint64_t appliedSeq = 0;
    bool appliedOk = false;
    uint32_t sleepSeq = 0;

    bool wantOn() const { return ready && systemAwake && displayPower && target != 0u; }
    unsigned wantCode() const { return wantOn() ? target : 0u; }

    // Records a brightness or display-power request and reports whether the lamps need a new I2C sync.
    // Unchanged effective hardware targets are coalesced when already applied cleanly or already in flight,
    // so CoreBrightness 16.16 micro-ramps that round to the same 11-bit KTZ8866 code do not spin bit-banged I2C.
    bool updateRequest(bool powerRequest, unsigned code, bool powerOn, bool forceSync = false) {
        const bool prevOn = wantOn();
        const unsigned prevCode = wantCode();
        if (powerRequest) displayPower = powerOn;
        else target = code;
        const bool nextOn = wantOn();
        const unsigned nextCode = wantCode();
        if (!forceSync && nextOn == prevOn && nextCode == prevCode && (seq != appliedSeq || appliedOk)) {
            return false;
        }
        ++seq;
        return true;
    }
};

template <class Io>
inline bool readLampState(Io &io, unsigned i, LampState &s)
{
    uint8_t lo = 0, hi = 0;
    if (!io.read(i, kRegId, s.id) || !io.read(i, kRegEn, s.sinks) ||
        !io.read(i, kRegBrtLsb, lo) || !io.read(i, kRegBrtMsb, hi)) {
        return false;
    }
    s.code = (unsigned(hi) << 3) | (lo & 7u);
    return true;
}

template <class Io, class SleepMs>
inline bool applyLamps(Io &io, SleepMs &&sleepMs, unsigned code, bool on, uint8_t defaultSinks, LampState out[2])
{
    // The caller may keep io alive after releasing hwLock or publishing the service.
    struct Burst {
        Io &io;
        ~Burst() { io.finishBurst(); }
    } burst{io};
    if (code > kMaxCode) code = kMaxCode;
    LampState initial[2]{};
    if (!readLampState(io, 0u, initial[0]) || !readLampState(io, 1u, initial[1])) {
        return false;
    }
    if (!initial[0].validId() || !initial[1].validId()) {
        return false;
    }

    const unsigned actual = on ? code : 0u;
    bool ok = true;

    if (!on) {
        // Off order: clear BL_EN first (preserving sinks, bit 7 always 0), wait ramp, then zero code.
        bool anyTurningOff = false;
        for (unsigned i = 0; i < 2; ++i) {
            if (initial[i].sinks & kEnBacklight) {
                anyTurningOff = true;
                const uint8_t en = safeEnableByte(initial[i].sinks, defaultSinks, false);
                if (!io.write(i, kRegEn, en)) ok = false;
            }
        }
        if (!ok) return false;
        if (anyTurningOff) sleepMs(10u);
        for (unsigned i = 0; i < 2; ++i) {
            if (initial[i].code != 0u || anyTurningOff) {
                if (!io.write(i, kRegBrtLsb, 0u) || !io.write(i, kRegBrtMsb, 0u)) ok = false;
            }
        }
        if (!ok) return false;
    } else {
        // On / brightness update order: write LSB then MSB (MSB latches 11-bit code), then ensure BL_EN set.
        for (unsigned i = 0; i < 2; ++i) {
            const bool needEnable = (initial[i].sinks & kEnBacklight) == 0u || (initial[i].sinks & kEnSinksMask) == 0u;
            if (needEnable || initial[i].code != actual) {
                if (!io.write(i, kRegBrtLsb, uint8_t(actual & 7u)) ||
                    !io.write(i, kRegBrtMsb, uint8_t(actual >> 3))) {
                    ok = false;
                }
            }
        }
        if (!ok) return false;
        for (unsigned i = 0; i < 2; ++i) {
            const bool needEnable = (initial[i].sinks & kEnBacklight) == 0u || (initial[i].sinks & kEnSinksMask) == 0u;
            if (needEnable) {
                const uint8_t en = safeEnableByte(initial[i].sinks, defaultSinks, true);
                if (!io.write(i, kRegEn, en)) ok = false;
            }
        }
        if (!ok) return false;
    }

    bool complete = ok;
    for (unsigned i = 0; i < 2; ++i) {
        if (!readLampState(io, i, out[i])) {
            complete = false;
            continue;
        }
        const uint8_t expectedEn = (!on && (initial[i].sinks & kEnBacklight) == 0u)
            ? initial[i].sinks
            : safeEnableByte(initial[i].sinks, defaultSinks, on);
        if (!out[i].validId() || out[i].code != actual || out[i].sinks != expectedEn) {
            complete = false;
        }
    }
    return complete;
}

template <class Io, class SleepMs, class NextDesired, class OnApplied>
inline bool syncLamps(Io &io, SleepMs &&sleepMs, uint8_t defaultSinks, NextDesired &&nextDesired,
                      OnApplied &&onApplied, LampState readback[2], unsigned maxRetries = 2u)
{
    bool lastOk = false;
    for (;;) {
        bool ready = false, on = false;
        unsigned code = 0;
        uint64_t seq = 0;
        nextDesired(ready, code, on, seq);
        if (!ready) return false;

        bool done = false;
        for (unsigned attempt = 0u; attempt <= maxRetries; ++attempt) {
            done = applyLamps(io, sleepMs, code, on, defaultSinks, readback);
            if (done) break;
            bool r2 = false, on2 = false;
            unsigned c2 = 0;
            uint64_t seq2 = 0;
            nextDesired(r2, c2, on2, seq2);
            if (!r2 || seq2 != seq) break;
        }
        onApplied(seq, done, code, on, readback);
        lastOk = done;

        bool rNext = false, onNext = false;
        unsigned cNext = 0;
        uint64_t seqNext = 0;
        nextDesired(rNext, cNext, onNext, seqNext);
        if (!rNext || seqNext == seq) break;
    }
    return lastOk;
}

inline void formatSleepLine(char *buf, size_t cap, uint32_t sleepSeq, bool readOk, const LampState s[2])
{
    if (!buf || !cap) return;
    const bool off = readOk && s[0].fullyOff() && s[1].fullyOff();
    snprintf(buf, cap,
             "PianoBacklight: sleep #%u: KTZ8866 lamps %s (code %u/%u, id 0x%x/0x%x, en 0x%x/0x%x)",
             sleepSeq, off ? "off" : "ON",
             s[0].code, s[1].code,
             unsigned(s[0].id), unsigned(s[1].id),
             unsigned(s[0].sinks), unsigned(s[1].sinks));
}

}  // namespace pianobacklight
