// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise HardwareDiag and hardware-diag reports without querying a service.
#import "DiagCore.h"
#include <assert.h>

@interface DiagCore (PowerTests)
+ (DiagItem *)powerReportWithBattery:(NSDictionary *)bp gauges:(NSDictionary *)gauges
                             thermal:(NSDictionary *)thermal pump:(NSDictionary *)pump;
@end

static DiagItem *reportWithPump(id sample, NSDictionary *pump) {
    NSDictionary *pack = @{@"Ok": @YES, @"SOC": @10, @"VoltageMV": @4000,
                           @"CurrentMA": @(-250), @"TempDeciC": @300};
    // Reserve can drop ExternalConnected even while the adapter is connected.
    // The top-level gauge values also survive invalidation of PowerTelemetryData.
    NSDictionary *bp = @{@"ExternalConnected": @NO, @"CurrentCapacity": @10,
                         @"Voltage": @4000, @"InstantAmperage": @4294966796LL,
                         @"PowerTelemetryData": sample};
    return [DiagCore powerReportWithBattery:bp gauges:@{@"GaugePackA": pack, @"GaugePackB": pack}
                                    thermal:@{@"hottest-cpu-deci-c": @400, @"skin-mC": @32200} pump:pump];
}

static DiagItem *report(id sample) {
    return reportWithPump(sample, @{});
}

