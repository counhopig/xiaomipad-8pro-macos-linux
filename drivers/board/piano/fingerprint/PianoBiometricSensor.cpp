// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "PianoBiometricSensor.h"

#include <IOKit/IOUserClient.h>
#include <Sm8750Bio.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>

OSDefineMetaClassAndStructors(AppleBiometricSensor, IOService)

namespace {

using namespace pianofp::sensor;

bool hasMesaEntitlement(task_t task) {
    if (!task) return false;
    OSObject *value = IOUserClient::copyClientEntitlement(task, kMesaEntitlement);
    const bool ok = value == kOSBooleanTrue;
    if (value) value->release();
    return ok;
}

IOReturn toIOReturn(PropertyStatus status) {
    switch (status) {
        case PropertyStatus::Ok: return kIOReturnSuccess;
        case PropertyStatus::Offline: return kIOReturnOffline;
        case PropertyStatus::NotPermitted: return kIOReturnNotPermitted;
        case PropertyStatus::Unsupported: return kIOReturnUnsupported;
        case PropertyStatus::BadArgument: return kIOReturnBadArgument;
    }
    return kIOReturnError;
}

} // namespace

bool AppleBiometricSensor::start(IOService *provider) {
    if (!sm8750bio::native(PE_boot_args())) return false;
    if (!IOService::start(provider)) return false;
    lock_ = IOLockAlloc();
    if (!lock_) {
        IOService::stop(provider);
        return false;
    }
    char sensorId[sizeof(kSensorId)];
    memcpy(sensorId, kSensorId, sizeof(kSensorId));
    if (!setProperty(kSensorIdKey, sensorId, sizeof(sensorId)) ||
        !setProperty(kReportStatusKey, kOSBooleanFalse)) {
        IOLockFree(lock_);
        lock_ = nullptr;
        IOService::stop(provider);
        return false;
    }
    registerService();
    return true;
}

void AppleBiometricSensor::deactivate() {
    if (!lock_) return;
    IOLockLock(lock_);
    stopping_ = true;
    IOLockUnlock(lock_);
}

bool AppleBiometricSensor::reportStatusMessages() const {
    if (!lock_) return false;
    IOLockLock(lock_);
    const bool enabled = reportStatusMessages_;
    IOLockUnlock(lock_);
    return enabled;
}

void AppleBiometricSensor::stop(IOService *provider) {
    deactivate();
    IOService::stop(provider);
}

void AppleBiometricSensor::free() {
    if (lock_) {
        IOLockFree(lock_);
        lock_ = nullptr;
    }
    IOService::free();
}

IOReturn AppleBiometricSensor::setProperties(OSObject *properties) {
    if (!lock_) return kIOReturnOffline;
    const bool nativeEnabled = sm8750bio::native(PE_boot_args());
    const bool entitled = nativeEnabled && hasMesaEntitlement(current_task());
    auto *dict = OSDynamicCast(OSDictionary, properties);
    OSObject *val = dict ? dict->getObject(kReportStatusKey) : nullptr;
    auto *asBool = OSDynamicCast(OSBoolean, val);
    auto *asNum = OSDynamicCast(OSNumber, val);

    IOLockLock(lock_);
    bool enabled = false;
    const PropertyStatus status = evaluateReportStatusUpdate(
        nativeEnabled,
        stopping_,
        entitled,
        dict != nullptr,
        dict ? dict->getCount() : 0u,
        val != nullptr,
        asBool != nullptr,
        asBool ? asBool->getValue() : false,
        asNum != nullptr,
        asNum ? asNum->unsigned64BitValue() : 0u,
        enabled);
    if (status == PropertyStatus::Ok) {
        reportStatusMessages_ = enabled;
        setProperty(kReportStatusKey, enabled ? kOSBooleanTrue : kOSBooleanFalse);
    }
    IOLockUnlock(lock_);
    return toIOReturn(status);
}

namespace pianofp {

AppleBiometricSensor *startBiometricSensor(IOService *provider, const char *bootArgs) {
    if (!provider || !sm8750bio::native(bootArgs)) return nullptr;
    auto *sensor = new AppleBiometricSensor;
    if (!sensor) return nullptr;
    if (!sensor->init() || !sensor->attach(provider)) {
        sensor->release();
        return nullptr;
    }
    if (!sensor->start(provider)) {
        sensor->detach(provider);
        sensor->release();
        return nullptr;
    }
    return sensor;
}

void stopBiometricSensor(AppleBiometricSensor *&sensor) {
    if (!sensor) return;
    sensor->deactivate();
    sensor->terminate();
    sensor->release();
    sensor = nullptr;
}

} // namespace pianofp
