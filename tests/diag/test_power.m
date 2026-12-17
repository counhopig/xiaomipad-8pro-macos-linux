// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise HardwareDiag and hardware-diag reports without querying a service.
#import "DiagCore.h"
#include <assert.h>

@interface DiagCore (PowerTests)
+ (DiagItem *)powerReportWithBattery:(NSDictionary *)bp gauges:(NSDictionary *)gauges
                             thermal:(NSDictionary *)thermal pump:(NSDictionary *)pump;
@end

static DiagItem *report(id sample) {
    NSDictionary *pack = @{@"Ok": @YES, @"SOC": @10, @"VoltageMV": @4000,
                           @"CurrentMA": @(-250), @"TempDeciC": @300};
    // Reserve can drop ExternalConnected even while the adapter is connected.
    // The top-level gauge values also survive invalidation of PowerTelemetryData.
    NSDictionary *bp = @{@"ExternalConnected": @NO, @"CurrentCapacity": @10,
                         @"Voltage": @4000, @"InstantAmperage": @4294966796LL,
                         @"PowerTelemetryData": sample};
    return [DiagCore powerReportWithBattery:bp gauges:@{@"GaugePackA": pack, @"GaugePackB": pack}
                                    thermal:@{@"hottest-cpu-deci-c": @400} pump:@{}];
}

int main(void) {
    @autoreleasepool {
        NSMutableDictionary *sample = [@{@"AppleRawExternalConnected": @YES, @"IsCharging": @NO,
            @"SystemVoltageIn": @8950, @"SystemCurrentIn": @335, @"SystemPowerIn": @2998,
            @"BatteryPower": @(-2000), @"SystemLoad": @4998,
            @"ContractMillivolts": @9000, @"ContractMilliamps": @3000} mutableCopy];
        DiagItem *item = report(sample);
        NSString *text = [DiagCore formatTextReport:@[item]];
        NSDictionary *json = [DiagCore formatJsonReport:@[item]];
        NSDictionary *m = json[@"items"][0][@"metrics"];
        assert(item.status == DiagStatusOK && [m[@"external"] boolValue]);
        assert([m[@"inputMw"] isEqual:@2998] && [m[@"inputMv"] isEqual:@8950] && [m[@"inputMa"] isEqual:@335]);
        assert([m[@"batteryNetMw"] isEqual:@(-2000)] && [m[@"estimatedLoadMw"] isEqual:@4998]);
        assert([m[@"contractMv"] isEqual:@9000] && [m[@"contractMa"] isEqual:@3000]);
        assert([text containsString:@"3.00 W"] && [text containsString:@"-2.00 W"]);
        assert([text containsString:@"9.00 V"] && ![text containsString:@"27.00 W"]);
        assert(![text containsString:@"电池供电"] && [text containsString:@"-500 mA"]);
        assert([NSJSONSerialization isValidJSONObject:json]);

        sample[@"SystemPowerIn"] = @0;
        sample[@"IsCharging"] = @YES;
        sample[@"BatteryPower"] = @3000;
        item = report(sample);
        assert(item.status == DiagStatusWarn);
        assert(!item.metrics[@"inputMw"] && !item.metrics[@"inputMv"] && !item.metrics[@"inputMa"]);
        assert(item.metrics[@"contractMa"] && !item.metrics[@"estimatedLoadMw"]);
        assert([item.details containsString:@"未测"] && [item.details containsString:@"+3.00 W"]);
        sample[@"BatteryPower"] = @0;
        sample[@"FullyCharged"] = @YES;
        sample[@"IsCharging"] = @NO;
        item = report(sample);
        assert([item.metrics[@"batteryNetMw"] isEqual:@0] && [item.details containsString:@"已充满"]);

        sample[@"SystemPowerIn"] = @2998;
        sample[@"AppleRawExternalConnected"] = @NO;
        sample[@"BatteryPower"] = @(-4998);
        item = report(sample);
        assert(item.status == DiagStatusOK && [item.metrics[@"external"] isEqual:@NO]);
        assert(!item.metrics[@"contractMa"] && !item.metrics[@"inputMw"]);
        assert(item.metrics[@"estimatedLoadMw"] && [item.details containsString:@"电池供电"]);
        [sample removeObjectForKey:@"AppleRawExternalConnected"];
        item = report(sample);
        assert(item.status == DiagStatusWarn && !item.metrics[@"external"] && !item.metrics[@"estimatedLoadMw"]);
        assert([item.details containsString:@"待确认"] && ![item.details containsString:@"电池供电"]);

        for (id stale in @[@{}, @"invalid"]) {
            item = report(stale);
            assert(item.status == DiagStatusWarn && !item.metrics.count);
            assert(![item.summary containsString:@"10%"] && ![item.details containsString:@"4.000 V"]);
        }
    }
}
