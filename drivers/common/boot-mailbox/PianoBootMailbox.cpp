// SPDX-License-Identifier: BSD-2-Clause-Patent
// PianoBootMailbox: PMIC SDAM2 boot mailbox service for macOS at EL1.
//
// Reads board parameters from /chosen/piano-boot in gIODTPlane:
//   - sdam-ppid (u64, required, 0x001..0xFFF)
//   - sdam-offset (u64, required, 0x40..0x78)
//   - sdam-stage-offset (u64, optional, 0x45..0x7E): 2-byte boot-stage marker (+0 current, +1 previous)
//   - sdam-trial-offset (u64, optional, 0x45..0x7E): 2-byte trial ack pair ([val, ~val])
//   - installed-os (u32 LE, optional, default 0): bit STAGE0_ID_* bitmap written
//     by UEFI DarwinLoader once per boot.
//
// Actions via IORegistryEntrySetCFProperties:
//   - "request-next" = "macos" | "linux" | "android" | "menu" | "fastboot" | "none"
//     (root or the console user, CallerPrivilege.h): rejects OS targets not
//     present in installed-os, writes the Stage 0 one-shot request to PMIC
//     SDAM2 via serialized kernel SPMI helpers and clears the guard; for
//     "fastboot" sets the PMIC restart reason byte (PPID 0x071 reg 0x48) to
//     bootloader (2) and freezes boot-guard reason resets; a pending "fastboot"
//     request is cleared on kIOMessageSystemWillPowerOff so powering off never
//     enters fastboot on the next cold boot; or clears any pending request
//     when given "none".
//   - "clear-attempts" = true (root or the console user, for the
//     LoginWindow/Aqua LaunchAgent): clears the
//     SDAM2 attempt counters once macOS reaches the login window or desktop.
//
// Read-only IORegistry properties:
//   - "have-android" (boolean): STAGE0_ID_ANDROID bit from installed-os.
//   - "have-linux" (boolean): STAGE0_ID_LINUX bit from installed-os.
//   - "have-fastboot" (boolean): always true when this mailbox is active.
//   - "pending-next" (string, present only while a valid request exists):
//     "macos" | "linux" | "android" | "menu" | "fastboot".

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/libkern.h>

#include "../../../boot/stage0/handoff.h"
#include "BootInventory.h"
#include "BootEvidence.h"
#include <Sm8750PowerContract.h>
#include <Sm8750SdamAbi.h>
#include "../privilege/CallerPrivilege.h"

extern "C" {
int kernel_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
}

namespace {

constexpr uint16_t kRestartReasonPpid = 0x071u;
constexpr uint8_t  kRestartReasonReg = 0x48u;
constexpr uint8_t  kRestartReasonNormal = 0u;
constexpr uint8_t  kRestartReasonBootloader = 2u;

unsigned parseTargetName(const char *s)
{
    if (!s) return STAGE0_ID_NONE;
    if (strcasecmp(s, "android") == 0) return STAGE0_ID_ANDROID;
    if (strcasecmp(s, "macos") == 0) return STAGE0_ID_MACOS;
    if (strcasecmp(s, "linux") == 0 || strcasecmp(s, "ubuntu") == 0) return STAGE0_ID_LINUX;
    if (strcasecmp(s, "menu") == 0) return STAGE0_ID_MENU;
    return STAGE0_ID_NONE;
}

const char *targetName(unsigned id)
{
    switch (id) {
    case STAGE0_ID_ANDROID: return "android";
    case STAGE0_ID_MACOS:   return "macos";
    case STAGE0_ID_LINUX:   return "linux";
    case STAGE0_ID_MENU:    return "menu";
    default:                return nullptr;
    }
}

bool readDtU32(IORegistryEntry *node, const char *name, uint32_t &out)
{
    auto *data = OSDynamicCast(OSData, node->getProperty(name));
    if (!data) return false;
    return piano_boot_decode_installed_os(
        static_cast<const uint8_t *>(data->getBytesNoCopy()),
        data->getLength(),
        &out);
}

bool readDtU64(IORegistryEntry *node, const char *name, uint64_t &out)
{
    auto *data = OSDynamicCast(OSData, node->getProperty(name));
    if (!data || data->getLength() != 8) return false;
    const auto *b = static_cast<const uint8_t *>(data->getBytesNoCopy());
    out = 0;
    for (unsigned i = 0; i < 8; ++i) {
        out |= static_cast<uint64_t>(b[i]) << (i * 8);
    }
    return true;
}

}  // namespace

