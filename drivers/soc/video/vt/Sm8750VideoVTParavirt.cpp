// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Copyright (c) 2026 Leo Zhang.
// The user client Apple's VideoToolbox paravirtualization support opens (type 0). Selectors: 0 buffers,
// 1/2 UUID register/deregister, 3 a message with up to 5 IOSurface IDs, 4 queue drained.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSharedDataQueue.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/proc.h>
#include <kern/task.h>
#include "Sm8750VideoVTContract.h"
#include "Sm8750VideoVTParavirtState.h"

static IOBufferMemoryDescriptor *capture;
extern "C" {
void *droidvm_vthost_client_open(void *transport, bool (*send)(void *, const uint8_t *, uint32_t), task_t task, int pid);
bool droidvm_vthost_available(void);
void droidvm_vthost_client_close(void *host);
int droidvm_vthost_message(void *host, const uint8_t *m, uint32_t n, const uint32_t *surfaces, unsigned surfaceCount);
volatile uint32_t droidvm_vtpv_sent, droidvm_vtpv_dropped;
}

namespace {
constexpr uint32_t FirstSendBytes = 0x4000;       // the framework's first request
constexpr uint64_t MaxSendBytes = sm8750video::vtcontract::kMaxMessageBytes;    // a message's limit (a compressed frame and its attachments)
constexpr uint32_t QueueBytes = 256 * 1024;       // the host's messages waiting for the guest
constexpr uint32_t HeaderBytes = 48;              // the 'vtpv' atom
constexpr uint32_t MaxSurfaces = 5;
constexpr unsigned LogEntries = 32, CaptureEntries = 32, CaptureBytes = 8192;

uint32_t big32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t big64(const uint8_t *p) { return uint64_t(big32(p)) << 32 | big32(p + 4); }
}

extern "C" {
// One message from the guest: who sent it, its header, its IOSurfaces and its first payload bytes (after the header).
struct droidvm_vtpv_record {
    uint32_t seq, pid, length, surface_count;
    uint32_t type, flags;
    uint64_t request;
    uint8_t uuid[16];
    uint32_t surfaces[MaxSurfaces];
    uint32_t reserved;
    uint8_t payload[64];
};
// For the host rig: 1 the class registered, 2 the service published; selector calls by selector; opens; refused messages.
volatile uint32_t droidvm_vtpv_stage, droidvm_vtpv_opens, droidvm_vtpv_messages, droidvm_vtpv_refused, droidvm_vtpv_uuids;
volatile uint32_t droidvm_vtpv_selectors[8];
// registerNotificationPort: calls, the last type and result; the step buffers() last failed at (1 the queue, 2 its mapping,
// 3 the send buffer, 4 its mapping, 5 too large); clients closed.
volatile uint32_t droidvm_vtpv_notify_calls, droidvm_vtpv_notify_type, droidvm_vtpv_notify_result, droidvm_vtpv_buffer_fail;
volatile uint32_t droidvm_vtpv_closes;
struct droidvm_vtpv_record droidvm_vtpv_log[LogEntries];
volatile uint64_t droidvm_vtpv_capture_pa;
int sm8750_video_vt_attach(void);
}

// The first message of each type and direction, whole, into the capture region.
// Steady-state calls check the lock-free captureKeys[] snapshot without taking captureLock.
static IOLock *captureLock;
struct CaptureKey { uint32_t type, dir; };
static CaptureKey captureKeys[CaptureEntries];
static uint32_t captureCount;
static void captureMessage(const uint8_t *bytes, uint32_t length, uint32_t direction) {
    if (!capture || !captureLock || length < HeaderBytes) return;
    const uint32_t type = big32(bytes + 8);
    const uint32_t seen = __atomic_load_n(&captureCount, __ATOMIC_ACQUIRE);
    if (seen >= CaptureEntries) return;
    for (unsigned i = 0; i < seen; ++i)
        if (captureKeys[i].dir == direction && captureKeys[i].type == type) return;
    IOLockLock(captureLock);
    const uint32_t cur = __atomic_load_n(&captureCount, __ATOMIC_RELAXED);
    bool dup = false;
    for (unsigned i = 0; i < cur; ++i)
        if (captureKeys[i].dir == direction && captureKeys[i].type == type) { dup = true; break; }
    if (!dup && cur < CaptureEntries) {
        uint8_t *region = static_cast<uint8_t *>(capture->getBytesNoCopy());
        if (!region) {
            IOLockUnlock(captureLock);
            return;
        }
        uint8_t *slot = region + cur * CaptureBytes;
        const uint32_t kept = length < CaptureBytes - 8 ? length : CaptureBytes - 8;
        memcpy(slot + 4, &direction, 4);
        memcpy(slot + 8, bytes, kept);
        memcpy(slot, &length, 4);
        captureKeys[cur] = {type, direction};
        __atomic_store_n(&captureCount, cur + 1u, __ATOMIC_RELEASE);
    }
    IOLockUnlock(captureLock);
}

