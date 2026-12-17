// SPDX-License-Identifier: BSD-2-Clause-Patent
// Decode only the immutable AppleSmartBattery PowerTelemetryData dictionary.
// ExternalConnected at the service root can be overridden by low-battery reserve.
#import "SystemMetrics.h"
#import <IOKit/pwr_mgt/IOPM.h>

static inline BOOL cfReadInt64(CFDictionaryRef dict, CFStringRef key, int64_t *out) {
    if (!dict) return NO;
    CFTypeRef v = CFDictionaryGetValue(dict, key);
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID()) return NO;
    return CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, out) ? YES : NO;
}

static inline BOOL cfReadBool(CFTypeRef v, BOOL *out) {
    if (!v) return NO;
    if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
        *out = CFBooleanGetValue((CFBooleanRef)v) ? YES : NO;
        return YES;
    }
    if (CFGetTypeID(v) == CFNumberGetTypeID()) {
        int64_t n = 0;
        if (CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &n)) {
            *out = n != 0;
            return YES;
        }
    }
    return NO;
}

static inline ErhaiPowerSample status_read_power(CFTypeRef telRef) {
    ErhaiPowerSample out = {0};
    out.timeToFullMin = 65535;
    out.timeToEmptyMin = 65535;

    if (telRef && CFGetTypeID(telRef) == CFDictionaryGetTypeID()) {
        CFDictionaryRef tel = (CFDictionaryRef)telRef;
        int64_t value = 0;
        out.telemetry.batteryKnown = cfReadInt64(tel, CFSTR("BatteryPower"), &out.telemetry.batteryMw);
        out.sourceKnown = cfReadBool(CFDictionaryGetValue(tel, CFSTR("AppleRawExternalConnected")), &out.online);
        if (out.sourceKnown && cfReadInt64(tel, CFSTR("SystemLoad"), &value) && value > 0)
            out.telemetry.loadMw = (uint64_t)value;
        if (out.online) {
            cfReadBool(CFDictionaryGetValue(tel, CFSTR(kIOPMPSIsChargingKey)), &out.charging);
            cfReadBool(CFDictionaryGetValue(tel, CFSTR("FullyCharged")), &out.fullyCharged);
            if (cfReadInt64(tel, CFSTR("SystemPowerIn"), &value) && value > 0)
                out.telemetry.inputMw = (uint64_t)value;
            if (cfReadInt64(tel, CFSTR("SystemVoltageIn"), &value) && value > 0 && value <= UINT32_MAX)
                out.systemVoltageInMv = (uint32_t)value;
            if (cfReadInt64(tel, CFSTR("SystemCurrentIn"), &value) && value > 0 && value <= UINT32_MAX)
                out.systemCurrentInMa = (uint32_t)value;
            int64_t mv = 0, ma = 0;
            if (cfReadInt64(tel, CFSTR("ContractMillivolts"), &mv) && mv > 0 && mv <= UINT32_MAX &&
                cfReadInt64(tel, CFSTR("ContractMilliamps"), &ma) && ma > 0 && ma <= UINT32_MAX) {
                out.telemetry.contractKnown = true;
                out.telemetry.contractMv = (uint32_t)mv;
                out.telemetry.contractMa = (uint32_t)ma;
            }
        }
        out.valid = out.sourceKnown || out.telemetry.batteryKnown;
    }
    return out;
}
