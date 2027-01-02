// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host glue tests compiling production BioServicesMethods.inc and FpNativeMethods.inc
// under POSIX threads to prove closure of concurrency, lifecycle, and security invariants.
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <MesaWire.h>
#include <Sm8750Bio.h>
#include <Sm8750Irq.h>
#include "../PianoFingerprintAbi.h"
#include "../PianoFingerprintBio.h"
#include "../PianoBiometricNative.h"

namespace {

using IOReturn = int;
using UInt32 = uint32_t;
using IOByteCount = size_t;
using task_t = int;
using thread_call_param_t = void *;
using thread_call_t = struct HostThreadCall *;

enum {
    kIOReturnSuccess = 0,
    kIOReturnError = 1,
    kIOReturnNoMemory = 2,
    kIOReturnUnsupported = 3,
    kIOReturnBadArgument = 4,
    kIOReturnNotReady = 5,
    kIOReturnNotPermitted = 6,
    kIOReturnNoSpace = 7,
    kIOReturnNotFound = 8,
    kIOReturnExclusiveAccess = 9,
    kIOReturnBusy = 10,
    kIOReturnOffline = 11,
    kIOReturnAborted = 12,
    kIOReturnIOError = 13,
    kIOReturnVMError = 14,
    kIOReturnNotPrivileged = 15,
    kIOReturnTimeout = 16,
    kIOClientPrivilegeAdministrator = 1,
    THREAD_UNINT = 0,
    THREAD_INTERRUPTIBLE = 1,
    THREAD_INTERRUPTED = 2,
};

constexpr unsigned NSEC_PER_MSEC = 1000000u;
constexpr uint32_t kPollIdlePeriodMs = 20;
constexpr uint32_t kPollActivePeriodMs = 5;

namespace sm8750power { enum { kOff = 0, kOn = 1, kAckNow = 0 }; }
struct OSDictionary {};
struct IORegistryEntry {};
struct AppleBiometricSensor {};
struct IOExternalMethodDispatch {};
struct IOService {
    virtual ~IOService() = default;
    virtual void stop(IOService *) {}
    virtual void free() {}
    void PMstop() {}
    virtual void messageClients(uint32_t, void *, size_t) {}
};
struct IOUserClient : IOService {
    bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    bool attach(IOService *) { return true; }
    bool start(IOService *) { return true; }
    void release() { delete this; }
    void detach(IOService *) {}
    static IOReturn clientHasPrivilege(task_t, int) { return kIOReturnSuccess; }
};

std::atomic<uint64_t> gClockNs{10000000000ULL};

struct IOLock {
    std::mutex mtx;
    std::condition_variable cv;
    bool held = false;
    std::thread::id owner{};
};

IOLock *IOLockAlloc() { return new IOLock; }
void IOLockFree(IOLock *l) { delete l; }
void IOLockLock(IOLock *l) {
    assert(l != nullptr);
    l->mtx.lock();
    assert(!l->held);
    l->held = true;
    l->owner = std::this_thread::get_id();
}
bool IOLockTryLock(IOLock *l) {
    if (!l->mtx.try_lock()) return false;
    l->held = true;
    l->owner = std::this_thread::get_id();
    return true;
}
void IOLockUnlock(IOLock *l) {
    assert(l && l->held && l->owner == std::this_thread::get_id());
    l->held = false;
    l->owner = {};
    l->mtx.unlock();
}
void IOLockWakeup(IOLock *l, void *, bool) {
    assert(l && l->held && l->owner == std::this_thread::get_id());
    l->cv.notify_all();
}
void IOLockSleep(IOLock *l, void *, int) {
    assert(l && l->held && l->owner == std::this_thread::get_id());
    l->held = false;
    l->owner = {};
    std::unique_lock<std::mutex> ul(l->mtx, std::adopt_lock);
    l->cv.wait(ul);
    ul.release();
    l->held = true;
    l->owner = std::this_thread::get_id();
}
bool advanceIrqTimeout = false;
int IOLockSleepDeadline(IOLock *l, void *, uint64_t deadlineNs, int) {
    assert(l && l->held && l->owner == std::this_thread::get_id());
    if (advanceIrqTimeout) {
        gClockNs.fetch_add(31000000000ULL);
        return 0;
    }
    l->held = false;
    l->owner = {};
    std::unique_lock<std::mutex> ul(l->mtx, std::adopt_lock);
    auto nowNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    auto waitNs = deadlineNs > nowNs ? (deadlineNs - nowNs) : 0ULL;
    if (waitNs > 50000000ULL) waitNs = 50000000ULL;
    if (l->cv.wait_for(ul, std::chrono::nanoseconds(waitNs)) == std::cv_status::timeout) {
        gClockNs.fetch_add(waitNs);
    }
    ul.release();
    l->held = true;
    l->owner = std::this_thread::get_id();
    return 0;
}

class Lock {
public:
    explicit Lock(IOLock *l) : lock_(l) { IOLockLock(lock_); }
    ~Lock() { IOLockUnlock(lock_); }
private:
    IOLock *const lock_;
};

size_t failAllocation = 0;
void *IOMallocData(size_t n) {
    if (n == failAllocation) return nullptr;
    return ::operator new(n, std::nothrow);
}
void IOFreeData(void *p, size_t) { ::operator delete(p); }
#define IOLog(...) ((void)0)

uint64_t monotonicNs() { return gClockNs.load(); }
uint64_t continuousNs() { return gClockNs.load(); }
uint64_t continuousMs() { return gClockNs.load() / 1000000ULL; }
void clock_interval_to_deadline(uint32_t interval, uint32_t scale, uint64_t *out) {
    auto nowNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    *out = nowNs + uint64_t(interval) * scale;
}

void read_random(void *buf, unsigned int n) {
    static std::atomic<uint8_t> seq{0x11};
    auto *p = static_cast<uint8_t *>(buf);
    for (unsigned int i = 0; i < n; ++i) p[i] = uint8_t(seq.fetch_add(1) + 0x21u);
}

task_t current_task() { return 1; }
template<typename Fn>
bool rootCaller(task_t task, task_t cur, Fn fn) { return task == cur && fn(task); }

struct HostThreadCall {
    void *param = nullptr;
    unsigned entered = 0;
    unsigned delayed = 0;
    unsigned cancelled = 0;
    std::function<void()> onEnter;
};
void thread_call_enter(thread_call_t c) {
    if (!c) return;
    ++c->entered;
    if (c->onEnter) c->onEnter();
}
void thread_call_enter1(thread_call_t c, void *p) {
    c->param = p;
    thread_call_enter(c);
}
void thread_call_enter1_delayed(thread_call_t c, thread_call_param_t, uint64_t) {
    if (c) ++c->delayed;
}
void thread_call_cancel_wait(thread_call_t c) {
    if (c) ++c->cancelled;
}

struct ReadRecord {
    size_t offset = 0;
    size_t length = 0;
};

struct MockMemoryDescriptor {
    std::vector<uint8_t> data;
    bool shortWrite = false;
    IOReturn prepareResult = kIOReturnSuccess;
    std::function<void()> duringWrite;
    std::vector<ReadRecord> reads;
    std::function<void(size_t callIdx)> afterRead;
    size_t getLength() const { return data.size(); }
    IOReturn prepare() { return prepareResult; }
    void complete() {}
    IOByteCount readBytes(size_t offset, void *dst, size_t len) {
        reads.push_back({offset, len});
        if (offset > data.size() || len > data.size() - offset) return 0;
        memcpy(dst, data.data() + offset, len);
        if (afterRead) afterRead(reads.size() - 1u);
        return len;
    }
    IOByteCount writeBytes(size_t offset, const void *src, size_t len) {
        if (offset > data.size() || len > data.size() - offset) return 0;
        if (duringWrite) duringWrite();
        if (shortWrite) return len - 1;
        memcpy(data.data() + offset, src, len);
        return len;
    }
};

struct IOExternalMethodArguments {
    uint32_t scalarInputCount = 0;
    uint32_t scalarOutputCount = 0;
    uint32_t asyncWakePort = 0;
    MockMemoryDescriptor *structureInputDescriptor = nullptr;
    MockMemoryDescriptor *structureOutputDescriptor = nullptr;
    const void *structureInput = nullptr;
    uint32_t structureInputSize = 0;
    void *structureOutput = nullptr;
    uint32_t structureOutputSize = 0;
    uint32_t structureOutputDescriptorSize = 0;
};

} // namespace

#define PIANO_BIOMETRIC_LOGIC_ONLY 1
#include "../PianoBiometricServices.h"

namespace pianofp::biometric {

struct NativeBridge {
    void *ctx = nullptr;
    bool (*aksBegin)(void *ctx, AksContext &out) = nullptr;
    IOReturn (*startEnroll)(void *ctx, uint32_t userId, uint64_t epoch) = nullptr;
    IOReturn (*continueEnroll)(void *ctx) = nullptr;
    IOReturn (*startMatch)(void *ctx, uint32_t userId, uint32_t flags,
                           const uint8_t *acmCtx, uint32_t acmCtxLen,
                           const mesawire::IdentityV1 *selected, uint32_t selectedCount,
                           uint64_t epoch) = nullptr;
    bool (*aksRemove)(void *ctx, uint32_t fid) = nullptr;
    bool (*sendRemove)(void *ctx, uint32_t fid) = nullptr;
    IOReturn (*cancelOp)(void *ctx, uint64_t epoch, bool forRemoval) = nullptr;
    void (*finishRemoval)(void *ctx, uint64_t epoch) = nullptr;
};

} // namespace pianofp::biometric

