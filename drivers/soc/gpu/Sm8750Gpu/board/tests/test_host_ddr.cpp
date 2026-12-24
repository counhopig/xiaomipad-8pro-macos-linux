// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of A830HostDdr.h and the exact HostVotes max-voter functions extracted from Adreno830Start.cpp.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using IOReturn = int32_t;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnIOError = -5;
constexpr IOReturn kIOReturnNotReady = -6;
constexpr int Sm8750RpmhOk = 0;
constexpr int Sm8750RpmhTimeout = -110;
constexpr uint32_t Sm8750RpmhHeldDdr = 1u;

#define ADRENO830_MACOS 1
#define ADRENO830_HOST_TEST 1
#include "A830HostDdr.h"

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {

constexpr uint32_t kDdrTable[12] = {
    0u, 781250u, 2136718u, 5285156u, 6074218u, 6671875u,
    8171875u, 10687500u, 12449218u, 14398437u, 16500000u, 18597656u
};

struct Adreno830Knobs { uint32_t rails = 1; };
struct Adreno830Board { uint8_t ddr_levels = 12; Adreno830Knobs knobs{}; };
struct Sm8750RpmhIo;
struct Sm8750RpmhResources;
struct Sm8750RpmhHost { void *drv2 = nullptr; uint32_t held = 0; uint32_t ddr_average = 0; uint32_t ddr_peak = 0; };
struct FakeOs {
    int lockDepth = 0;
    int locks = 0;
    int unlocks = 0;
    void mutex_lock(void *) { CHECK(lockDepth == 0); ++lockDepth; ++locks; }
    void mutex_unlock(void *) { CHECK(lockDepth == 1); --lockDepth; ++unlocks; }
};
struct FakePowerState {
    bool isSuspended = false;
    bool suspended() const { return isSuspended; }
};
struct FakeDevice {
    bool running = false;
    bool power_bound = false;
    void *host_mutex = reinterpret_cast<void *>(uintptr_t(1));
    const Adreno830Board *board = nullptr;
    Sm8750RpmhHost host{};
    FakePowerState power_state{};
};

FakeOs gOs;
FakeDevice g830;
Adreno830Board gBoard;
struct { uint8_t ddrLevel = 5; uint32_t railVlvl = 0x140; } gIdle;
std::vector<uint32_t> gDdrWrites;
int gFailKbps = -1;
int gRailsDown = 0;
int gRailsUp = 0;

FakeOs &os() { return gOs; }
bool adreno830_running() { return g830.running; }
uint32_t adreno830_ddr_kbps(unsigned level) { return level < 12u ? kDdrTable[level] : 0u; }
int Sm8750RpmhHostDdr(Sm8750RpmhHost *h, uint32_t average_kbps, uint32_t peak_kbps)
{
    CHECK(average_kbps == 0u);
    gDdrWrites.push_back(peak_kbps);
    if (gFailKbps >= 0 && uint32_t(gFailKbps) == peak_kbps) return Sm8750RpmhTimeout;
    h->ddr_average = average_kbps;
    h->ddr_peak = peak_kbps;
    h->held |= Sm8750RpmhHeldDdr;
    return Sm8750RpmhOk;
}
int Sm8750RpmhHostRailsIdle(Sm8750RpmhHost *, uint32_t, uint32_t) { ++gRailsDown; return Sm8750RpmhOk; }
int Sm8750RpmhHostRails(Sm8750RpmhHost *, int) { ++gRailsUp; return Sm8750RpmhOk; }

}  // namespace

// Extracted verbatim from Adreno830Start.cpp: HostVotes, gHostDdr, applyHostDdrLocked, dcvsHostDdr,
// idleVotesDown, idleVotesUp, adreno830_host_ddr_set_cpu_floor, adreno830_host_ddr_cpu_floor, adreno830_host_ddr_sources.
#include "host_ddr_ops.inc"

