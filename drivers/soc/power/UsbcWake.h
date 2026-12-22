// SPDX-License-Identifier: BSD-2-Clause-Patent
// Event-driven UCSI observation wake slot and change tracker shared between PianoPower and Sm8750UsbHost, and the USB-C presence
// word PianoPower publishes for Sm8750Dwc3.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#endif

namespace pianopower {

// The port as UCSI last confirmed it, in one word PianoPower's worker alone writes (on IOResources as kResource): bits 1:0 the
// state, bits 31:2 the detaches, each a port read empty after a partner or after not knowing. Known: a committed connector status
// stands (no failure, link change or change indication since). Sm8750Dwc3 ends its session at a detach, as Linux's dwc3-qcom does
// when the role leaves device; a refresh or a repeated status changes nothing.
struct UsbcPresence {
    static constexpr const char *kResource = "PianoUsbcPresence";
    static constexpr uint32_t kUnknown = 0, kEmpty = 1, kPartner = 2;

    static uint32_t next(uint32_t word, bool known, bool connected)
    {
        const uint32_t state = !known ? kUnknown : connected ? kPartner : kEmpty;
        return ((word & ~3u) + (state == kEmpty && (word & 3u) != kEmpty ? 4u : 0u)) | state;
    }
    static uint32_t detaches(uint32_t word) { return word >> 2; }
    static bool empty(uint32_t word) { return (word & 3u) == kEmpty; }
#ifdef KERNEL
    // A reader's copy of the word: found on IOResources once PianoPower's worker has published it (it stays for the boot), read
    // with acquire against the worker's release store. False and 0 until then, and without PianoPower.
    static bool read(uint32_t *word)
    {
        static const volatile uint32_t *published;
        if (!published)
            if (OSData *d = OSDynamicCast(OSData, IOService::getResourceService()->getProperty(kResource)))
                if (d->getLength() == sizeof(uint32_t)) published = static_cast<const volatile uint32_t *>(d->getBytesNoCopy());
        *word = published ? __atomic_load_n(published, __ATOMIC_ACQUIRE) : 0;
        return published != nullptr;
    }
#endif
};

// Fresh USB-C partner/power role published by PianoPower alongside PianoUsbcPresence
// so Sm8750Dwc3 can release DCTL.RUN_STOP (D+ pull-up) on wall chargers without losing
// PC/COM7 across transient UCSI stale (fresh=0) refresh windows.
struct UsbcRole {
    static constexpr const char *kResource = "PianoUsbcRole";
    static constexpr uint32_t kUnknown = 0;        // UCSI not fresh / notify pending: hold state
    static constexpr uint32_t kEmpty = 1;          // fresh & !connected
    static constexpr uint32_t kWallCharger = 2;    // fresh & connected & sink & pd & partner != DFP/Debug
    static constexpr uint32_t kTypec3Charger = 3;  // fresh & connected & sink & !pd & mode==TypeC 3.0A & partner != DFP/Debug
    static constexpr uint32_t kDataHost = 4;       // fresh & connected & partner in {DFP, Debug}
    static constexpr uint32_t kNonPdSink = 5;      // fresh & connected & sink & !pd & mode != TypeC 3.0A & partner != DFP/Debug
    static constexpr uint32_t kOther = 6;          // fresh & connected & !sink (provider / OTG)

    static constexpr uint32_t kMcaUnknown = 0;
    static constexpr uint32_t kMcaSdp = 1;
    static constexpr uint32_t kMcaCdp = 2;
    static constexpr uint64_t kReadingsMaxAgeMs = 5000u; // matches PianoPower.cpp:1565 review freshness window (commit dc7ab7f7)

    static uint32_t freshChargerType(bool fresh, bool connected, bool sink,
                                     bool connectorEvent, bool quarantined,
                                     bool hasReadings, uint32_t readingsGen, uint32_t contractGen,
                                     uint64_t readingsAt, uint64_t now, uint32_t readingsType)
    {
        if (!fresh || !connected || !sink || connectorEvent || quarantined) return kMcaUnknown;
        if (!hasReadings || !readingsGen || readingsGen != contractGen) return kMcaUnknown;
        if (now < readingsAt || now - readingsAt >= kReadingsMaxAgeMs) return kMcaUnknown;
        return readingsType;
    }