class AppleVideoToolboxParavirtualizationDriver : public IOService {
    OSDeclareDefaultStructors(AppleVideoToolboxParavirtualizationDriver)
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setProperty("IOUserClientClass", "AppleVideoToolboxParavirtualizationUserClient");
        // The 27.3 support framework's guest gate matches this IOClass and then calls IOServiceOpen(type 0).
        // It does not read kern.hv_vmm_present or a guest boolean property.  Keep a diagnostic property so the
        // registry records exactly what this service implements; IOUserClientClass is consumed by IOServiceOpen.
        setProperty("sm8750-video-vt-guest-gate", "IOServiceMatching(AppleVideoToolboxParavirtualizationDriver)+IOServiceOpen(type=0)");
        IOLog("Sm8750Video: vt guest property published: gate=IOServiceMatching(AppleVideoToolboxParavirtualizationDriver)+IOServiceOpen(type=0), kern.hv_vmm_present untouched\n");
        // Synchronously: a process that writes kern.sm8750_video_vt finds the service as soon as the write returns.
        registerService(kIOServiceSynchronous);
        IOLog("Sm8750Video: vt service started: AppleVideoToolboxParavirtualizationDriver user-client AppleVideoToolboxParavirtualizationUserClient\n");
        return true;
    }
};
OSDefineMetaClassAndStructors(AppleVideoToolboxParavirtualizationDriver, IOService)

class AppleVideoToolboxParavirtualizationUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleVideoToolboxParavirtualizationUserClient)
    typedef IOUserClient super;
    task_t owner;
    int ownerPid;
    char ownerName[32];
    IOLock *lock;
    IOBufferMemoryDescriptor *send;
    IOMemoryMap *sendMap;
    IOSharedDataQueue *queue;
    IOMemoryMap *queueMap;
    uint64_t capacity;
    // Lock order: lock -> sendLock.
    // sendToGuest() takes only sendLock (never lock) to read queue and call queue->enqueue().
    // buffers() allocates and maps under lock, then takes sendLock only to publish queue/queueMap.
    // registerNotificationPort() takes sendLock under lock around q->setNotificationPort(port).
    IOLock *sendLock;     // the queue has one producer at a time: the guest's thread and the host's workers both send
    void *host;
    uint8_t uuids[32][16];
    unsigned uuidCount;
    static bool sendToGuest(void *transport, const uint8_t *bytes, uint32_t size);

    IOReturn buffers(uint64_t size, uint64_t *out);
    IOReturn message(uint64_t length, const uint64_t *surfaces, unsigned count, uint64_t *status);
public:
    bool initWithTask(task_t task, void *token, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    IOReturn clientClose() override;
    void free() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t refCon) override;
};
OSDefineMetaClassAndStructors(AppleVideoToolboxParavirtualizationUserClient, IOUserClient)

// No entitlement at open, as in Apple's own driver: the sandbox's iokit-open rule for this class decides,
// and each IOSurface is reached only with this task's own rights (Sm8750VideoVTCallerSurface.h).
bool AppleVideoToolboxParavirtualizationUserClient::initWithTask(task_t task, void *token, UInt32 type, OSDictionary *properties) {
    if (type != 0 || !super::initWithTask(task, token, type, properties)) return false;
    owner = task;
    ownerPid = -1;
    strlcpy(ownerName,"?",sizeof ownerName);
    proc_t process = task ? (proc_t)get_bsdtask_info(task) : nullptr;
    if (process) {
        ownerPid = proc_pid(process);
        proc_name(ownerPid,ownerName,sizeof ownerName);
    }
    setProperty("sm8750-video-owner-pid",uint64_t(ownerPid),32);
    setProperty("sm8750-video-owner-name",ownerName);
    lock = IOLockAlloc();
    sendLock = IOLockAlloc();
    return lock && sendLock;
}