int main(void) {
    @autoreleasepool {
        // A request and a raw AICL status are independent of the measured current.
        NSMutableDictionary *limits = [@{@"AppleRawExternalConnected": @YES,
            @"SystemPowerIn": @1981, @"SystemVoltageIn": @5080, @"SystemCurrentIn": @390,
            @"BatteryPower": @(-1000), @"SystemLoad": @2981,
            @"InputLimitRequestMa": @100, @"AICLStatusRaw": @100,
            @"USBPowerOperationMode": @3, @"ActiveRDO": @319074604} mutableCopy];
        DiagItem *bus = report(limits);
        assert([bus.details containsString:@"无启动探测结果"]);
        NSDictionary *service = @{@"IOProviderClass": @"IOPlatformDevice"};
        assert([reportWithPump(limits, service).details containsString:@"无启动探测结果"]);
        NSMutableDictionary *primary = [@{@"i2c-ack": @NO, @"present": @NO} mutableCopy];
        NSDictionary *pump = @{@"PumpProbe": @{@"chip": @"sc8541", @"mode": @"read-only-probe", @"primary": primary}};
        // The GPIO page can fail to map before the first transaction.
        [primary setObject:@"TLMM page does not map" forKey:@"refused"];
        assert([reportWithPump(limits, pump).details containsString:@"未读到芯片 ID"]);
        [primary removeObjectForKey:@"refused"];
        [primary setObject:@(-6) forKey:@"last"];
        assert([reportWithPump(limits, pump).details containsString:@"未读到芯片 ID"]);
        [primary removeObjectForKey:@"last"];
        [primary setObject:@YES forKey:@"i2c-ack"];
        assert([reportWithPump(limits, pump).details containsString:@"芯片 ID 不匹配"]);
        [primary setObject:@YES forKey:@"present"];
        [primary setObject:@NO forKey:@"switching"];
        [primary setObject:@NO forKey:@"bypass"];
        assert(![reportWithPump(limits, pump).details containsString:@"CHG_EN"]);
        // Older drivers included zero-valued control fields after an unsuccessful transfer.
        [primary setObject:@(-6) forKey:@"last"];
        DiagItem *partial = reportWithPump(limits, pump);
        assert([partial.details containsString:@"读取不完整"] && ![partial.details containsString:@"CHG_EN"]);
        [primary setObject:@0 forKey:@"last"];
        DiagItem *idle = reportWithPump(limits, pump);
        assert([idle.details containsString:@"启动时"] && [idle.details containsString:@"CHG_EN=0"]);
        [primary removeObjectForKey:@"bypass"];
        assert(![reportWithPump(limits, pump).details containsString:@"CHG_EN"]);
        [primary setObject:@NO forKey:@"bypass"];
        [primary setObject:@YES forKey:@"switching"];
        DiagItem *active = reportWithPump(limits, pump);
        assert([active.details containsString:@"CHG_EN=1"] && [active.details containsString:@"EN_BYPASS=0"]);
        assert([active.metrics isEqual:bus.metrics] && active.status == bus.status);
        assert([bus.metrics[@"inputMa"] isEqual:@390] && [bus.metrics[@"inputMw"] isEqual:@1981]);
        assert([bus.metrics[@"inputLimitRequestMa"] isEqual:@100] && [bus.metrics[@"aiclStatusRaw"] isEqual:@100]);
        assert([bus.metrics[@"usbPowerOperationMode"] isEqual:@3] && [bus.metrics[@"activeRdo"] isEqual:@319074604]);
        assert(!bus.metrics[@"contractMa"] && !bus.metrics[@"contractMv"]);
        assert([bus.details containsString:@"100 mA"] && [bus.details containsString:@"0x00000064"]);
        assert([bus.details containsString:@"0x1304B12C"] && [bus.details containsString:@"0.390 A"]);
        for (NSString *key in @[@"USB 输入", @"输入限流请求（ICL）", @"自动限流状态（AICL 原始值）",
                                @"USB 供电模式", @"PD 请求对象（RDO）", @"电池净功率", @"整机估算（含损耗）"])
            assert([bus.details containsString:key]);
        assert([bus.details containsString:@"CPU Hottest"] && [bus.details containsString:@"40.0 °C"]);
        assert([bus.details containsString:@"CPU Board NTC"] && [bus.details containsString:@"32.2 °C"]);
        assert(![bus.details containsString:@"Skin Temp"]);
        [limits setObject:@0 forKey:@"InputLimitRequestMa"];
        [limits setObject:@2147483648LL forKey:@"AICLStatusRaw"];
        bus = report(limits);
        assert([bus.metrics[@"inputLimitRequestMa"] isEqual:@0] && [bus.details containsString:@"0x80000000"]);
        [limits removeObjectForKey:@"InputLimitRequestMa"];
        [limits setObject:@0 forKey:@"AICLStatusRaw"];
        bus = report(limits);
        assert(!bus.metrics[@"inputLimitRequestMa"] && [bus.metrics[@"aiclStatusRaw"] isEqual:@0]);
        [limits setObject:@(-1) forKey:@"InputLimitRequestMa"];
        [limits setObject:@4294967296LL forKey:@"AICLStatusRaw"];
        [limits setObject:@2 forKey:@"USBPowerOperationMode"];
        bus = report(limits);
        assert(!bus.metrics[@"inputLimitRequestMa"] && !bus.metrics[@"aiclStatusRaw"]);
        assert([bus.metrics[@"usbPowerOperationMode"] isEqual:@2] && !bus.metrics[@"activeRdo"]);
        [limits setObject:@YES forKey:@"InputLimitRequestMa"];
        [limits setObject:@0 forKey:@"AICLStatusRaw"];
        [limits setObject:@3 forKey:@"USBPowerOperationMode"];
        [limits setObject:@0 forKey:@"ActiveRDO"];
        bus = report(limits);
        assert(!bus.metrics[@"inputLimitRequestMa"] && !bus.metrics[@"activeRdo"]);
        [limits setObject:@0 forKey:@"SystemPowerIn"];
        bus = report(limits);
        assert(!bus.metrics[@"aiclStatusRaw"] && !bus.metrics[@"usbPowerOperationMode"] && !bus.metrics[@"activeRdo"]);

        NSMutableDictionary *sample = [@{@"AppleRawExternalConnected": @YES, @"IsCharging": @NO,
            @"SystemVoltageIn": @8950, @"SystemCurrentIn": @335, @"SystemPowerIn": @2998,
            @"BatteryPower": @(-2000), @"SystemLoad": @4998,
            @"ContractMillivolts": @9000, @"ContractMilliamps": @3000} mutableCopy];
        DiagItem *item = report(sample);
        NSString *text = [DiagCore formatTextReport:@[item]];
        NSDictionary *json = [DiagCore formatJsonReport:@[item]];
        NSDictionary *row = [json[@"items"] firstObject];
        assert([row[@"details"] isEqualToString:item.details]);
        assert([text containsString:@"协商档位"] && [text containsString:@"电池电压 / 电流"]);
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
