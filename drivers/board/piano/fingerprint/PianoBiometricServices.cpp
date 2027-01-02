// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PianoBiometricServices.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <Sm8750Bio.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <pexpert/pexpert.h>

OSDefineMetaClassAndStructors(AppleBiometricServices, IOService)
OSDefineMetaClassAndStructors(AppleBiometricServicesUserClient, IOUserClient)

namespace {

using namespace pianofp::biometric;

struct QueuePlace {};

} // namespace

inline void *operator new(size_t, QueuePlace, void *ptr) noexcept { return ptr; }

namespace {

template<typename T>
struct ScopedWipe {
    T &value;
    ~ScopedWipe() { mesawire::wipe(&value, sizeof(value)); }
};

bool hasMesaEntitlement(task_t task) {
    if (!task) return false;
    OSObject *value = IOUserClient::copyClientEntitlement(task, kMesaEntitlement);
    const bool ok = value == kOSBooleanTrue;
    if (value) value->release();
    return ok;
}

uint64_t monotonicNs() {
    uint64_t abs = 0;
    uint64_t ns = 0;
    clock_get_uptime(&abs);
    absolutetime_to_nanoseconds(abs, &ns);
    return ns;
}

IOReturn toIOReturn(Status status) {
    switch (status) {
        case Status::Ok: return kIOReturnSuccess;
        case Status::BadArgument: return kIOReturnBadArgument;
        case Status::NotPermitted: return kIOReturnNotPermitted;
        case Status::NoSpace: return kIOReturnNoSpace;
        case Status::NotFound: return kIOReturnNotFound;
        case Status::Unsupported: return kIOReturnUnsupported;
        case Status::Offline: return kIOReturnOffline;
        case Status::NoMemory: return kIOReturnNoMemory;
    }
    return kIOReturnError;
}

void clearOutputSize(IOExternalMethodArguments *args) {
    if (!args) return;
    if (args->structureOutputDescriptor) {
        args->structureOutputDescriptorSize = 0;
    } else {
        args->structureOutputSize = 0;
    }
}

IOReturn readInputPrefix(IOExternalMethodArguments *args, uint8_t *buf, size_t cap,
                         size_t &copiedLen, size_t &totalLen) {
    copiedLen = 0;
    totalLen = 0;
    if (args->structureInputDescriptor) {
        const size_t n = args->structureInputDescriptor->getLength();
        if (n < mesawire::kRequestHeaderSize || n > mesawire::kMaxRequestFrameSize) {
            return kIOReturnBadArgument;
        }
        const size_t toRead = n < cap ? n : cap;
        const IOReturn rc = args->structureInputDescriptor->prepare();
        if (rc != kIOReturnSuccess) return rc;
        const IOByteCount got = args->structureInputDescriptor->readBytes(0, buf, toRead);
        args->structureInputDescriptor->complete();
        if (got != toRead) return kIOReturnVMError;
        copiedLen = toRead;
        totalLen = n;
        return kIOReturnSuccess;
    }
    const size_t n = args->structureInputSize;
    if (!args->structureInput || n < mesawire::kRequestHeaderSize ||
        n > mesawire::kMaxRequestFrameSize) {
        return kIOReturnBadArgument;
    }
    const size_t toRead = n < cap ? n : cap;
    memcpy(buf, args->structureInput, toRead);
    copiedLen = toRead;
    totalLen = n;
    return kIOReturnSuccess;
}

IOReturn writeOutput(IOExternalMethodArguments *args, const uint8_t *data, size_t n) {
    if (args->structureOutputDescriptor) {
        if (n > args->structureOutputDescriptor->getLength()) {
            args->structureOutputDescriptorSize = 0;
            return kIOReturnNoSpace;
        }
        if (n > 0) {
            const IOReturn rc = args->structureOutputDescriptor->prepare();
            if (rc != kIOReturnSuccess) {
                args->structureOutputDescriptorSize = 0;
                return rc;
            }
            const IOByteCount written = args->structureOutputDescriptor->writeBytes(0, data, n);
            args->structureOutputDescriptor->complete();
            if (written != n) {
                args->structureOutputDescriptorSize = 0;
                return kIOReturnVMError;
            }
        }
        args->structureOutputDescriptorSize = static_cast<uint32_t>(n);
        return kIOReturnSuccess;
    }
    if (n > 0 && (!args->structureOutput || n > args->structureOutputSize)) {
        args->structureOutputSize = 0;
        return kIOReturnNoSpace;
    }
    if (n > 0) memcpy(args->structureOutput, data, n);
    args->structureOutputSize = static_cast<uint32_t>(n);
    return kIOReturnSuccess;
}

} // namespace

