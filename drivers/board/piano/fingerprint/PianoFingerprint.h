// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: mccding/Snapdragon8Elite-Hackintosh PR #18 e28f14af drivers/PianoFingerprint/PianoFingerprint.h
#pragma once

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLocks.h>
#include <kern/thread_call.h>
#include "PianoFingerprintGpio.h"
#include "PianoFingerprintQtee.h"
#include <MesaWire.h>

class PianoFingerprintUserClient;
class AppleBiometricSensor;
class AppleBiometricServices;
namespace pianofp::biometric { struct AksContext; }

class PianoFingerprint : public IOService {
    OSDeclareDefaultStructors(PianoFingerprint)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn setPowerState(unsigned long state, IOService *device) override;
    IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) override;
    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) override;

    void releaseClient(PianoFingerprintUserClient *);
    IOReturn method(PianoFingerprintUserClient *, uint32_t selector, const void *input, void *output);

private:
    bool startHardware(IOService *);
    struct PinIo {
        uintptr_t reset, irq;
        uint32_t readReset(uint32_t) const;
        uint32_t readIrq(uint32_t) const;
        void writeReset(uint32_t, uint32_t) const;
        void writeIrq(uint32_t, uint32_t) const;
        void sleepMs(uint32_t) const;
    };

    enum class OwnerKind : uint8_t { None, RouteB, Native };
    struct NativeOp {
        enum class Kind : uint8_t { None, Enroll, Match } kind = Kind::None;
        uint32_t userId = 0;
        uint32_t flags = 0;
        uint64_t challenge = 0;
        uint64_t epoch = 0;
        uint32_t savedFid = 0;
        uint32_t selectedCount = 0;
        mesawire::IdentityV1 selected[mesawire::kMaxIdentityCount] = {};
    };

    IOMemoryMap *resetMap_ = nullptr, *irqMap_ = nullptr;
    IOLock *sessionLock_ = nullptr, *pinsLock_ = nullptr;
    thread_call_t powerCall_ = nullptr;
    thread_call_t nativeCall_ = nullptr;
    PianoFingerprintUserClient *owner_ = nullptr; // updates hold both locks
    OwnerKind ownerKind_ = OwnerKind::None;
    bool nativeActive_ = false;
    bool nativeRunning_ = false;
    bool nativeCancelRequested_ = false;
    bool nativePaused_ = false;
    uint64_t nativeEpoch_ = 0;
    uint64_t removalEpoch_ = 0;
    NativeOp nativeOp_ = {};
    pianofp::GoodixPins pins_;
    PinIo io_ = {};
    pianofp::Qtee qtee_;
    pianofp::Bio bio_;
    thread_call_t expiry_ = nullptr;
    static void expireReceipt(thread_call_param_t, thread_call_param_t);
    static void nativeWorker(thread_call_param_t, thread_call_param_t);
    IORegistryEntry *mesa_ = nullptr;
    AppleBiometricSensor *bioSensor_ = nullptr;
    AppleBiometricServices *bioServices_ = nullptr;
    IOReturn send(const PianoFpSendRequestData &, PianoFpSendResponse &);
    uint32_t mode_ = 0, rail_ = 0, generation_ = 0;
    int32_t powerError_ = 0;
    bool powered_ = false, sensorReady_ = false, railVoted_ = false, pmJoined_ = false;
    bool systemOn_ = true, powerTransition_ = false, stopping_ = false;
    bool sleepWake_ = false, sleepArmed_ = false;

    IOReturn acquireNative();
    void releaseNative();
    IOReturn ensureNativeController();
    IOReturn startNativeEnroll(uint32_t userId, uint64_t epoch);
    IOReturn continueNativeEnroll();
    IOReturn startNativeMatch(uint32_t userId, uint32_t flags,
                              const uint8_t *acmCtx, uint32_t acmCtxLen,
                              const mesawire::IdentityV1 *selected, uint32_t selectedCount,
                              uint64_t epoch);
    IOReturn cancelNativeOp(uint64_t epoch, bool forRemoval);
    void finishRemoval(uint64_t epoch);
    bool nativeAksBegin(pianofp::biometric::AksContext &out);
    bool nativeAksRemove(uint32_t fid);
    bool nativeSendRemove(uint32_t fid);
    bool removeNativeFid(uint32_t fid);
    bool nativeRemoveOrphan(uint64_t epoch, uint32_t fid);
    bool nativeReconnect(uint64_t epoch);
    void nativeClearReceipt(uint64_t epoch);
    bool nativeIsCancelled(uint64_t epoch);
    bool nativeSendCmd(uint64_t epoch, uint32_t cmd, uint8_t *payload, uint32_t bytes,
                       uint32_t &cmdStatus, bool &stale, bool useBio, bool allowCleanup = false);
    bool nativeRearm(uint64_t epoch, uint32_t &count, uint32_t &level, uint32_t &flags, uint32_t &gen);
    bool nativeWaitIrq(uint64_t epoch, uint32_t lastCount, uint32_t timeoutMs,
                       uint32_t &count, uint32_t &level, uint32_t &flags, uint32_t &gen);
    bool nativeWaitContinue(uint64_t epoch, uint32_t timeoutMs);
    bool nativeBeginSession(uint64_t epoch, uint32_t cmd, uint32_t userId, bool requireExactUid);
    bool nativeBindSession(uint64_t epoch, uint32_t fid);
    bool nativeVerifyReceipt(uint64_t epoch, uint64_t challenge, uint32_t fid, uint32_t userId);
    void runNativeWorker();

    static void powerWorker(thread_call_param_t context, thread_call_param_t state);
    void finishPower(AppleBiometricServices *services);
    void applyPower(bool on);
    bool restoreSensor(bool pulse);
    void parkSensor();
    void fillInfo(PianoFpInfo &);
    void publishDiag();
    void fillIrq(PianoFpIrqStatus &, uint32_t flags = 0);
    IOReturn irqMethod(PianoFingerprintUserClient *, uint32_t selector, const PianoFpIrqWaitRequest *, PianoFpIrqStatus &);
    IOReturn reset(const PianoFpResetRequest &, PianoFpIrqStatus &);
};

class PianoFingerprintUserClient : public IOUserClient {
    OSDeclareDefaultStructors(PianoFingerprintUserClient)

public:
    bool initWithTask(task_t, void *, UInt32, OSDictionary *) override;
    bool start(IOService *) override;
    void free() override;
    void stop(IOService *) override;
    IOReturn clientClose() override;
    IOReturn clientDied() override;
    IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *) override;

private:
    task_t task_ = nullptr;
    PianoFingerprint *service_ = nullptr;
};
