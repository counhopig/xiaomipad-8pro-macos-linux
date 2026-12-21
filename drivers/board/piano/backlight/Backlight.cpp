// SPDX-License-Identifier: BSD-2-Clause-Patent
// Paired Kinetic KTZ8866 backlight driver for Xiaomi Pad 8 Pro (piano).
// Uses the upstream CoreBrightness interface and the KTZ8866 register protocol from
// datasheet rev 04b and UniXNU-piano/package/PianoBacklight.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "Sm8750BitI2c.h"
#include "Ktz8866Logic.h"
#include "PianoBacklightBoard.h"

namespace {
using sm8750i2c::BitI2c;
using sm8750i2c::I2c;

void delayUs(void *, unsigned us) {
    uint64_t interval = 0;
    nanoseconds_to_absolutetime(uint64_t(us) * 1000ULL, &interval);
    const uint64_t start = mach_absolute_time();
    while (mach_absolute_time() - start < interval) asm volatile("yield");
}

struct Pin {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *regs = nullptr;
    uint32_t original = 0, output = 0, released = 0;
    bool owned = false;

    void write(unsigned word, uint32_t value) {
        regs[word] = value;
        __builtin_arm_dsb(0xf);
    }
    bool acquire(unsigned number) {
        IODeviceMemory *memory = IODeviceMemory::withRange(kTlmm + number * 0x1000ULL, 4096);
        if (!memory) return false;
        map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
        memory->release();
        if (!map) return false;
        regs = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        original = regs[0];
        output = regs[1] & 2u;
        if ((original & (1u << 11)) && !(original & (1u << 12))) {
            OSSafeReleaseNULL(map);
            regs = nullptr;
            return false;
        }
        released = (original & ~0x23fu) | 3u;
        owned = true;
        return true;
    }
    void mux() {
        if (!owned) return;
        write(1, 0);
        write(0, released);
    }
    void restore() {
        if (!owned) return;
        write(0, released);
        write(1, output);
        write(0, original);
    }
    void line(bool high) { write(0, high ? released : (released | (1u << 9))); }
    bool high() const { return regs[1] & 1u; }
    void close() {
        if (owned) {
            restore();
            owned = false;
        }
        OSSafeReleaseNULL(map);
        regs = nullptr;
    }
};

// Primary KTZ8866 (GPIO 70/71, i2c_hub_3) and secondary KTZ8866 (GPIO 0/1, QUP2 SE0).
// Mux TLMM pins only for an I2C burst and restore immediately afterwards.
struct Lamp {
    Pin sda, scl;
    BitI2c bus;
    bool muxed = false;
    using State = pianobacklight::LampState;
    bool acquire(unsigned i) {
        if (!sda.acquire(kPins[i][0]) || !scl.acquire(kPins[i][1])) return false;
        bus.configure({this,
            [](void *ctx, bool high) { static_cast<Lamp *>(ctx)->sda.line(high); },
            [](void *ctx, bool high) { static_cast<Lamp *>(ctx)->scl.line(high); },
            [](void *ctx) { return static_cast<Lamp *>(ctx)->sda.high(); },
            [](void *ctx) { return static_cast<Lamp *>(ctx)->scl.high(); },
            delayUs}, 5, 2000);
        return true;
    }
    void ensureMuxed() {
        if (muxed) return;
        sda.mux();
        scl.mux();
        muxed = true;
        delayUs(nullptr, 12);
    }
    void finishBurst() {
        if (!muxed) return;
        sda.restore();
        scl.restore();
        muxed = false;
    }
    void close() { finishBurst(); scl.close(); sda.close(); }
    bool write(uint8_t reg, uint8_t value) {
        ensureMuxed();
        const uint8_t tx[] = {reg, value};
        return bus.write(kAddress, tx, sizeof(tx)) == I2c::ok;
    }
    bool read(uint8_t reg, uint8_t &value) {
        ensureMuxed();
        return bus.writeRead(kAddress, &reg, 1, &value, 1) == I2c::ok;
    }
};

struct LampArrayIo {
    Lamp *lamps;
    ~LampArrayIo() { finishBurst(); }
    void finishBurst() {
        lamps[0].finishBurst();
        lamps[1].finishBurst();
    }
    bool read(unsigned i, uint8_t reg, uint8_t &value) { return lamps[i].read(reg, value); }
    bool write(unsigned i, uint8_t reg, uint8_t value) { return lamps[i].write(reg, value); }
};

unsigned nearest(uint32_t value, bool byCode) {
    unsigned first = kMinLevel, last = kLastLevel;
    auto at = [byCode](unsigned n) -> uint32_t { return byCode ? kPanel[n].code : kPanel[n].nits; };
    if (value <= at(first)) return first;
    if (value >= at(last)) return last;
    while (last - first > 1) {
        unsigned mid = (first + last) / 2;
        if (at(mid) < value) first = mid;
        else last = mid;
    }
    return value - at(first) <= at(last) - value ? first : last;
}
uint32_t milli(uint32_t fixed) { return (uint64_t(fixed) * 1000 + 32768) >> 16; }

class NativeProperties {
 public:
  explicit NativeProperties(IOService &service) : service_(service), fields_(OSDictionary::withCapacity(6)) {}
  ~NativeProperties() { OSSafeReleaseNULL(fields_); }

