// SPDX-License-Identifier: BSD-2-Clause-Patent
// Thermal zones and cooling devices as Linux runs them (linux-sm8750 e87020348141, piano-v1.0.2): trip lists
// (thermal_core.c thermal_zone_handle_trips), passive polling (monitor_thermal_zone), step_wise (gov_step_wise.c),
// deepest instance wins (thermal_helpers.c __thermal_cdev_update). Cooling state n is n levels below the fastest.
#pragma once

#include <stdint.h>
#include "PianoThermalBoard.h"
#include "Scmi.h"

namespace sm8750thermal::envelope {

// NSProcessInfoThermalState order. Fair: a cooling device is below its fastest level. Serious: a hot trip is reached,
// or a device is at its slowest level with a passive trip still reached. Critical: a critical trip, halting.
enum class Stage : uint8_t { Nominal = 0, Fair = 1, Serious = 2, Critical = 3 };

enum Cdev : uint8_t { kCpu0, kCpu1, kGpu, kCdevs };
constexpr int kNoTarget = -1;   // THERMAL_NO_TARGET
enum class Trend : uint8_t { stable, raising, dropping };

struct TripState {
    bool reached = false;
    int threshold(const piano::Trip &t) const { return reached ? t.milliC - t.hystMilliC : t.milliC; }
    bool crosses(const piano::Trip &t, int milliC) const { return reached ? milliC < threshold(t) : milliC >= t.milliC; }
};

// struct thermal_instance; THERMAL_NO_LIMIT bounds are 0 and the device's maximum state.
struct Instance {
    uint8_t cdev = kCdevs;
    uint8_t lower = 0;
    uint8_t upper = UINT8_MAX;   // Unbounded hardware trips use the full device range.
    int target = kNoTarget;
    bool initialized = false;
};

constexpr int clampState(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// gov_step_wise.c get_target_state.
inline int stepWiseTarget(const Instance &in, unsigned cur, unsigned maxState, Trend trend, bool throttle)
{
    const int upper = int(maxState), lower = in.lower < maxState ? int(in.lower) : upper;
    if (!in.initialized) return throttle ? clampState(int(cur) + 1, lower, upper) : kNoTarget;
    if (throttle) {
        if (trend == Trend::raising) return clampState(int(cur) + 1, lower, upper);
        if (trend == Trend::dropping) return clampState(int(cur) - 1, lower + 1 < upper ? lower + 1 : upper, upper);
    } else if (trend == Trend::dropping) {
        return kNoTarget;
    }
    return in.target;
}

struct Zone {
    static constexpr unsigned kMaxPassive = 2, kMaxInstances = 3;
    piano::Trip passive[kMaxPassive]{};
    Instance instances[kMaxPassive][kMaxInstances]{};
    unsigned passiveCount = 0;
    piano::Trip hot{};
    bool hasHot = false;
    uint32_t pollMs = 0;   // polling-delay-passive

    TripState passiveState[kMaxPassive]{}, hotState{};
    bool seen = false;
    int temperature = 0, lastTemperature = 0;
    uint64_t nextPollMs = 0;

    bool needsPoll() const
    {
        for (unsigned i = 0; i < passiveCount; ++i) {
            if (passiveState[i].reached) return true;
            // Finish unwinding a bounded vote even after its trip clears.
            for (const Instance &in : instances[i])
                if (in.upper != UINT8_MAX && in.target > 0) return true;
        }
        return false;
    }
    bool crossing(int milliC) const
    {
        for (unsigned i = 0; i < passiveCount; ++i)
            if (passiveState[i].crosses(passive[i], milliC)) return true;
        // Only CPU zones have a bounded second vote. A skipped read cannot
        // have relaxed that vote, so the last evaluated temperature suffices.
        if (passiveCount == 2 && instances[1][0].upper != UINT8_MAX &&
            temperature < piano::cpuSoftFastMilliC && milliC >= piano::cpuSoftFastMilliC) return true;
        return hasHot && hotState.crosses(hot, milliC);
    }
};

struct CoolingDevice {
    unsigned maxState = 0, state = 0;
};

class Zones {
public:
    static constexpr unsigned kTsensSensors = 16;
    Zone tsens[4][kTsensSensors]{};
    Zone xo{};
    CoolingDevice cdev[kCdevs]{};

    Zones()
    {
        for (unsigned c = 0; c < 4; ++c) {
            for (unsigned s = 0; s < piano::tsens[c].count && s < kTsensSensors; ++s) {
                Zone &z = tsens[c][s];
                const bool passive = s >= 1 && s <= piano::tsens[c].passiveLast;
                if (passive && c < 2) {
                    bindPassive(z, piano::cpuPassive, c == 0 ? kCpu0 : kCpu1);
                    bindPassive(z, piano::cpuSoftPassive, c == 0 ? kCpu0 : kCpu1);
                    z.instances[1][0].upper = 0;   // Enabled once the SCMI table is known.
                    z.pollMs = piano::cpuPollMs;
                } else if (passive && c == 2) {
                    bindPassive(z, piano::gpuPassive, kGpu);
                    z.pollMs = piano::gpuPollMs;
                }
                // gpuss0-7 have no hot trip.
                if (!(passive && c == 2)) {
                    z.hot = piano::tsensHot;
                    z.hasHot = true;
                }
            }
        }
        bindPassive(xo, piano::xoPassive0, kCpu0, kCpu1, kGpu);
        xo.instances[0][2].lower = piano::xoGpuLowerState;
        bindPassive(xo, piano::xoPassive1, kCpu0, kCpu1);
        xo.hot = piano::xoHot;
        xo.hasHot = true;
        xo.pollMs = piano::xoPollMs;
    }

    // Evaluates the zone on a trip crossing (the threshold interrupt) or when its passive poll is due. A sensor without
    // a reading is not sampled and keeps its state, as thermal_zone_recheck does.
    bool sample(Zone &zone, int milliC, uint64_t nowMs)
    {
        const bool polled = zone.needsPoll() && nowMs >= zone.nextPollMs;
        if (zone.seen && !polled && !zone.crossing(milliC)) return false;
        zone.lastTemperature = zone.seen ? zone.temperature : INT32_MIN;   // THERMAL_TEMP_INIT
        zone.temperature = milliC;
        zone.seen = true;
        for (unsigned i = 0; i < zone.passiveCount; ++i) cross(zone.passiveState[i], zone.passive[i], milliC);
        if (zone.hasHot) cross(zone.hotState, zone.hot, milliC);
        const Trend trend = milliC > zone.lastTemperature ? Trend::raising
                          : milliC < zone.lastTemperature ? Trend::dropping : Trend::stable;
        for (unsigned i = 0; i < zone.passiveCount; ++i) {
            const bool throttle = milliC >= zone.passiveState[i].threshold(zone.passive[i]);
            for (Instance &in : zone.instances[i]) {
                if (in.cdev >= kCdevs) continue;
                const CoolingDevice &d = cdev[in.cdev];
                // Advance each soft vote independently. Several sensors can cross in one poll,
                // and neither a sibling nor a deeper hardware vote should accelerate the ramp.
                if (in.upper != UINT8_MAX) {
                    const unsigned cur = in.target > 0 ? unsigned(in.target) : 0;
                    if (milliC >= piano::cpuSoftFastMilliC)
                        in.target = in.upper;
                    else if (!throttle)
                        in.target = cur > 1 ? int(cur) - 1 : kNoTarget;
                    else
                        in.target = stepWiseTarget(in, cur, in.upper, trend, throttle);
                } else {
                    in.target = stepWiseTarget(in, d.state, d.maxState, trend, throttle);
                }
                in.initialized = true;
            }
        }
        for (unsigned d = 0; d < kCdevs; ++d) update(d);
        if (zone.needsPoll())
            zone.nextPollMs = polled && zone.nextPollMs + zone.pollMs > nowMs ? zone.nextPollMs + zone.pollMs
                                                                              : nowMs + zone.pollMs;
        return true;
    }

    void setCpuLevels(unsigned d, const scmi::Domain &dom, uint32_t kneeKhz)
    {
        if (d >= kGpu || !dom.count) return;
        const unsigned top = dom.count - 1;
        const unsigned knee = scmi::slowestAtLeast(dom, kneeKhz);
        // Reserve the slowest OPP for hardware trips even on a truncated table.
        const unsigned floor = knee ? knee : 1;
        for (unsigned s = 1; s <= piano::tsens[d].passiveLast; ++s)
            tsens[d][s].instances[1][0].upper = uint8_t(top > floor ? top - floor : 0);
        setMaxState(d, top);
    }

    void setMaxState(unsigned d, unsigned maxState)
    {
        if (cdev[d].maxState == maxState) return;
        cdev[d].maxState = maxState;
        update(d);
    }

    Stage stage() const
    {
        bool limited = false;
        for (unsigned d = 0; d < kCdevs; ++d) {
            if (!cdev[d].state) continue;
            limited = true;
            if (cdev[d].state >= cdev[d].maxState && passiveReached(d)) return Stage::Serious;
        }
        for (const auto &controller : tsens)
            for (const Zone &z : controller)
                if (z.hotState.reached) return Stage::Serious;
        if (xo.hotState.reached) return Stage::Serious;
        return limited ? Stage::Fair : Stage::Nominal;
    }

private:
    static void bindPassive(Zone &z, const piano::Trip &trip, Cdev a, Cdev b = kCdevs, Cdev c = kCdevs)
    {
        const unsigned i = z.passiveCount++;
        z.passive[i] = trip;
        z.instances[i][0].cdev = a;
        z.instances[i][1].cdev = b;
        z.instances[i][2].cdev = c;
    }

    static void cross(TripState &st, const piano::Trip &t, int milliC)
    {
        if (st.crosses(t, milliC)) st.reached = !st.reached;
    }

    template <typename F> void forEachZone(F f) const
    {
        for (const auto &controller : tsens)
            for (const Zone &z : controller) f(z);
        f(xo);
    }

    void update(unsigned d)
    {
        int target = 0;
        forEachZone([&](const Zone &z) {
            for (unsigned i = 0; i < z.passiveCount; ++i)
                for (const Instance &in : z.instances[i])
                    if (in.cdev == d && in.target > target) target = in.target;
        });
        cdev[d].state = unsigned(target) > cdev[d].maxState ? cdev[d].maxState : unsigned(target);
    }

    bool passiveReached(unsigned d) const
    {
        bool reached = false;
        forEachZone([&](const Zone &z) {
            for (unsigned i = 0; i < z.passiveCount; ++i)
                for (const Instance &in : z.instances[i])
                    if (in.cdev == d && z.passiveState[i].reached) reached = true;
        });
        return reached;
    }
};

inline unsigned cpuCeilingLevel(const scmi::Domain &dom, unsigned state)
{
    if (!dom.count) return 0;
    return state >= dom.count ? 0 : dom.count - 1 - state;
}

// levels: the GPU driver's levels for the fused bin, lowest first (piano_gpu_levels_khz). 0 clears the thermal slot.
inline uint32_t gpuCeilingKhz(const uint32_t *levels, unsigned n, unsigned state)
{
    if (!state || !n) return 0;
    return levels[state >= n ? 0 : n - 1 - state];
}

struct GpuVote {
    unsigned acceptedKhz = 0;  // Last accepted thermal slot request, before OPP rounding.

    template <typename Vote, typename ParkIfAbove>
    void update(unsigned cap, unsigned required, Vote vote, ParkIfAbove parkIfAbove)
    {
        if (cap == acceptedKhz) return;
        if (vote(cap)) acceptedKhz = cap;
        else if (required) parkIfAbove(required);
        // Leave failed votes pending on the existing poll. A pre-registration
        // park can be a no-op; a live DCVS park lasts for the boot.
    }
};

// Dynamic CPU-driven host DDR floor policy (Sm8750Thermal 100 ms poll -> Sm8750Gpu "sm8750-ddr-floor").
// Levels match SM8750_GPU_DDR_KBPS indices 8..10 so pure CPU memory-bound workloads escape idle_ddr_level=5
// (6,671,875 kBps) while idle desktop stays strictly at 0 (falling back to L5).
constexpr uint32_t kCpuDdrL8Kbps = 12449218u;   // 12.45 GB/s
constexpr uint32_t kCpuDdrL9Kbps = 14398437u;   // 14.40 GB/s
constexpr uint32_t kCpuDdrL10Kbps = 16500000u;  // 16.50 GB/s
constexpr uint32_t kCpuDdrPerfHighKhz = 2400000u;
constexpr uint32_t kCpuDdrPerfSoloKhz = 2745600u;
constexpr uint32_t kCpuDdrPrimeHighKhz = 2500000u;
constexpr uint32_t kCpuDdrPrimePeakKhz = 3321600u;

inline uint32_t cpuDdrRawTarget(uint32_t perfKhz, uint32_t primeKhz)
{
    if (primeKhz >= kCpuDdrPrimePeakKhz && perfKhz >= kCpuDdrPerfHighKhz) return kCpuDdrL10Kbps;
    if (primeKhz >= kCpuDdrPrimePeakKhz ||
        (primeKhz >= kCpuDdrPrimeHighKhz && perfKhz >= kCpuDdrPerfHighKhz)) return kCpuDdrL9Kbps;
    if (primeKhz >= kCpuDdrPrimeHighKhz || perfKhz >= kCpuDdrPerfSoloKhz) return kCpuDdrL8Kbps;
    return 0u;
}

// Asymmetric hysteresis: 1 high poll tick raises immediately (within 100 ms), 3 consecutive lower ticks
// (300 ms) are required before stepping down to the highest demand seen in that window (or 0).
// Any suppression condition (Low Power Mode, Serious/Critical thermal stage, display off) withdraws to 0 immediately.
struct CpuDdrVoter {
    static constexpr unsigned kDownTicks = 3u;
    uint32_t activeKbps = 0;
    uint32_t downPeakKbps = 0;
    unsigned downTicks = 0;

    uint32_t step(uint32_t perfKhz, uint32_t primeKhz, bool suppress)
    {
        if (suppress) {
            activeKbps = 0;
            downPeakKbps = 0;
            downTicks = 0;
            return 0u;
        }
        const uint32_t raw = cpuDdrRawTarget(perfKhz, primeKhz);
        if (raw >= activeKbps) {
            activeKbps = raw;
            downPeakKbps = 0;
            downTicks = 0;
            return activeKbps;
        }
        if (downTicks == 0 || raw > downPeakKbps) downPeakKbps = raw;
        if (++downTicks >= kDownTicks) {
            activeKbps = downPeakKbps;
            downPeakKbps = 0;
            downTicks = 0;
        }
        return activeKbps;
    }
};

struct CpuDdrVote {
    uint32_t acceptedKbps = 0;

    template <typename Vote>
    void update(uint32_t targetKbps, Vote vote)
    {
        if (targetKbps == acceptedKbps) return;
        if (vote(targetKbps)) acceptedKbps = targetKbps;
    }
};

// Thermal_Level_Warning. Only Warning (100) and Trap (110) act: IOPMrootDomain sets thermalWarningState, powerd creates
// /private/var/run/thermal/.thermalpressure, ThermalTrap shows its warning and sleeps the system or traps the screen.
// Linux takes no action before the critical trip, which halts here, so neither is sent.
constexpr uint32_t iopmThermalWarningLevel(Stage s)
{
    switch (s) {
    case Stage::Nominal:
        return 0u;
    case Stage::Fair:
    case Stage::Serious:
        return 5u;
    case Stage::Critical:
        return 10u;
    }
    return 0u;
}

// kIOPMCPUPowerLimitProcessorSpeedKey, percent of the fastest level.
constexpr uint32_t cpuSpeedLimitPercent(uint32_t ceilingKhz, uint32_t maxKhz)
{
    if (!maxKhz || ceilingKhz >= maxKhz) return 100u;
    const uint32_t pct = uint32_t((uint64_t(ceilingKhz) * 100u + maxKhz / 2u) / maxKhz);
    return pct ? pct : 1u;
}

}  // namespace sm8750thermal::envelope