bool AppleBiometricServices::start(IOService *provider) {
    if (!sm8750bio::native(PE_boot_args())) return false;
    if (!IOService::start(provider)) return false;
    lock_ = IOLockAlloc();
    void *queueMem = IOMallocData(sizeof(Queue));
    if (!lock_ || !queueMem) {
        if (queueMem) IOFreeData(queueMem, sizeof(Queue));
        if (lock_) {
            IOLockFree(lock_);
            lock_ = nullptr;
        }
        IOService::stop(provider);
        return false;
    }
    queue_ = new (QueuePlace{}, queueMem) Queue(Queue::OverflowPolicy::RejectNew, 1u);
    state_.initDefaults();
    logger_.reset();
    registerService();
    return true;
}

void AppleBiometricServices::deactivate() {
    if (!lock_) return;
    IOLockLock(lock_);
    stopping_ = true;
    if (queue_) queue_->cancel();
    IOLockUnlock(lock_);
}

void AppleBiometricServices::stop(IOService *provider) {
    deactivate();
    IOService::stop(provider);
}

void AppleBiometricServices::free() {
    if (queue_) {
        queue_->~Queue();
        mesawire::wipe(queue_, sizeof(Queue));
        IOFreeData(queue_, sizeof(Queue));
        queue_ = nullptr;
    }
    if (lock_) {
        IOLockFree(lock_);
        lock_ = nullptr;
    }
    IOService::free();
}

IOReturn AppleBiometricServices::newUserClient(task_t task, void *security, UInt32 type,
                                               OSDictionary *properties, IOUserClient **out) {
    if (!out) return kIOReturnBadArgument;
    *out = nullptr;
    if (type != kOpenType || !sm8750bio::native(PE_boot_args())) return kIOReturnUnsupported;
    if (!task || task != current_task()) return kIOReturnNotPermitted;
    if (!lock_) return kIOReturnOffline;

    IOLockLock(lock_);
    const bool stopping = stopping_;
    IOLockUnlock(lock_);
    if (stopping) return kIOReturnOffline;

    auto *client = new AppleBiometricServicesUserClient;
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
}

IOReturn AppleBiometricServices::newUserClient(task_t task, void *security, UInt32 type,
                                               IOUserClient **out) {
    return newUserClient(task, security, type, nullptr, out);
}

IOReturn AppleBiometricServices::handleCommand(bool hasMesaEntitlement,
                                               IOExternalMethodArguments *args) {
    if (!args || args->scalarInputCount || args->scalarOutputCount || args->asyncWakePort) {
        clearOutputSize(args);
        return kIOReturnBadArgument;
    }
    if (!lock_ || !sm8750bio::native(PE_boot_args())) {
        clearOutputSize(args);
        return kIOReturnOffline;
    }
    if (!args->structureOutputDescriptor && args->structureOutputSize > 0 &&
        !args->structureOutput) {
        clearOutputSize(args);
        return kIOReturnBadArgument;
    }

    alignas(8) uint8_t inBuf[kMaxHandledInputSize] = {};
    ScopedWipe<decltype(inBuf)> wipeIn{inBuf};
    size_t copiedLen = 0;
    size_t totalLen = 0;
    const IOReturn readRc = readInputPrefix(args, inBuf, sizeof(inBuf), copiedLen, totalLen);
    if (readRc != kIOReturnSuccess) {
        clearOutputSize(args);
        return readRc;
    }

    const size_t outCap = args->structureOutputDescriptor
        ? args->structureOutputDescriptor->getLength()
        : size_t(args->structureOutput ? args->structureOutputSize : 0u);
    const bool isPull = hasMesaEntitlement &&
                        totalLen >= mesawire::kRequestHeaderSize + 8u &&
                        mesawire::get16(inBuf) == mesawire::kBmMagic &&
                        mesawire::get16(inBuf + 2u) == mesawire::kCmdRequestMessageData;

    alignas(8) uint8_t stackOut[kMaxInlineOutputSize] = {};
    ScopedWipe<decltype(stackOut)> wipeStackOut{stackOut};
    uint8_t *heapOut = nullptr;
    size_t heapOutSize = 0;
    uint8_t *workOut = nullptr;
    size_t workOutCap = 0;
    if (isPull && outCap > 0) {
        heapOutSize = outCap < kQueueMaxPayload ? outCap : kQueueMaxPayload;
        heapOut = static_cast<uint8_t *>(IOMallocData(heapOutSize));
        if (!heapOut) {
            clearOutputSize(args);
            return kIOReturnNoMemory;
        }
        workOut = heapOut;
        workOutCap = heapOutSize;
    } else {
        workOutCap = outCap < sizeof(stackOut) ? outCap : sizeof(stackOut);
        workOut = workOutCap ? stackOut : nullptr;
    }

    DispatchOutput res;
    ScopedWipe<decltype(res.notifyBuf)> wipeNotify{res.notifyBuf};
    const uint64_t nowNs = monotonicNs();

    IOLockLock(lock_);
    if (stopping_) {
        res.status = Status::Offline;
    } else {
        res = dispatchRequest(true, hasMesaEntitlement, inBuf, copiedLen, totalLen,
                              workOut, workOutCap, nowNs, state_, queue_, logger_);
    }
    IOLockUnlock(lock_);

    // Log and deliver interest notifications outside lock_ to avoid re-entrancy deadlocks.
    if (res.dryRunLogged) {
        IOLog("AppleBiometricServices: dry-run unsupported cmd=0x%02x ver=%u inVal=0x%04x "
              "inLen=%zu outCap=%zu\n",
              unsigned(res.dryRun.command), unsigned(res.dryRun.version),
              unsigned(res.dryRun.inValue), res.dryRun.inLen, res.dryRun.outCap);
    }
    if (res.emitNotify) {
        messageClients(mesawire::kMessageTypeVendor, res.notifyBuf, res.notifyLen);
    }

    IOReturn rc = toIOReturn(res.status);
    if (rc == kIOReturnSuccess) {
        rc = writeOutput(args, workOut, res.outLen);
    } else {
        clearOutputSize(args);
    }
    if (heapOut) {
        mesawire::wipe(heapOut, heapOutSize);
        IOFreeData(heapOut, heapOutSize);
    }
    return rc;
}