bool AppleVideoToolboxParavirtualizationUserClient::start(IOService *provider) {
    if (!super::start(provider)) return false;
    __atomic_fetch_add(&droidvm_vtpv_opens, 1u, __ATOMIC_RELAXED);
    host = droidvm_vthost_client_open(this, sendToGuest, owner, ownerPid);
    return host != nullptr;
}

IOReturn AppleVideoToolboxParavirtualizationUserClient::clientClose() {
    __atomic_fetch_add(&droidvm_vtpv_closes, 1u, __ATOMIC_RELAXED);
    IOLockLock(lock);
    void *closing = host;
    host = nullptr;
    droidvm_vthost_client_close(closing);
    IOLockUnlock(lock);
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}

void AppleVideoToolboxParavirtualizationUserClient::free() {
    if (host) { droidvm_vthost_client_close(host); host = nullptr; }
    OSSafeReleaseNULL(sendMap);
    OSSafeReleaseNULL(send);
    OSSafeReleaseNULL(queueMap);
    OSSafeReleaseNULL(queue);
    if (lock) IOLockFree(lock);
    if (sendLock) IOLockFree(sendLock);
    super::free();
}

// Selector 0: the send buffer at least `size` bytes (a new one, mapped anew, when it must grow; the framework stops using the
// old one as it takes the answer) and the queue, made and mapped once.
IOReturn AppleVideoToolboxParavirtualizationUserClient::buffers(uint64_t size, uint64_t *out) {
    if (size > MaxSendBytes) { __atomic_store_n(&droidvm_vtpv_buffer_fail, 5u, __ATOMIC_RELAXED); return kIOReturnNoMemory; }
    size = size < FirstSendBytes ? FirstSendBytes : (size + page_size - 1) & ~uint64_t(page_size - 1);
    if (size > MaxSendBytes + page_size) { __atomic_store_n(&droidvm_vtpv_buffer_fail, 5u, __ATOMIC_RELAXED); return kIOReturnNoMemory; }
    if (!sm8750video::vtparavirt::ensureQueuePair(
            queue, queueMap,
            [] { return IOSharedDataQueue::withCapacity(QueueBytes); },
            [this](IOSharedDataQueue *q) -> IOMemoryMap * {
                IOMemoryDescriptor *memory = q->getMemoryDescriptor();
                IOMemoryMap *map = memory ? memory->createMappingInTask(owner, 0, kIOMapAnywhere) : nullptr;
                OSSafeReleaseNULL(memory);
                return map;
            },
            [](IOSharedDataQueue *q) { OSSafeReleaseNULL(q); },
            [](IOMemoryMap *m) { OSSafeReleaseNULL(m); },
            [this](auto &&publish) {
                IOLockLock(sendLock);
                publish();
                IOLockUnlock(sendLock);
            },
            droidvm_vtpv_buffer_fail)) {
        return kIOReturnNoMemory;
    }
    if (!sm8750video::vtparavirt::ensureSendPair(
            send, sendMap, capacity, size,
            [](uint64_t bytes) {
                return IOBufferMemoryDescriptor::inTaskWithOptions(
                    kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared),
                    bytes, page_size);
            },
            [this](IOBufferMemoryDescriptor *b) { return b->createMappingInTask(owner, 0, kIOMapAnywhere); },
            [](IOBufferMemoryDescriptor *b) { OSSafeReleaseNULL(b); },
            [](IOMemoryMap *m) { OSSafeReleaseNULL(m); },
            droidvm_vtpv_buffer_fail)) {
        return kIOReturnNoMemory;
    }
    out[0] = capacity;
    out[1] = sendMap->getAddress();
    out[2] = queueMap->getAddress();
    return kIOReturnSuccess;
}

