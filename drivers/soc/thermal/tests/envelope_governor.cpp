// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../../../board/piano/keyboard/HidDescriptors.h"
#include "../../../board/piano/touch/MtHid.h"
#include "../../../board/piano/touch/TouchScreenHid.h"
#include "Governor.h"
#include "ThermalEnvelope.h"

#include <chrono>
#include <initializer_list>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <mutex>

#define CHECK(cond)                                                                                    \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                       \
            std::abort();                                                                              \
        }                                                                                              \
    } while (0)

namespace {

using namespace sm8750thermal;
using namespace sm8750thermal::envelope;

constexpr uint32_t kPerfOpps[16] = {
    384000,  556800,  748800,  960000,  1152000, 1363200, 1555200, 1785600,
    1996800, 2227200, 2400000, 2745600, 2918400, 3072000, 3321600, 3532800,
};
constexpr uint32_t kPrimeOpps[16] = {
    1017600, 1209600, 1401600, 1689600, 1958400, 2246400, 2438400, 2649600,
    2745600, 2841600, 3072000, 3321600, 3532800, 3801600, 4089600, 4320000,
};

scmi::Domain makeDomain(const uint32_t (&table)[16])
{
    scmi::Domain d{};
    d.count = 16;
    d.canSet = true;
    for (unsigned i = 0; i < 16; ++i) {
        d.levels[i].khz = table[i];
        d.levels[i].key = i;
        d.levels[i].latencyUs = 30;
    }
    return d;
}

// What piano_gpu_levels_khz returns for this board's bin 2, and with the top at 342 MHz (no ACD).
constexpr uint32_t kBin2[14] = {160000, 222000, 342000, 389000, 443000, 525000, 607000,
                                660000, 734000, 832000, 900000, 967000, 1050000, 1100000};
constexpr unsigned kBin2NoAcd = 3;

// Zones with this board's level counts: 16 CPU levels per cluster, 14 GPU levels.
Zones boardZones()
{
    Zones z;
    z.setCpuLevels(kCpu0, makeDomain(kPerfOpps), governor::inputBoostTargetKhz(0));
    z.setCpuLevels(kCpu1, makeDomain(kPrimeOpps), governor::inputBoostTargetKhz(1));
    z.setMaxState(kGpu, 13);
    return z;
}

// Every passive zone of a CPU cluster at one temperature.
void sampleCluster(Zones &z, unsigned cluster, int milliC, uint64_t ms)
{
    for (unsigned s = 1; s <= piano::tsens[cluster].passiveLast; ++s) z.sample(z.tsens[cluster][s], milliC, ms);
}

void testBootAndSoftCeilings()
{
    using namespace governor;
    CHECK(kBootCapSec == 90 && bootSeconds(-1) == 90 && bootSeconds(INT32_MAX) == 180);
    CHECK(parseBootSeconds([](const char *, void *, int) { return false; }) == 90);
    // Model bootargs.c getval's G suffix and argnumcpy's width-dependent store.
    auto parsed = [](int64_t value) {
        return parseBootSeconds([value](const char *name, void *out, int size) {
            CHECK(std::strcmp(name, "sm8750-boot-cap-sec") == 0);
            if (size == 4) {
                const int32_t narrow = static_cast<int32_t>(value);
                std::memcpy(out, &narrow, sizeof(narrow));
            } else {
                CHECK(size == 8);
                std::memcpy(out, &value, sizeof(value));
            }
            return true;
        });
    };
    CHECK(parsed(4294967296LL) == 180 && parsed(4294967297LL) == 180);
    CHECK(parsed(4LL * 1024 * 1024 * 1024) == 180); // 4G
    CHECK(parsed(-4294967296LL) == 90 && parsed(-1) == 90);
    CHECK(parsed(INT64_MIN) == 90 && parsed(INT64_MAX) == 180);
    CHECK(parsed(0) == 0 && parsed(90) == 90 && parsed(179) == 179);
    CHECK(parsed(180) == 180 && parsed(181) == 180);
    CHECK(!bootCapActive(0, 0) && bootCapActive(999, 1) && !bootCapActive(1000, 1));
    for (unsigned d : {0u, 1u}) {
        const auto dom = makeDomain(d ? kPrimeOpps : kPerfOpps);
        const uint32_t max = dom.levels[15].khz, knee = d ? 2438400 : 2400000;
        const unsigned bound = d ? 9 : 5;
        Zones z = boardZones();
        Tracker tr;
        tr.halfLife = 32;
        ThreadLoad worker{};
        tr.contextSwitch(0, 1, nullptr, &worker);
        SchedutilDomain ds;
        uint32_t reg = ds.nextLevel = 15;   // Firmware left the domain at turbo.
        const scmi::FastChannel fc{&reg};
        auto poll = [&](uint64_t ms, int seconds = kBootCapSec) {
            const auto cap = effectiveCapKhz(0, false, bootCapActive(ms, seconds) ? inputBoostTargetKhz(d) : 0);
            ds.maxLevel = cpuCeiling(dom, 2, 15, 0, cap, cpuCeilingLevel(dom, z.cdev[d].state), false);
            const auto demand = tr.domainDemandKhz(1, ms, max, max, 0, d);
            CHECK(demand == max);
            ds.commitFast(fc, dom, scmi::slowestAtLeast(dom, demand), [=] { return ms; });
            CHECK(reg == ds.nextLevel && reg == ds.maxLevel);
            return dom.levels[reg].khz;
        };
        CHECK(poll(10000) == knee && ds.lastUpdate == 10000);
        sampleCluster(z, d, 95000, 10000);
        CHECK(z.cdev[d].state == bound && poll(10000) == knee && z.stage() == Stage::Fair);
        for (unsigned i = 1; i <= bound; ++i) sampleCluster(z, d, 81900, 10000 + 250 * i);
        for (uint64_t ms : {60000, 85000}) {
            CHECK(poll(ms, 45) == max);
            CHECK(poll(ms) == knee && z.stage() == Stage::Nominal);
        }
        CHECK(poll(89999) == knee && poll(90000) == max && poll(90001) == max);
        CHECK(poll(90002, 180) == knee && poll(90003, 0) == max);
        CHECK(effectiveCapKhz(1785600, true, knee) == 1785600);
        CHECK(effectiveCapKhz(3072000, false, knee) == knee);
        CHECK(effectiveCapKhz(0, true, knee) == 2400000);
        CHECK(cpuCeiling(dom, 0, 2, 0, knee, 15, false) == 2);
        CHECK(cpuCeiling(dom, 1, 15, dom.levels[3].khz, knee, 15, false) == 3);
        CHECK(cpuCeiling(dom, 2, 15, 0, knee, 1, false) == 1);

        uint64_t ms = 90250;
        Zone &sensor = z.tsens[d][1];
        CHECK(z.sample(sensor, 95000, ms));
        CHECK(z.cdev[d].state == bound && poll(ms) == knee && z.stage() == Stage::Fair);
        CHECK(cpuSpeedLimitPercent(knee, max) == (d ? 56u : 68u));
        for (unsigned state = bound; state > 0; --state) {
            CHECK(z.sample(sensor, 81900, ms += 250));
            CHECK(!sensor.passiveState[1].reached && z.cdev[d].state == state - 1);
            CHECK(poll(ms) == dom.levels[16 - state].khz);
            CHECK(!z.sample(sensor, 81900, ms + 249));
        }
        CHECK(z.stage() == Stage::Nominal && poll(ms) == max);

        sampleCluster(z, d, 90000, ms += 250);
        CHECK(z.cdev[d].state == 1);
        sampleCluster(z, d, 91000, ms += 250);
        CHECK(z.cdev[d].state == 2 && poll(ms) == dom.levels[13].khz);
        sampleCluster(z, d, 93900, ms += 250);
        CHECK(z.cdev[d].state == 3);
        sampleCluster(z, d, 94000, ms + 249);
        CHECK(z.cdev[d].state == bound && poll(ms + 249) == knee);
        for (int t : {94000, 103900, 117900, 95000}) {
            sampleCluster(z, d, t, ms += 250);
            CHECK(z.cdev[d].state == bound && poll(ms) == knee);
            CHECK(z.cdev[1 - d].state == 0 && z.stage() == Stage::Fair);
        }
        sampleCluster(z, d, 82000, ms += 250);
        CHECK(sensor.passiveState[1].reached && z.cdev[d].state == bound - 1);
        for (unsigned i = 1; i < bound; ++i) sampleCluster(z, d, 81900, ms += 250);
        CHECK(!z.cdev[d].state && z.stage() == Stage::Nominal && poll(ms) == max);

        // A hard trip can exhaust all levels without reaching the 120 C hot trip.
        for (int i = 0; i < 15; ++i) z.sample(z.tsens[d][1], 118000 + 100 * i, ms += 250);
        CHECK(z.cdev[d].state == 15 && z.stage() == Stage::Serious && poll(ms) == dom.levels[0].khz);
        CHECK(piano::criticalMilliC == 125000 && cpuCeiling(dom, 2, 15, 0, knee, 15, true) == 0);
    }
}

void testFastCrossingAndSleep()
{
    for (int hot : {94000, 104700, 118000, 125000}) {
        Zones z = boardZones();
        Zone &s = z.tsens[1][1];
        CHECK(z.sample(s, 91000, 0) && z.cdev[1].state == 1);
        CHECK(z.sample(s, hot, 1) && z.cdev[1].state == 9);
        CHECK(s.passiveState[0].reached == (hot >= 118000));
        CHECK(z.stage() == (hot >= 120000 ? Stage::Serious : Stage::Fair));
        CHECK(!z.sample(s, hot, 100) && !z.sample(s, hot, 200));
        CHECK(z.sample(s, hot, 300) && z.cdev[1].state == 9);
    }

    governor::Tracker tr;
    tr.base = 1;
    tr.halfLife = 32000;
    governor::ThreadLoad worker{};
    const auto demand = [&](uint64_t t) {
        return tr.domainDemandKhz(1ULL << 6, t, 1017600, 4320000, 0, 1);
    };
    tr.contextSwitch(6, 1000, nullptr, &worker, 1017600, 4320000);
    CHECK(demand(1000) == 636000);
    tr.contextSwitch(6, 1100, &worker, nullptr, 2745600, 4320000);
    CHECK(demand(1001100) == 0);
    tr.contextSwitch(6, 1001100, nullptr, &worker, 1017600, 4320000);
    // The old 50% FI seed survived one second asleep and rounded to Prime #8.
    CHECK(demand(1001100) == 0 && !worker.fiEst);
    const auto prime = makeDomain(kPrimeOpps);
    CHECK(scmi::slowestAtLeast(prime, 2700000) == 8 && scmi::slowestAtLeast(prime, demand(1001100)) == 0);
    CHECK(demand(1011100) == 4320000);
    tr.contextSwitch(6, 1011100, &worker, nullptr, 4320000, 4320000);
    const auto est = worker.fiEst;
    tr.contextSwitch(7, 1043100, nullptr, &worker, 1017600, 4320000, false, 32001);
    CHECK(est && worker.fiEst == est);
}

void testSparseSoftLevels()
{
    auto dom = makeDomain(kPerfOpps);
    dom.count = 3;
    dom.levels[1].khz = 2500000;
    dom.levels[2].khz = 3000000;
    for (unsigned knee : {200000u, 2400000u, 3200000u}) {
        Zones z;
        z.setCpuLevels(0, dom, knee);
        for (int i = 0; i < 10; ++i) sampleCluster(z, 0, 92000 + i * 100, 250 * i);
        CHECK(z.cdev[0].state == (knee > 3000000 ? 0u : 1u));
        CHECK(z.stage() == (z.cdev[0].state ? Stage::Fair : Stage::Nominal));
        sampleCluster(z, 0, 118000, 3000);
        CHECK(z.cdev[0].state == 2 && z.stage() == Stage::Serious);
    }
}

void testCpuFullSpeedBelowPassiveTrip()
{
    const scmi::Domain prime = makeDomain(kPrimeOpps);
    Zones z = boardZones();
    uint64_t ms = 0;
    // Warm up to 89.9 C, then hold for ten minutes, sampled every 100 ms as the driver does.
    for (int t = 25000; t <= 89900; t += 10, ms += 100) sampleCluster(z, 1, t, ms);
    for (unsigned i = 0; i < 6000; ++i, ms += 100) sampleCluster(z, 1, 89900, ms);
    CHECK(z.cdev[kCpu1].state == 0 && z.cdev[kCpu0].state == 0);
    CHECK(prime.levels[cpuCeilingLevel(prime, z.cdev[kCpu1].state)].khz == 4320000u);
    CHECK(z.stage() == Stage::Nominal);
    CHECK(iopmThermalWarningLevel(z.stage()) == 0u);
    CHECK(cpuSpeedLimitPercent(prime.levels[15].khz, prime.levels[15].khz) == 100u);
}

void testCpuStepsAtPassiveTrip()
{
    Zones z = boardZones();
    Zone &zone = z.tsens[0][3];
    uint64_t ms = 0;
    for (; ms < 1000; ms += 100) z.sample(zone, 89000, ms);
    CHECK(z.cdev[kCpu0].state == 0);
    // The soft knee and first hardware step are independent on a direct jump.
    int t = 118000;
    CHECK(z.sample(zone, t, ms) && z.cdev[kCpu0].state == 5);
    CHECK(zone.instances[0][0].target == 1);
    // Still rising: a step at every 250 ms of passive polling (sampled by the 100 ms poll), none in between.
    const uint64_t start = ms;
    unsigned steps = 1;
    for (ms += 100; ms <= start + 2000; ms += 100) {
        t += 50;
        const bool evaluated = z.sample(zone, t, ms);
        if (evaluated) ++steps;
        CHECK(z.cdev[kCpu0].state == steps + 4);
    }
    CHECK(steps == 1 + 8);   // 2 s of polling at 250 ms
    steps += 4;   // Initial knee at state 5 instead of state 1.
    CHECK(z.cdev[kCpu1].state == 0 && z.cdev[kGpu].state == 0);
    CHECK(z.stage() == Stage::Fair);
    // A steady temperature above the trip holds the state.
    for (unsigned i = 0; i < 50; ++i, ms += 100) z.sample(zone, t, ms);
    CHECK(z.cdev[kCpu0].state == steps);
    // Cooling inside the hysteresis band (110-118 C): step back up to the soft ceiling.
    unsigned prev = steps;
    for (t = 117000; t >= 110500; t -= 100, ms += 100) {
        z.sample(zone, t, ms);
        CHECK(z.cdev[kCpu0].state <= prev && prev - z.cdev[kCpu0].state <= 1 && z.cdev[kCpu0].state >= 5);
        prev = z.cdev[kCpu0].state;
    }
    CHECK(prev == 5);
    // Below 110 C only the independent soft trip remains.
    z.sample(zone, 109900, ms);
    CHECK(!zone.passiveState[0].reached && z.cdev[kCpu0].state == 5 && z.stage() == Stage::Fair);
    // Within the hardware band again, the bounded vote stays at the knee.
    for (unsigned i = 0; i < 50; ++i, ms += 100) z.sample(zone, 115000 + int(i), ms);
    CHECK(!zone.passiveState[0].reached && z.cdev[kCpu0].state == 5);
}

void testCpuZonesShareTheCluster()
{
    Zones z = boardZones();
    uint64_t ms = 0;
    z.sample(z.tsens[1][1], 119000, ms);
    z.sample(z.tsens[1][2], 118000, ms);
    // Each zone steps from the cluster's current state (step_wise reads the cooling device's state).
    CHECK(z.cdev[kCpu1].state == 10);
    ms += 300;
    z.sample(z.tsens[1][1], 119500, ms);
    CHECK(z.cdev[kCpu1].state == 11);
    // One zone leaves its trip; the cluster keeps the deepest state another zone holds.
    z.sample(z.tsens[1][2], 81000, ms);
    CHECK(z.cdev[kCpu1].state == 11);
    // The slowest level with a passive trip still reached is the end of the hardware's steps.
    for (unsigned i = 0; i < 100; ++i) {
        ms += 300;
        z.sample(z.tsens[1][1], 120000 + int(i), ms);
    }
    CHECK(z.cdev[kCpu1].state == 15 && z.cdev[kCpu0].state == 0);
    const scmi::Domain prime = makeDomain(kPrimeOpps);
    CHECK(cpuCeilingLevel(prime, z.cdev[kCpu1].state) == 0u);
    CHECK(cpuSpeedLimitPercent(prime.levels[0].khz, prime.levels[15].khz) == 24u);
    CHECK(z.stage() == Stage::Serious);   // also the 120 C hot trip
}

void testGpuStepsAtPassiveTrip()
{
    Zones z = boardZones();
    Zone &zone = z.tsens[2][4];
    uint64_t ms = 0;
    for (; ms < 600000; ms += 100) z.sample(zone, 104900, ms);
    CHECK(z.cdev[kGpu].state == 0 && gpuCeilingKhz(kBin2, 14, 0) == 0);
    // At 105 C and rising: a level at every TSENS read (the stock 4 ms period is shorter than the read).
    int t = 105000;
    for (unsigned i = 1; i <= 5; ++i, ms += 100, t += 100) {
        z.sample(zone, t, ms);
        CHECK(z.cdev[kGpu].state == i);
    }
    CHECK(gpuCeilingKhz(kBin2, 14, 1) == 1050000u && gpuCeilingKhz(kBin2, 14, 5) == 734000u && gpuCeilingKhz(kBin2, 14, 13) == 160000u);
    CHECK(z.cdev[kCpu0].state == 0 && z.cdev[kCpu1].state == 0);
    // A sensor without a reading leaves the zone as it is.
    const unsigned held = z.cdev[kGpu].state;
    CHECK(held == 5);
    // Dropping inside the band (100-105 C): back up a level per read, not past the first.
    for (t = 104000; t >= 100500; t -= 500, ms += 100) z.sample(zone, t, ms);
    CHECK(z.cdev[kGpu].state == 1);
    z.sample(zone, 99900, ms);
    CHECK(z.cdev[kGpu].state == 0 && z.stage() == Stage::Nominal);
    // CPU soft trimming cannot change the GPU state.
    sampleCluster(z, 0, 110000, ms);
    CHECK(z.cdev[kCpu0].state == 5 && z.cdev[kGpu].state == 0);
}

void testGpuLevels()
{
    CHECK(gpuCeilingKhz(kBin2, kBin2NoAcd, 1) == 222000u && gpuCeilingKhz(kBin2, kBin2NoAcd, 2) == 160000u);
    CHECK(gpuCeilingKhz(kBin2, kBin2NoAcd, 9) == 160000u && gpuCeilingKhz(kBin2, 0, 3) == 0);
    Zones z = boardZones();
    for (unsigned i = 0; i < 20; ++i) z.sample(z.tsens[2][1], 106000 + int(i), 100 * i);
    CHECK(z.cdev[kGpu].state == 13);
    z.setMaxState(kGpu, kBin2NoAcd - 1);
    CHECK(z.cdev[kGpu].state == 2);
}

void testXoTrips()
{
    Zones z = boardZones();
    uint64_t ms = 0;
    // The XO thermistor is read every second.
    for (; ms < 60000; ms += 1000) z.sample(z.xo, 87900, ms);
    CHECK(z.cdev[kCpu0].state == 0 && z.cdev[kGpu].state == 0);
    z.sample(z.xo, 88000, ms);
    // 88 C: both clusters a level down, the GPU to at least cooling state 5 (734 MHz on this bin).
    CHECK(z.cdev[kCpu0].state == 1 && z.cdev[kCpu1].state == 1 && z.cdev[kGpu].state == 5);
    CHECK(gpuCeilingKhz(kBin2, 14, z.cdev[kGpu].state) == 734000u);
    // Rising: the next step comes with the 5 s passive poll.
    int t = 88000;
    for (unsigned i = 0; i < 4; ++i) {
        ms += 1000;
        z.sample(z.xo, t += 100, ms);
        CHECK(z.cdev[kCpu0].state == 1);
    }
    ms += 1000;
    z.sample(z.xo, t += 100, ms);
    CHECK(z.cdev[kCpu0].state == 2 && z.cdev[kCpu1].state == 2 && z.cdev[kGpu].state == 6);
    // 90 C is a crossing: evaluated at once, both trips step from the same state.
    ms += 1000;
    z.sample(z.xo, 90000, ms);
    CHECK(z.cdev[kCpu0].state == 3 && z.cdev[kGpu].state == 7);
    CHECK(z.stage() == Stage::Fair);
    ms += 1000;
    z.sample(z.xo, 100000, ms);
    CHECK(z.stage() == Stage::Serious);
    // Below 80 C and falling: both trips are left (88 - 8, 90 - 10).
    ms += 1000;
    z.sample(z.xo, 80000, ms);
    CHECK(z.cdev[kCpu0].state >= 1);
    ms += 1000;
    z.sample(z.xo, 79900, ms);
    CHECK(z.cdev[kCpu0].state == 0 && z.cdev[kCpu1].state == 0 && z.cdev[kGpu].state == 0);
    CHECK(z.stage() == Stage::Nominal);
}

void testHotTripsReport()
{
    Zones z = boardZones();
    z.sample(z.tsens[3][2], 119900, 0);
    CHECK(z.stage() == Stage::Nominal);
    z.sample(z.tsens[3][2], 120000, 100);
    CHECK(z.stage() == Stage::Serious && z.cdev[kCpu0].state == 0);
    z.sample(z.tsens[3][2], 115100, 200);
    CHECK(z.stage() == Stage::Serious);
    z.sample(z.tsens[3][2], 114900, 300);
    CHECK(z.stage() == Stage::Nominal);

    CHECK(iopmThermalWarningLevel(Stage::Nominal) == 0u);
    CHECK(iopmThermalWarningLevel(Stage::Fair) == 5u && iopmThermalWarningLevel(Stage::Serious) == 5u);
    CHECK(iopmThermalWarningLevel(Stage::Critical) == 10u);
    // Warning (100) and Trap (110) start ThermalTrap's sleep and screen trap: never sent.
    for (Stage s : {Stage::Nominal, Stage::Fair, Stage::Serious, Stage::Critical})
        CHECK(iopmThermalWarningLevel(s) < 100u);
}

// Each branch of Linux's get_target_state (gov_step_wise.c), on a 16-level device.
void testStepWiseRules()
{
    Instance fresh, lowered;
    lowered.lower = 5;
    CHECK(stepWiseTarget(fresh, 0, 15, Trend::raising, true) == 1);
    CHECK(stepWiseTarget(fresh, 0, 15, Trend::stable, true) == 1);
    CHECK(stepWiseTarget(lowered, 0, 15, Trend::raising, true) == 5);
    CHECK(stepWiseTarget(fresh, 15, 15, Trend::raising, true) == 15);
    CHECK(stepWiseTarget(fresh, 3, 15, Trend::raising, false) == kNoTarget);
    Instance on;
    on.initialized = true;
    on.target = 4;
    CHECK(stepWiseTarget(on, 4, 15, Trend::raising, true) == 5);
    CHECK(stepWiseTarget(on, 15, 15, Trend::raising, true) == 15);
    CHECK(stepWiseTarget(on, 4, 15, Trend::dropping, true) == 3);
    CHECK(stepWiseTarget(on, 1, 15, Trend::dropping, true) == 1);
    CHECK(stepWiseTarget(on, 0, 15, Trend::dropping, true) == 1);
    CHECK(stepWiseTarget(on, 7, 15, Trend::stable, true) == 4);
    CHECK(stepWiseTarget(on, 4, 15, Trend::dropping, false) == kNoTarget);
    CHECK(stepWiseTarget(on, 4, 15, Trend::raising, false) == 4);
    CHECK(stepWiseTarget(on, 4, 15, Trend::stable, false) == 4);
    lowered.initialized = true;
    CHECK(stepWiseTarget(lowered, 6, 15, Trend::dropping, true) == 6);
    CHECK(stepWiseTarget(lowered, 9, 15, Trend::dropping, true) == 8);
    // A lower bound past the device's levels is its last level.
    CHECK(stepWiseTarget(lowered, 0, 2, Trend::raising, true) == 2);
    CHECK(stepWiseTarget(fresh, 0, 0, Trend::raising, true) == 0);
}

// The zones and their bindings, as the trees describe them.
void testZoneBindings()
{
    const Zones z;
    CHECK(z.tsens[0][0].hasHot && !z.tsens[0][0].passiveCount);        // aoss0
    CHECK(z.tsens[0][1].passiveCount == 2 && z.tsens[0][1].instances[0][0].cdev == kCpu0);
    CHECK(z.tsens[0][12].passiveCount == 2 && z.tsens[0][12].hasHot);
    CHECK(z.tsens[0][12].instances[0][1].cdev == kCdevs);
    CHECK(z.tsens[0][13].hasHot && !z.tsens[0][13].passiveCount);      // cpuss-0-0
    CHECK(z.tsens[1][1].passiveCount == 2 && z.tsens[1][1].instances[0][0].cdev == kCpu1);
    CHECK(z.tsens[1][4].passiveCount == 2 && z.tsens[1][5].passiveCount == 0);
    CHECK(z.tsens[0][1].passive[0].milliC == 118000 && z.tsens[0][1].passive[0].hystMilliC == 8000);
    CHECK(z.tsens[0][1].pollMs == 250 && z.tsens[1][4].pollMs == 250);
    CHECK(!z.tsens[2][1].hasHot && !z.tsens[2][8].hasHot);              // gpuss0, gpuss7
    CHECK(z.tsens[2][1].instances[0][0].cdev == kGpu && z.tsens[2][8].instances[0][0].cdev == kGpu);
    CHECK(z.tsens[2][1].passive[0].milliC == 105000 && z.tsens[2][1].passive[0].hystMilliC == 5000);
    CHECK(z.tsens[2][9].hasHot && !z.tsens[2][9].passiveCount);         // modem0
    CHECK(z.tsens[3][8].hasHot && !z.tsens[3][8].passiveCount);
    CHECK(z.tsens[0][1].hot.milliC == 120000 && z.tsens[0][1].hot.hystMilliC == 5000);
    CHECK(z.xo.passiveCount == 2 && z.xo.pollMs == 5000);
    CHECK(z.xo.instances[0][0].cdev == kCpu0 && z.xo.instances[0][1].cdev == kCpu1);
    CHECK(z.xo.instances[0][2].cdev == kGpu && z.xo.instances[0][2].lower == 5);
    CHECK(z.xo.instances[1][2].cdev == kCdevs);
    CHECK(z.xo.hasHot && z.xo.hot.milliC == 100000 && z.xo.hot.hystMilliC == 0);
}

// Cooling state n is the n-th level below the top (devfreq and cpufreq cooling).
void testCoolingStateLevels()
{
    const uint32_t bin[14] = {1100000, 1050000, 967000, 900000, 832000, 734000, 660000,
                              607000, 525000, 443000, 389000, 342000, 222000, 160000};
    CHECK(gpuCeilingKhz(kBin2, 14, 0) == 0);
    for (unsigned s = 1; s < 14; ++s) CHECK(gpuCeilingKhz(kBin2, 14, s) == bin[s]);
    CHECK(gpuCeilingKhz(kBin2, 14, 20) == 160000u);
    CHECK(gpuCeilingKhz(kBin2 + 1, 13, 0) == 0 && gpuCeilingKhz(kBin2 + 1, 13, 12) == 222000u);
    CHECK(gpuCeilingKhz(kBin2, 13, 1) == 967000u);

    const scmi::Domain perf = makeDomain(kPerfOpps);
    CHECK(cpuCeilingLevel(perf, 0) == 15u && cpuCeilingLevel(perf, 1) == 14u);
    CHECK(cpuCeilingLevel(perf, 15) == 0u && cpuCeilingLevel(perf, 40) == 0u);
    CHECK(cpuCeilingLevel(scmi::Domain{}, 3) == 0u);
    CHECK(cpuSpeedLimitPercent(3532800u, 3532800u) == 100u);
    CHECK(cpuSpeedLimitPercent(perf.levels[14].khz, perf.levels[15].khz) == 94u);
    CHECK(cpuSpeedLimitPercent(384000u, 3532800u) == 11u);
    CHECK(cpuSpeedLimitPercent(1u, 3532800u) == 1u && cpuSpeedLimitPercent(5u, 0u) == 100u);
}

// A zone that has not been read, or a sensor that stops reading, changes nothing.
void testMissingReadings()
{
    Zones z = boardZones();
    CHECK(z.stage() == Stage::Nominal && !z.tsens[0][1].seen);
    z.sample(z.tsens[0][1], 119000, 0);
    CHECK(z.cdev[kCpu0].state == 5);
    for (uint64_t ms = 100; ms < 10000; ms += 100) z.sample(z.tsens[0][2], 60000, ms);
    CHECK(z.cdev[kCpu0].state == 5 && z.tsens[0][1].passiveState[0].reached);
    z.sample(z.tsens[0][1], 119500, 10000);
    CHECK(z.cdev[kCpu0].state == 6);
}

void testGpuVoteFailures()
{
    GpuVote slot;
    bool online = false;
    unsigned checks = 0, votes = 0, requiredKhz = 0;
    auto vote = [&](unsigned) { ++votes; return online; };
    auto parkIfAbove = [&](unsigned required) {
        ++checks;
        requiredKhz = required;
    };
    slot.update(525000, 0, vote, parkIfAbove);
    CHECK(votes == 1 && !checks && !slot.acceptedKhz);
    slot.update(160000, 160000, vote, parkIfAbove);
    CHECK(votes == 2 && checks == 1 && requiredKhz == 160000 && !slot.acceptedKhz);
    online = true;  // GPU service starts after the emergency park found no live DCVS.
    slot.update(160000, 160000, vote, parkIfAbove);
    CHECK(slot.acceptedKhz == 160000 && votes == 3);
    online = false;
    slot.update(734000, 734000, vote, parkIfAbove);
    CHECK(checks == 2 && slot.acceptedKhz == 160000 && requiredKhz == 734000);
    slot.update(0, 0, vote, parkIfAbove);
    CHECK(slot.acceptedKhz == 160000);
    online = true;
    slot.update(0, 0, vote, parkIfAbove);
    slot.update(0, 0, vote, parkIfAbove);
    CHECK(votes == 6 && checks == 2 && !slot.acceptedKhz);
    online = false;
    slot.update(734000, 734000, vote, parkIfAbove);
    CHECK(checks == 3 && requiredKhz == 734000);
}

void testMultiThreadContinuityAndSubordinateInteractiveFloor()
{
    const scmi::Domain perf = makeDomain(kPerfOpps);
    const uint32_t maxKhz = perf.levels[15].khz;
    constexpr uint64_t kUs = 192ULL;

    governor::Tracker tr;
    tr.halfLife = 32000ULL * kUs;
    tr.base = 0;

    // 4 short pipeline threads (WindowServer, Metal encoder, IPC worker, driver workloop) rotating on CPU 0
    // every 400 us with zero idle time. Each individual thread only runs 25% of wall time (~0.25 PELT),
    // which previously dropped core.slot on every contextSwitch and starved CPU->GPU submission!
    governor::ThreadLoad pipeline[4]{};
    uint64_t now = 1000ULL * kUs;
    uint32_t curKhz = perf.levels[4].khz;   // start low (1.15 GHz)
    tr.contextSwitch(0, now, nullptr, &pipeline[0], curKhz, maxKhz);
    for (unsigned step = 1; step <= 400; ++step) {
        now += 400ULL * kUs;   // 400 us slice -> 160 ms total continuous 4-thread handoff
        governor::ThreadLoad *off = &pipeline[(step - 1) % 4];
        governor::ThreadLoad *on = &pipeline[step % 4];
        tr.contextSwitch(0, now, off, on, curKhz, maxKhz);
        const uint32_t req = tr.domainDemandKhz(1ULL << 0, now, curKhz, maxKhz);
        curKhz = perf.levels[scmi::slowestAtLeast(perf, req)].khz;
    }
    // Individual thread PELT is ~25%, yet per-CPU runqueue continuity drives the domain to 100% max OPP!
    CHECK(pipeline[0].util < (governor::kUtilOne * 40) / 100);
    CHECK(curKhz == maxKhz);

    // Interactive burst floor test on CPU 1: two short threads briefly hand off (total busy < 1.2 ms),
    // activating the ~1.69 GHz interactive floor even before PELT builds high utilization.
    governor::ThreadLoad uiA{}, uiB{};
    // Pre-age both threads so their individual PELT utilization is near zero (< 5%).
    uiA.stamp = 100ULL * kUs;
    uiA.util = governor::kUtilOne / 32;
    uiA.fiUtil = governor::kUtilOne / 32;
    uiB.stamp = 100ULL * kUs;
    uiB.util = governor::kUtilOne / 32;
    uiB.fiUtil = governor::kUtilOne / 32;

    uint64_t t1 = 500000ULL * kUs;
    const uint32_t lowCur = perf.levels[0].khz;   // 384 MHz
    tr.contextSwitch(1, t1, nullptr, &uiA, lowCur, maxKhz);
    t1 += 200ULL * kUs;
    tr.contextSwitch(1, t1, &uiA, &uiB, lowCur, maxKhz);
    t1 += 200ULL * kUs;
    tr.contextSwitch(1, t1, &uiB, &uiA, lowCur, maxKhz);

    CHECK(tr.coreInteractiveFloorKhz(1, t1) == governor::kInteractiveFloorKhz);
    const uint32_t boostedReq = tr.domainDemandKhz(1ULL << 1, t1, lowCur, maxKhz);
    CHECK(boostedReq >= governor::kInteractiveFloorKhz);

    // Thermal ceiling strictly dominates interactive floor!
    CHECK(tr.domainDemandKhz(1ULL << 1, t1, lowCur, maxKhz, 1152000u) == 1152000u);
    CHECK(tr.domainDemandKhz(1ULL << 1, t1, lowCur, maxKhz, 384000u) == 384000u);
    CHECK(governor::effectiveTargetKhz(960000u, 2400000u, governor::kInteractiveFloorKhz) == 960000u);
    CHECK(governor::effectiveTargetKhz(2400000u, 748800u, governor::kInteractiveFloorKhz) ==
          governor::kInteractiveFloorKhz);

    // Enter idle and let 300 ms pass: interactive floor decays to 0 and Perf drops back to 384 MHz minimum OPP!
    t1 += 100ULL * kUs;
    tr.contextSwitch(1, t1, &uiA, nullptr, lowCur, maxKhz);
    const uint64_t idleLater = t1 + 300000ULL * kUs;
    CHECK(tr.coreInteractiveFloorKhz(1, idleLater) == 0u);
    const uint32_t idleReq = tr.domainDemandKhz(1ULL << 1, idleLater, lowCur, maxKhz);
    CHECK(scmi::slowestAtLeast(perf, idleReq) == 0u);
    CHECK(perf.levels[scmi::slowestAtLeast(perf, idleReq)].khz == 384000u);
}

// Low Power Mode: the lower of its ceiling and the user's cap*_khz, rounded down to each domain's levels; a saturated core and
// the input boost both stay under it; off, the user's cap alone (0: the top level).
void testLowPowerCap()
{
    using governor::effectiveCapKhz;
    using governor::kLowPowerCapKhz;
    CHECK(effectiveCapKhz(0, true) == kLowPowerCapKhz);
    CHECK(effectiveCapKhz(3072000, true) == kLowPowerCapKhz);
    CHECK(effectiveCapKhz(1785600, true) == 1785600u);
    CHECK(effectiveCapKhz(0, false) == 0u);
    CHECK(effectiveCapKhz(3072000, false) == 3072000u);

    const scmi::Domain perf = makeDomain(kPerfOpps), prime = makeDomain(kPrimeOpps);
    const unsigned perfCap = scmi::fastestAtMost(perf, effectiveCapKhz(0, true));
    const unsigned primeCap = scmi::fastestAtMost(prime, effectiveCapKhz(0, true));
    CHECK(perf.levels[perfCap].khz == 2400000u && prime.levels[primeCap].khz == 2246400u);
    CHECK(scmi::fastestAtMost(prime, effectiveCapKhz(1785600, true)) == 3u);

    constexpr uint64_t kUs = 192ULL;
    governor::Tracker tr;
    tr.halfLife = 32000ULL * kUs;
    governor::ThreadLoad busy{};
    uint64_t now = 1000ULL * kUs;
    tr.contextSwitch(6, now, nullptr, &busy, kPrimeOpps[0], kPrimeOpps[15]);
    now += 200000ULL * kUs;
    CHECK(tr.liveKhz(6, now, kPrimeOpps[0], kPrimeOpps[15]) == kPrimeOpps[15]);
    CHECK(tr.domainDemandKhz(1ULL << 6, now, kPrimeOpps[0], kPrimeOpps[15], prime.levels[primeCap].khz, 1) == 2246400u);

    tr.boostInput(now, 200000ULL * kUs);
    CHECK(tr.domainDemandKhz(1ULL << 0, now, kPerfOpps[0], kPerfOpps[15], perf.levels[perfCap].khz, 0) == 2400000u);
    governor::SchedutilDomain ds;
    ds.maxLevel = primeCap;
    CHECK(ds.clampLevel(scmi::slowestAtLeast(prime, governor::inputBoostTargetKhz(1))) == primeCap);
    ds.maxLevel = 15;
    CHECK(prime.levels[ds.clampLevel(scmi::slowestAtLeast(prime, governor::inputBoostTargetKhz(1)))].khz == 2438400u);
}

void testUninterruptedQuantumRise()
{
    const auto domain = makeDomain(kPerfOpps);
    governor::Tracker tracker;
    tracker.halfLife = 32000;
    governor::SchedutilDomain policy;
    policy.rateLimitAbs = governor::rateLimitUs(domain);
    policy.maxLevel = domain.count - 1;
    uint32_t reg = domain.levels[0].key;
    scmi::FastChannel channel{&reg};

    // An established worker just below the existing 80% target resumes at the lowest OPP.
    constexpr uint64_t dispatch = 1000000;
    governor::ThreadLoad worker{dispatch, governor::kUtilOne * 25 / 32, governor::kUtilOne / 16, 0, 0};
    tracker.contextSwitch(0, dispatch, nullptr, &worker, kPerfOpps[0], kPerfOpps[15]);
    const auto target = [&](uint64_t now) {
        return scmi::slowestAtLeast(domain, tracker.domainDemandKhz(1, now, kPerfOpps[0], kPerfOpps[15]));
    };
    CHECK(target(dispatch) == 0u);
    CHECK(target(dispatch + 500) == 0u);  // A short wake does not cross an OPP.

    // XNU's normal AMP timeslice is 10 ms (sched_amp.c initial_quantum_size, sched_prim.c).
    const uint64_t quantum = dispatch + 10000;
    const unsigned requested = target(quantum);
    uint64_t now = quantum;
    const auto clock = [&] { return now; };
    const auto rise = [&](unsigned level) {
        return policy.commitFast(channel, domain, level, clock, governor::FastRequest::RiseOnly);
    };
    CHECK(requested == 15u);
    policy.maxLevel = 1;
    CHECK(rise(requested) == 1 && reg == domain.levels[1].key);
    CHECK(tracker.coreInteractiveFloorKhz(0, quantum) == 0u);
    now += policy.rateLimitAbs - 1;
    policy.maxLevel = 15;
    CHECK(rise(2) < 0);

    // The preceding candidate is stale by the time this writer owns the shared domain.
    ++now;
    CHECK(policy.commitFast(channel, domain, 3, clock) == 3);
    now += policy.rateLimitAbs - 1;
    CHECK(policy.commitFast(channel, domain, 2, clock) < 0);
    ++now;
    CHECK(rise(1) < 0);
    policy.maxLevel = 2;
    CHECK(rise(4) < 0);

    // Symmetric hardware rate limit permits lowering once rateLimitAbs elapses, while Clamp is immediate.
    CHECK(policy.commitFast(channel, domain, 2, clock) == 2 && reg == domain.levels[2].key);
    now += policy.rateLimitAbs - 1;
    CHECK(policy.commitFast(channel, domain, 1, clock) < 0);
    policy.maxLevel = 1;
    CHECK(policy.commitFast(channel, domain, 1, clock, governor::FastRequest::Clamp) == 1 && reg == domain.levels[1].key);
}

void testDelayedSecondDomainWrite()
{
    const auto dom = makeDomain(kPrimeOpps);
    governor::SchedutilDomain policy[2]{};
    for (auto &ds : policy) {
        ds.rateLimitAbs = 100;
        ds.maxLevel = dom.count - 1;
    }
    uint32_t reg[2]{};
    const scmi::FastChannel fc0{&reg[0]}, fc1{&reg[1]};
    constexpr uint64_t pollSample = 1000;
    CHECK(policy[0].commitFast(fc0, dom, 1, [] { return pollSample; }) == 1);

    // Both domains share the load sample, but domain 0's telemetry delays domain 1.
    // Its write is issued at 1300 and completes at 1310, after the register changes.
    CHECK(policy[1].commitFast(fc1, dom, 2, [&] { return reg[1] == dom.levels[2].key ? 1310 : 1300; }) == 2);
    CHECK(policy[1].lastUpdate == 1310);
    uint64_t now = 1311;
    const auto clock = [&] { return now; };
    const auto rise = [&] { return policy[1].commitFast(fc1, dom, 3, clock, governor::FastRequest::RiseOnly); };
    CHECK(rise() < 0 && reg[1] == dom.levels[2].key);
    now = 1409;
    CHECK(rise() < 0 && policy[1].lastUpdate == 1310);
    ++now;
    CHECK(rise() == 3 && reg[1] == dom.levels[3].key && policy[1].lastUpdate == 1410);

    ++now;
    CHECK(policy[1].commitFast(fc1, dom, 1, clock, governor::FastRequest::SetUnknown) < 0);
    policy[1].maxLevel = 1;
    CHECK(policy[1].commitFast(fc1, dom, 1, clock, governor::FastRequest::Clamp) == 1);
    CHECK(reg[1] == dom.levels[1].key && policy[1].lastUpdate == now);
    now += 100;
    CHECK(policy[1].commitFast({}, dom, 0, clock) < 0 && policy[1].lastUpdate == 1411);
}

void testIdleReleaseAndPeriodicDaemonWakeDropsToMinOpp()
{
    const scmi::Domain perf = makeDomain(kPerfOpps);
    const uint32_t maxKhz = perf.levels[15].khz;
    const uint32_t minKhz = perf.levels[0].khz;
    constexpr uint64_t kUs = 192ULL;

    governor::Tracker tr;
    tr.halfLife = 32000ULL * kUs;
    tr.base = 0;

    // 1. Trigger 1.69 GHz interactive floor with continuous UI handoff, then enter idle immediately:
    //    coreInteractiveFloorKhz must drop to 0 on the thread->idle switch without waiting 16-300 ms.
    governor::ThreadLoad uiA{}, uiB{};
    uiA.stamp = 100ULL * kUs;
    uiA.util = governor::kUtilOne / 32;
    uiA.fiUtil = governor::kUtilOne / 32;
    uiB.stamp = 100ULL * kUs;
    uiB.util = governor::kUtilOne / 32;
    uiB.fiUtil = governor::kUtilOne / 32;

    uint64_t now = 100000ULL * kUs;
    tr.contextSwitch(0, now, nullptr, &uiA, minKhz, maxKhz);
    now += 200ULL * kUs;
    tr.contextSwitch(0, now, &uiA, &uiB, minKhz, maxKhz);
    now += 200ULL * kUs;
    tr.contextSwitch(0, now, &uiB, &uiA, minKhz, maxKhz);
    CHECK(tr.coreInteractiveFloorKhz(0, now) == governor::kInteractiveFloorKhz);

    now += 50ULL * kUs;
    tr.contextSwitch(0, now, &uiA, nullptr, governor::kInteractiveFloorKhz, maxKhz);
    CHECK(tr.coreInteractiveFloorKhz(0, now) == 0u);
    CHECK(scmi::slowestAtLeast(perf, tr.domainDemandKhz(0x3FULL, now, governor::kInteractiveFloorKhz, maxKhz)) == 0u);

    // 2. Periodic background daemon wakeups (2.5 ms idle, brief 150 us double-thread work, idle) across 6 cores
    //    must not latch the cluster at 1.69 GHz across sleep gaps.
    governor::ThreadLoad bgA{}, bgB{};
    bgA.stamp = now;
    bgA.util = governor::kUtilOne / 64;
    bgA.fiUtil = governor::kUtilOne / 64;
    bgB.stamp = now;
    bgB.util = governor::kUtilOne / 64;
    bgB.fiUtil = governor::kUtilOne / 64;

    uint64_t t = now + 5000ULL * kUs;
    for (unsigned round = 0; round < 12; ++round) {
        const unsigned cpu = round % 6u;
        tr.contextSwitch(cpu, t, nullptr, &bgA, minKhz, maxKhz);
        t += 150ULL * kUs;
        tr.contextSwitch(cpu, t, &bgA, &bgB, minKhz, maxKhz);
        t += 150ULL * kUs;
        tr.contextSwitch(cpu, t, &bgB, nullptr, minKhz, maxKhz);
        CHECK(tr.domainInteractiveFloorKhz(0x3FULL, t) == 0u);
        t += 3000ULL * kUs;
    }
}

void testCpuDdrVoterAndVote()
{
    CpuDdrVoter voter;
    // Idle desktop and interactive UI floor keep CPU DDR vote strictly at 0 (falls back to idle L5).
    for (unsigned i = 0; i < 10; ++i)
        CHECK(voter.step(kPerfOpps[4], kPrimeOpps[0], false) == 0u);
    CHECK(voter.step(kPerfOpps[7], kPrimeOpps[3], false) == 0u);  // 1.78 GHz / 1.69 GHz interactive floor
    CHECK(voter.step(kPerfOpps[10], kPrimeOpps[5], false) == 0u); // 2.40 GHz / 2.25 GHz (below solo/high threshold)

    // Single-cluster high load raises within 1 tick (100 ms) to L8.
    CHECK(voter.step(kPerfOpps[11], kPrimeOpps[0], false) == kCpuDdrL8Kbps);  // Perf >= 2.745 GHz
    // Brief 2-tick idle dip holds L8 (no thrash).
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == kCpuDdrL8Kbps);
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == kCpuDdrL8Kbps);
    // 3rd consecutive idle tick drops cleanly to 0.
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == 0u);

    // Prime >= 2.5 GHz alone -> L8; Prime >= 2.5 GHz + Perf >= 2.4 GHz -> L9; Prime >= 3.32 GHz + Perf >= 2.4 GHz -> L10.
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[7], false) == kCpuDdrL8Kbps);
    CHECK(voter.step(kPerfOpps[10], kPrimeOpps[7], false) == kCpuDdrL9Kbps);
    CHECK(voter.step(kPerfOpps[10], kPrimeOpps[11], false) == kCpuDdrL10Kbps);

    // Stepping down across fluctuating lower levels drops to the highest demand seen in the 3-tick window.
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[7], false) == kCpuDdrL10Kbps);   // raw L8
    CHECK(voter.step(kPerfOpps[10], kPrimeOpps[7], false) == kCpuDdrL10Kbps);  // raw L9
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == kCpuDdrL9Kbps);    // raw 0 -> drops to peak L9

    // Recovering to >= active cancels the down counter.
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == kCpuDdrL9Kbps);
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == kCpuDdrL9Kbps);
    CHECK(voter.step(kPerfOpps[10], kPrimeOpps[7], false) == kCpuDdrL9Kbps);
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == kCpuDdrL9Kbps);
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == kCpuDdrL9Kbps);
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[0], false) == 0u);

    // Suppression (lowPowerMode, Serious/Critical thermal stage, display off) withdraws to 0 immediately.
    CHECK(voter.step(kPerfOpps[15], kPrimeOpps[15], false) == kCpuDdrL10Kbps);
    CHECK(voter.step(kPerfOpps[15], kPrimeOpps[15], true) == 0u);
    CHECK(voter.activeKbps == 0u && voter.downTicks == 0u && voter.downPeakKbps == 0u);
    // Clearing suppression with low CPU stays at 0; high CPU raises on tick 1.
    CHECK(voter.step(kPerfOpps[2], kPrimeOpps[0], false) == 0u);
    CHECK(voter.step(kPerfOpps[0], kPrimeOpps[11], false) == kCpuDdrL9Kbps);

    // CpuDdrVote deduplicates repeats and retries failed votes (including failed 0 withdrawals).
    CpuDdrVote vote;
    bool online = false;
    unsigned calls = 0;
    uint32_t lastSent = UINT32_MAX;
    auto send = [&](uint32_t kbps) { ++calls; lastSent = kbps; return online; };
    vote.update(kCpuDdrL10Kbps, send);
    CHECK(calls == 1 && lastSent == kCpuDdrL10Kbps && vote.acceptedKbps == 0u);
    online = true;
    vote.update(kCpuDdrL10Kbps, send);
    CHECK(calls == 2 && vote.acceptedKbps == kCpuDdrL10Kbps);
    vote.update(kCpuDdrL10Kbps, send);
    CHECK(calls == 2);
    online = false;
    vote.update(0u, send);
    CHECK(calls == 3 && lastSent == 0u && vote.acceptedKbps == kCpuDdrL10Kbps);
    online = true;
    vote.update(0u, send);
    CHECK(calls == 4 && lastSent == 0u && vote.acceptedKbps == 0u);
}