static void resetHarness(uint32_t baseKbps)
{
    gOs = FakeOs{};
    gBoard = Adreno830Board{};
    g830 = FakeDevice{};
    g830.running = true;
    g830.power_bound = true;
    g830.board = &gBoard;
    g830.host.drv2 = reinterpret_cast<void *>(uintptr_t(2));
    g830.host.held = Sm8750RpmhHeldDdr;
    g830.host.ddr_average = 0u;
    g830.host.ddr_peak = baseKbps;
    gIdle = {5, 0x140};
    gIdleDdrFloorKbps = baseKbps;
    gHostDdr.reset(baseKbps);
    gDdrWrites.clear();
    gFailKbps = -1;
    gRailsDown = 0;
    gRailsUp = 0;
}

int main()
{
    constexpr uint32_t kL5 = kDdrTable[5];
    constexpr uint32_t kL6 = kDdrTable[6];
    constexpr uint32_t kL8 = kDdrTable[8];
    constexpr uint32_t kL9 = kDdrTable[9];
    constexpr uint32_t kL10 = kDdrTable[10];
    constexpr uint32_t kL11 = kDdrTable[11];

    // 1. Pure A830HostDdrVoter unit checks.
    {
        A830HostDdrVoter v;
        CHECK(v.effective() == 0u);
        v.reset(kL5);
        CHECK(v.effective() == kL5);
        v.cpuFloorKbps = kL9;
        v.underrunFloorKbps = kL6;
        CHECK(v.effective() == kL9);
        v.underrunFloorKbps = 0u;
        CHECK(v.effective() == kL9);
        v.underrunFloorKbps = kL10;
        v.cpuFloorKbps = 0u;
        CHECK(v.effective() == kL10);
        v.underrunFloorKbps = 0u;
        CHECK(v.effective() == kL5);
    }

    // 2. Pre-start / not-running returns NotReady with zero side effects.
    {
        resetHarness(kL5);
        g830.running = false;
        CHECK(adreno830_host_ddr_set_cpu_floor(kL9) == kIOReturnNotReady);
        CHECK(adreno830_host_ddr_cpu_floor() == 0u);
        uint32_t b = 1, u = 1, c = 1, e = 1;
        adreno830_host_ddr_sources(&b, &u, &c, &e);
        CHECK(b == 0u && u == 0u && c == 0u && e == 0u && gDdrWrites.empty());
    }

    // 3. Mode 2 default (base = L5): idleVotesDown and underrun raise/expire never clobber active CPU L9;
    //    CPU withdraw falls back to active underrun L6, and expiring underrun drops cleanly to L5.
    {
        resetHarness(kL5);
        CHECK(adreno830_host_ddr_set_cpu_floor(kL9) == kIOReturnSuccess);
        CHECK(adreno830_host_ddr_set_cpu_floor(kL9) == kIOReturnSuccess);  // repeat is no-op
        CHECK(gDdrWrites == std::vector<uint32_t>({kL9}) && g830.host.ddr_peak == kL9);

        CHECK(idleVotesDown() == Sm8750RpmhOk && gRailsDown == 1);
        CHECK(gDdrWrites.size() == 1u && g830.host.ddr_peak == kL9);

        CHECK(dcvsHostDdr(nullptr, kL6) == kIOReturnSuccess && gDdrWrites.size() == 1u);
        uint32_t b = 0, u = 0, c = 0, e = 0;
        adreno830_host_ddr_sources(&b, &u, &c, &e);
        CHECK(b == kL5 && u == kL6 && c == kL9 && e == kL9);

        CHECK(dcvsHostDdr(nullptr, kL5) == kIOReturnSuccess && gDdrWrites.size() == 1u && g830.host.ddr_peak == kL9);
        adreno830_host_ddr_sources(&b, &u, &c, &e);
        CHECK(u == 0u && c == kL9 && e == kL9);

        CHECK(dcvsHostDdr(nullptr, kL6) == kIOReturnSuccess && gDdrWrites.size() == 1u);
        CHECK(adreno830_host_ddr_set_cpu_floor(0u) == kIOReturnSuccess && g830.host.ddr_peak == kL6);
        CHECK(idleVotesDown() == Sm8750RpmhOk && g830.host.ddr_peak == kL6);  // underrun L6 preserved too
        CHECK(dcvsHostDdr(nullptr, kL5) == kIOReturnSuccess && g830.host.ddr_peak == kL5);
        CHECK(gOs.locks == gOs.unlocks && gOs.lockDepth == 0);
    }

    // 4. Clamping above max DDR level and RPMh failure rollback on CPU, underrun, and base paths.
    {
        resetHarness(kL5);
        CHECK(adreno830_host_ddr_set_cpu_floor(99999999u) == kIOReturnSuccess);
        CHECK(adreno830_host_ddr_cpu_floor() == kL11 && g830.host.ddr_peak == kL11);

        gFailKbps = int(kL8);
        CHECK(adreno830_host_ddr_set_cpu_floor(kL8) == kIOReturnIOError);
        CHECK(adreno830_host_ddr_cpu_floor() == kL11 && g830.host.ddr_peak == kL11);

        CHECK(adreno830_host_ddr_set_cpu_floor(0u) == kIOReturnSuccess && g830.host.ddr_peak == kL5);
        gFailKbps = int(kL6);
        CHECK(dcvsHostDdr(nullptr, kL6) == kIOReturnIOError);
        uint32_t b = 0, u = 0, c = 0, e = 0;
        adreno830_host_ddr_sources(&b, &u, &c, &e);
        CHECK(u == 0u && e == kL5 && g830.host.ddr_peak == kL5);
        gFailKbps = -1;
    }

    // 5. suspendGateShut blocks both CPU and underrun updates without touching RPMh or source floors.
    {
        resetHarness(kL5);
        g830.power_state.isSuspended = true;
        CHECK(adreno830_host_ddr_set_cpu_floor(kL10) == kIOReturnNotReady);
        CHECK(dcvsHostDdr(nullptr, kL6) == kIOReturnNotReady);
        CHECK(gDdrWrites.empty() && adreno830_host_ddr_cpu_floor() == 0u);
        g830.power_state.isSuspended = false;
        CHECK(adreno830_host_ddr_set_cpu_floor(kL10) == kIOReturnSuccess && g830.host.ddr_peak == kL10);
        CHECK(adreno830_host_ddr_set_cpu_floor(0u) == kIOReturnSuccess && g830.host.ddr_peak == kL5);
    }

    // 6. Explicit base = L11: idleVotesDown lowers base to L5, stopping at active CPU L8;
    //    withdrawing CPU drops to L5; idleVotesUp restores rails then L11.
    {
        resetHarness(kL11);
        CHECK(adreno830_host_ddr_set_cpu_floor(kL8) == kIOReturnSuccess && gDdrWrites.empty() && g830.host.ddr_peak == kL11);
        gFailKbps = int(kL8);
        CHECK(idleVotesDown() == Sm8750RpmhTimeout);
        uint32_t b = 0, u = 0, c = 0, e = 0;
        adreno830_host_ddr_sources(&b, &u, &c, &e);
        CHECK(b == kL11 && c == kL8 && e == kL11 && g830.host.ddr_peak == kL11);  // base rolled back
        gFailKbps = -1;

        CHECK(idleVotesDown() == Sm8750RpmhOk && g830.host.ddr_peak == kL8 && gDdrWrites.back() == kL8);
        CHECK(adreno830_host_ddr_set_cpu_floor(0u) == kIOReturnSuccess && g830.host.ddr_peak == kL5);
        CHECK(idleVotesUp() == Sm8750RpmhOk && gRailsUp == 1 && g830.host.ddr_peak == kL11);
        CHECK(gOs.locks == gOs.unlocks && gOs.lockDepth == 0);
    }

    std::printf("PASS: host DDR max-voter (A830HostDdr.h + Adreno830Start ops, %u checks)\n", checks);
    return 0;
}
