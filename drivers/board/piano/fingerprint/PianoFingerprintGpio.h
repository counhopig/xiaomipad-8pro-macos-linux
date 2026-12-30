// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprintGpio.h
#pragma once

#include <Sm8750Irq.h>
#include <string.h>

namespace pianofp {
namespace {

using namespace sm8750irq::tlmm;
constexpr unsigned kResetGpio = 73, kIrqGpio = 85;
constexpr uint64_t kResetPa = kBase + kResetGpio * kStride;
constexpr uint64_t kIrqPa = kBase + kIrqGpio * kStride;
static_assert(kResetPa == 0x0f149000 && kIrqPa == 0x0f155000);
static_assert(!reserved(kResetGpio) && !reserved(kIrqGpio));

constexpr uint32_t kOutputEnable = 1u << 9, kOutputHigh = 1u << 1;
constexpr uint32_t kGpioConfigMask = 0x3ff, kPullDown = 1;
constexpr uint32_t kSupplyMillivolts = 3300, kSupplyMode = 3;

inline bool bootSeparator(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

inline unsigned fingerprintBootMode(const char *args) {
    constexpr char key[] = "piano-fp";
    bool enabled = false;
    while (args && *args) {
        while (bootSeparator(*args)) ++args;
        const char *end = args;
        while (*end && !bootSeparator(*end)) ++end;
        const size_t n = size_t(end - args);
        if (n >= sizeof(key) - 1 && !memcmp(args, key, sizeof(key) - 1) &&
            (n == sizeof(key) - 1 || args[sizeof(key) - 1] == '=')) {
            if (enabled || n != sizeof(key) + 1 || end[-1] != '1') return 0;
            enabled = true;
        }
        args = end;
    }
    return enabled;
}

template<class Start> bool startEnabled(const char *args, Start start) {
    return fingerprintBootMode(args) == 1 && start();
}

// IOUserClient.cpp:1500-1508 checks token.val[0] (effective uid) for
// kIOClientPrivilegeAdministrator. Recheck it on every use of the port.
template<class Task, class Check> bool rootCaller(Task owner, Task caller, Check isRoot) {
    return owner && owner == caller && isRoot(caller);
}

// The backend supplies ordered MMIO reads/writes and a thread-context delay.
struct GoodixPins {
    uint32_t count = 0, level = 0;
    bool armed = false;

    template<class Io> void reset(Io &io, bool release) {
        const uint32_t old = io.readReset(kIo);
        io.writeReset(kIo, (old & ~kOutputHigh) | (release ? kOutputHigh : 0));
    }

    template<class Io> void disarm(Io &io) {
        io.writeIrq(kIntrCfg, io.readIrq(kIntrCfg) & ~kCfgEnable);
        io.writeIrq(kIntrStatus, 0);
        armed = false;
    }

    template<class Io> void configure(Io &io) {
        // Set the output latch low before switching GPIO73 to output.
        reset(io, false);
        io.writeReset(kCtl, (io.readReset(kCtl) & ~kGpioConfigMask) | kOutputEnable);
        io.writeIrq(kCtl, (io.readIrq(kCtl) & ~kGpioConfigMask) | kPullDown);
        io.writeIrq(kIntrCfg, intrCfg(io.readIrq(kIntrCfg), Trigger::rising, false));
        disarm(io);
        level = io.readIrq(kIo) & 1u;
    }

    template<class Io> void pulse(Io &io) {
        disarm(io);
        io.sleepMs(1);
        reset(io, false);
        io.sleepMs(10);
        reset(io, true);
        io.sleepMs(10);
    }

    template<class Io> void rearm(Io &io) {
        io.writeIrq(kIntrStatus, 0);
        // Raw status latches while masked. Keep the shared TLMM SPI quiet.
        io.writeIrq(kIntrCfg, intrCfg(io.readIrq(kIntrCfg), Trigger::rising, false));
        level = io.readIrq(kIo) & 1u;
        armed = true;
    }

    template<class Io> bool sample(Io &io) {
        const uint32_t previous = level;
        level = io.readIrq(kIo) & 1u;
        if (!armed || (!(io.readIrq(kIntrStatus) & 1u) && (previous || !level))) return false;
        disarm(io);
        ++count;
        return true;
    }
};

} // namespace
} // namespace pianofp
