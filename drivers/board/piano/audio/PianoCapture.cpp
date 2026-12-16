// SPDX-License-Identifier: GPL-2.0-or-later
// Piano (Xiaomi Pad 8 Pro, SM8750) LPASS VA macro + LPI DMIC capture hardware backend.
// Accessed only while CapturePipeline holds PRM LPASS macro/dcodec votes and TX core MCLK.
#include <IOKit/IOService.h>
#include "Hardware.h"
#include "ErhaiAudioBoard.h"
#include "CaptureHardware.h"
#include "AudioVa.h"

namespace erhai {
namespace {

Mmio gVaMacro;
Mmio gLpiPins[AUDIO_VA_PINS];
AudioVaPin gPinSpecs[AUDIO_VA_PINS];
AudioVaPinState gPinStates[AUDIO_VA_PINS];
unsigned gPinCount;
bool gOnline;
unsigned gStarts;
unsigned gStops;

uint32_t vaRead(void *, uint32_t off) {
    return gVaMacro.read(off);
}

void vaWrite(void *, uint32_t off, uint32_t value) {
    gVaMacro.write(off, value);
}

void vaSleep(void *, uint32_t us) {
    if (us >= 1000u) IOSleep(us / 1000u);
    if (us % 1000u) IODelay(us % 1000u);
}

uint32_t lpiRead(void *, unsigned pin, unsigned off) {
    return gLpiPins[pin].read(off);
}

void lpiWrite(void *, unsigned pin, unsigned off, uint32_t value) {
    gLpiPins[pin].write(off, value);
}

const AudioVaIo kVaIo = {nullptr, vaRead, vaWrite, vaSleep};
const AudioVaPinIo kLpiIo = {nullptr, lpiRead, lpiWrite};

void unmapAll() {
    for (unsigned i = 0; i < gPinCount; ++i) gLpiPins[i].close();
    gVaMacro.close();
    gPinCount = 0;
}

}  // namespace

int captureHardwareOn(void *owner) {
    auto *service = static_cast<IOService *>(owner);
    if (gOnline) return 0;

    constexpr int kRoute = ERHAI_AUDIO_MIC_ROUTE;
    constexpr unsigned kGain = ERHAI_AUDIO_VA_GAIN;
    gPinCount = audio_va_pins(kRoute, gPinSpecs);
    if (!gPinCount || gPinCount > AUDIO_VA_PINS) {
        if (service) service->setProperty("CaptureHardwarePhase", "invalid VA DMIC route");
        return -5;
    }
    if (!gVaMacro.open(ERHAI_AUDIO_VA_MACRO, 0x1000u)) {
        if (service) service->setProperty("CaptureHardwarePhase", "VA macro map failed");
        gPinCount = 0;
        return -5;
    }
    for (unsigned i = 0; i < gPinCount; ++i) {
        const uint64_t pa = ERHAI_AUDIO_LPI_TLMM + uint64_t(gPinSpecs[i].gpio) * 0x1000u;
        if (!gLpiPins[i].open(pa, 0x1000u)) {
            if (service) service->setProperty("CaptureHardwarePhase", "LPI DMIC pin map failed");
            unmapAll();
            return -5;
        }
    }

    const unsigned pinErrors = audio_va_pin_apply(&kLpiIo, gPinSpecs, gPinStates, gPinCount);
    AudioVaReadback rb = {};
    const int vaRc = pinErrors ? -1 : audio_va_on(&kVaIo, kGain, kRoute, &rb);
    if (vaRc) {
        const unsigned restoreErrors = audio_va_pin_restore(&kLpiIo, gPinStates, gPinCount);
        IOLog("ErhaiAudio: VA DMIC enable failed route %d pinErrors %u vaRc %d restoreErrors %u\n",
              kRoute, pinErrors, vaRc, restoreErrors);
        unmapAll();
        if (service) service->setProperty("CaptureHardwarePhase", pinErrors ? "LPI DMIC pin setup failed" : "VA macro enable failed");
        return -5;
    }

    gOnline = true;
    if (service) {
        service->setProperty("CaptureHardwareStarts", ++gStarts, 32);
        service->setProperty("CaptureVaRoute", uint32_t(kRoute), 32);
        service->setProperty("CaptureVaGain", kGain, 32);
        service->setProperty("CaptureHardwarePhase", "VA DMIC DEC0/DEC1 active");
    }
    return 0;
}

int captureHardwareOff(void *owner) {
    auto *service = static_cast<IOService *>(owner);
    if (!gOnline) return 0;

    constexpr int kRoute = ERHAI_AUDIO_MIC_ROUTE;
    AudioVaReadback rb = {};
    const int vaRc = audio_va_off(&kVaIo, kRoute, &rb);
    const unsigned pinErrors = audio_va_pin_restore(&kLpiIo, gPinStates, gPinCount);
    unmapAll();
    gOnline = false;

    if (service) {
        service->setProperty("CaptureHardwareStops", ++gStops, 32);
        service->setProperty("CaptureHardwarePhase", (vaRc || pinErrors) ? "idle (restore mismatch)" : "idle");
    }
    if (vaRc || pinErrors) {
        IOLog("ErhaiAudio: VA DMIC disable warning vaRc %d pinErrors %u\n", vaRc, pinErrors);
        return -5;
    }
    return 0;
}

}  // namespace erhai