bool AppleBiometricServicesUserClient::initWithTask(task_t task, void *security, UInt32 type,
                                                    OSDictionary *properties) {
    if (!IOUserClient::initWithTask(task, security, type, properties)) return false;
    task_ = task;
    hasMesaEntitlement_ = hasMesaEntitlement(task);
    setProperty("IOUserClientDefaultLocking", false);
    setProperty("IOUserClientDefaultLockingSetProperties", false);
    setProperty("IOUserClientDefaultLockingSingleThreadExternalMethod", false);
    return true;
}

bool AppleBiometricServicesUserClient::start(IOService *provider) {
    auto *service = OSDynamicCast(AppleBiometricServices, provider);
    if (!service || !IOUserClient::start(provider)) return false;
    service->retain();
    service_ = service;
    return true;
}

void AppleBiometricServicesUserClient::stop(IOService *provider) {
    IOUserClient::stop(provider);
}

void AppleBiometricServicesUserClient::free() {
    if (service_) {
        service_->release();
        service_ = nullptr;
    }
    IOUserClient::free();
}

IOReturn AppleBiometricServicesUserClient::clientClose() {
    terminate();
    return kIOReturnSuccess;
}

IOReturn AppleBiometricServicesUserClient::clientDied() { return clientClose(); }

IOReturn AppleBiometricServicesUserClient::externalMethod(uint32_t selector,
                                                          IOExternalMethodArguments *args,
                                                          IOExternalMethodDispatch *,
                                                          OSObject *, void *) {
    if (!service_ || isInactive()) {
        clearOutputSize(args);
        return kIOReturnOffline;
    }
    if (!task_ || task_ != current_task()) {
        clearOutputSize(args);
        return kIOReturnNotPermitted;
    }
    if (selector != kExternalSelector) {
        clearOutputSize(args);
        return kIOReturnUnsupported;
    }
    return service_->handleCommand(hasMesaEntitlement_, args);
}

namespace pianofp {

AppleBiometricServices *startBiometricServices(IOService *provider, const char *bootArgs) {
    if (!provider || !sm8750bio::native(bootArgs)) return nullptr;
    auto *service = new AppleBiometricServices;
    if (!service) return nullptr;
    if (!service->init() || !service->attach(provider)) {
        service->release();
        return nullptr;
    }
    if (!service->start(provider)) {
        service->detach(provider);
        service->release();
        return nullptr;
    }
    return service;
}

void stopBiometricServices(AppleBiometricServices *&service) {
    if (!service) return;
    service->deactivate();
    service->terminate();
    service->release();
    service = nullptr;
}

} // namespace pianofp
