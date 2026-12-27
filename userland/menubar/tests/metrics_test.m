// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise snapshot joining and preference readback without touching a service.
#import "SystemMetrics.m"
#include <assert.h>

static BOOL syncOK;
static id storedRotation;
static CFTypeRef copyRotation(void) {
    return storedRotation ? CFRetain((__bridge CFTypeRef)storedRotation) : NULL;
}
#define CFPreferencesAppSynchronize(domain) (syncOK)
#define CFPreferencesCopyAppValue(key, domain) copyRotation()
#import "RotationPreference.h"

static void testRotation(void) {
    BOOL value = YES;
    syncOK = YES;
    assert(rotationLocked(&value, YES) && !value); // initial daemon default
    assert(!rotationLocked(&value, NO));
    storedRotation = @YES;
    assert(rotationLocked(&value, NO) && value);
    storedRotation = @NO;
    syncOK = NO;
    assert(!rotationLocked(&value, NO) && value); // failed unlock readback
    syncOK = YES;
    storedRotation = @"false";
    assert(!rotationLocked(&value, YES) && value);
    storedRotation = @NO;
    assert(rotationLocked(&value, NO) && !value);
}

static void testPowerJoin(void) {
    NSDictionary *telemetry = @{
        @"AppleRawExternalConnected": @YES, @"IsCharging": @YES, @"BatteryPower": @2000,
        @"SystemVoltageIn": @9000, @"SystemCurrentIn": @1000, @"SystemPowerIn": @9000,
        @"SystemLoad": @7000, @"ContractMillivolts": @9000, @"ContractMilliamps": @2000,
    };
    NSMutableDictionary *root = [@{@"PowerTelemetryData": telemetry, @"TelemetryValid": @YES,
        @"ExternalConnected": @YES, @"Voltage": @4000, @"CurrentCapacity": @21, @"MaxCapacity": @100} mutableCopy];
    NSDictionary *policy = @{@"Mode": @"active", @"ChargeLimitPct": @75, @"ManualBypass": @1};
    NSDictionary *pack = @{@"Ok": @YES, @"LastError": @0, @"VoltageMV": @4000, @"CurrentMA": @250, @"SOC": @19};
    NSMutableDictionary *parent = [@{
        @"LastValidSampleUptimeMS": @10000, @"TelemetryValid": @YES, @"UCSIStatusUptimeMS": @10100,
        @"ConnectorStatusKnown": @YES, @"USBSink": @NO, @"PianoChargePolicy": policy,
        @"GaugePackA": pack, @"GaugePackB": pack,
    } mutableCopy];
    PianoPowerSample p = powerSnapshot(parent, root, parent, YES, 10200, 0);
    assert(!p.online && !p.charging && !p.controlsKnown && p.percentValid && p.percent == 21);
    assert(!p.telemetry.inputMw && !p.telemetry.loadMw && !p.telemetry.contractKnown);
    assert(p.telemetry.batteryKnown && p.telemetry.batteryMw == 2000 && p.voltageMv == 4000);

    parent[@"USBSink"] = @YES;
    p = powerSnapshot(parent, root, parent, YES, 10200, 0);
    assert(p.dualPackValid && p.pack[0].soc == 19 && status_resolve(&p).bypass == BypassInhibited);
    NSMutableDictionary *mixed = [parent mutableCopy];
    mixed[@"GaugePackB"] = @{@"Ok": @YES, @"LastError": @0, @"VoltageMV": @4000, @"CurrentMA": @251};
    p = powerSnapshot(mixed, root, mixed, YES, 10200, 0);
    assert(!p.dualPackValid && !p.controlsKnown && p.telemetry.batteryMw == 2000);
    p = powerSnapshot(parent, root, mixed, YES, 10200, 0);
    assert(!p.dualPackValid && !p.controlsKnown);
    mixed[@"LastValidSampleUptimeMS"] = @10150;
    assert(!powerSnapshot(parent, root, mixed, YES, 10200, 0).valid);
    assert(!powerSnapshot(parent, root, parent, YES, 10200, 10001).valid);

    root[@"ExternalConnected"] = @NO;
    root[@"AtWarnLevel"] = root[@"AtCriticalLevel"] = @YES;
    root[@"PowerTelemetryData"] = @{@"AppleRawExternalConnected": @YES, @"IsCharging": @NO,
        @"BatteryPower": @(-3000), @"SystemPowerIn": @5000};
    p = powerSnapshot(parent, root, parent, NO, 10200, 0);
    assert(!p.percentValid && p.effectiveKnown && !p.external && p.warn && p.critical);
    PowerDisplayModel d = status_resolve(&p);
    assert(d.glyph == GlyphBattery && d.reserve && d.low && d.measured.watts == 5);
    root[@"PowerTelemetryData"] = @{@"BatteryPower": @(-3000)};
    p = powerSnapshot(parent, root, parent, NO, 10200, 0);
    assert(!p.sourceKnown && p.warn && p.critical && status_resolve(&p).low);
    root[@"TelemetryValid"] = @NO;
    assert(!powerSnapshot(parent, root, parent, YES, 10200, 0).valid);
}

int main(void) {
    @autoreleasepool {
        testPowerJoin();
        testRotation();
    }
    return 0;
}