  bool range(const char *key, uint32_t min, uint32_t max, uint32_t value)
  {
    OSDictionary *range = OSDictionary::withCapacity(3);
    const bool ok = fields_ && range && put(range, "min", min) && put(range, "max", max)
        && put(range, "value", value) && fields_->setObject(key, range);
    OSSafeReleaseNULL(range);
    return ok;
  }
  bool number(const char *key, uint32_t value) { return put(fields_, key, value); }
  bool scalar(const char *key, uint32_t value) { return service_.setProperty(key, uint64_t(value), 32); }
  bool data(const char *key, const void *bytes, unsigned size)
  {
    OSData *data = OSData::withBytes(bytes, size);
    const bool ok = data && service_.setProperty(key, data);
    OSSafeReleaseNULL(data);
    return ok;
  }
  bool commit(const char *key) { return fields_ && service_.setProperty(key, fields_); }

 private:
  static bool put(OSDictionary *dict, const char *key, uint32_t value)
  {
    OSNumber *number = OSNumber::withNumber(uint64_t(value), 32);
    const bool ok = dict && number && dict->setObject(key, number);
    OSSafeReleaseNULL(number);
    return ok;
  }
  IOService &service_;
  OSDictionary *fields_;
};

}  // namespace

class PianoBacklight : public IOService {
    OSDeclareDefaultStructors(PianoBacklight)
    Lamp lamps[2];
    IOLock *stateLock = nullptr;
    IOLock *hwLock = nullptr;
    bool workerRunning = false;
    bool workerStop = false;
    bool workerDone = false;
    bool pmJoined = false;
    pianobacklight::PolicyState policy{};
    uint64_t failures = 0;
    static void workerEntry(void *self, wait_result_t);
    void workerLoop();
    bool publish(unsigned code, bool calibration);
    bool recordReadback(const Lamp::State readback[2], bool ok, unsigned code, bool on, uint64_t seq);
    bool syncNow(Lamp::State readback[2], bool *okOut = nullptr, bool onlyIfPending = false);
    IOReturn request(bool powerRequest, int64_t value, bool sync);
    void shutdown();
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;
    using IOService::callPlatformFunction;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
};
OSDefineMetaClassAndStructors(PianoBacklight, IOService)

bool PianoBacklight::publish(unsigned code, bool calibration) {
    const uint32_t lo = kPanel[kMinLevel].nits, hi = kPanel[kLastLevel].nits;
    const uint32_t nits = code ? kPanel[nearest(code, true)].nits : 0;
    NativeProperties params(*this);
    if (!params.range("brightness", kPanel[kMinLevel].code, kPanel[kLastLevel].code, code) ||
        !params.range("BrightnessMilliNits", milli(lo), milli(hi), milli(nits)) ||
        !params.commit("IODisplayParameters")) return false;
    if (!calibration) return true;
    const uint32_t table[] = {lo, kPanel[(kMinLevel + kLastLevel) / 2].nits, hi};
    NativeProperties props(*this);
    return props.number("lMinProduct", table[0]) && props.number("lMidProduct", table[1]) &&
        props.number("lMaxProduct", table[2]) && props.number("lMinPanel", table[0]) &&
        props.number("lMidPanel", table[1]) && props.number("lMaxPanel", table[2]) &&
        props.commit("backlight-calibration-parameters") &&
        props.data("backlight-marketing-table", table, sizeof(table)) &&
        props.data("LmaxProduct", &table[2], sizeof(table[2])) &&
        props.scalar("LminProduct", (table[0] + 32768) >> 16) &&
        props.scalar("LmidProduct", (table[1] + 32768) >> 16) &&
        setProperty("backlight-control", true);
}