#include "registered_callbacks.inc"

}  // namespace

void testMemorySteps()
{
    CHECK(governor::memoryKbps(0, 748800u) == 547u * 4000u);
    CHECK(governor::memoryKbps(0, 960000u) == 1353u * 4000u);
    CHECK(governor::memoryKbps(0, 1785600u) == 2092u * 4000u);
    CHECK(governor::memoryKbps(0, 2572800u) == 3187u * 4000u);
    CHECK(governor::memoryKbps(0, 3532800u) == 3686u * 4000u);
    CHECK(governor::memoryKbps(1, 614400u) == 547u * 4000u);
    CHECK(governor::memoryKbps(1, 1689600u) == 2092u * 4000u);
    CHECK(governor::memoryKbps(1, 2841600u) == 3686u * 4000u);
    CHECK(governor::memoryKbps(1, 3513600u) == 4224u * 4000u);
    CHECK(governor::memoryKbps(1, 4320000u) == 4761u * 4000u);
    std::printf("PASS: governor memory steps (memlat table)\n");
}

int main()
{
    testBootAndSoftCeilings();
    testFastCrossingAndSleep();
    testSparseSoftLevels();
    testCpuFullSpeedBelowPassiveTrip();
    testCpuStepsAtPassiveTrip();
    testCpuZonesShareTheCluster();
    testGpuStepsAtPassiveTrip();
    testGpuLevels();
    testXoTrips();
    testHotTripsReport();
    testStepWiseRules();
    testZoneBindings();
    testCoolingStateLevels();
    testMissingReadings();
    testGpuVoteFailures();
    testMultiThreadContinuityAndSubordinateInteractiveFloor();
    testUninterruptedQuantumRise();
    testLowPowerCap();
    registered_callbacks::testRegisteredQuantum();
    registered_callbacks::testUnregister(false);
    registered_callbacks::testUnregister(true);
    registered_callbacks::testUnregister(true, true);   // Secondary CPU with IPIs disabled
    registered_callbacks::testOldDispatchAfterRestart();
    registered_callbacks::testFilteredSwitches();
    registered_callbacks::testCappedSaturatedWake();
    registered_callbacks::testInputBoostWrap();
    registered_callbacks::testInputBoost();
    registered_callbacks::testDropWithoutIdleAndBackgroundFloorExclusion();
    testDelayedSecondDomainWrite();
    testIdleReleaseAndPeriodicDaemonWakeDropsToMinOpp();
    testCpuDdrVoterAndVote();
    testMemorySteps();
    registered_callbacks::testShortBurstIdleDropWithoutStuckClock();
    registered_callbacks::testEstimateFallsPerSleepNotPerPreemption();
    registered_callbacks::testWakeUnsafeRouting();
    registered_callbacks::testBandwidthSerializationAndBoostContinue();
    return 0;
}