class PianoBootMailbox : public IOService {
    OSDeclareDefaultStructors(PianoBootMailbox)

private:
    IOLock   *fLock;
    uint16_t  fSdamPpid;
    uint8_t   fSdamOffset;
    uint8_t   fSdamTrialOffset;
    uint32_t  fInstalledOs;
    bool      fFastbootPending;
    bool      fPmJoined;
    uint8_t   fEvidence[96];
    uint8_t   fPrevEvidence[48];

    static int sdamRead8(void *ctx, stage0_u8 reg, stage0_u8 *val);
    static int sdamWrite8(void *ctx, stage0_u8 reg, stage0_u8 val);
    struct stage0_sdam_io sdamIo();
    int writeRestartReasonLocked(uint8_t reason);

    void publishPendingLocked();

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;
    void systemWillShutdown(IOOptionBits specifier) override;
    bool serializeProperties(OSSerialize *stream) const override;
    IOReturn setProperties(OSObject *properties) override;
};

OSDefineMetaClassAndStructors(PianoBootMailbox, IOService)

int PianoBootMailbox::sdamRead8(void *ctx, stage0_u8 reg, stage0_u8 *val)
{
    auto *self = static_cast<PianoBootMailbox *>(ctx);
    uint8_t v = 0;
    if (sm8750_sdam_read8(self->fSdamPpid, reg, &v) != 0) return -1;
    *val = v;
    return 0;
}

int PianoBootMailbox::sdamWrite8(void *ctx, stage0_u8 reg, stage0_u8 val)
{
    auto *self = static_cast<PianoBootMailbox *>(ctx);
    return sm8750_sdam_write8(self->fSdamPpid, reg, val) == 0 ? 0 : -1;
}

struct stage0_sdam_io PianoBootMailbox::sdamIo()
{
    struct stage0_sdam_io io = { sdamRead8, sdamWrite8, this, fSdamOffset };
    return io;
}

