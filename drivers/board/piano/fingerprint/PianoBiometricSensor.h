// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pianofp::sensor {

// macOS 27.3 (26C62) AppleBiometricSensor discovery contract.
inline constexpr char kSensorIdKey[] = "sensor-id";
inline constexpr char kReportStatusKey[] = "reportStatusMessages";
inline constexpr char kMesaEntitlement[] = "com.apple.private.applemesa.allow";
inline constexpr char kSensorId[4] = {'V', '3', '\0', '\0'};

enum class PropertyStatus : uint8_t {
    Ok,
    Offline,
    NotPermitted,
    Unsupported,
    BadArgument,
};

inline bool parseBoolValue(bool isBool, bool boolVal, bool isNumber, uint64_t numVal, bool &out) {
    if (isBool) {
        out = boolVal;
        return true;
    }
    if (isNumber && numVal <= 1u) {
        out = numVal != 0u;
        return true;
    }
    return false;
}

inline PropertyStatus evaluateReportStatusUpdate(bool nativeEnabled, bool stopping,
                                                 bool hasEntitlement, bool isDict,
                                                 size_t dictCount, bool hasKey,
                                                 bool isBool, bool boolVal,
                                                 bool isNumber, uint64_t numVal,
                                                 bool &outEnabled) {
    outEnabled = false;
    if (!nativeEnabled || stopping) return PropertyStatus::Offline;
    if (!hasEntitlement) return PropertyStatus::NotPermitted;
    if (!isDict || !hasKey || dictCount != 1u) return PropertyStatus::Unsupported;
    if (!parseBoolValue(isBool, boolVal, isNumber, numVal, outEnabled)) {
        return PropertyStatus::BadArgument;
    }
    return PropertyStatus::Ok;
}

} // namespace pianofp::sensor

#if !defined(PIANO_BIOMETRIC_LOGIC_ONLY)

#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>

class AppleBiometricSensor : public IOService {
    OSDeclareDefaultStructors(AppleBiometricSensor)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn setProperties(OSObject *properties) override;

    void deactivate();
    bool reportStatusMessages() const;

private:
    IOLock *lock_ = nullptr;
    bool reportStatusMessages_ = false;
    bool stopping_ = false;
};

namespace pianofp {
AppleBiometricSensor *startBiometricSensor(IOService *provider, const char *bootArgs);
void stopBiometricSensor(AppleBiometricSensor *&sensor);
} // namespace pianofp

#endif // !PIANO_BIOMETRIC_LOGIC_ONLY