bool PianoBacklight::recordReadback(const Lamp::State readback[2], bool ok, unsigned code, bool on, uint64_t seq) {
    for (unsigned i = 0; i < 2; ++i) {
        setProperty(i == 0 ? "piano-primary-code" : "piano-secondary-code", uint64_t(readback[i].code), 32);
        setProperty(i == 0 ? "piano-primary-control" : "piano-secondary-control", uint64_t(readback[i].id), 32);
        setProperty(i == 0 ? "piano-primary-sinks" : "piano-secondary-sinks", uint64_t(readback[i].sinks), 32);
    }
    const bool done = ok && publish(on ? code : 0, false);
    if (!done) {
        IOLockLock(stateLock);
        const uint64_t errs = ++failures;
        IOLockUnlock(stateLock);
        setProperty("piano-backlight-errors", errs, 64);
    }
    setProperty("piano-backlight-applied", done);
    setProperty("piano-backlight-request", seq, 64);
    return done;
}

bool PianoBacklight::syncNow(Lamp::State readback[2], bool *okOut, bool onlyIfPending) {
    IOLockLock(hwLock);
    if (onlyIfPending) {
        IOLockLock(stateLock);
        const bool skip = workerStop || !policy.ready || policy.seq == policy.appliedSeq;
        IOLockUnlock(stateLock);
        if (skip) {
            IOLockUnlock(hwLock);
            if (okOut) *okOut = true;
            return true;
        }
    }
    LampArrayIo io{lamps};
    const bool ok = pianobacklight::syncLamps(
        io, [&io](unsigned ms) { io.finishBurst(); IOSleep(ms); }, kSinks,
        [this](bool &r, unsigned &c, bool &o, uint64_t &s) {
            IOLockLock(stateLock);
            r = policy.ready;
            c = policy.wantCode();
            o = policy.wantOn();
            s = policy.seq;
            IOLockUnlock(stateLock);
        },
        [this](uint64_t seq, bool appliedOk, unsigned code, bool on, const Lamp::State rb[2]) {
            const bool done = recordReadback(rb, appliedOk, code, on, seq);
            IOLockLock(stateLock);
            policy.appliedSeq = seq;
            policy.appliedOk = done;
            IOLockUnlock(stateLock);
        },
        readback);
    IOLockUnlock(hwLock);
    if (okOut) *okOut = ok;
    return ok;
}

void PianoBacklight::workerEntry(void *arg, wait_result_t) {
    static_cast<PianoBacklight *>(arg)->workerLoop();
}

// Bit-banged I2C busy-waits for milliseconds; on the shared kernel thread-call pool it starves other callouts.
void PianoBacklight::workerLoop() {
    for (;;) {
        IOLockLock(stateLock);
        while (!workerStop && (!policy.ready || policy.seq == policy.appliedSeq)) {
            IOLockSleep(stateLock, &policy, THREAD_UNINT);
        }
        if (workerStop) {
            workerDone = true;
            IOLockWakeup(stateLock, &workerDone, false);
            IOLockUnlock(stateLock);
            return;
        }
        IOLockUnlock(stateLock);
        Lamp::State readback[2]{};
        (void)syncNow(readback, nullptr, true);
    }
}

