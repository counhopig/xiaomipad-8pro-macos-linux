// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for PianoPower -> Sm8750UsbHost event-driven UCSI wakeups, and PianoPower's USB-C presence word for Sm8750Dwc3.
#include <cstdio>
#include "ChargeContract.h"
#include "UsbcWake.h"

namespace {

using namespace sm8750usbc;

static int gFailures = 0;

static void check(bool cond, const char *msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

static void testUcsiWakeTracker()
{
    UsbcWakeTracker tracker;
    UsbcWakeKey k{};
    k.ready = true;
    k.valid = true;
    k.pd = 1;
    k.generation = 1;
    k.ucsiVersion = 0x0200;
    k.connector = 1;
    k.statusBytes = 9;
    k.status[2] = 0x01;  // connected

    check(tracker.observe(k), "first UCSI observation triggers wake");
    check(!tracker.observe(k), "steady-state identical observation does not trigger wake");

    // Periodic contractRefresh refreshes timestamps/seq in PianoPower without changing status bytes;
    // UsbcWakeKey omits updated_ms so steady state stays quiet.
    check(!tracker.observe(k), "identical status after refresh stays quiet");

    k.status[2] = 0x00;  // unplugged
    check(tracker.observe(k), "unplug status change triggers immediate wake");
    check(!tracker.observe(k), "steady-state unplugged stays quiet");

    k.status[4] = 0x10;  // RDO / power role change
    check(tracker.observe(k), "status byte transition triggers immediate wake");

    k.valid = false;
    check(tracker.observe(k), "fresh-to-stale or quarantine transition triggers wake");

    k.generation = 2;
    check(tracker.observe(k), "DSP generation change triggers wake");

    k.ready = false;
    check(tracker.observe(k), "channel down triggers wake");
}

static void testUsbcWakeSlot()
{
    UsbcWakeSlot slot;
    int wakeCount = 0;
    auto cb = [](void *ctx) { ++(*static_cast<int *>(ctx)); };

    slot.notify();
    check(wakeCount == 0, "notify before attach is a no-op");

    check(!slot.attach(nullptr, &wakeCount), "null wake callback rejected");
    check(slot.attach(cb, &wakeCount), "first CAS attach succeeds");
    check(!slot.attach(cb, &wakeCount), "second CAS attach refused");

    slot.notify();
    slot.notify();
    check(wakeCount == 2, "notify invokes callback with attached context");
}

// The worker's word after each UCSI frame (PianoPower publishPresence), against the contract that commits the statuses.
static void testPresence()
{
    Sm8750ChargeContract c;
    sm8750_contract_init(&c);
    uint32_t word = 0;
    const auto sample = [&] { word = UsbcPresence::next(word, c.status_valid, c.connected); };
    const auto relink = [&] {
        sm8750_contract_link(&c, 1);
        c.initialized = 1;
        sample();
    };
    const auto frame = [&](uint32_t opcode, uint32_t cci, uint32_t flags, bool inFlight) {
        uint8_t f[64] = {};
        sm8750_contract_put32(f, SM8750_CONTRACT_OWNER);
        sm8750_contract_put32(f + 4, 1);
        sm8750_contract_put32(f + 8, opcode);
        f[13] = 1;  // UCSI 1.0
        sm8750_contract_put32(f + 16, cci);
        sm8750_contract_put32(f + 28, flags);
        if (inFlight) c.in_flight = SM8750_CONTRACT_READ;
        sm8750_contract_receive(&c, 1, f, opcode == SM8750_CONTRACT_NOTIFY ? 24 : sizeof f);
        sample();
    };
    const auto status = [&](uint32_t flags) {  // GET_CONNECTOR_STATUS, then the ACK that commits it
        c.stage = Sm8750ContractStatus;
        frame(SM8750_CONTRACT_READ, (1u << 31) | (9u << 8), flags, true);
        frame(SM8750_CONTRACT_READ, 1u << 29, 0, true);
    };
    const auto is = [&](uint32_t state, uint32_t detaches) {
        return (word & 3u) == state && UsbcPresence::detaches(word) == detaches;
    };
    constexpr uint32_t partner = 1u << 19;  // connect status, not PD (committed without a source list)

    relink();
    check(is(UsbcPresence::kUnknown, 0), "no status yet: nothing known");
    status(partner);
    check(is(UsbcPresence::kPartner, 0), "a partner");
    status(partner);
    check(is(UsbcPresence::kPartner, 0), "a refresh with the partner changes nothing");
    status(0);
    check(is(UsbcPresence::kEmpty, 1) && UsbcPresence::empty(word), "the port empty: one detach");
    status(0);
    check(is(UsbcPresence::kEmpty, 1), "a refresh of the empty port is no detach");
    frame(SM8750_CONTRACT_READ, 1u << 29, 0, false);
    check(is(UsbcPresence::kEmpty, 1), "a repeated reply, nothing in flight, is no detach");
    frame(SM8750_CONTRACT_NOTIFY, 0, 0, false);
    check(is(UsbcPresence::kEmpty, 1), "a notification leaves the status standing");
    sm8750_contract_link(&c, 0);
    sample();
    check(is(UsbcPresence::kUnknown, 1), "UCSI lost: nothing known, the detaches kept");
    relink();
    status(0);
    check(is(UsbcPresence::kEmpty, 2), "empty again after not knowing: a detach");
    sm8750_contract_timeout(&c, 1);
    sample();
    check(is(UsbcPresence::kUnknown, 2), "a quarantined link: nothing known");
    relink();
    status(partner);
    status(0);
    check(is(UsbcPresence::kEmpty, 3), "a partner, then empty: a detach");
}

static void testUsbcRole()
{
    using sm8750usbc::UsbcRole;
    check(UsbcRole::classify(false, false, false, false, 0, 0) == UsbcRole::kUnknown, "stale disconnected -> unknown");
    check(UsbcRole::classify(false, true, true, true, 3, 0) == UsbcRole::kUnknown, "stale PD wall charger -> unknown");
    check(UsbcRole::classify(true, false, false, false, 0, 0) == UsbcRole::kEmpty, "fresh empty");
    check(UsbcRole::classify(true, true, true, false, 1, 1) == UsbcRole::kDataHost, "PC DFP");
    check(UsbcRole::classify(true, true, true, false, 1, 0, 1) == UsbcRole::kDataHost, "PC USB-A-to-C SDP");
    check(UsbcRole::classify(true, true, true, false, 2, 0, 2) == UsbcRole::kDataHost, "PC BC CDP");
    check(UsbcRole::classify(true, true, true, true, 3, 0, 1) == UsbcRole::kDataHost, "PD dock/PC with SDP");
    check(UsbcRole::classify(true, true, true, true, 3, 1, 1) == UsbcRole::kDataHost, "Mac PD DFP with SDP");
    check(UsbcRole::classify(true, true, true, true, 3, 1, 0) == UsbcRole::kWallCharger, "PD wall charger reporting DFP");
    check(UsbcRole::classify(true, true, true, true, 3, 1, 11) == UsbcRole::kWallCharger, "Xiaomi 45W PD+PPS reporting DFP");
    check(UsbcRole::classify(true, true, true, false, 1, 5) == UsbcRole::kDataHost, "debug accessory");
    check(UsbcRole::classify(true, true, true, true, 3, 0) == UsbcRole::kWallCharger, "PD wall charger");
    check(UsbcRole::classify(true, true, true, false, 5, 0) == UsbcRole::kTypec3Charger, "Type-C 3.0A pre-PD charger");
    check(UsbcRole::classify(true, true, true, false, 5, 1, 0) == UsbcRole::kTypec3Charger, "Type-C 3.0A pre-PD with transient DFP");
    check(UsbcRole::classify(true, true, true, false, 0, 0, 0) == UsbcRole::kUnknown, "unnegotiated op=0 holds state");
    check(UsbcRole::classify(true, true, true, false, 0, 1, 0) == UsbcRole::kUnknown, "unnegotiated op=0 transient DFP holds state");
    check(UsbcRole::classify(true, true, true, false, 2, 0, 3) == UsbcRole::kWallCharger, "DCP charger");
    check(UsbcRole::classify(true, true, true, false, 2, 0, 11) == UsbcRole::kWallCharger, "transient !pd PPS charger");
    check(UsbcRole::classify(true, true, true, false, 1, 0, 6) == UsbcRole::kWallCharger, "QC3 charger");
    check(UsbcRole::classify(true, true, true, false, 1, 0) == UsbcRole::kNonPdSink, "USB-A-to-C PC (default mode, type unknown)");
    check(UsbcRole::classify(true, true, true, false, 2, 0) == UsbcRole::kNonPdSink, "BC1.2 sink (type unknown)");
    check(UsbcRole::classify(true, true, true, false, 4, 0) == UsbcRole::kUnknown, "Type-C 1.5A (type unknown) waits for BC1.2");
    check(UsbcRole::classify(true, true, false, true, 3, 2) == UsbcRole::kOther, "provider/OTG");

    // Gating against stale SDP=1 / PPS=11 across unplug, generation change, events, or age.
    const uint32_t staleSdpGen = UsbcRole::freshChargerType(true, true, true, false, false, true, 5, 6, 1000, 1200, 1);
    check(staleSdpGen == UsbcRole::kMcaUnknown, "stale SDP across generation gated to unknown");
    check(UsbcRole::classify(true, true, true, true, 3, 1, staleSdpGen) == UsbcRole::kWallCharger,
          "stale SDP across generation cannot wake DWC3 on PD wall charger");
    const uint32_t staleSdpCe = UsbcRole::freshChargerType(true, true, true, true, false, true, 6, 6, 1000, 1200, 1);
    check(staleSdpCe == UsbcRole::kMcaUnknown, "stale SDP during connector_event gated");
    const uint32_t staleSdpAge = UsbcRole::freshChargerType(true, true, true, false, false, true, 6, 6, 1000, 6000, 1);
    check(staleSdpAge == UsbcRole::kMcaUnknown, "expired SDP (>=5s) gated");
    const uint32_t staleSdpUnfresh = UsbcRole::freshChargerType(false, true, true, false, false, true, 6, 6, 1000, 1200, 1);
    check(staleSdpUnfresh == UsbcRole::kMcaUnknown, "stale SDP when !fresh gated");

    const uint32_t stalePpsGen = UsbcRole::freshChargerType(true, true, true, false, false, true, 5, 6, 1000, 1200, 11);
    check(stalePpsGen == UsbcRole::kMcaUnknown, "stale PPS across generation gated to unknown");
    check(UsbcRole::classify(true, true, true, false, 1, 1, stalePpsGen) == UsbcRole::kDataHost,
          "stale PPS across generation cannot lock C-to-C PC in wall-idle");
    check(UsbcRole::classify(true, true, true, false, 2, 0, stalePpsGen) == UsbcRole::kNonPdSink,
          "stale PPS across generation cannot lock BC1.2 PC in wall-idle");
    const uint32_t stalePpsQuar = UsbcRole::freshChargerType(true, true, true, false, true, true, 6, 6, 1000, 1200, 11);
    check(stalePpsQuar == UsbcRole::kMcaUnknown, "stale PPS during quarantine gated");
    const uint32_t stalePpsNoSink = UsbcRole::freshChargerType(true, true, false, false, false, true, 6, 6, 1000, 1200, 11);
    check(stalePpsNoSink == UsbcRole::kMcaUnknown, "stale PPS when !sink gated");
    const uint32_t stalePpsZeroGen = UsbcRole::freshChargerType(true, true, true, false, false, true, 0, 0, 1000, 1200, 11);
    check(stalePpsZeroGen == UsbcRole::kMcaUnknown, "uninitialized gen=0 gated");
    const uint32_t stalePpsClock = UsbcRole::freshChargerType(true, true, true, false, false, true, 6, 6, 2000, 1999, 11);
    check(stalePpsClock == UsbcRole::kMcaUnknown, "future readings timestamp gated");
    const uint32_t freshSdp = UsbcRole::freshChargerType(true, true, true, false, false, true, 6, 6, 1000, 1200, 1);
    check(freshSdp == UsbcRole::kMcaSdp && UsbcRole::classify(true, true, true, false, 2, 0, freshSdp) == UsbcRole::kDataHost,
          "same-gen fresh SDP immediately returns kDataHost");
}

}  // namespace

int main()
{
    testUcsiWakeTracker();
    testUsbcWakeSlot();
    testPresence();
    testUsbcRole();
    if (gFailures) return 1;
    std::printf("usb-host-lpm-ucsi: ok\n");
    return 0;
}