// Selector3 snapshots a bounded message and its IOSurface IDs, then dispatches
// to the native frontend without waiting for any guest reply.
IOReturn AppleVideoToolboxParavirtualizationUserClient::message(uint64_t length, const uint64_t *surfaces, unsigned count,
                                                               uint64_t *status) {
    if (!send || length < HeaderBytes || length > capacity || length > MaxSendBytes) {
        __atomic_fetch_add(&droidvm_vtpv_refused, 1u, __ATOMIC_RELAXED);
        IOLog("Sm8750VideoVT V5c: send-event decision envelope-rejected status %08x\n",kIOReturnBadArgument);
        return kIOReturnBadArgument;
    }
    // The caller controls this shared mapping. Snapshot once and parse only the
    // private copy; a concurrent userspace mutation cannot change checked lengths.
    uint8_t *bytes = static_cast<uint8_t *>(IOMalloc(length));
    if (!bytes) { IOLog("Sm8750VideoVT V5c: send-event decision snapshot-no-memory status %08x\n",kIOReturnNoMemory);return kIOReturnNoMemory; }
    memcpy(bytes, send->getBytesNoCopy(), length);
    vtwire::Header checked;
    if (!vtwire::header(bytes, uint32_t(length), checked)) {
        IOLog("Sm8750VideoVT V5c: send-event decision header-rejected status %08x\n",kIOReturnBadArgument);
        IOFree(bytes, length); return kIOReturnBadArgument;
    }
    if (!sm8750video::vtcontract::message(bytes, uint32_t(length))) {
        IOLog("Sm8750VideoVT V5c: send-event request %llu decision atom-layout-rejected status %08x\n",checked.request,kIOReturnBadArgument);
        IOFree(bytes, length); return kIOReturnBadArgument;
    }
    bool owned = checked.type == vtwire::cc("decs") || checked.type == vtwire::cc("encs");
    for (unsigned i = 0; i < uuidCount; ++i) if (!memcmp(uuids[i], checked.uuid, 16)) owned = true;
    if (!owned) { IOLog("Sm8750VideoVT V5c: send-event request %llu decision uuid-rejected status %08x\n",checked.request,kIOReturnNotPermitted);IOFree(bytes, length); return kIOReturnNotPermitted; }
    uint32_t ids[MaxSurfaces];
    unsigned surfaceCount = 0;
    for (unsigned i = 0; i < count && i < MaxSurfaces && surfaces[i]; ++i) ids[surfaceCount++] = uint32_t(surfaces[i]);
    if (captureLock) IOLockLock(captureLock);
    const uint32_t seq = __atomic_fetch_add(&droidvm_vtpv_messages, 1u, __ATOMIC_RELAXED);
    droidvm_vtpv_record &r = droidvm_vtpv_log[seq % LogEntries];
    r.seq = seq;
    r.pid = uint32_t(ownerPid);
    r.length = uint32_t(length);
    r.type = big32(bytes + 8);
    r.flags = big32(bytes + 12);
    memcpy(r.uuid, bytes + 16, sizeof r.uuid);
    r.request = big64(bytes + 32);
    r.surface_count = surfaceCount;
    for (unsigned i = 0; i < surfaceCount; ++i) r.surfaces[i] = ids[i];
    memset(r.payload, 0, sizeof r.payload);
    memcpy(r.payload, bytes + HeaderBytes, length - HeaderBytes < sizeof r.payload ? length - HeaderBytes : sizeof r.payload);
    if (captureLock) IOLockUnlock(captureLock);
    captureMessage(bytes, uint32_t(length), 0);
    const int rc = host ? droidvm_vthost_message(host, bytes, uint32_t(length), ids, surfaceCount) : -1;
    if (!host || rc)
        IOLog("Sm8750VideoVT V5c: send-event request %llu flags %u decision %s status %d\n",checked.request,checked.flags,host?"host-transport-rejected":"host-closed",rc);
    IOFree(bytes, length);
    *status = uint64_t(int64_t(rc));
    if (rc) __atomic_fetch_add(&droidvm_vtpv_refused, 1u, __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}

// A message to the guest, into its queue (whose notification wakes the framework's dequeue loop).
bool AppleVideoToolboxParavirtualizationUserClient::sendToGuest(void *transport, const uint8_t *bytes, uint32_t size) {
    auto *self = static_cast<AppleVideoToolboxParavirtualizationUserClient *>(transport);
    captureMessage(bytes, size, 1);
    IOLockLock(self->sendLock);
    const bool sent = self->queue && self->queue->enqueue(const_cast<uint8_t *>(bytes), size);
    IOLockUnlock(self->sendLock);
    if (sent) __atomic_fetch_add(&droidvm_vtpv_sent, 1u, __ATOMIC_RELAXED);
    else { __atomic_fetch_add(&droidvm_vtpv_dropped, 1u, __ATOMIC_RELAXED); IOLog("Sm8750VideoVT V5a: transport DROP size %u\n", size); }
    return sent;
}

IOReturn AppleVideoToolboxParavirtualizationUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                                                                       IOExternalMethodDispatch *, OSObject *, void *) {
    if (selector < 8) __atomic_fetch_add(&droidvm_vtpv_selectors[selector], 1u, __ATOMIC_RELAXED);
    IOReturn result = kIOReturnUnsupported;
    IOLockLock(lock);
    switch (selector) {
    case 0:
        if (a->scalarInputCount != 1 || a->scalarOutputCount < 3) { result = kIOReturnBadArgument; break; }
        result = buffers(a->scalarInput[0], a->scalarOutput);
        if (!result) a->scalarOutputCount = 3;
        break;
    case 1: case 2:
        if (a->structureInputSize != 16 || !a->structureInput) { result = kIOReturnBadArgument; break; }
        { if (selector == 1) {
            unsigned found = uuidCount;
            for (unsigned i = 0; i < uuidCount; ++i) if (!memcmp(uuids[i], a->structureInput, 16)) { found = i; break; }
            if (found == uuidCount) {
              if (uuidCount == 32) { result = kIOReturnNoResources; break; }
              memcpy(uuids[uuidCount++], a->structureInput, 16);
              __atomic_fetch_add(&droidvm_vtpv_uuids, 1u, __ATOMIC_RELAXED);
            }
          } else {
            if (!sm8750video::vtparavirt::removeUuid(uuids, uuidCount, static_cast<const uint8_t *>(a->structureInput))) {
              result = kIOReturnBadArgument;
              break;
            }
          }
          result = kIOReturnSuccess;
        }
        break;
    case 3:
        if (a->scalarInputCount < 1 || a->scalarInputCount > 1 + MaxSurfaces || a->scalarOutputCount < 1) {
            IOLog("Sm8750VideoVT V5c: send-event decision scalar-shape-rejected inputs %u outputs %u status %08x\n",a->scalarInputCount,a->scalarOutputCount,kIOReturnBadArgument);
            result = kIOReturnBadArgument;
            break;
        }
        result = message(a->scalarInput[0], a->scalarInput + 1, a->scalarInputCount - 1, a->scalarOutput);
        if (!result) a->scalarOutputCount = 1;
        break;
    case 4:
        result = kIOReturnSuccess;
        break;
    }
    IOLockUnlock(lock);
    return result;
}

