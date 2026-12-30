#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Compile the driver's edge and completion methods against deterministic clocks
# and a small IOMFB fixture. Run with bash tests/frame-vbl.sh from NativeGopDisplay.
set -euo pipefail
cd "$(dirname "$0")/.."
src=NativeGopDisplay.cpp
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
{
cat <<'CPP'
#include "GopRefresh.h"
CPP
sed -n '/^constexpr uint32_t kSm8750DpuVsyncOffFrames =/p' ../Sm8750Dpu/Sm8750DpuFlipClient.h
sed -n '/^struct VblankGate {/,/^};/p' ../Sm8750Dpu/DpuFlip.h
cat <<'CPP'
#include <cassert>
using IOReturn = int;
constexpr int kIOReturnSuccess = 0, kIOReturnUnsupported = -1;
struct OSObject {};
struct IOTimerEventSource {};
struct SwapInfoBlob {};
struct IOMFBSwapIORequest {};
struct Event { void interruptOccurred(void *, void *, int) {} };
uint64_t absolute = 10, continuous = 1000;
uint64_t mach_absolute_time() { return absolute; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t; }
#define PIANO_TRACE(trace, kind, seq, delta, flags) ((void)(delta))
enum { kCurrentSwap, kSwapDropReasons, kSwapInfoTime, kSwapInfoA, kSwapInfoB };
template<class T> T &at(void *, unsigned key) {
    static T slots[5]{};
    return slots[key];
}
struct NativeGopDisplay : OSObject {
    struct SwapInfo { uint32_t id; uint64_t words[5]; };
    static constexpr unsigned kSwapInfoRing = 6;
    SwapInfo fSwapInfo[kSwapInfoRing]{};
    unsigned fSwapInfoRead = 0, fSwapInfoWrite = 0, releases = 0, ticks = 0, notices = 0;
    uint64_t fTickRuns = 0, fVBLDue = 0, fVBLLate = 0, fVBLLateMaxNs = 0;
    uint64_t fVsyncAbs = 0, fVsyncPrevAbs = 0, fVsyncSeq = 0, fPendingRelbufAbs = 0;
    uint64_t shown = 0, presentation = 0, fLastVsyncNotifyAbs = 0;
    bool fDisplayOn = true, fPlugged = false, external = false, listeners = false;
    bool fPowerPublished = false, fPowerPublishedOn = true, fHwVsyncLive = false;
    Event *fVsyncEvent = nullptr;
    bool fVblIdle = false;
    unsigned fIdleStops = 0;
    void schedule(goprefresh::VblDecision vbl) {
CPP
sed -n '/if (vbl.idleStopped && !fVblIdle)/,/fVblIdle = vbl.idleStopped;/p' "$src"
cat <<'CPP'
    }
CPP
sed -n '/uint64_t fFrameVblCont =/p' "$src"
cat <<'CPP'
    uint64_t get_current_absolute_time() const { return continuous; }
    bool isExternal() const { return external; }
    bool vsyncClientsWanted() const { return listeners; }
    uint64_t effectivePeriodAbs() const { return 10; }
    void iomfbSwapNotifyDispatch(void *, uint64_t, uint64_t, uint64_t) { ++notices; }
    void recordVblankEdge(uint64_t, uint64_t) {}
    void swap_begin_gated() { ++ticks; }
    void finishSwap(unsigned) {}
    bool swapInfoHeld(void *) { return false; }
    void iomfbSwapInfoDispatch(void *, SwapInfo *info) { presentation = info->words[0]; }
    void iomfbRelbufInfoDispatch(void *, unsigned id, uint64_t a, uint64_t b) {
        assert(id && a == b);
        ++releases;
        shown = a;
    }
    void complete(unsigned id = 1) {
        assert(notify_swap_done_gated(id, nullptr, nullptr, 0) == kIOReturnSuccess);
        assert(fPendingRelbufAbs == 0);
    }
CPP
sed -nE '/^(void|IOReturn) NativeGopDisplay::(vblFired|vsyncIrqCallback|dispatchVsyncNotify|notify_swap_done_gated)\(/,/^}/ {
    s/NativeGopDisplay:://
    p
}' "$src"
cat <<'CPP'
};
void hardwareIdle(bool external) {
    NativeGopDisplay d;
    d.external = d.fPlugged = external;
    d.fHwVsyncLive = true;
    VblankGate gate;
    assert(gate.activity(kSm8750DpuVsyncOffFrames));
    const auto idle = goprefresh::chooseVblSource(true, false, true, true, 0, false, false, false, false);
    assert(idle.idleStopped && !idle.armSoftTimer);
    d.schedule(idle);
    for (unsigned i = 1; i <= 12; ++i) {
        absolute += 10;
        continuous += 10;
        assert(gate.onVsyncIrq() == (i == 12));
        d.vsyncIrqCallback(&d, absolute, i); // DPU delivers even the disabling edge
        d.schedule(idle);
    }
    assert(!gate.enabled && d.fIdleStops == 1 && continuous == 1120);
    absolute += 10000;
    continuous += 10000;
    assert(gate.activity(kSm8750DpuVsyncOffFrames));
    d.schedule(goprefresh::chooseVblSource(true, false, true, true, 0, false, false, true, true));
    d.complete(0);
    assert(!d.fVblIdle && continuous == 11120 && d.presentation == 0);
    absolute += 10;
    continuous += 10;
    d.vsyncIrqCallback(&d, absolute, 13);
    d.complete(0);
    assert(d.presentation == continuous);
    absolute = 10;
    continuous = 1000;
}
int main() {
    hardwareIdle(false);
    hardwareIdle(true);
    NativeGopDisplay d;
    d.complete(0);
    assert(!d.presentation && !d.releases);
    d.vblFired(&d, nullptr);
    continuous += 3; // completion must not sample the clock again
    d.fPendingRelbufAbs = 7;
    d.complete();
    assert(d.shown == 7 && d.releases == 1 && !d.notices);
    assert(d.presentation == 1000);
    auto idle = goprefresh::chooseVblSource(false, false, true, true, 0, false, false, false, false);
    assert(idle.idleStopped && !idle.armSoftTimer);
    d.schedule(idle);
    d.schedule(idle);
    assert(d.fIdleStops == 1 && d.ticks == 1);
    absolute += 500;
    continuous += 10000;
    auto wake = goprefresh::chooseVblSource(false, false, true, true, 0, false, false, true, true);
    assert(wake.armSoftTimer && goprefresh::nextDeadline(0, absolute, 10) == absolute + 10);
    d.schedule(wake);
    d.complete(0);
    assert(!d.presentation && !d.fVblIdle);
    d.vblFired(&d, nullptr);
    d.complete();
    assert(d.presentation == continuous && d.shown == absolute && d.releases == 2);
    assert(d.ticks == 2 && !d.notices);
    d.fHwVsyncLive = true;
    for (unsigned i = 1; i <= 1000; ++i) {
        const auto prev = d.presentation;
        absolute += 10;
        continuous += 10;
        d.vsyncIrqCallback(&d, absolute, i);
        const auto edge = continuous++;
        d.vblFired(&d, nullptr); // timed-swap polling while IRQ is live
        d.complete(0);
        assert(d.presentation == edge && edge > prev);
        assert(d.fVsyncAbs == absolute && d.fVsyncSeq == i && d.releases == 2);
    }
    d.fHwVsyncLive = false;
    d.listeners = true;
    d.vblFired(&d, nullptr);
    ++absolute;
    ++continuous;
    d.vblFired(&d, nullptr);
    d.complete();
    assert(d.notices == 1 && d.presentation == continuous); // rate-limited listener
    d.fDisplayOn = false;
    d.complete();
    assert(!d.presentation);
    d.fDisplayOn = d.external = true;
    d.complete();
    assert(!d.presentation);
}
CPP
} > "$out/test.cpp"
"${CXX:-clang++}" -std=c++20 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -DNATIVE_GOP_IOMFB_ABI=2 -I. "$out/test.cpp" -o "$out/test"
"$out/test"