IOReturn PianoBacklight::request(bool powerRequest, int64_t value, bool sync) {
    IOLockLock(stateLock);
    if (!policy.ready) { IOLockUnlock(stateLock); return kIOReturnNotReady; }
    unsigned code = 0;
    bool powerOn = false;
    if (powerRequest) powerOn = value != 0;
    else if (value > 0) code = kPanel[nearest(value > INT32_MAX ? INT32_MAX : uint32_t(value), false)].code;
    else if (value == 0) code = 0;
    else { IOLockUnlock(stateLock); return kIOReturnBadArgument; }
    const bool needsSync = policy.updateRequest(powerRequest, code, powerOn, sync);
    if (needsSync && !sync) IOLockWakeup(stateLock, &policy, true);
    IOLockUnlock(stateLock);
    if (!sync || !needsSync) return kIOReturnSuccess;
    Lamp::State readback[2]{};
    return syncNow(readback) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn PianoBacklight::setPowerState(unsigned long powerStateOrdinal, IOService *) {
    const bool wake = powerStateOrdinal != 0;
    IOLockLock(stateLock);
    if (!policy.ready) { IOLockUnlock(stateLock); return kIOPMAckImplied; }
    policy.systemAwake = wake;
    ++policy.seq;
    const uint32_t sleepId = wake ? 0u : ++policy.sleepSeq;
    IOLockUnlock(stateLock);

    Lamp::State readback[2]{};
    bool ok = false;
    (void)syncNow(readback, &ok);
    if (!wake) {
        char line[160];
        pianobacklight::formatSleepLine(line, sizeof(line), sleepId, ok, readback);
        IOLog("%s\n", line);
    }
    return kIOPMAckImplied;
}

IOReturn PianoBacklight::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) {
    if (name && name->isEqualTo("PianoBacklightNits")) return request(false, int32_t(uintptr_t(p1)), false);
    if (name && name->isEqualTo("PianoBacklightDisplay")) return request(true, uintptr_t(p1) != 0, p4 != nullptr);
    return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

bool PianoBacklight::start(IOService *provider) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("piano-backlight", &enabled, sizeof(enabled)) || enabled != 2) return false;
    if (!IOService::start(provider)) return false;
    stateLock = IOLockAlloc();
    hwLock = IOLockAlloc();
    Lamp::State s[2]{};
    LampArrayIo io{lamps};
    if (!stateLock || !hwLock || !lamps[0].acquire(0) || !lamps[1].acquire(1) ||
        !pianobacklight::readLampState(io, 0, s[0]) || !pianobacklight::readLampState(io, 1, s[1]) ||
        !s[0].validId() || !s[1].validId()) {
        IOLog("PianoBacklight: KTZ8866 probe failed (id 0x%x/0x%x)\n", unsigned(s[0].id), unsigned(s[1].id));
        shutdown();
        return false;
    }
    policy.target = s[0].code ? s[0].code : kPanel[kBootLevel].code;
    policy.displayPower = s[0].on();
    policy.systemAwake = true;
    Lamp::State rb[2]{};
    if (!pianobacklight::applyLamps(io, [&io](unsigned ms) { io.finishBurst(); IOSleep(ms); }, policy.target, policy.displayPower, kSinks, rb) ||
        !publish(policy.displayPower ? policy.target : 0, true)) {
        shutdown();
        return false;
    }
    const bool initialApplied = recordReadback(rb, true, policy.target, policy.displayPower, 0u);
    IOLockLock(stateLock);
    policy.appliedSeq = 0u;
    policy.appliedOk = initialApplied;
    workerStop = false;
    workerDone = false;
    workerRunning = true;
    IOLockUnlock(stateLock);
    thread_t worker = nullptr;
    if (kernel_thread_start(workerEntry, this, &worker) != KERN_SUCCESS) {
        IOLog("PianoBacklight: failed to start worker thread\n");
        IOLockLock(stateLock);
        workerRunning = false;
        IOLockUnlock(stateLock);
        shutdown();
        return false;
    }
    thread_set_thread_name(worker, "PianoBacklight");
    thread_deallocate(worker);
    IOLockLock(stateLock);
    policy.ready = true;
    IOLockUnlock(stateLock);

    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMPowerOn | kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
    };
    PMinit();
    pmJoined = true;
    if (auto *plat = IOService::getPlatform()) plat->PMRegisterDevice(provider, this);
    if (registerPowerDriver(this, states, 2) == kIOReturnSuccess) changePowerStateTo(1);

    registerService();
    IOLog("PianoBacklight: paired KTZ8866 ready (id 0x%x/0x%x), inherited code %u, display power %u, en 0x%x/0x%x\n",
          unsigned(rb[0].id), unsigned(rb[1].id), policy.target, unsigned(policy.displayPower),
          unsigned(rb[0].sinks), unsigned(rb[1].sinks));
    return true;
}

void PianoBacklight::shutdown() {
    bool wasReady = false;
    if (stateLock) {
        IOLockLock(stateLock);
        wasReady = policy.ready;
        policy.systemAwake = false;
        ++policy.seq;
        IOLockUnlock(stateLock);
    }
    if (wasReady && hwLock) {
        Lamp::State rb[2]{};
        (void)syncNow(rb);
    }
    if (stateLock) {
        IOLockLock(stateLock);
        policy.ready = false;
        workerStop = true;
        IOLockWakeup(stateLock, &policy, false);
        while (workerRunning && !workerDone) {
            IOLockSleep(stateLock, &workerDone, THREAD_UNINT);
        }
        workerRunning = false;
        IOLockUnlock(stateLock);
    }
    if (pmJoined) {
        pmJoined = false;
        PMstop();
    }
    for (Lamp &lamp : lamps) lamp.close();
}
void PianoBacklight::stop(IOService *provider) { shutdown(); IOService::stop(provider); }
void PianoBacklight::free() {
    shutdown();
    if (stateLock) { IOLockFree(stateLock); stateLock = nullptr; }
    if (hwLock) { IOLockFree(hwLock); hwLock = nullptr; }
    IOService::free();
}