IOReturn AppleVideoToolboxParavirtualizationUserClient::registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t) {
    __atomic_fetch_add(&droidvm_vtpv_notify_calls, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&droidvm_vtpv_notify_type, type, __ATOMIC_RELAXED);
    if (type != 0) {
        if (port != MACH_PORT_NULL) IOUserClient::releaseNotificationPort(port);
        __atomic_store_n(&droidvm_vtpv_notify_result, uint32_t(kIOReturnBadArgument), __ATOMIC_RELAXED);
        return kIOReturnBadArgument;
    }
    IOLockLock(lock);
    const IOReturn result = IOReturn(sm8750video::vtparavirt::registerPort(
        queue, queueMap,
        [this] {
            uint64_t out[3];
            return int(buffers(FirstSendBytes, out));
        },
        [this, port](IOSharedDataQueue *q) {
            IOLockLock(sendLock);
            q->setNotificationPort(port);
            IOLockUnlock(sendLock);
        },
        kIOReturnSuccess, kIOReturnNotReady));
    IOLockUnlock(lock);
    if (result != kIOReturnSuccess && port != MACH_PORT_NULL) IOUserClient::releaseNotificationPort(port);
    __atomic_store_n(&droidvm_vtpv_notify_result, uint32_t(result), __ATOMIC_RELAXED);
    if(result)IOLog("Sm8750VideoVT V5a: notification type %u pid %d status %08x\n", type, ownerPid, result);
    return result;
}