namespace {

using namespace pianofp;
using namespace pianofp::biometric;
namespace native = pianofp::native;

std::atomic<bool> gNativeBootArg{true};
namespace sm8750bio {
inline bool native(const char *) { return gNativeBootArg.load(); }
using ::sm8750bio::Action;
using ::sm8750bio::Event;
using ::sm8750bio::kStateUnlocked;
using ::sm8750bio::kStateEnrollActive;
} // namespace sm8750bio
const char *PE_boot_args() { return gNativeBootArg.load() ? "piano-fp=1 piano-fp-native=1" : "piano-fp=1"; }

struct AppleBiometricServicesUserClient : IOUserClient {};
struct PianoFingerprintUserClient : IOUserClient {};

struct RecordedNotification {
    uint32_t type = 0;
    uint32_t version = 0;
    uint64_t ordinal = 0;
    uint64_t ticket = 0;
};

struct AppleBiometricServices : IOService {
    IOLock *lock_ = nullptr;
    State state_ = {};
    native::NativeState *native_ = nullptr;
    Queue *queue_ = nullptr;
    DryRunLogger logger_;
    NativeBridge bridge_ = {};
    AppleBiometricServicesUserClient *activeClient_ = nullptr;
    AppleBiometricServicesUserClient *stagingClient_ = nullptr;
    uint32_t inFlightBridge_ = 0;
    bool hasBridge_ = false;
    bool removing_ = false;
    bool stopping_ = false;

    std::mutex obsMtx;
    std::vector<RecordedNotification> notifications;

    AppleBiometricServices() {
        lock_ = IOLockAlloc();
        queue_ = new Queue(Queue::OverflowPolicy::RejectNew, 1u);
        native_ = new native::NativeState();
        uint8_t key[mesawire::kCatacombMacSize] = {};
        for (size_t i = 0; i < sizeof(key); ++i) key[i] = uint8_t(0x20 + i);
        native_->setCatacombKey(key);
        state_.initDefaults();
    }
    ~AppleBiometricServices() {
        if (native_) {
            native_->wipeAll();
            delete native_;
        }
        delete queue_;
        if (lock_) IOLockFree(lock_);
    }

    bool enterBridge(NativeBridge &out);
    void leaveBridge();
    void setBridge(const NativeBridge *bridge);
    void setSensorReady(uint64_t epoch, bool ready);
    bool copyNativeIdentities(native::NativeIdentity out[mesawire::kMaxIdentityCount],
                              uint32_t &outCount, native::LockoutState &outLockout);
    void deactivate();
    void messageClients(uint32_t, void *msg, size_t len) override {
        mesawire::McMessageHeader hdr = {};
        size_t inlineLen = 0;
        if (mesawire::parseMcMessageHeader(static_cast<const uint8_t *>(msg), len, hdr, inlineLen)) {
            std::lock_guard<std::mutex> g(obsMtx);
            notifications.push_back({hdr.type, hdr.version, hdr.ordinal, hdr.ticket});
        }
    }
    void stop(IOService *provider) override;
    void free() override;
    void emitNotification(const uint8_t *msg, size_t len);
    void emitTemplateListUpdated();
    void onClientClose(AppleBiometricServicesUserClient *client, bool hasEntitlement);
    uint64_t onSleepCancel();
    void onNativeFinished(uint64_t epoch, pianofp::native::OpStatus status, bool ready);
    void onNativeStatus(uint64_t epoch, uint64_t ordinal);
    void onNativeProgress(uint64_t epoch, uint32_t percent);
    void onNativeEnrolled(uint64_t epoch, const native::NativeIdentity &id);
    void onNativeMatched(uint64_t epoch, const native::NativeIdentity &id, uint64_t timestampNs, uint8_t *buf);
    void onNativeNoMatch(uint64_t epoch, uint32_t userId, bool lockedOut, uint64_t timestampNs, uint8_t *buf);
    IOReturn removeIdentities(const pianofp::biometric::NativeBridge &bridge,
                              const pianofp::biometric::DispatchOutput &res, uint64_t epoch, bool &changed);
    IOReturn handleCommand(AppleBiometricServicesUserClient *client, bool hasMesaEntitlement,
                           IOExternalMethodArguments *args);
};

// Mock kernel hooks for PianoFingerprint's native methods.
struct MockAksScript {
    bool ok = true;
    uint32_t uid = 501u;
    uint64_t session = 42u;
    uint64_t flags = ::sm8750bio::kStateUnlocked | ::sm8750bio::kStateEnrollActive;
    bool allowBegin = true;
    bool allowBind = true;
    bool allowRemove = true;
    std::function<bool(uint32_t)> onRemove;
    std::vector<::sm8750bio::Action> actions;
};
MockAksScript *gAks = nullptr;

struct MockQtee {
    bool ready = true;
    uint32_t ctrl = 1u;
    unsigned invalidations = 0;
    unsigned shutdowns = 0;
    unsigned releases = 0;
    std::function<IOReturn(uint32_t cmd, uint8_t *payload, uint32_t bytes,
                           PianoFpSendResponse &resp, Bio *bio)> onSendKernel;
    struct Status { bool ready = true; int32_t scmStatus = 0; int32_t qteeResult = 0; };
    Status status() const { return {ready, 0, 0}; }
    uint32_t controller() const { return ctrl; }
    void probe() {}
    void init() { ready = true; }
    IOReturn loadNativeAssets(uint64_t, uint32_t &chip) { chip = 1; ctrl = 1; return kIOReturnSuccess; }
    void invalidateController() { ++invalidations; ctrl = 0; }
    void shutdown() { ++shutdowns; ctrl = 0; }
    void releasePreallocatedTaBuffer() { ++releases; }
    IOReturn sendKernel(uint32_t cmd, uint8_t *payload, uint32_t bytes, uint64_t,
                        PianoFpSendResponse &resp, Bio *bio) {
        resp = {};
        resp.payloadBytes = bytes;
        resp.qtee.ready = ready;
        if (onSendKernel) return onSendKernel(cmd, payload, bytes, resp, bio);
        return kIOReturnSuccess;
    }
};

struct MockPins {
    unsigned count = 0;
    unsigned level = 0;
    bool armed = false;
    int pulseDelay = -1;
    bool sample(int) {
        if (pulseDelay > 0) {
            --pulseDelay;
            return false;
        }
        if (pulseDelay == 0) {
            pulseDelay = -1;
            ++count;
            level = 1;
            return true;
        }
        return false;
    }
    void rearm(int) { armed = true; }
};

struct PianoFingerprint : IOService {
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

    IOLock *sessionLock_ = nullptr;
    IOLock *pinsLock_ = nullptr;
    HostThreadCall powerCallObj, nativeCallObj, expiryObj;
    thread_call_t powerCall_ = &powerCallObj;
    thread_call_t nativeCall_ = &nativeCallObj;
    thread_call_t expiry_ = &expiryObj;
    PianoFingerprintUserClient *owner_ = nullptr;
    OwnerKind ownerKind_ = OwnerKind::None;
    bool nativeActive_ = false;
    bool nativeRunning_ = false;
    bool nativeCancelRequested_ = false;
    bool nativePaused_ = false;
    uint64_t nativeEpoch_ = 0;
    uint64_t removalEpoch_ = 0;
    NativeOp nativeOp_ = {};
    MockPins pins_;
    int io_ = 0;
    MockQtee qtee_;
    Bio bio_;
    IORegistryEntry *mesa_ = nullptr;
    AppleBiometricSensor *bioSensor_ = nullptr;
    AppleBiometricServices *bioServices_ = nullptr;
    uint32_t mode_ = 1, generation_ = 1;
    bool powered_ = false, sensorReady_ = false;
    bool systemOn_ = true, powerTransition_ = false, stopping_ = false;
    bool sleepWake_ = false, sleepArmed_ = false, pmJoined_ = false;
    unsigned parkCalls = 0, restoreCalls = 0;
    std::vector<std::string> stopOrder;

    PianoFingerprint() {
        sessionLock_ = IOLockAlloc();
        pinsLock_ = IOLockAlloc();
    }
    ~PianoFingerprint() {
        if (sessionLock_) IOLockFree(sessionLock_);
        if (pinsLock_) IOLockFree(pinsLock_);
    }

    bool restoreSensor(bool) { ++restoreCalls; sensorReady_ = true; ++generation_; return true; }
    void parkSensor() {
        ++parkCalls;
        bio_.nativeCancel();
        sleepArmed_ = false;
        sensorReady_ = false;
        ++generation_;
        qtee_.invalidateController();
    }
    void publishDiag() {}
    void stopBiometricServices(AppleBiometricServices *&svc) {
        if (svc) stopOrder.push_back("stopBioServices");
        svc = nullptr;
    }
    void stopBiometricSensor(AppleBiometricSensor *&s) { s = nullptr; }
    void detachMesa(IORegistryEntry *&m) { m = nullptr; }

    void stop(IOService *provider) override;
    void finishPower(AppleBiometricServices *services);
    void applyPower(bool on);
    IOReturn setPowerState(unsigned long, IOService *);
    static void powerWorker(void *, void *);
    unsigned acks = 0;
    void acknowledgeSetPowerState() { ++acks; }
    IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **);
    static void expireReceipt(thread_call_param_t, thread_call_param_t);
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
    bool nativeAksBegin(AksContext &out);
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
    static void nativeWorker(thread_call_param_t, thread_call_param_t);
    void runNativeWorker();
};

} // namespace

