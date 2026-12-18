// SPDX-License-Identifier: GPL-2.0-or-later
// Piano (Xiaomi Pad 8 Pro, SM8750) FourSemi FS19xx quad amplifier and TDM pin backend
// for PianoAudio, reusing the hardware-verified Fs19xx, AudioAmps and AudioSafety cores.
#include <IOKit/IOLib.h>
#include <libkern/libkern.h>
#include "Hardware.h"
#include "PianoAudioBoard.h"
#include "Fs19xxPresetData.h"
#include "PianoPins.h"
#include "BitI2c.h"
#include "AudioAmps.h"
#include "AudioSafety.h"
#include "AudioSha256.h"
#if !PIANO_FS19XX_EMBEDDED_PRESET
#include "AudioPreset.h"
#include "FatVolume.h"

extern "C" {
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks);
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst);
}
#endif

namespace piano {
namespace {

struct Pin {
    Mmio reg;
    uint32_t ctl;
    uint32_t io;
};

#if !PIANO_FS19XX_EMBEDDED_PRESET
struct Partition {
    uint32_t lun;
    uint64_t first;
    uint64_t cached;
    uint8_t block[4096];
};
#endif

constexpr unsigned kI2cHalfUs = 3;
constexpr unsigned kI2cStretchUs = 2000;
constexpr unsigned kAmpCount = AUDIO_AMPS;

Pin gSda, gScl;
Pin gReset[kAmpCount];
Pin gTdm[4];
sm8750audio::BitI2c gI2c;
bool gBusMapped;
bool gBusMuxed;
AudioAmps gAmps;
bool gAmpsInitialized;
AudioChain gSafetyChain;
bool gSafetyReady;

#if !PIANO_FS19XX_EMBEDDED_PRESET
uint8_t *gEspPreset;
uint32_t gEspPresetBytes;
#endif

void delayUs(void *, unsigned us) {
    uint64_t interval = 0;
    nanoseconds_to_absolutetime(uint64_t(us) * 1000u, &interval);
    const uint64_t start = mach_absolute_time();
    while (mach_absolute_time() - start < interval) {
        asm volatile("yield");
    }
}

void sleepUs(void *, uint32_t us) {
    if (us >= 1000u) IOSleep(us / 1000u);
    if (us % 1000u) IODelay(us % 1000u);
}

bool mapPin(Pin &pin, unsigned number, bool refuseForeign) {
    if (pin.reg.map) return true;
    if (!pin.reg.open(PIANO_AUDIO_TLMM + uint64_t(number) * 0x1000u, 0x1000u)) {
        IOLog("PianoAudio: gpio%u map failed\n", number);
        return false;
    }
    pin.ctl = pin.reg.read(0);
    pin.io = pin.reg.read(4);
    if (refuseForeign && pianoaudio::foreign(pin.ctl)) {
        IOLog("PianoAudio: gpio%u is routed to island TLMM (ctl %#x), refusing\n", number, pin.ctl);
        pin.reg.close();
        return false;
    }
    return true;
}

void restorePin(Pin &pin) {
    if (!pin.reg.map) return;
    pin.reg.write(4, pin.io & 2u);
    pin.reg.write(0, pin.ctl);
    pin.reg.close();
}

void setLine(Pin &pin, bool release) {
    pin.reg.write(0, pianoaudio::i2cCtl(pin.ctl, !release));
}

void ensureBusMuxed() {
    if (gBusMuxed) return;
    gSda.reg.write(4, 0);
    gScl.reg.write(4, 0);
    setLine(gSda, true);
    setLine(gScl, true);
    gBusMuxed = true;
    delayUs(nullptr, 4u * kI2cHalfUs);
}

void restoreBus() {
    if (!gBusMuxed) return;
    gSda.reg.write(4, gSda.io & 2u);
    gSda.reg.write(0, gSda.ctl);
    gScl.reg.write(4, gScl.io & 2u);
    gScl.reg.write(0, gScl.ctl);
    gBusMuxed = false;
}

int busTransfer(void *, uint8_t address, const uint8_t *out, uint32_t outLen, uint8_t *in, uint32_t inLen) {
    if (!gBusMapped) return -1;
    ensureBusMuxed();
    const sm8750audio::I2c r = inLen ? gI2c.writeRead(address, out, outLen, in, inLen)
                                     : gI2c.write(address, out, outLen);
    return r == sm8750audio::I2c::ok ? 0 : -1;
}

void busDone(void *) {
    restoreBus();
}

int ampReset(void *, unsigned slot, int release) {
    if (slot >= kAmpCount) return -1;
    const unsigned gpio = piano_amp_reset_gpios[slot];
    if (!mapPin(gReset[slot], gpio, false)) return -1;
    Pin &pin = gReset[slot];
    // Write output level before enabling output to avoid a glitch; claim eGPIO on gpio107/108.
    pin.reg.write(4, pianoaudio::resetIo(release != 0));
    pin.reg.write(0, pianoaudio::resetCtl(pin.ctl));
    return 0;
}

const Fs19xxBus kFsBus = {nullptr, busTransfer, sleepUs};
const AudioAmpsIo kAmpsIo = {nullptr, &kFsBus, ampReset, busDone};

#if !PIANO_FS19XX_EMBEDDED_PRESET
int partitionRead(void *context, uint64_t offset, void *to, size_t length) {
    auto *p = static_cast<Partition *>(context);
    auto *out = static_cast<uint8_t *>(to);
    while (length) {
        const uint64_t lba = offset / 4096u;
        const size_t within = size_t(offset % 4096u);
        if (p->cached != lba) {
            p->cached = ~0ull;
            if (!native_ufs_part_read(p->lun, p->first + lba, 1, p->block)) return -1;
            p->cached = lba;
        }
        const size_t take = (4096u - within) < length ? (4096u - within) : length;
        memcpy(out, p->block + within, take);
        out += take;
        offset += take;
        length -= take;
    }
    return 0;
}

bool loadPresetFromEsp(const uint8_t **data, uint32_t *size) {
    if (gEspPreset && gEspPresetBytes) {
        *data = gEspPreset;
        *size = gEspPresetBytes;
        return true;
    }
    static const char *const kPartitions[] = {"macos_esp", "esp"};
    static const char *const kPaths[] = {
        "EFI/UniXNU/firmware/PianoAudio/fs19xx.fsm",
        "EFI/UniXNU/piano-fs19xx.fsm",
        "EFI/DARWIN/piano-fs19xx.fsm",
    };

    uint32_t lun = 0;
    uint64_t first = 0, blocks = 0;
    const char *foundPart = nullptr;
    for (const char *partName : kPartitions) {
        if (native_ufs_part_find(partName, &lun, &first, &blocks)) {
            foundPart = partName;
            break;
        }
    }
    if (!foundPart) {
        IOLog("PianoAudio: FS19xx preset ESP partition not available yet\n");
        return false;
    }

    auto *part = IOMallocType(Partition);
    auto *vol = IOMallocType(FatVolume);
    auto *buf = static_cast<uint8_t *>(IOMallocData(AUDIO_PRESET_MAX_BYTES));
    bool loaded = false;
    uint32_t loadedBytes = 0;

    if (part && vol && buf) {
        part->lun = lun;
        part->first = first;
        part->cached = ~0ull;
        if (fat_mount(vol, blocks * 4096ull, partitionRead, part) == FatOk) {
            for (const char *path : kPaths) {
                uint32_t n = 0;
                const int rc = audio_preset_load(vol, path, buf, AUDIO_PRESET_MAX_BYTES, &n);
                if (rc == AP_OK) {
                    loaded = true;
                    loadedBytes = n;
                    IOLog("PianoAudio: loaded FS19xx preset from %s:%s (%u bytes)\n", foundPart, path, n);
                    break;
                }
            }
            if (!loaded) {
                IOLog("PianoAudio: FS19xx preset not found on %s (expected EFI/UniXNU/firmware/PianoAudio/fs19xx.fsm)\n",
                      foundPart);
            }
        } else {
            IOLog("PianoAudio: failed to mount FAT volume on %s\n", foundPart);
        }
    }

    if (part) IOFreeType(part, Partition);
    if (vol) IOFreeType(vol, FatVolume);
    if (!loaded) {
        if (buf) IOFreeData(buf, AUDIO_PRESET_MAX_BYTES);
        return false;
    }

    gEspPreset = buf;
    gEspPresetBytes = loadedBytes;
    *data = gEspPreset;
    *size = gEspPresetBytes;
    return true;
}
#endif

bool acquirePreset(const uint8_t **data, uint32_t *size) {
#if PIANO_FS19XX_EMBEDDED_PRESET
    *data = piano_fs19xx_preset_bytes;
    *size = piano_fs19xx_preset_size;
    return true;
#else
    return loadPresetFromEsp(data, size);
#endif
}

bool initBus() {
    if (gBusMapped) return true;
    if (!mapPin(gSda, piano_i2c_pins[0], true) || !mapPin(gScl, piano_i2c_pins[1], true)) {
        restorePin(gSda);
        restorePin(gScl);
        return false;
    }
    gI2c.configure({nullptr,
                    [](void *, bool release) { setLine(gSda, release); },
                    [](void *, bool release) { setLine(gScl, release); },
                    [](void *) { return (gSda.reg.read(4) & 1u) != 0; },
                    [](void *) { return (gScl.reg.read(4) & 1u) != 0; },
                    delayUs},
                   kI2cHalfUs, kI2cStretchUs);
    gBusMapped = true;
    return true;
}

}  // namespace

bool tdmPins(bool enable) {
    if (!enable) {
        for (auto &pin : gTdm) restorePin(pin);
        return true;
    }
    for (unsigned i = 0; i < 4u; ++i) {
        Pin &pin = gTdm[i];
        if (!mapPin(pin, piano_tdm_pins[i], true)) {
            tdmPins(false);
            return false;
        }
        const uint32_t cfg = pianoaudio::tdmCtl(pin.ctl);
        pin.reg.write(0, cfg);
        if (pin.reg.read(0) != cfg) {
            IOLog("PianoAudio: TDM gpio%u CTL readback mismatch\n", piano_tdm_pins[i]);
            tdmPins(false);
            return false;
        }
    }
    return true;
}

bool ampsProbe() {
    if (!initBus()) return false;
    if (!gAmpsInitialized) {
        audio_amps_init(&gAmps, &kAmpsIo);
        gAmpsInitialized = true;
    }
    const unsigned present = audio_amps_probe(&gAmps);
    const unsigned allMask = (1u << kAmpCount) - 1u;
    if (present != allMask) {
        IOLog("PianoAudio: FS19xx probe mask %#x (expected %#x)\n", present, allMask);
        audio_amps_hold(&gAmps);
        return false;
    }
    const uint8_t *preset = nullptr;
    uint32_t presetBytes = 0;
    if (!acquirePreset(&preset, &presetBytes)) {
        audio_amps_hold(&gAmps);
        return false;
    }
    const int rc = audio_amps_configure(&gAmps, preset, presetBytes, 0);
    if (rc != AudioAmpsOk) {
        IOLog("PianoAudio: FS19xx configure failed: %s (preset: %s, fsm: %s)\n",
              audio_amps_error(rc), audio_preset_error(gAmps.preset), fsm_error(gAmps.preset_fsm));
        return false;
    }
    IOLog("PianoAudio: all four FS19xx identified (0x35/0x37/0x34/0x36), stock preset configured, I2C hub pins restored\n");
    return true;
}

int ampsOn(void *) {
    if (!gAmpsInitialized || gAmps.configured != ((1u << kAmpCount) - 1u)) return -1;
    // Without ADSP VI speaker protection, cap amplifier gain at FS19XX_GAIN_CAP (231, -9 dB).
    int rc = audio_amps_start_capped(&gAmps, FS19XX_GAIN_CAP, FS19XX_GAIN_CAP);
    if (rc != AudioAmpsOk) {
        IOLog("PianoAudio: FS19xx start failed: %s\n", audio_amps_error(rc));
        return -1;
    }
    rc = audio_amps_unmute(&gAmps);
    if (rc != AudioAmpsOk) {
        IOLog("PianoAudio: FS19xx unmute failed: %s\n", audio_amps_error(rc));
        return -1;
    }
    const unsigned readBad = audio_amps_read(&gAmps);
    const unsigned checkBad = readBad ? readBad : audio_amps_check(&gAmps);
    if (checkBad) {
        IOLog("PianoAudio: FS19xx status check failed (mask %#x), shutting down amplifiers\n", checkBad);
        audio_amps_off(&gAmps);
        return -1;
    }
    return 0;
}

int ampsOff(void *) {
    if (!gAmpsInitialized) return 0;
    const unsigned bad = audio_amps_off(&gAmps);
    if (bad) {
        IOLog("PianoAudio: FS19xx shutdown bus error mask %#x (held in reset)\n", bad);
        return -1;
    }
    return 0;
}

void playbackFilterReset() {
    audio_chain_init(&gSafetyChain, 4u);
    audio_chain_set_ceiling(&gSafetyChain, AUDIO_CEILING_MAX);
    audio_chain_set_gain(&gSafetyChain, AUDIO_Q15_ONE);
    gSafetyReady = true;
}

void playbackFilter(int16_t *quadFrames, unsigned frames) {
    if (!gSafetyReady) playbackFilterReset();
    audio_chain_run(&gSafetyChain, quadFrames, frames);
}

}  // namespace piano