    static uint32_t classify(bool fresh, bool connected, bool sink, bool pd,
                             uint32_t powerMode, uint32_t partnerType,
                             uint32_t chargerType = kMcaUnknown)
    {
        if (!fresh) return kUnknown;
        if (!connected) return kEmpty;
        // Confirmed SDP/CDP data host always wins, including PD docks/PCs.
        if (chargerType == kMcaSdp || chargerType == kMcaCdp) return kDataHost;
        // Explicit debug accessory with no charger classification stays data host.
        if (partnerType == 5u && chargerType == kMcaUnknown) return kDataHost;
        if (!sink) return kOther;
        // PD wall chargers can report partnerType=1 (DFP) or bounce across op=0/2/3/4/5.
        if (pd) return kWallCharger;
        if (chargerType != kMcaUnknown) return kWallCharger; // DCP/FLOAT/HVDCP*/TypeC/PD/PPS/PD_VERIFY/ACA/DCP_B
        // With chargerType still unknown, hold on unnegotiated op=0 and pre-PD Type-C 3.0A (op=5).
        if (powerMode == 0u) return kUnknown;
        if (powerMode == 5u) return kTypec3Charger; // UCSI kModeTypec3_0 (transient before PD on wall chargers)
        if (partnerType == 1u) return kDataHost;    // UCSI kPartnerDfp (non-PD C-to-C host)
        if (powerMode == 1u || powerMode == 2u) return kNonPdSink; // fallback until BC1.2 reports SDP/CDP/DCP
        return kUnknown;
    }
#ifdef KERNEL
    static bool read(uint32_t *word)
    {
        static const volatile uint32_t *published;
        if (!published)
            if (OSData *d = OSDynamicCast(OSData, IOService::getResourceService()->getProperty(kResource)))
                if (d->getLength() == sizeof(uint32_t)) published = static_cast<const volatile uint32_t *>(d->getBytesNoCopy());
        *word = published ? __atomic_load_n(published, __ATOMIC_ACQUIRE) : kUnknown;
        return published != nullptr;
    }
#endif
};

struct UsbcWakeKey {
    bool ready = false;
    bool valid = false;
    uint32_t pd = 0;
    uint32_t generation = 0;
    uint16_t ucsiVersion = 0;
    uint8_t connector = 0;
    uint8_t statusBytes = 0;
    uint8_t status[16] = {};

    bool operator==(const UsbcWakeKey &o) const
    {
        if (ready != o.ready || valid != o.valid || pd != o.pd || generation != o.generation ||
            ucsiVersion != o.ucsiVersion || connector != o.connector || statusBytes != o.statusBytes)
            return false;
        for (unsigned i = 0; i < 16; ++i)
            if (status[i] != o.status[i]) return false;
        return true;
    }
    bool operator!=(const UsbcWakeKey &o) const { return !(*this == o); }
};

struct UsbcWakeTracker {
    bool initialized = false;
    UsbcWakeKey last{};

    bool observe(const UsbcWakeKey &next)
    {
        if (!initialized || next != last) {
            initialized = true;
            last = next;
            return true;
        }
        return false;
    }
};

struct UsbcWakeSlot {
    uint32_t claimed = 0;
    void (*wake)(void *) = nullptr;
    void *ctx = nullptr;

    bool attach(void (*fn)(void *), void *arg)
    {
        if (!fn) return false;
        uint32_t expected = 0;
        if (!__atomic_compare_exchange_n(&claimed, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return false;
        ctx = arg;
        __atomic_store_n(&wake, fn, __ATOMIC_RELEASE);
        return true;
    }

    void notify()
    {
        void (*fn)(void *) = __atomic_load_n(&wake, __ATOMIC_ACQUIRE);
        if (fn) fn(ctx);
    }
};

}  // namespace pianopower