// Publishes the service on IOResources, once.
static int publish(void) {
    const uint32_t stage = __atomic_load_n(&droidvm_vtpv_stage, __ATOMIC_ACQUIRE);
    if (stage != 1) return stage == 2 ? 0 : -1;
    if (!droidvm_vthost_available()) return -1;   // no codec to stand for: VideoToolbox keeps its own
    capture = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut) |
                                                               IOOptionBits(kIOMemoryPhysicallyContiguous),
                                                               CaptureEntries * CaptureBytes, 0x0000fffffffff000ULL);
    captureLock = IOLockAlloc();
    bool capturePrepared = false;
    if (capture) {
        if (capture->prepare(kIODirectionInOut) == kIOReturnSuccess) {
            capturePrepared = true;
            void *buf = capture->getBytesNoCopy();
            if (buf) {
                bzero(buf, CaptureEntries * CaptureBytes);
                __atomic_store_n(&droidvm_vtpv_capture_pa,
                                 capture->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), __ATOMIC_RELEASE);
            } else {
                capture->complete();
                capturePrepared = false;
                OSSafeReleaseNULL(capture);
                __atomic_store_n(&droidvm_vtpv_capture_pa, 0ULL, __ATOMIC_RELEASE);
            }
        } else {
            OSSafeReleaseNULL(capture);
            __atomic_store_n(&droidvm_vtpv_capture_pa, 0ULL, __ATOMIC_RELEASE);
        }
    }
    IOService *resources = IOService::getResourceService();
    AppleVideoToolboxParavirtualizationDriver *driver = OSTypeAlloc(AppleVideoToolboxParavirtualizationDriver);
    if (!driver || !resources || !driver->init() || !driver->attach(resources)) {
        OSSafeReleaseNULL(driver);
        if (capturePrepared && capture) capture->complete();
        OSSafeReleaseNULL(capture);
        __atomic_store_n(&droidvm_vtpv_capture_pa, 0ULL, __ATOMIC_RELEASE);
        if (captureLock) {
            IOLockFree(captureLock);
            captureLock = nullptr;
        }
        return -1;
    }
    if (!driver->start(resources)) {
        driver->detach(resources);
        driver->release();
        if (capturePrepared && capture) capture->complete();
        OSSafeReleaseNULL(capture);
        __atomic_store_n(&droidvm_vtpv_capture_pa, 0ULL, __ATOMIC_RELEASE);
        if (captureLock) {
            IOLockFree(captureLock);
            captureLock = nullptr;
        }
        return -1;
    }
    driver->release();
    __atomic_store_n(&droidvm_vtpv_stage, 2u, __ATOMIC_RELEASE);
    return 0;
}

static IOLock *publishLock;

static int droidvm_vtpv_sysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req) {
    int value = int(__atomic_load_n(&droidvm_vtpv_stage, __ATOMIC_ACQUIRE));
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value != 1) return EINVAL;
    IOLockLock(publishLock);
    const int published = publish();
    IOLockUnlock(publishLock);
    return published ? EIO : 0;
}

static struct sysctl_oid droidvm_vtpv_oid;

// Registers the sysctl and, with sm8750-video-vt=1, publishes the service. The classes are registered at boot with the kernel's
// other C++ initialisers: registering them here (preModLoad, then postModLoad's kext lookup) took OSMetaClass's stalled-classes
// lock before the kext lock, the kext loader's reverse order, and deadlocked against a kext loading at the same time.
int sm8750_video_vt_attach(void) {
    if (__atomic_load_n(&droidvm_vtpv_stage, __ATOMIC_ACQUIRE)) return -1;
    __atomic_store_n(&droidvm_vtpv_stage, 1u, __ATOMIC_RELEASE);
    if (!(publishLock = IOLockAlloc())) return -1;
    droidvm_vtpv_oid.oid_parent = &sysctl__kern_children;
    droidvm_vtpv_oid.oid_number = OID_AUTO;
    // CTLFLAG_OID2: the structure carries oid_descr and oid_version (SYSCTL_OID sets it; arm64 panics without it).
    droidvm_vtpv_oid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    droidvm_vtpv_oid.oid_name = "sm8750_video_vt";
    droidvm_vtpv_oid.oid_handler = droidvm_vtpv_sysctl;
    droidvm_vtpv_oid.oid_fmt = "I";
    droidvm_vtpv_oid.oid_descr = "VideoToolbox paravirtualization: 1 classes registered, 2 service published; write 1 to publish";
    droidvm_vtpv_oid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&droidvm_vtpv_oid);
    uint32_t enabled = 0;
    PE_parse_boot_argn("sm8750-video-vt", &enabled, sizeof enabled);
    if (!enabled) return 0;
    IOLockLock(publishLock);
    const int published = publish();
    IOLockUnlock(publishLock);
    return published;
}