IOService *PianoBootMailbox::probe(IOService *provider, SInt32 *score)
{
    if (!OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
    IORegistryEntry *node = IORegistryEntry::fromPath("/chosen/piano-boot", gIODTPlane);
    if (!node) return nullptr;
    node->release();
    return IOService::probe(provider, score);
}

bool PianoBootMailbox::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;

    IORegistryEntry *node = IORegistryEntry::fromPath("/chosen/piano-boot", gIODTPlane);
    if (!node) return false;

    uint64_t ppid = 0;
    uint64_t offset = 0;
    uint64_t stageOffset = 0;
    uint64_t trialOffset = 0;
    uint32_t installedOs = 0;
    const bool hasPpid = readDtU64(node, "sdam-ppid", ppid);
    const bool hasOffset = readDtU64(node, "sdam-offset", offset);
    const bool hasStageOffset = readDtU64(node, "sdam-stage-offset", stageOffset);
    const bool hasTrialOffset = readDtU64(node, "sdam-trial-offset", trialOffset);
    (void)readDtU32(node, "installed-os", installedOs);
    node->release();

    if (!hasPpid || !hasOffset || ppid == 0 || ppid > 0xFFFULL ||
        offset < STAGE0_SDAM_MIN_OFFSET || offset + STAGE0_SDAM_BYTES > STAGE0_SDAM_MAX_END) {
        IOLog("PianoBootMailbox: invalid /chosen/piano-boot SDAM2 parameters\n");
        return false;
    }

    bzero(fEvidence, sizeof(fEvidence));
    bzero(fPrevEvidence, sizeof(fPrevEvidence));
    if (auto *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        auto *data = OSDynamicCast(OSData, chosen->getProperty("piano-ota-v1"));
        if (data && data->getLength() == sizeof(fEvidence)) {
            memcpy(fEvidence, data->getBytesNoCopy(), sizeof(fEvidence));
            if (!bootEvidenceValid(fEvidence, sizeof(fEvidence))) bzero(fEvidence, sizeof(fEvidence));
        }
        data = OSDynamicCast(OSData, chosen->getProperty("piano-ota-prev-v1"));
        if (data && data->getLength() == sizeof(fPrevEvidence)) {
            memcpy(fPrevEvidence, data->getBytesNoCopy(), sizeof(fPrevEvidence));
            if (!prevBootEvidenceValid(fPrevEvidence, sizeof(fPrevEvidence)))
                bzero(fPrevEvidence, sizeof(fPrevEvidence));
        }
        chosen->release();
    }
    fLock = IOLockAlloc();
    if (!fLock) return false;

    fSdamPpid = static_cast<uint16_t>(ppid);
    fSdamOffset = static_cast<uint8_t>(offset);
    fSdamTrialOffset = 0;
    if (hasTrialOffset && piano_boot_sdam_trial_offset_valid(trialOffset, fSdamOffset)) {
        fSdamTrialOffset = static_cast<uint8_t>(trialOffset);
    } else if (hasTrialOffset) {
        IOLog("PianoBootMailbox: ignoring invalid sdam-trial-offset 0x%llx\n",
              static_cast<unsigned long long>(trialOffset));
    }
    fInstalledOs = installedOs;
    fFastbootPending = false;
    setProperty("have-android", piano_boot_have_android(fInstalledOs) ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("have-linux", piano_boot_have_linux(fInstalledOs) ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("have-fastboot", kOSBooleanTrue);
    IOLockLock(fLock);
    if (hasStageOffset) {
        if (piano_boot_sdam_stage_offset_valid(stageOffset, fSdamOffset, fSdamTrialOffset)) {
            const struct stage0_sdam_io io = sdamIo();
            if (stage0_sdam_stage_write(&io, static_cast<stage0_u8>(stageOffset), STAGE0_BOOT_STAGE_XNU) == 0) {
                IOLog("PianoBootMailbox: boot-stage 0x%02x -> 0x%02x\n",
                      static_cast<unsigned>(stageOffset), static_cast<unsigned>(STAGE0_BOOT_STAGE_XNU));
            }
        } else {
            IOLog("PianoBootMailbox: ignoring invalid/overlapping sdam-stage-offset 0x%llx\n",
                  static_cast<unsigned long long>(stageOffset));
        }
    }
    publishPendingLocked();
    IOLockUnlock(fLock);
    fPmJoined = true;
    const IOReturn pmStatus = sm8750power::join(this);
    if (pmStatus != kIOReturnSuccess) {
        IOLog("PianoBootMailbox: power tree join failed: 0x%x\n", pmStatus);
    }
    registerService();
    return true;
}

void PianoBootMailbox::stop(IOService *provider)
{
    if (fPmJoined) {
        fPmJoined = false;
        PMstop();
    }
    IOService::stop(provider);
}

IOReturn PianoBootMailbox::setPowerState(unsigned long, IOService *)
{
    return sm8750power::kAckNow;
}

void PianoBootMailbox::systemWillShutdown(IOOptionBits specifier)
{
    if (specifier == kIOMessageSystemWillPowerOff && fLock && fSdamPpid != 0 && fSdamOffset != 0) {
        IOLockLock(fLock);
        if (fFastbootPending) {
            if (writeRestartReasonLocked(kRestartReasonNormal) == 0) {
                fFastbootPending = false;
                publishPendingLocked();
                IOLog("PianoBootMailbox: cleared pending fastboot request on power-off\n");
            } else {
                IOLog("PianoBootMailbox: failed to clear fastboot request on power-off\n");
            }
        }
        IOLockUnlock(fLock);
    }
    IOService::systemWillShutdown(specifier);
}

int PianoBootMailbox::writeRestartReasonLocked(uint8_t reason)
{
    return sm8750_sdam_update8(kRestartReasonPpid, kRestartReasonReg, 0xfeu,
                               piano_boot_encode_restart_reason(0u, reason));
}

// ioreg and IORegistryEntryCreateCFProperties serialize the whole entry.
// Add a per-read snapshot only to the copy. Never cache a healthy result.
bool PianoBootMailbox::serializeProperties(OSSerialize *stream) const
{
    if (!fLock || !fSdamTrialOffset) return IOService::serializeProperties(stream);
    // k27 0063 defines the guard string and its 384-byte output buffer.
    char line[384] = {};
    size_t len = sizeof(line);
    if (kernel_sysctlbyname("machdep.piano_boot_guard", line, &len, nullptr, 0) ||
        !len || len > sizeof(line) || line[len - 1]) return IOService::serializeProperties(stream);
    const bool ok = bootGuardHealthy(line);

    BootStatus status = {};
    const stage0_sdam_io io = { sdamRead8, nullptr, const_cast<PianoBootMailbox *>(this), fSdamOffset };
    IOLockLock(fLock);
    const bool valid = readBootStatus(io, fSdamTrialOffset, status);
    const bool fastboot = fFastbootPending;
    auto *props = dictionaryWithProperties();
    IOLockUnlock(fLock);
    if (!props) return false;
    auto *ota = valid ? OSDictionary::withCapacity(10) : nullptr;
    if (ota) {
        auto number = [&](const char *key, unsigned value) {
            auto *n = OSNumber::withNumber(value, 32);
            if (!n) return false;
            bool added = ota->setObject(key, n);
            n->release();
            return added;
        };
        auto flag = [&](const char *key, bool value) {
            return ota->setObject(key, value ? kOSBooleanTrue : kOSBooleanFalse);
        };
        if (fEvidence[0]) {
            if (auto *data = OSData::withBytes(fEvidence, sizeof(fEvidence))) {
                ota->setObject("boot_evidence", data);
                data->release();
            }
        }
        if (fPrevEvidence[0]) {
            if (auto *data = OSData::withBytes(fPrevEvidence, sizeof(fPrevEvidence))) {
                ota->setObject("prev_boot_evidence", data);
                data->release();
            }
        }
        const auto &g = status.guard;
        // BootHandoff.h increments both on primary. A second primary
        // attempt also reaches the PREV threshold. Neither proves usedPrev.
        if (number("attempts", g.macos > g.boot_bin ? g.macos : g.boot_bin) &&
            number("macos_attempts", g.macos) && number("bundle_attempts", g.boot_bin) &&
            number("selector", status.selector) && flag("fastboot", fastboot) &&
            flag("guard_healthy", ok) && flag("prev_latched", g.boot_bin >= STAGE0_MAX_ATTEMPTS) &&
            flag("trial", status.trial != 0) && flag("trial_acked", status.trial & STAGE0_SDAM_TRIAL_ACK_FLAG))
            props->setObject("ota-status", ota);
        ota->release();
    }
    bool result = props->serialize(stream);
    props->release();
    return result;
}

void PianoBootMailbox::publishPendingLocked()
{
    if (fFastbootPending) {
        setProperty("pending-next", "fastboot");
        return;
    }
    unsigned target = STAGE0_ID_NONE;
    const struct stage0_sdam_io io = sdamIo();
    const char *name = stage0_sdam_request_read(&io, &target) ? targetName(target) : nullptr;
    if (name) {
        setProperty("pending-next", name);
    } else {
        removeProperty("pending-next");
    }
}

void PianoBootMailbox::free()
{
    fSdamPpid = 0;
    fSdamOffset = 0;
    fSdamTrialOffset = 0;
    fInstalledOs = 0;
    fFastbootPending = false;
    if (fLock) {
        IOLockFree(fLock);
        fLock = nullptr;
    }
    IOService::free();
}

IOReturn PianoBootMailbox::setProperties(OSObject *properties)
{
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (!dict || dict->getCount() != 1) return kIOReturnBadArgument;
    if (!fLock || fSdamPpid == 0 || fSdamOffset == 0) return kIOReturnNotReady;

    const bool isConsole = callerPrivilege(current_task()) != CallerPrivilege::None;

    if (OSObject *reqObj = dict->getObject("request-next")) {
        if (!isConsole) return kIOReturnNotPrivileged;
        auto *str = OSDynamicCast(OSString, reqObj);
        const char *name = str ? str->getCStringNoCopy() : nullptr;
        if (!name) return kIOReturnBadArgument;

        if (strcasecmp(name, "none") == 0) {
            IOLockLock(fLock);
            if (fFastbootPending) {
                const int err = writeRestartReasonLocked(kRestartReasonNormal);
                if (err != 0) {
                    IOLockUnlock(fLock);
                    return kIOReturnIOError;
                }
                fFastbootPending = false;
            }
            const struct stage0_sdam_io io = sdamIo();
            const int cleared = stage0_sdam_request_clear(&io);
            publishPendingLocked();
            IOLockUnlock(fLock);
            return cleared ? kIOReturnSuccess : kIOReturnIOError;
        }

        if (strcasecmp(name, "fastboot") == 0 || strcasecmp(name, "bootloader") == 0) {
            IOLockLock(fLock);
            const struct stage0_sdam_io io = sdamIo();
            const int err = piano_boot_request_fastboot(
                [&]() { (void)stage0_sdam_request_clear(&io); },
                []() {
                    // k27 0069: mark restart started before writing the reason so the boot
                    // guard cannot overwrite it while the request is in flight.
                    int one = 1;
                    const int marked = kernel_sysctlbyname("machdep.sm8750_restart_started", nullptr, nullptr, &one, sizeof(one));
                    if (marked != 0) {
                        IOLog("PianoBootMailbox: no machdep.sm8750_restart_started (%d): the boot guard may still rewrite the restart reason\n", marked);
                    }
                    return marked;
                },
                [&]() { return writeRestartReasonLocked(kRestartReasonBootloader); },
                [&]() { publishPendingLocked(); },
                fFastbootPending);
            if (err == 0) {
                IOLog("PianoBootMailbox: request-next=fastboot ok\n");
            } else {
                IOLog("PianoBootMailbox: request-next=fastboot failed (%d)\n", err);
            }
            IOLockUnlock(fLock);
            return err == 0 ? kIOReturnSuccess : kIOReturnIOError;
        }

        const unsigned target = parseTargetName(name);
        if (!stage0_id_is_request_target(target)) return kIOReturnBadArgument;
        if (!piano_boot_request_allowed(fInstalledOs, target)) return kIOReturnNotFound;

        IOLockLock(fLock);
        if (fFastbootPending) {
            const int err = writeRestartReasonLocked(kRestartReasonNormal);
            if (err != 0) {
                IOLockUnlock(fLock);
                return kIOReturnIOError;
            }
            fFastbootPending = false;
        }
        const struct stage0_sdam_io io = sdamIo();
        const int wrote = stage0_sdam_request_write(&io, target);
        if (wrote == 0) (void)stage0_sdam_guard_clear(&io);
        publishPendingLocked();
        IOLockUnlock(fLock);
        return wrote == 0 ? kIOReturnSuccess : kIOReturnIOError;
    }

    if (OSObject *clearObj = dict->getObject("clear-attempts")) {
        if (!isConsole) return kIOReturnNotPrivileged;
        auto *b = OSDynamicCast(OSBoolean, clearObj);
        if (!b || !b->isTrue()) return kIOReturnBadArgument;

        IOLockLock(fLock);
        const struct stage0_sdam_io io = sdamIo();
        const int rc = stage0_sdam_guard_clear(&io);
        int trialRc = 0;
        if (rc == 0 && fSdamTrialOffset != 0) {
            trialRc = stage0_sdam_trial_ack(&io, fSdamTrialOffset);
            if (trialRc > 0) {
                IOLog("PianoBootMailbox: trial-ack ok\n");
            } else if (trialRc < 0) {
                IOLog("PianoBootMailbox: trial-ack failed (%d)\n", trialRc);
            }
        }
        IOLockUnlock(fLock);
        if (rc == 0 && trialRc >= 0) {
            IOLog("PianoBootMailbox: clear-attempts ok\n");
            return kIOReturnSuccess;
        }
        return kIOReturnIOError;
    }

    return kIOReturnUnsupported;
}