bool pianofp::Bio::aks(::sm8750bio::Event &event) {
    if (!gAks) return false;
    gAks->actions.push_back(event.action);
    if (event.action == ::sm8750bio::Action::QueryState) {
        if (!gAks->ok) return false;
        event.uid = gAks->uid;
        event.session = gAks->session;
        event.authenticator = gAks->flags;
        return true;
    }
    if (event.action == ::sm8750bio::Action::Begin) {
        if (!gAks->allowBegin) return false;
        event.uid = gAks->uid;
        event.session = gAks->session;
        return true;
    }
    if (event.action == ::sm8750bio::Action::Bind) return gAks->allowBind;
    if (event.action == ::sm8750bio::Action::Remove)
        return gAks->onRemove ? gAks->onRemove(event.fid) : gAks->allowRemove;
    return false;
}

#include <BioServicesMethods.inc>
#include <FpNativeMethods.inc>

namespace {

constexpr uint32_t kUid = 501u;

bool isAllZero(const void *p, size_t n) {
    const auto *b = static_cast<const uint8_t *>(p);
    for (size_t i = 0; i < n; ++i) {
        if (b[i] != 0u) return false;
    }
    return true;
}

IOReturn sendFrame(AppleBiometricServices &svc, AppleBiometricServicesUserClient *client,
                   bool entitled, uint16_t cmd, uint16_t ver, uint16_t inVal,
                   const uint8_t *payload, size_t payloadLen,
                   uint8_t *outBuf, size_t outCap, size_t &outLen) {
    std::vector<uint8_t> frame(mesawire::kRequestHeaderSize + payloadLen, 0);
    size_t frameLen = 0;
    assert(mesawire::encodeBmRequest(frame.data(), frame.size(), cmd, ver, inVal,
                                     payload, payloadLen, frameLen));
    IOExternalMethodArguments args = {};
    args.structureInput = frame.data();
    args.structureInputSize = uint32_t(frameLen);
    args.structureOutput = outBuf;
    args.structureOutputSize = uint32_t(outCap);
    const IOReturn rc = svc.handleCommand(client, entitled, &args);
    outLen = args.structureOutputSize;
    return rc;
}

void makeEnrollPayload(uint8_t out[0x44], uint32_t uid) {
    memset(out, 0, 0x44);
    mesawire::put32(out + 4u, uid);
    mesawire::put32(out + 0x30u, mesawire::kBioDeviceGroupTypeBuiltin);
}

void testB1UnentitledClientClose() {
    struct Ctx {
        AksContext aks{true, true, true, kUid, 7u};
        unsigned cancels = 0;
        unsigned clears = 0;
    } ctx;
    AppleBiometricServices svc;
    NativeBridge br = {};
    br.ctx = &ctx;
    br.aksBegin = [](void *p, AksContext &o) { o = static_cast<Ctx *>(p)->aks; return true; };
    br.startEnroll = [](void *, uint32_t, uint64_t) -> IOReturn { return kIOReturnSuccess; };
    br.cancelOp = [](void *p, uint64_t, bool) -> IOReturn {
        ++static_cast<Ctx *>(p)->cancels;
        return kIOReturnSuccess;
    };
    br.finishRemoval = [](void *p, uint64_t) { ++static_cast<Ctx *>(p)->clears; };
    svc.setBridge(&br);

    AppleBiometricServicesUserClient owner, other, unentitled;
    uint8_t req[24] = {}, out[4] = {};
    mesawire::put32(req, kUid);
    mesawire::put32(req + 4u, mesawire::kBioDeviceGroupTypeBuiltin);
    size_t outLen = 0;
    assert(sendFrame(svc, &owner, true, mesawire::kCmdPrepareSaveCatacomb, 2u, 0,
                     req, sizeof(req), out, sizeof(out), outLen) == kIOReturnSuccess);
    assert(svc.native_->catacombStaging.valid && svc.stagingClient_ == &owner);

    // Unentitled and non-owner closes must not touch staged catacomb state.
    svc.onClientClose(&unentitled, false);
    svc.onClientClose(&other, true);
    assert(svc.native_->catacombStaging.valid && svc.stagingClient_ == &owner && ctx.cancels == 0);

    // After onNativeMatched (activeClient_ == nullptr), unentitled close must preserve tickets.
    native::NativeIdentity id = {};
    id.active = true; id.userId = kUid; id.fid = 7u; id.uuid[0] = 0xab;
    std::vector<uint8_t> resultBuf(native::kGoodixIrqPayloadSize);
    svc.onNativeMatched(svc.native_->activeEpoch, id, gClockNs.load(), resultBuf.data());
    assert(!svc.activeClient_ && svc.queue_->count() == 2u);
    svc.onClientClose(&unentitled, false);
    assert(svc.queue_->count() == 2u && ctx.cancels == 0 && ctx.clears == 0);

    // Active enroll owned by &other while &owner owns stagingClient_: closing &owner wipes only staging.
    uint8_t eReq[0x44] = {};
    makeEnrollPayload(eReq, kUid);
    assert(sendFrame(svc, &other, true, mesawire::kCmdEnrollMode, 2u, 0,
                     eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnSuccess);
    assert(sendFrame(svc, &owner, true, mesawire::kCmdPrepareSaveCatacomb, 2u, 0,
                     req, sizeof(req), out, sizeof(out), outLen) == kIOReturnSuccess);
    assert(svc.activeClient_ == &other && svc.stagingClient_ == &owner);
    svc.onClientClose(&owner, true);
    assert(!svc.native_->catacombStaging.valid && !svc.stagingClient_);
    assert(svc.activeClient_ == &other && ctx.cancels == 0);

    // Closing the actual activeClient_ cancels and releases.
    svc.onClientClose(&other, true);
    assert(!svc.activeClient_ && ctx.cancels == 1u && svc.queue_->empty());
}

void testB2DeactivateWaitsForInFlightBridge() {
    struct SyncCtx {
        std::mutex m;
        std::condition_variable cv;
        bool inBridge = false;
        bool releaseBridge = false;
        std::atomic<bool> deactivateDone{false};
        std::atomic<bool> bridgeSawStop{false};
        std::atomic<bool> *stoppingFlag = nullptr;
    } sc;
    std::atomic<bool> targetAlive{true};
    sc.stoppingFlag = &targetAlive;

    AppleBiometricServices svc;
    NativeBridge br = {};
    br.ctx = &sc;
    br.aksBegin = [](void *, AksContext &o) { o = {true, true, true, kUid, 9u}; return true; };
    br.startEnroll = [](void *p, uint32_t, uint64_t) -> IOReturn {
        auto &c = *static_cast<SyncCtx *>(p);
        {
            std::lock_guard<std::mutex> g(c.m);
            c.inBridge = true;
        }
        c.cv.notify_all();
        std::unique_lock<std::mutex> ul(c.m);
        c.cv.wait(ul, [&] { return c.releaseBridge; });
        if (!c.stoppingFlag->load()) c.bridgeSawStop.store(true);
        return kIOReturnSuccess;
    };
    svc.setBridge(&br);

    AppleBiometricServicesUserClient client;
    std::atomic<IOReturn> cmdRc{kIOReturnError};
    std::thread tCmd([&] {
        uint8_t eReq[0x44] = {};
        makeEnrollPayload(eReq, kUid);
        size_t outLen = 0;
        cmdRc.store(sendFrame(svc, &client, true, mesawire::kCmdEnrollMode, 2u, 0,
                              eReq, sizeof(eReq), nullptr, 0, outLen));
    });
    {
        std::unique_lock<std::mutex> ul(sc.m);
        sc.cv.wait(ul, [&] { return sc.inBridge; });
    }
    std::thread tStop([&] {
        svc.deactivate();
        sc.deactivateDone.store(true);
        targetAlive.store(false);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    assert(!sc.deactivateDone.load()); // Must block until in-flight bridge call exits.
    {
        std::lock_guard<std::mutex> g(sc.m);
        sc.releaseBridge = true;
    }
    sc.cv.notify_all();
    tCmd.join();
    tStop.join();
    assert(sc.deactivateDone.load() && !sc.bridgeSawStop.load());
    assert(cmdRc.load() == kIOReturnSuccess && svc.inFlightBridge_ == 0u && !svc.hasBridge_);

    // Commands after deactivate() return kIOReturnOffline immediately.
    uint8_t eReq[0x44] = {};
    makeEnrollPayload(eReq, kUid);
    size_t outLen = 0;
    assert(sendFrame(svc, &client, true, mesawire::kCmdEnrollMode, 2u, 0,
                     eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnOffline);

    // PianoFingerprint::stop() wipes nativeOp_ (including challenge) and shuts down cleanly.
    PianoFingerprint fp;
    fp.bioServices_ = &svc;
    fp.nativeOp_.kind = PianoFingerprint::NativeOp::Kind::Match;
    fp.nativeOp_.challenge = 0xdeadbeefcafebabeULL;
    fp.stop(nullptr);
    assert(fp.stopping_ && fp.nativeCallObj.cancelled == 1u);
    assert(isAllZero(&fp.nativeOp_, sizeof(fp.nativeOp_)));
    assert(fp.qtee_.shutdowns == 1u && fp.qtee_.releases == 1u);
}

void testB3ApplyPowerAndClearReceipt() {
    MockAksScript aks;
    gAks = &aks;
    PianoFingerprint fp;
    AppleBiometricServices svc;
    fp.bioServices_ = &svc;
    fp.mesa_ = reinterpret_cast<IORegistryEntry *>(1);
    fp.systemOn_ = true;
    fp.sensorReady_ = true;
    fp.ownerKind_ = PianoFingerprint::OwnerKind::Native;
    fp.nativeActive_ = true;
    fp.nativeRunning_ = true;
    fp.nativeEpoch_ = svc.native_->activeEpoch = 5u;
    fp.bio_.stage = Bio::Matched;
    fp.bio_.issued = uint32_t(continuousMs());

    // applyPower(false) must keep OwnerKind::Native while nativeRunning_ is true.
    assert(fp.setPowerState(sm8750power::kOff, nullptr) == sm8750power::kAckNow);
    assert(fp.ownerKind_ == PianoFingerprint::OwnerKind::Native && fp.nativeActive_);
    assert(fp.nativeCancelRequested_ && fp.nativeEpoch_ == 6u && fp.bio_.stage == Bio::Idle);

    // Wake while worker is still exiting: Route B newUserClient MUST fail ExclusiveAccess.
    assert(fp.setPowerState(sm8750power::kOn, nullptr) == sm8750power::kAckNow);
    IOUserClient *uc = nullptr;
    assert(fp.newUserClient(1, nullptr, PIANO_FP_OPEN_TYPE, nullptr, &uc) == kIOReturnExclusiveAccess);
    assert(!uc);

    // Once worker finishes and releases Native, Route B can open and hold a live receipt.
    fp.nativeRunning_ = false;
    fp.ownerKind_ = PianoFingerprint::OwnerKind::None;
    fp.nativeActive_ = false;
    assert(fp.newUserClient(1, nullptr, PIANO_FP_OPEN_TYPE, nullptr, &uc) == kIOReturnSuccess && uc);
    fp.bio_.stage = Bio::Matched;
    fp.bio_.issued = uint32_t(continuousMs());
    // Stale nativeClearReceipt calls must NOT wipe Route B receipt.
    fp.nativeClearReceipt(5u);
    fp.nativeClearReceipt(6u);
    assert(fp.bio_.stage == Bio::Matched);
    fp.owner_ = nullptr;
    fp.ownerKind_ = PianoFingerprint::OwnerKind::None;
    uc->release();

    // In Native mode, stale epoch clearReceipt must NOT wipe a newer epoch's receipt.
    fp.ownerKind_ = PianoFingerprint::OwnerKind::Native;
    fp.nativeEpoch_ = 10u;
    fp.bio_.stage = Bio::Matched;
    fp.nativeClearReceipt(9u);
    assert(fp.bio_.stage == Bio::Matched);
    fp.nativeClearReceipt(10u);
    assert(fp.bio_.stage == Bio::Idle);
    gAks = nullptr;
}

void testB4EpochMonotonicityAndRace() {
    // 1. PianoFingerprint rejects stale epochs without deadlocking on pinsLock_.
    MockAksScript aks;
    gAks = &aks;
    PianoFingerprint fp;
    AppleBiometricServices svc;
    fp.bioServices_ = &svc;
    fp.mesa_ = reinterpret_cast<IORegistryEntry *>(1);
    fp.qtee_.ctrl = 1u;
    fp.qtee_.ready = true;
    fp.sensorReady_ = true;
    svc.native_->activeEpoch = 5u;
    assert(fp.startNativeEnroll(kUid, 5u) == kIOReturnSuccess);
    assert(fp.nativeEpoch_ == 5u && fp.nativeRunning_ && svc.state_.sensorReady);
    assert(fp.startNativeEnroll(kUid, 4u) == kIOReturnAborted);
    assert(fp.startNativeEnroll(kUid, 5u) == kIOReturnAborted);
    assert(fp.startNativeMatch(kUid, 0, nullptr, 0, nullptr, 0, 5u) == kIOReturnAborted);
    assert(fp.startNativeEnroll(kUid, 6u) == kIOReturnBusy);
    fp.cancelNativeOp(6u, false);
    assert(fp.nativeEpoch_ == 6u && fp.nativeCancelRequested_);
    fp.nativeRunning_ = false;
    gAks = nullptr;

    // 2. Concurrent Cancel + new Enroll while earlier startEnroll is in-flight never rewinds activeEpoch.
    struct RaceCtx {
        std::mutex m;
        std::condition_variable cv;
        int calls = 0;
        bool releaseFirst = false;
    } rc;
    AppleBiometricServices rsvc;
    NativeBridge br = {};
    br.ctx = &rc;
    br.aksBegin = [](void *, AksContext &o) { o = {true, true, true, kUid, 12u}; return true; };
    br.startEnroll = [](void *p, uint32_t, uint64_t) -> IOReturn {
        auto &c = *static_cast<RaceCtx *>(p);
        int idx = 0;
        {
            std::lock_guard<std::mutex> g(c.m);
            idx = ++c.calls;
        }
        c.cv.notify_all();
        if (idx == 1) {
            std::unique_lock<std::mutex> ul(c.m);
            c.cv.wait(ul, [&] { return c.releaseFirst; });
        }
        return kIOReturnSuccess;
    };
    br.cancelOp = [](void *, uint64_t, bool) -> IOReturn { return kIOReturnSuccess; };
    rsvc.setBridge(&br);

    AppleBiometricServicesUserClient cA, cB;
    std::thread t1([&] {
        uint8_t eReq[0x44] = {};
        makeEnrollPayload(eReq, kUid);
        size_t outLen = 0;
        (void)sendFrame(rsvc, &cA, true, mesawire::kCmdEnrollMode, 2u, 0,
                        eReq, sizeof(eReq), nullptr, 0, outLen);
    });
    {
        std::unique_lock<std::mutex> ul(rc.m);
        rc.cv.wait(ul, [&] { return rc.calls == 1; });
    }
    // Second client while cA is active must get kIOReturnBusy without bumping activeEpoch.
    {
        uint8_t eReq[0x44] = {};
        makeEnrollPayload(eReq, kUid);
        size_t outLen = 0;
        const uint64_t beforeEpoch = rsvc.native_->activeEpoch;
        assert(sendFrame(rsvc, &cB, true, mesawire::kCmdEnrollMode, 2u, 0,
                         eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnBusy);
        assert(rsvc.native_->activeEpoch == beforeEpoch && rsvc.activeClient_ == &cA);
    }
    // Cancel bumps epoch (1 -> 2) and clears activeClient_; then cB starts epoch 3.
    size_t outLen = 0;
    assert(sendFrame(rsvc, &cA, true, mesawire::kCmdCancel, 1u, 0,
                     nullptr, 0, nullptr, 0, outLen) == kIOReturnSuccess);
    uint8_t eReq[0x44] = {};
    makeEnrollPayload(eReq, kUid);
    assert(sendFrame(rsvc, &cB, true, mesawire::kCmdEnrollMode, 2u, 0,
                     eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnSuccess);
    assert(rsvc.native_->activeEpoch == 3u && rsvc.activeClient_ == &cB);
    {
        std::lock_guard<std::mutex> g(rc.m);
        rc.releaseFirst = true;
    }
    rc.cv.notify_all();
    t1.join();
    assert(rsvc.native_->activeEpoch == 3u && rsvc.activeClient_ == &cB && rsvc.native_->enrollActive);
    // Stale epoch-1 progress callback is dropped; epoch-3 callback is delivered.
    rsvc.onNativeProgress(1u, 50u);
    assert(rsvc.queue_->empty());
    rsvc.onNativeProgress(3u, 50u);
    assert(rsvc.queue_->count() == 1u);
}

void testB5OrphanRemovalBoundIdentityAndReconnect() {
    // 1. onNativeEnrolled records bound identity even if activeEpoch already moved on.
    AppleBiometricServices svc;
    AppleBiometricServicesUserClient active;
    svc.activeClient_ = &active;
    svc.native_->activeEpoch = 10u;
    svc.native_->enrollActive = true;
    native::NativeIdentity id = {};
    id.active = true; id.userId = kUid; id.fid = 55u; id.uuid[0] = 0x33u;
    svc.onNativeEnrolled(8u, id);
    assert(svc.native_->findByFid(55u) != nullptr && svc.state_.enrolledIdentityCount == 1u);
    assert(svc.activeClient_ == &active && svc.native_->enrollActive);
    assert(svc.notifications.size() == 1u &&
           svc.notifications[0].type == mesawire::kMsgBioStatus &&
           svc.notifications[0].ordinal == 0x49u);

    // 2. dbSaveIoLost + racing epoch bump triggers nativeReconnect, allowCleanup ListTemplates, and removeOrphan.
    MockAksScript aks;
    gAks = &aks;
    PianoFingerprint fp;
    AppleBiometricServices wsvc;
    fp.bioServices_ = &wsvc;
    fp.mesa_ = reinterpret_cast<IORegistryEntry *>(1);
    fp.systemOn_ = true;
    fp.sensorReady_ = true;
    fp.ownerKind_ = PianoFingerprint::OwnerKind::Native;
    fp.nativeActive_ = true;
    fp.nativeRunning_ = true;
    fp.nativeEpoch_ = 1u;
    fp.nativeOp_.kind = PianoFingerprint::NativeOp::Kind::Enroll;
    fp.nativeOp_.userId = kUid;
    fp.nativeOp_.epoch = 1u;

    int irqStep = 0;
    bool usePost = false;
    std::vector<uint32_t> removedFids;
    fp.qtee_.onSendKernel = [&](uint32_t cmd, uint8_t *payload, uint32_t,
                                PianoFpSendResponse &, Bio *) -> IOReturn {
        if (cmd == PianoFpRemoveTemplate) removedFids.push_back(wire::get32(payload + 0x70u));
        return kIOReturnSuccess;
    };
    fp.nativeEpoch_ = 9u;
    fp.nativeOp_.savedFid = 77u;
    assert(!fp.nativeRemoveOrphan(2u, 77u) && !fp.nativeRemoveOrphan(1u, 78u));
    assert(fp.nativeReconnect(1u) && fp.qtee_.invalidations >= 1u);
    assert(fp.nativeRemoveOrphan(1u, 77u) && !fp.nativeRemoveOrphan(1u, 77u));
    assert(removedFids == std::vector<uint32_t>{77u});
    fp.nativeOp_.savedFid = 78u;
    fp.sensorReady_ = false;
    assert(!fp.nativeRemoveOrphan(1u, 78u) && removedFids.size() == 1u);
    // Run end-to-end production runNativeWorker() for BOTH dbSaveIoLost+reconnect+allowCleanup
    // and post-DbSave bind refusal under a racing epoch bump.
    for (int mode = 0; mode < 5; ++mode) {
        fp.stopping_ = false;
        fp.systemOn_ = true;
        fp.sensorReady_ = true;
        fp.qtee_.ctrl = 1u;
        fp.qtee_.ready = true;
        fp.ownerKind_ = PianoFingerprint::OwnerKind::Native;
        fp.nativeActive_ = true;
        fp.nativeRunning_ = true;
        fp.nativeCancelRequested_ = false;
        fp.nativeEpoch_ = 1u;
        fp.nativeOp_ = {};
        fp.nativeOp_.kind = PianoFingerprint::NativeOp::Kind::Enroll;
        fp.nativeOp_.userId = kUid;
        fp.nativeOp_.epoch = 1u;
        fp.pins_.pulseDelay = 1; // fire inside waitIrq(), not the preceding rearm() sample()
        usePost = false;
        irqStep = 0;
        removedFids.clear();
        aks.allowBind = true;
        const unsigned invBefore = fp.qtee_.invalidations;
        fp.qtee_.onSendKernel = [&](uint32_t cmd, uint8_t *payload, uint32_t bytes,
                                    PianoFpSendResponse &resp, Bio *bio) -> IOReturn {
            resp.commandStatus = 0;
            if (cmd == PianoFpListTemplates) {
                memset(payload, 0, bytes);
                if (!usePost) {
                    wire::put32(payload + 0x6cu, 1u);
                    wire::put32(payload + 0x98u, 10u);
                } else {
                    // Wrong addition, extra addition, and missing baseline must all fail closed.
                    wire::put32(payload + 0x6cu, mode == 3 ? 3u : mode == 4 ? 1u : 2u);
                    wire::put32(payload + 0x98u, mode == 4 ? 0u : 10u);
                    wire::put32(payload + 0x9cu, mode == 2 ? 56u : 55u);
                    if (mode == 3) wire::put32(payload + 0xa0u, 56u);
                }
                return kIOReturnSuccess;
            }
            if (cmd == PianoFpEnrollStart) {
                wire::put64(payload + 0x70u, 0x11223344ULL);
                return kIOReturnSuccess;
            }
            if (cmd == PianoFpEnrollStep) return kIOReturnSuccess;
            if (cmd == PianoFpServiceIrq) {
                memset(payload + 0x6cu, 0, 0x30u);
                if (irqStep == 0) {
                    wire::put32(payload + 0x6cu, 0x80u);
                    wire::put32(payload + 0x70u, 0u);
                    wire::put32(payload + 0x80u, native::kGoodixGroup);
                    wire::put32(payload + 0x84u, 55u);
                    payload[0x88u] = 0u;
                    wire::put32(payload + 0x98u, 1u);
                    if (bio) bio->irq(payload, continuousMs(), resp.commandStatus);
                }
                ++irqStep;
                return kIOReturnSuccess;
            }
            if (cmd == PianoFpEnrollFinish) {
                return kIOReturnSuccess;
            }
            if (cmd == PianoFpDbSave) {
                usePost = true;
                if (mode != 1) return kIOReturnIOError;
                // Case 1: DbSave succeeded, then epoch bumped so bindSession refuses; removeOrphan deletes fid=55.
                fp.nativeEpoch_ = 9u;
                return kIOReturnSuccess;
            }
            if (cmd == PianoFpRemoveTemplate) {
                removedFids.push_back(wire::get32(payload + 0x70u));
                return kIOReturnSuccess;
            }
            return kIOReturnSuccess;
        };
        fp.runNativeWorker();
        if (mode < 2) assert(removedFids == std::vector<uint32_t>{55u});
        else assert(removedFids.empty());
        if (mode != 1) assert(fp.qtee_.invalidations > invBefore);
        assert(!fp.nativeRunning_ && !wsvc.native_->findByFid(55u));
    }
    // Also confirm nativeSendCmd enforces allowCleanup on stale epoch for ListTemplates.
    fp.ownerKind_ = PianoFingerprint::OwnerKind::Native;
    fp.sensorReady_ = true;
    fp.qtee_.ctrl = 1u;
    fp.nativeEpoch_ = 9u;
    usePost = true;
    uint8_t dummyList[0xcc] = {};
    uint32_t st = 0;
    bool stale = false;
    assert(!fp.nativeSendCmd(1u, PianoFpListTemplates, dummyList, sizeof(dummyList), st, stale, false, false));
    assert(!fp.nativeSendCmd(1u, PianoFpListTemplates, dummyList, sizeof(dummyList), st, stale, false, true));
    fp.nativeRunning_ = true;
    fp.nativeOp_.epoch = 1;
    fp.nativeOp_.savedFid = 55;
    fp.qtee_.onSendKernel = {};
    assert(fp.nativeSendCmd(1u, PianoFpListTemplates, dummyList, sizeof(dummyList), st, stale, false, true));
    assert(!fp.nativeSendCmd(1u, PianoFpRemoveTemplate, dummyList, sizeof(dummyList), st, stale, false, true));
    gAks = nullptr;
}

void testB6AksLockWindowAndRemoveOrder() {
    struct OrderCtx {
        AksContext aks{true, false, false, kUid, 5u};
        std::vector<std::string> order;
    } ctx;
    AppleBiometricServices svc;
    NativeBridge br = {};
    br.ctx = &ctx;
    br.aksBegin = [](void *p, AksContext &o) { o = static_cast<OrderCtx *>(p)->aks; return true; };
    br.startEnroll = [](void *, uint32_t, uint64_t) -> IOReturn { return kIOReturnSuccess; };
    br.cancelOp = [](void *p, uint64_t, bool forRemoval) -> IOReturn {
        assert(forRemoval);
        static_cast<OrderCtx *>(p)->order.push_back("cancelWait");
        return kIOReturnSuccess;
    };
    br.aksRemove = [](void *p, uint32_t) {
        static_cast<OrderCtx *>(p)->order.push_back("aksRemove");
        return true;
    };
    br.sendRemove = [](void *p, uint32_t) {
        static_cast<OrderCtx *>(p)->order.push_back("sendRemove");
        return true;
    };
    br.finishRemoval = [](void *p, uint64_t) {
        static_cast<OrderCtx *>(p)->order.push_back("finishRemoval");
    };
    svc.setBridge(&br);

    uint8_t uuid[16] = {9, 8, 7, 6};
    assert(svc.native_->insertIdentity(kUid, 12u, uuid, gClockNs.load()));
    AppleBiometricServicesUserClient client;
    size_t outLen = 0;

    uint8_t eReq[0x44] = {};
    makeEnrollPayload(eReq, kUid);
    uint8_t pcReq[0x3c] = {};
    mesawire::put32(pcReq, kUid);
    mesawire::put32(pcReq + 4u, 1u);
    uint8_t rmReq[20] = {};
    mesawire::put32(rmReq, kUid);
    memcpy(rmReq + 4u, uuid, 16u);
    uint8_t uidReq[4] = {};
    mesawire::put32(uidReq, kUid);
    uint8_t sysReq[sizeof(mesawire::SetSystemProtectedConfigV1)] = {};

    // While locked: 0x03, 0x2f(enable), 0x44, 0x0d, 0x48 all denied.
    assert(sendFrame(svc, &client, true, mesawire::kCmdEnrollMode, 2u, 0, eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnNotPermitted);
    assert(sendFrame(svc, &client, true, mesawire::kCmdSetProtectedConfig, 1u, 0, pcReq, sizeof(pcReq), nullptr, 0, outLen) == kIOReturnNotPermitted);
    assert(sendFrame(svc, &client, true, mesawire::kCmdSetSystemProtectedConfig, 1u, 0, sysReq, sizeof(sysReq), nullptr, 0, outLen) == kIOReturnNotPermitted);
    assert(sendFrame(svc, &client, true, mesawire::kCmdRemoveTemplate, 1u, 0, rmReq, sizeof(rmReq), nullptr, 0, outLen) == kIOReturnNotPermitted);
    assert(sendFrame(svc, &client, true, mesawire::kCmdRemoveUserData, 1u, 0, uidReq, sizeof(uidReq), nullptr, 0, outLen) == kIOReturnNotPermitted);

    // Unlocked without enrollActive: 0x03, 0x2f(enable), 0x44 denied; 0x2f(disable) allowed.
    ctx.aks.unlocked = true;
    assert(sendFrame(svc, &client, true, mesawire::kCmdEnrollMode, 2u, 0, eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnNotPermitted);
    assert(sendFrame(svc, &client, true, mesawire::kCmdSetProtectedConfig, 1u, 0, pcReq, sizeof(pcReq), nullptr, 0, outLen) == kIOReturnNotPermitted);
    assert(sendFrame(svc, &client, true, mesawire::kCmdSetSystemProtectedConfig, 1u, 0, sysReq, sizeof(sysReq), nullptr, 0, outLen) == kIOReturnNotPermitted);
    // Enable with enrollActive=true, then disable with enrollActive=false.
    ctx.aks.enrollActive = true;
    assert(sendFrame(svc, &client, true, mesawire::kCmdSetProtectedConfig, 1u, 0, pcReq, sizeof(pcReq), nullptr, 0, outLen) == kIOReturnSuccess);
    assert(svc.native_->getProtectedConfig(kUid).effectiveConfig.unlockEnabled);
    ctx.aks.enrollActive = false;
    mesawire::put32(pcReq + 4u, 0u);
    assert(sendFrame(svc, &client, true, mesawire::kCmdSetProtectedConfig, 1u, 0, pcReq, sizeof(pcReq), nullptr, 0, outLen) == kIOReturnSuccess);
    assert(!svc.native_->getProtectedConfig(kUid).effectiveConfig.unlockEnabled);

    // Re-enable then verify RemoveTemplate ordering: cancelWait -> aksRemove -> sendRemove -> finishRemoval.
    ctx.aks.enrollActive = true;
    mesawire::put32(pcReq + 4u, 1u);
    assert(sendFrame(svc, &client, true, mesawire::kCmdSetProtectedConfig, 1u, 0, pcReq, sizeof(pcReq), nullptr, 0, outLen) == kIOReturnSuccess);
    ctx.aks.enrollActive = false;
    assert(sendFrame(svc, &client, true, mesawire::kCmdRemoveTemplate, 1u, 0, rmReq, sizeof(rmReq), nullptr, 0, outLen) == kIOReturnSuccess);
    assert(ctx.order.size() == 4u && ctx.order[0] == "cancelWait" && ctx.order[1] == "aksRemove" &&
           ctx.order[2] == "sendRemove" && ctx.order[3] == "finishRemoval");

    // RemoveUserData clears per-user protectedConfig and enabledForUnlock.
    ctx.order.clear();
    assert(svc.native_->insertIdentity(kUid, 13u, uuid, gClockNs.load()));
    assert(sendFrame(svc, &client, true, mesawire::kCmdRemoveUserData, 1u, 0, uidReq, sizeof(uidReq), nullptr, 0, outLen) == kIOReturnSuccess);
    assert(!svc.native_->getProtectedConfig(kUid).effectiveConfig.unlockEnabled);
    assert(ctx.order.size() == 4u && ctx.order[0] == "cancelWait" && ctx.order[1] == "aksRemove" &&
           ctx.order[2] == "sendRemove" && ctx.order[3] == "finishRemoval");

    // PianoFingerprint::nativeSendRemove temporarily acquires from OwnerKind::None and rejects RouteB.
    MockAksScript fpAks;
    gAks = &fpAks;
    PianoFingerprint fp;
    fp.bioServices_ = &svc;
    fp.mesa_ = reinterpret_cast<IORegistryEntry *>(1);
    fp.ownerKind_ = PianoFingerprint::OwnerKind::RouteB;
    assert(!fp.nativeSendRemove(12u));
    fp.ownerKind_ = PianoFingerprint::OwnerKind::None;
    assert(!fp.nativeSendRemove(12u)); // no reservation
    assert(fp.cancelNativeOp(1u, true) == kIOReturnSuccess);
    assert(fp.nativeSendRemove(12u));
    fp.finishRemoval(1u);
    assert(fp.ownerKind_ == PianoFingerprint::OwnerKind::None && !fp.nativeActive_);
    // startNativeEnroll re-checks AKS unlock + enrollActive.
    fpAks.flags = ::sm8750bio::kStateUnlocked;
    assert(fp.startNativeEnroll(kUid, 20u) == kIOReturnNotPermitted);
    assert(fp.ownerKind_ == PianoFingerprint::OwnerKind::None);
    gAks = nullptr;
}

void testB7NonDestructiveFailureAndM1ToM5() {
    struct FailCtx {
        IOReturn startRc = kIOReturnBusy;
    } fc;
    AppleBiometricServices svc;
    NativeBridge br = {};
    br.ctx = &fc;
    br.aksBegin = [](void *, AksContext &o) { o = {true, true, true, kUid, 3u}; return true; };
    br.startEnroll = [](void *p, uint32_t, uint64_t) { return static_cast<FailCtx *>(p)->startRc; };
    br.startMatch = [](void *p, uint32_t, uint32_t, const uint8_t *, uint32_t,
                       const mesawire::IdentityV1 *, uint32_t, uint64_t) {
        return static_cast<FailCtx *>(p)->startRc;
    };
    svc.setBridge(&br);

    AppleBiometricServicesUserClient client;
    uint8_t req[24] = {}, out[4] = {};
    mesawire::put32(req, kUid);
    mesawire::put32(req + 4u, mesawire::kBioDeviceGroupTypeBuiltin);
    size_t outLen = 0;
    // Stage 0x3d and enqueue a ticket.
    assert(sendFrame(svc, &client, true, mesawire::kCmdPrepareSaveCatacomb, 2u, 0,
                     req, sizeof(req), out, sizeof(out), outLen) == kIOReturnSuccess);
    uint8_t dummy[29] = {1};
    mesawire::McMessageHeader hdr = {};
    assert(svc.queue_->push(mesawire::kMsgMatchEvent, 1u, gClockNs.load(), 0u, dummy, sizeof(dummy), hdr));

    // Failed 0x03 (Busy) and 0x04 (ExclusiveAccess) preserve staging, stagingClient_, and queue.
    uint8_t eReq[0x44] = {};
    makeEnrollPayload(eReq, kUid);
    assert(sendFrame(svc, &client, true, mesawire::kCmdEnrollMode, 2u, 0,
                     eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnBusy);
    assert(svc.native_->catacombStaging.valid && svc.stagingClient_ == &client && svc.queue_->count() == 1u);
    assert(!svc.native_->enrollActive && !svc.activeClient_);

    fc.startRc = kIOReturnExclusiveAccess;
    uint8_t mReq[0x44] = {};
    mesawire::put32(mReq + 4u, kUid);
    assert(sendFrame(svc, &client, true, mesawire::kCmdMatchMode, 1u, 0,
                     mReq, sizeof(mReq), nullptr, 0, outLen) == kIOReturnExclusiveAccess);
    assert(svc.native_->catacombStaging.valid && svc.stagingClient_ == &client && svc.queue_->count() == 1u);

    // Succeeding 0x03 clears staging, stagingClient_, and stale queue tickets.
    fc.startRc = kIOReturnSuccess;
    assert(sendFrame(svc, &client, true, mesawire::kCmdEnrollMode, 2u, 0,
                     eReq, sizeof(eReq), nullptr, 0, outLen) == kIOReturnSuccess);
    assert(!svc.native_->catacombStaging.valid && !svc.stagingClient_ && svc.queue_->empty());

    // 0x3d short outCap clears stagingClient_.
    assert(sendFrame(svc, &client, true, mesawire::kCmdPrepareSaveCatacomb, 2u, 0,
                     req, sizeof(req), out, sizeof(out), outLen) == kIOReturnSuccess);
    assert(svc.stagingClient_ == &client);
    assert(sendFrame(svc, &client, true, mesawire::kCmdPrepareSaveCatacomb, 2u, 0,
                     req, sizeof(req), out, 2u, outLen) == kIOReturnNoSpace);
    assert(!svc.stagingClient_ && !svc.native_->catacombStaging.valid);

    // M3: 0x04 descriptor read over 256 B reads [0..256) once and tail once (no double-fetch).
    MockMemoryDescriptor desc;
    desc.data.assign(300u, 0u);
    size_t fLen = 0;
    assert(mesawire::encodeBmRequest(desc.data.data(), desc.data.size(),
                                     mesawire::kCmdMatchMode, 1u, 0, mReq, sizeof(mReq), fLen));
    desc.afterRead = [&](size_t idx) {
        if (idx == 0) mesawire::put16(desc.data.data() + 2u, 0x99u); // mutate header after read 1
    };
    IOExternalMethodArguments args = {};
    args.structureInputDescriptor = &desc;
    assert(svc.handleCommand(&client, true, &args) == kIOReturnBadArgument);
    assert(desc.reads.size() == 2u && desc.reads[0].offset == 0u && desc.reads[0].length == 256u &&
           desc.reads[1].offset == 256u && desc.reads[1].length == 44u);

    // M4: expireReceipt releases idle OwnerKind::Native, retains while nativeRunning_ is true.
    PianoFingerprint fp;
    fp.ownerKind_ = PianoFingerprint::OwnerKind::Native;
    fp.nativeActive_ = true;
    fp.nativeRunning_ = true;
    fp.bio_.stage = Bio::Matched;
    fp.bio_.issued = uint32_t(continuousMs() - Bio::kReceiptMs - 50u);
    fp.expireReceipt(&fp, nullptr);
    assert(fp.bio_.stage == Bio::Idle && fp.ownerKind_ == PianoFingerprint::OwnerKind::Native);
    fp.nativeRunning_ = false;
    fp.bio_.stage = Bio::Matched;
    fp.bio_.issued = uint32_t(continuousMs() - Bio::kReceiptMs - 50u);
    fp.expireReceipt(&fp, nullptr);
    assert(fp.bio_.stage == Bio::Idle && fp.ownerKind_ == PianoFingerprint::OwnerKind::None);

    // M5: onSleepCancel clears sensorReady (0x53 -> 0).
    svc.setSensorReady(svc.native_->activeEpoch, true);
    uint8_t ready = 0;
    assert(sendFrame(svc, &client, true, mesawire::kCmdIsSensorReady, 1u, 0,
                     nullptr, 0, &ready, 1u, outLen) == kIOReturnSuccess && ready == 1u);
    svc.onSleepCancel();
    assert(sendFrame(svc, &client, true, mesawire::kCmdIsSensorReady, 1u, 0,
                     nullptr, 0, &ready, 1u, outLen) == kIOReturnSuccess && ready == 0u);

    // M4: runNativeWorker releases idle OwnerKind::Native when finished without a Matched receipt.
    fp.bioServices_ = &svc;
    fp.ownerKind_ = PianoFingerprint::OwnerKind::Native;
    fp.nativeActive_ = true;
    fp.nativeRunning_ = true;
    fp.nativeOp_.kind = PianoFingerprint::NativeOp::Kind::Enroll;
    fp.nativeOp_.userId = kUid;
    fp.nativeOp_.epoch = 1u;
    fp.nativeEpoch_ = 1u;
    fp.nativeCancelRequested_ = true;
    fp.runNativeWorker();
    assert(!fp.nativeRunning_ && fp.ownerKind_ == PianoFingerprint::OwnerKind::None &&
           isAllZero(&fp.nativeOp_, sizeof(fp.nativeOp_)));
}

// Use the same bridge callbacks as start(), including both halves of each
// service/driver handoff. The fixture schedules thread calls explicitly.
struct Flow : PianoFingerprint {
    AppleBiometricServices svc;
    AppleBiometricServicesUserClient client;
    MockAksScript aks;
    IORegistryEntry mesa;
    uint8_t identity[20] = {};

    Flow() {
        gAks = &aks;
        bioServices_ = &svc;
        mesa_ = &mesa;
        sensorReady_ = powered_ = true;
        mesawire::put32(identity, kUid);
        identity[4] = 3;
#include <FpBridge.inc>
        svc.setBridge(&bridge);
    }
    ~Flow() { gAks = nullptr; }

    IOReturn request(uint16_t cmd, const uint8_t *in, size_t count, uint8_t *out = nullptr,
                     size_t cap = 0, AppleBiometricServicesUserClient *caller = nullptr) {
        size_t len = 0;
        return sendFrame(svc, caller ? caller : &client, true, cmd, cmd == 3 ? 2 : 1, 0,
                         in, count, out, cap, len);
    }

    IOReturn submit(uint16_t cmd = 3) {
        uint8_t data[0x44] = {};
        if (cmd == 3) makeEnrollPayload(data, kUid);
        else mesawire::put32(data + 4, kUid);
        return request(cmd, data, sizeof(data));
    }

    bool ready() {
        uint8_t flag = 0;
        assert(request(0x53, nullptr, 0, &flag, 1) == kIOReturnSuccess);
        return flag != 0;
    }

    void addIdentity() {
        assert(svc.native_->insertIdentity(kUid, 9, identity + 4, continuousNs()));
    }

    IOReturn remove(uint16_t cmd) { return request(cmd, identity, cmd == 0x0d ? 20 : 4); }

    void checkRouteB(IOReturn expected) {
        IOUserClient *uc = nullptr;
        assert(newUserClient(1, nullptr, PIANO_FP_OPEN_TYPE, nullptr, &uc) == expected);
        assert((uc != nullptr) == (expected == kIOReturnSuccess));
        if (uc) {
            owner_ = nullptr;
            ownerKind_ = OwnerKind::None;
            uc->release();
        }
    }

    uint32_t stage(AppleBiometricServicesUserClient *stager = nullptr) {
        uint8_t size[4] = {};
        assert(request(0x3d, identity, 4, size, 4, stager) == kIOReturnSuccess);
        return mesawire::get32(size);
    }

    IOReturn transfer(MockMemoryDescriptor &desc, uint16_t cmd = 0x3e) {
        uint8_t frame[12] = {};
        size_t n = 0;
        assert(mesawire::encodeBmRequest(frame, sizeof(frame), cmd, 1, 0, identity, 4, n));
        IOExternalMethodArguments args = {};
        args.structureInput = frame;
        args.structureInputSize = uint32_t(n);
        args.structureOutputDescriptor = &desc;
        const auto rc = svc.handleCommand(&client, true, &args);
        assert(args.structureOutputDescriptorSize == (rc ? 0 : desc.data.size()));
        return rc;
    }

    void match() {
        addIdentity();
        pins_.pulseDelay = 1;
        qtee_.onSendKernel = [](uint32_t cmd, uint8_t *buf, uint32_t, PianoFpSendResponse &, Bio *bio) {
            if (cmd == PianoFpIdentify) bio->input(cmd, buf);
            if (cmd == PianoFpServiceIrq) {
                wire::put32(buf + 0x6c, 0x80);
                wire::put32(buf + 0x70, 1);
                wire::put32(buf + 0x84, 9);
                wire::put64(buf + 0x2ad, bio->challenge);
                wire::put64(buf + 0x2bd, 1);
                bio->irq(buf, continuousMs());
            }
            return kIOReturnSuccess;
        };
        assert(submit(4) == kIOReturnSuccess);
        nativeWorker(this, nullptr);
        assert(!nativeRunning_ && !svc.activeClient_ && ready() && svc.state_.lastMatchValid);
        assert(ownerKind_ == OwnerKind::Native && bio_.stage == Bio::Matched);
    }
};

void testPowerEpochsAndDelayedCancel() {
    for (bool deferred : {false, true}) {
        Flow f;
        for (unsigned state : {0u, 1u}) {
            if (deferred) {
                {
                    Lock held(f.sessionLock_);
                    std::thread pm([&] { assert(f.setPowerState(state, nullptr) > 0); });
                    pm.join();
                    assert(f.powerTransition_ && f.powerCallObj.entered == state + 1);
                }
                f.powerWorker(&f, f.powerCallObj.param);
                assert(f.acks == state + 1);
            } else {
                assert(f.setPowerState(state, nullptr) == sm8750power::kAckNow);
            }
            assert(!f.powerTransition_ && f.nativeEpoch_ == state + 1);
            assert(f.svc.native_->activeEpoch == f.nativeEpoch_ && !f.ready());
        }
        assert(f.submit() == kIOReturnSuccess && f.nativeRunning_ && f.nativeEpoch_ == 3);
        assert(f.request(0x0c, nullptr, 0) == kIOReturnSuccess);
        f.nativeWorker(&f, nullptr);
        assert(!f.svc.activeClient_ && !f.ready());
    }
    Flow f;
    f.svc.bridge_.cancelOp = [](void *ctx, uint64_t epoch, bool removing) -> IOReturn {
        auto &flow = *static_cast<Flow *>(static_cast<PianoFingerprint *>(ctx));
        std::thread next([&] { assert(flow.submit() == kIOReturnSuccess); });
        next.join();
        assert(flow.cancelNativeOp(epoch, removing) == kIOReturnAborted);
        return kIOReturnAborted;
    };
    assert(f.request(0x0c, nullptr, 0) == kIOReturnSuccess);
    assert(f.nativeEpoch_ == 2 && f.nativeOp_.epoch == 2 && f.svc.native_->activeEpoch == 2);
    assert(!f.nativeIsCancelled(2) && f.ready());
    f.svc.onNativeFinished(1, native::OpStatus::IoError, false);
    assert(f.svc.activeClient_ == &f.client && f.svc.native_->enrollActive && f.ready());
    assert(f.svc.notifications.empty());
}

void testFailedWorkerRetry() {
    for (uint16_t cmd : {3, 4}) {
        for (unsigned mode = 0; mode < 5; ++mode) {
            Flow f;
            assert(f.submit(cmd) == kIOReturnSuccess && f.ready());
            const auto epoch = f.nativeEpoch_;
            if (mode == 0) {
                f.qtee_.onSendKernel = [](uint32_t, uint8_t *, uint32_t, PianoFpSendResponse &, Bio *) {
                    return kIOReturnIOError;
                };
            } else if (mode == 1) failAllocation = native::kGoodixIrqPayloadSize;
            else if (mode == 2) failAllocation = sizeof(native::NativeState);
            else if (mode == 3) advanceIrqTimeout = true;
            else f.aks.allowBegin = false;
            f.nativeWorker(&f, nullptr);
            advanceIrqTimeout = false;
            failAllocation = 0;
            f.aks.allowBegin = true;
            f.qtee_.onSendKernel = {};
            assert(!f.nativeRunning_ && !f.svc.activeClient_ && !f.svc.native_->enrollActive);
            assert(!f.svc.native_->matchReq.active && !f.svc.native_->activeOpUserId);
            assert(!f.sensorReady_ && !f.ready() && f.ownerKind_ == Flow::OwnerKind::None);
            assert(!f.svc.native_->lockout.failedAttempts && !f.svc.state_.lastMatchValid);
            assert(f.svc.notifications.size() == 1);
            const auto &msg = f.svc.notifications.front();
            const uint32_t error = mode == 0 ? kIOReturnIOError : mode < 3 ? kIOReturnNoMemory :
                                   mode == 3 ? kIOReturnTimeout : kIOReturnNotPermitted;
            assert(msg.type == mesawire::kMsgSensorStatus && msg.ordinal == error && !msg.ticket);
            assert(f.submit(cmd) == kIOReturnSuccess && f.nativeEpoch_ == epoch + 1);
            f.svc.onNativeFinished(epoch, native::OpStatus::TimedOut, false);
            assert(f.ready() && f.svc.activeClient_ == &f.client && !f.nativeIsCancelled(epoch + 1));
        }
    }
}

void testRemovalReservationAndRecovery() {
    for (uint16_t cmd : {0x0d, 0x48}) {
        for (bool denied : {false, true}) {
            Flow f;
            f.match();
            f.aks.allowRemove = !denied;
            assert(f.remove(cmd) == (denied ? kIOReturnNotPermitted : kIOReturnSuccess));
            assert(!f.ready() && !f.svc.state_.lastMatchValid && !f.removalEpoch_ && !f.svc.removing_);
            assert(f.bio_.stage == Bio::Idle && f.ownerKind_ == Flow::OwnerKind::None);
            f.checkRouteB(kIOReturnSuccess);
            gClockNs.fetch_add(11000000000ULL);
            f.expireReceipt(&f, nullptr);
            f.checkRouteB(kIOReturnSuccess);
        }
        {
            Flow f;
            f.addIdentity();
            assert(f.submit() == kIOReturnSuccess);
            f.aks.allowRemove = false;
            std::thread worker([&] {
                {
                    Lock guard(f.pinsLock_);
                    while (!f.nativeCancelRequested_) IOLockSleep(f.pinsLock_, &f.pins_, THREAD_UNINT);
                }
                f.nativeWorker(&f, nullptr);
            });
            assert(f.remove(cmd) == kIOReturnNotPermitted);
            worker.join();
            assert(!f.nativeRunning_ && !f.svc.activeClient_ && !f.svc.native_->enrollActive);
            assert(!f.svc.removing_ && !f.removalEpoch_ && !f.ready() && f.svc.native_->findByFid(9));
            assert(f.submit() == kIOReturnSuccess);
        }
        {
            Flow f;
            f.addIdentity();
            unsigned removes = 0;
            auto overlap = [&] {
                std::thread other([&] {
                    assert(f.submit() == kIOReturnBusy && f.submit(4) == kIOReturnBusy);
                    assert(f.remove(0x48) == kIOReturnBusy && f.remove(0x0d) == kIOReturnBusy);
                    f.checkRouteB(kIOReturnExclusiveAccess);
                });
                other.join();
            };
            f.aks.onRemove = [&](uint32_t fid) {
                assert(fid == 9 && f.removalEpoch_ && f.svc.removing_);
                overlap();
                return true;
            };
            f.qtee_.onSendKernel = [&](uint32_t id, uint8_t *, uint32_t, PianoFpSendResponse &resp, Bio *) {
                if (id == PianoFpRemoveTemplate) {
                    assert(!f.nativeRunning_ && !f.svc.activeClient_ && f.svc.removing_);
                    ++removes;
                    assert(f.submit() == kIOReturnBusy);
                    resp.commandStatus = 1;
                }
                return kIOReturnSuccess;
            };
            assert(f.remove(cmd) == kIOReturnIOError && removes == 1);
            assert(!f.svc.native_->findByFid(9) && f.svc.native_->countAll() == 0);
            assert(f.svc.native_->findByFid(9, true)->removalPending);
            assert(!f.svc.native_->insertIdentity(kUid, 9, f.identity + 4, continuousNs()));
            assert(!f.svc.removing_ && !f.removalEpoch_ && !f.ready());
            f.checkRouteB(kIOReturnSuccess);
            f.qtee_.onSendKernel = {};
            assert(f.remove(cmd) == kIOReturnSuccess && !f.svc.native_->findByFid(9, true));
            assert(!f.svc.native_->occupiedSlots());
        }
    }
    for (bool partial : {false, true}) {
        Flow f;
        f.addIdentity();
        uint8_t uuid[16] = {4};
        assert(f.svc.native_->insertIdentity(kUid, 10, uuid, continuousNs()));
        uuid[0] = 5;
        assert(f.svc.native_->insertIdentity(kUid + 1, 11, uuid, continuousNs()));
        std::vector<int> events;
        f.aks.onRemove = [&](uint32_t fid) {
            events.push_back(int(fid));
            return !partial || fid != 10;
        };
        f.qtee_.onSendKernel = [&](uint32_t cmd, uint8_t *buf, uint32_t, PianoFpSendResponse &, Bio *) {
            if (cmd == PianoFpRemoveTemplate) events.push_back(-int(wire::get32(buf + 0x70)));
            return kIOReturnSuccess;
        };
        if (partial) {
            assert(f.remove(0x48) == kIOReturnNotPermitted);
            assert(events == std::vector<int>({9, 10}));
            assert(!f.svc.native_->findByFid(9) && f.svc.native_->findByFid(10));
            assert(f.svc.native_->findByFid(9, true)->removalPending);
            partial = false;
            events.clear();
        }
        assert(f.remove(0x48) == kIOReturnSuccess);
        assert(events == std::vector<int>({9, 10, -9, -10}));
        assert(f.svc.native_->countAll() == 1 && f.svc.native_->findByFid(11));
    }
    {
        Flow f;
        f.match();
        gClockNs.fetch_add(11000000000ULL);
        f.expireReceipt(&f, nullptr);
        assert(!f.ready() && !f.sensorReady_);
        f.checkRouteB(kIOReturnSuccess);
    }
}

void testSaveDeliveryAndIsolation() {
    for (bool shortWrite : {false, true}) {
        Flow f;
        MockMemoryDescriptor d;
        d.data.resize(f.stage());
        d.shortWrite = shortWrite;
        d.prepareResult = shortWrite ? kIOReturnSuccess : kIOReturnNotReady;
        assert(f.transfer(d) == (shortWrite ? kIOReturnVMError : kIOReturnNotReady));
        assert(!f.svc.native_->pendingHashValid && !f.svc.native_->catacombStaging.valid);
        assert(isAllZero(f.svc.native_->pendingHash, sizeof(f.svc.native_->pendingHash)));
        assert(isAllZero(f.svc.native_->pendingHashKey, sizeof(f.svc.native_->pendingHashKey)));
        assert(f.request(0x3f, f.identity, 4) == kIOReturnNotReady);
        assert(!f.svc.native_->catacombGeneration && !f.svc.state_.catacombHashValid);
        d.data.resize(4);
        assert(f.transfer(d, 0x3d) != kIOReturnSuccess);
        assert(!f.svc.native_->catacombStaging.valid && !f.svc.stagingClient_);
    }
    for (bool shortWrite : {false, true}) {
        Flow f;
        MockMemoryDescriptor old, next;
        old.data.resize(f.stage());
        old.shortWrite = shortWrite;
        old.duringWrite = [&] {
            assert(f.request(0x3f, f.identity, 4) == kIOReturnNotReady);
            f.addIdentity();
            next.data.resize(f.stage());
            assert(f.transfer(next) == kIOReturnSuccess);
            assert(f.svc.native_->pendingHashValid && next.data.size() != old.data.size());
        };
        assert(f.transfer(old) == (shortWrite ? kIOReturnVMError : kIOReturnSuccess));
        uint8_t digest[mesawire::kCatacombHashSize] = {};
        native::sha256(next.data.data(), next.data.size(), digest);
        assert(f.request(0x3f, f.identity, 4) == kIOReturnSuccess);
        assert(!memcmp(digest, f.svc.state_.catacombHash, sizeof(digest)));
        assert(f.request(0x3f, f.identity, 4) == kIOReturnNotReady);
        assert(f.svc.native_->catacombGeneration == 1);
    }
    {
        Flow f;
        MockMemoryDescriptor d;
        d.data.resize(f.stage());
        d.duringWrite = [&] { assert(f.request(0x0c, nullptr, 0) == kIOReturnSuccess); };
        assert(f.transfer(d) == kIOReturnSuccess);
        assert(f.request(0x3f, f.identity, 4) == kIOReturnNotReady);
    }
    {
        Flow f;
        AppleBiometricServicesUserClient stager;
        assert(f.submit() == kIOReturnSuccess);
        const auto bytes = f.stage(&stager);
        f.svc.onClientClose(&f.client, true);
        f.nativeWorker(&f, nullptr);
        assert(f.svc.stagingClient_ == &stager && f.svc.native_->catacombStaging.valid);
        std::vector<uint8_t> data(bytes);
        assert(f.request(0x3e, f.identity, 4, data.data(), bytes, &stager) == kIOReturnSuccess);
        assert(f.request(0x3f, f.identity, 4, nullptr, 0, &stager) == kIOReturnSuccess);
    }
    {
        Flow f;
        uint8_t config[0x3c] = {}, enabled = 0, pair[32] = {};
        mesawire::put32(config, kUid);
        mesawire::put32(config + 4, 1);
        assert(f.request(0x2f, config, sizeof(config)) == kIOReturnSuccess);
        for (uint32_t uid : {kUid, kUid + 1, kUid}) {
            f.aks.uid = uid;
            ++f.aks.session;
            mesawire::put32(config, uid);
            assert(f.request(0x2e, config, 4, pair, sizeof(pair)) == kIOReturnSuccess);
            assert(f.request(0x30, nullptr, 0, &enabled, 1) == kIOReturnSuccess);
            assert(enabled == (uid == kUid) && enabled == mesawire::get32(pair + 16));
        }
        f.aks.ok = false;
        assert(f.request(0x30, nullptr, 0, &enabled, 1) == kIOReturnSuccess && !enabled);
    }
}

} // namespace

int main() {
    testPowerEpochsAndDelayedCancel();
    testFailedWorkerRetry();
    testRemovalReservationAndRecovery();
    testSaveDeliveryAndIsolation();
    testB1UnentitledClientClose();
    testB2DeactivateWaitsForInFlightBridge();
    testB3ApplyPowerAndClearReceipt();
    testB4EpochMonotonicityAndRace();
    testB5OrphanRemovalBoundIdentityAndReconnect();
    testB6AksLockWindowAndRemoveOrder();
    testB7NonDestructiveFailureAndM1ToM5();
    puts("PianoBiometricBridge glue checks: PASS (B1-B7, M1-M5)");
    return 0;
}
