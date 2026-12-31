// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
// Exercise HardwareDiag and hardware-diag reports without querying a service.
#import "DiagCore.h"
#include "CameraState.h"
#include <assert.h>

@interface DiagCore (PowerTests)
+ (DiagItem *)powerReportWithBattery:(NSDictionary *)bp gauges:(NSDictionary *)gauges
                             thermal:(NSDictionary *)thermal pump:(NSDictionary *)pump;
@end

static DiagItem *reportWithExtras(id sample, NSDictionary *pump, NSDictionary *extras) {
    NSDictionary *pack = @{@"Ok": @YES, @"SOC": @10, @"VoltageMV": @4000,
                           @"CurrentMA": @(-250), @"TempDeciC": @300};
    // Reserve can drop ExternalConnected even while the adapter is connected.
    // The top-level gauge values also survive invalidation of PowerTelemetryData.
    NSDictionary *bp = @{@"ExternalConnected": @NO, @"CurrentCapacity": @10,
                         @"Voltage": @4000, @"InstantAmperage": @4294966796LL,
                         @"PowerTelemetryData": sample};
    NSMutableDictionary *gauges = [@{@"GaugePackA": pack, @"GaugePackB": pack} mutableCopy];
    [gauges addEntriesFromDictionary:extras];
    return [DiagCore powerReportWithBattery:bp gauges:gauges
                                    thermal:@{@"hottest-cpu-deci-c": @400, @"skin-mC": @32200} pump:pump];
}

static DiagItem *reportWithPump(id sample, NSDictionary *pump) {
    return reportWithExtras(sample, pump, @{});
}

static DiagItem *reportWithPolicy(id sample, id policy, BOOL handoverFailed) {
    NSMutableDictionary *extra = [NSMutableDictionary dictionary];
    if (policy) [extra setObject:policy forKey:@"PianoChargePolicy"];
    if (handoverFailed) [extra setObject:@YES forKey:@"McaHandoverUnconfirmed"];
    return reportWithExtras(sample, @{}, extra);
}

static DiagItem *report(id sample) {
    return reportWithPump(sample, @{});
}

static void checkObservedLimits(NSDictionary *sample) {
    NSMutableDictionary *data = [@{@"Mode": @"observe", @"Reason": @"liquid",
        @"LpdEnableRaw": @0, @"LpdStatusRaw": @0, @"LpdControlRaw": @0, @"LpdUartControlRaw": @4294967295ULL,
        @"ModelIclMa": @1500, @"ModelFccMa": @1500, @"ModelCharge": @1, @"ModelWhyOff": @0,
        @"ModelUnmapped": @1, @"Grouped5vMa": @1250, @"CeilingMa": @1500, @"NextMa": @500} mutableCopy];
    DiagItem *item = reportWithPolicy(sample, data, NO);
    NSDictionary *json = [DiagCore formatJsonReport:@[item]];
    NSDictionary *metrics = json[@"items"][0][@"metrics"];
    NSDictionary *p = metrics[@"chargePolicy"];
    assert([NSJSONSerialization isValidJSONObject:json] && [p[@"grouped5vMa"] isEqual:@1250]);
    assert([p[@"lpdControlRaw"] isEqual:@0] && [p[@"lpdUartControlRaw"] isEqual:@4294967295ULL]);
    assert([item.details containsString:@"5 V 输入估算"] && [item.details containsString:@"1250 mA"]);
    assert([item.details containsString:@"检测未启用"] && [item.details containsString:@"0xFFFFFFFF"]);
    assert(!p[@"ceilingMa"] && !p[@"nextMa"] && item.status == DiagStatusWarn);
    assert([metrics[@"inputMa"] isEqual:@390] && [metrics[@"inputLimitRequestMa"] isEqual:@100]);
    for (NSDictionary *change in @[@{@"ModelUnmapped": @0}, @{@"Mode": @"active"}, @{@"ModelIclMa": @1000},
         @{@"ModelCharge": @0, @"ModelWhyOff": @2}, @{@"ModelFccMa": @NO}, @{@"Grouped5vMa": @0},
         @{@"Grouped5vMa": @YES}, @{@"Grouped5vMa": @1501, @"ModelIclMa": @1600}, @{@"Grouped5vMa": @1000.5}, @{@"Grouped5vMa": @(-1)}]) {
        NSMutableDictionary *bad = [data mutableCopy];
        [bad addEntriesFromDictionary:change];
        item = reportWithPolicy(sample, bad, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"grouped5vMa"] && ![item.details containsString:@"5 V 输入估算"]);
        if ([change[@"Mode"] isEqual:@"active"]) assert(!p[@"lpdControlRaw"] && !p[@"lpdUartControlRaw"]);
    }
    [data removeObjectForKey:@"ModelCharge"];
    [data setObject:@"pack" forKey:@"Reason"];
    for (NSString *key in @[@"LpdControlRaw", @"LpdUartControlRaw"]) {
        for (id value in @[[NSNull null], @NO, @(-1), @4294967296ULL, @0.5]) {
            NSMutableDictionary *bad = [data mutableCopy];
            if (value == [NSNull null]) [bad removeObjectForKey:key];
            else [bad setObject:value forKey:key];
            item = reportWithPolicy(sample, bad, NO);
            p = item.metrics[@"chargePolicy"];
            assert(!!p[@"lpdControlRaw"] == ![key isEqual:@"LpdControlRaw"]);
            assert(!!p[@"lpdUartControlRaw"] == ![key isEqual:@"LpdUartControlRaw"]);
            assert(!p[@"grouped5vMa"] && item.status == DiagStatusWarn);
        }
    }
    for (NSString *key in @[@"LpdEnableRaw", @"LpdStatusRaw"]) {
        NSMutableDictionary *bad = [data mutableCopy];
        [bad setObject:@1 forKey:key];
        item = reportWithPolicy(sample, bad, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"lpdControlRaw"] && !p[@"lpdUartControlRaw"]);
        if ([key isEqual:@"LpdStatusRaw"]) assert([item.details containsString:@"状态异常"]);
        [bad removeObjectForKey:key];
        item = reportWithPolicy(sample, bad, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"lpdControlRaw"] && !p[@"lpdUartControlRaw"]);
    }

    data = [@{@"Mode": @"active", @"Reason": @"demand", @"State": @"supervising", @"Supervised": @1,
        @"Inhibited": @0, @"Unanswered": @0, @"ExpectedMa": @500, @"CeilingMa": @1500,
        @"DemandMinMa": @400, @"BusMa": @394} mutableCopy];
    item = reportWithPolicy(sample, data, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"demandMinMa"] isEqual:@400] && [p[@"busMa"] isEqual:@394]);
    assert([item.details containsString:@"394 mA"] && [item.details containsString:@"400 mA"]);
    assert([item.metrics[@"inputMa"] isEqual:@390] && !p[@"targetMa"]);
    for (NSDictionary *change in @[@{@"Reason": @"expired"}, @{@"BusMa": @400}, @{@"BusMa": @(-1)}, @{@"BusMa": @NO},
         @{@"DemandMinMa": @400.5}, @{@"DemandMinMa": @501}, @{@"DemandMinMa": @0},
         @{@"DemandMinMa": @99, @"BusMa": @1}, @{@"Inhibited": @1}, @{@"Unanswered": @1}, @{@"CeilingMa": @600},
         @{@"Mode": @"observe"}, @{@"LpdStatusRaw": @1}, @{@"ModelUnmapped": @1}]) {
        NSMutableDictionary *bad = [data mutableCopy];
        [bad addEntriesFromDictionary:change];
        item = reportWithPolicy(sample, bad, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"demandMinMa"] && !p[@"busMa"]);
    }
    data = [@{@"Mode": @"observe", @"Reason": @"demand", @"CeilingMa": @500,
        @"DemandMinMa": @100, @"BusMa": @0} mutableCopy];
    item = reportWithPolicy(sample, data, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"busMa"] isEqual:@0] && [p[@"demandMinMa"] isEqual:@100]);
    for (NSString *key in @[@"DemandMinMa", @"BusMa"]) {
        NSMutableDictionary *bad = [data mutableCopy];
        [bad removeObjectForKey:key];
        item = reportWithPolicy(sample, bad, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"demandMinMa"] && !p[@"busMa"]);
    }
}

static void checkModel(NSDictionary *sample) {
    checkObservedLimits(sample);
    NSMutableDictionary *data = [@{@"Mode": @"observe", @"Reason": @"liquid",
        @"ModelIclMa": @1500, @"ModelFccMa": @1500, @"ModelCharge": @1, @"ModelWhyOff": @0,
        @"ModelUnmapped": @0, @"LpdEnableRaw": @0, @"LpdStatusRaw": @0} mutableCopy];
    for (NSNumber *unmapped in @[@0, @1]) {
        [data setObject:unmapped forKey:@"ModelUnmapped"];
        DiagItem *item = reportWithPolicy(sample, data, NO);
        NSDictionary *json = [DiagCore formatJsonReport:@[item]];
        NSDictionary *metrics = json[@"items"][0][@"metrics"];
        NSDictionary *p = metrics[@"chargePolicy"];
        assert([NSJSONSerialization isValidJSONObject:json]);
        assert([p[@"modelIclMa"] isEqual:@1500] && [p[@"modelFccMa"] isEqual:@1500]);
        assert([p[@"modelCharge"] boolValue] && [p[@"modelWhyOff"] isEqual:@0]);
        assert([p[@"modelUnmapped"] boolValue] == unmapped.boolValue);
        assert([item.details containsString:@"未匹配供电档位"] == unmapped.boolValue);
        assert([item.details containsString:@"输入 1500 mA"] && [item.details containsString:@"电池 1500 mA"]);
        assert([p[@"lpdEnableRaw"] isEqual:@0] && [p[@"lpdStatusRaw"] isEqual:@0]);
        assert([item.details containsString:@"检测未启用"] && item.status == DiagStatusWarn);
        assert(!p[@"nextMa"] && !p[@"targetMa"] && !p[@"fixed9Ma"] && !p[@"ceilingMa"]);
        assert([metrics[@"inputMa"] isEqual:@390] && [metrics[@"inputLimitRequestMa"] isEqual:@100]);
    }
    [data setObject:@0 forKey:@"ModelUnmapped"];
    [data setObject:@1 forKey:@"LpdEnableRaw"];
    [data setObject:@"model" forKey:@"Reason"];
    [data setObject:@0 forKey:@"ModelCharge"];
    [data setObject:@7 forKey:@"ModelWhyOff"];
    DiagItem *item = reportWithPolicy(sample, data, YES);
    NSDictionary *p = item.metrics[@"chargePolicy"];
    assert([p[@"reason"] isEqual:@"model"] && [p[@"modelWhyOff"] isEqual:@7]);
    assert([item.details containsString:@"模型限制提流"] && [item.details containsString:@"建议暂停（故障"]);
    assert([item.details containsString:@"曾无法确认"] && item.status == DiagStatusWarn);
    // Each driver veto can occur with no model, PM or liquid warning.
    for (NSString *reason in @[@"temperature", @"connector", @"alarm", @"charger", @"pump", @"pack", @"limit",
                                @"bus", @"readings"]) {
        NSDictionary *fault = @{@"Mode": @"observe", @"Reason": reason, @"LpdEnableRaw": @1, @"LpdStatusRaw": @0};
        item = reportWithPolicy(sample, fault, NO);
        assert(item.status == DiagStatusWarn && !item.metrics[@"mcaHandoverUnconfirmed"]);
    }
    // Policy stops due to operator choice, sleep or SOC are ordinary.
    for (int code = 1; code <= 10; ++code) {
        [data setObject:@(code) forKey:@"ModelWhyOff"];
        item = reportWithPolicy(sample, data, NO);
        BOOL normal = code == 1 || code == 4 || code == 5 || code == 10;
        assert(item.status == (normal ? DiagStatusOK : DiagStatusWarn));
    }
    [data setObject:@"hold" forKey:@"Reason"];
    [data setObject:@1 forKey:@"ModelWhyOff"];
    item = reportWithPolicy(sample, data, NO);
    assert(item.status == DiagStatusOK && [item.details containsString:@"建议暂停（电量上限"]);
    [data setObject:@"model" forKey:@"Reason"];
    [data setObject:@7 forKey:@"ModelWhyOff"];
    for (NSString *key in @[@"ModelCharge", @"ModelWhyOff", @"ModelIclMa", @"ModelFccMa", @"ModelUnmapped"]) {
        NSMutableDictionary *partial = [data mutableCopy];
        [partial removeObjectForKey:key];
        for (id value in @[[NSNull null], @YES, @0.0, @"0", @(-1), @2000]) {
            if (![value isEqual:[NSNull null]]) [partial setObject:value forKey:key];
            item = reportWithPolicy(sample, partial, NO);
            p = item.metrics[@"chargePolicy"];
            assert(!p[@"modelIclMa"] && !p[@"modelFccMa"] && !p[@"modelCharge"] &&
                   !p[@"modelWhyOff"] && !p[@"modelUnmapped"]);
        }
    }
    for (NSDictionary *bad in @[@{@"ModelIclMa": @1601}, @{@"ModelFccMa": @1501}, @{@"ModelWhyOff": @11},
         @{@"ModelWhyOff": @0}, @{@"ModelCharge": @1}, @{@"ModelUnmapped": @2},
         @{@"ModelFccMa": @0, @"ModelWhyOff": @0, @"ModelCharge": @1}]) {
        NSMutableDictionary *copy = [data mutableCopy];
        [copy addEntriesFromDictionary:bad];
        item = reportWithPolicy(sample, copy, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"modelCharge"]);
    }
    NSMutableDictionary *active = [data mutableCopy];
    [active addEntriesFromDictionary:@{@"Mode": @"active", @"State": @"supervising", @"Supervised": @1,
        @"Unanswered": @0, @"Inhibited": @0, @"ExpectedMa": @1000, @"ModelIclMa": @500,
        @"ModelWhyOff": @0, @"ModelCharge": @1}];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"expectedMa"] isEqual:@1000] && [p[@"modelIclMa"] isEqual:@500]);
    assert(item.status == DiagStatusOK);
    assert(!p[@"nextMa"] && !p[@"targetMa"] && ![item.details containsString:@"建议暂停"]);
    [active setObject:@1 forKey:@"ModelUnmapped"];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"expectedMa"] isEqual:@1000] && !p[@"modelIclMa"]);
    for (NSString *reason in @[@"health", @"assertion"]) {
        NSDictionary *fault = @{@"Mode": @"active", @"State": @"idle", @"Inhibited": @0,
            @"Supervised": @0, @"Unanswered": @0, @"Reason": reason};
        item = reportWithPolicy(sample, fault, NO);
        assert(item.status == DiagStatusWarn && !item.metrics[@"mcaHandoverUnconfirmed"]);
    }
    NSDictionary *rejected = @{@"Mode": @"active", @"State": @"inhibited", @"Inhibited": @1,
        @"Supervised": @0, @"Unanswered": @0, @"Reason": @"source", @"InhibitedBy": @"exchange"};
    item = reportWithPolicy(sample, rejected, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"inhibitedBy"] isEqual:@"exchange"] && item.status == DiagStatusWarn);
    assert([item.details containsString:@"控制请求或保护检查未通过"]);
    // A detector warning must stand on its own even when the remaining
    // sample is waiting for a source, with no sticky or model fault.
    data = [@{@"Mode": @"observe", @"Reason": @"source", @"LpdStatusRaw": @0, @"LpdEnableRaw": @1} mutableCopy];
    assert(reportWithPolicy(sample, data, NO).status == DiagStatusOK);
    [data setObject:@0 forKey:@"LpdEnableRaw"];
    assert(reportWithPolicy(sample, data, NO).status == DiagStatusOK);
    [data removeObjectForKey:@"LpdEnableRaw"];
    for (NSNumber *alarm in @[@1, @256, @4294967295ULL]) {
        [data setObject:alarm forKey:@"LpdStatusRaw"];
        item = reportWithPolicy(sample, data, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"lpdEnableRaw"] && [p[@"lpdStatusRaw"] isEqual:alarm]);
        assert([item.details containsString:@"状态异常"] && item.status == DiagStatusWarn);
    }
    [data setObject:@0 forKey:@"LpdEnableRaw"];
    item = reportWithPolicy(sample, data, NO);
    assert([item.details containsString:@"状态异常"] && item.status == DiagStatusWarn);
    [data setObject:@YES forKey:@"LpdEnableRaw"];
    [data setObject:@4294967296ULL forKey:@"LpdStatusRaw"];
    item = reportWithPolicy(sample, data, NO);
    p = item.metrics[@"chargePolicy"];
    assert(!p[@"lpdEnableRaw"] && !p[@"lpdStatusRaw"] && [item.details containsString:@"防护读数不完整"]);
}

static void checkPolicy(NSDictionary *sample) {
    NSDictionary *observe = @{@"Mode": @"observe", @"Reason": @"step", @"NextMa": @500,
                              @"CeilingMa": @1500, @"State": @"raising", @"TargetMa": @1500};
    DiagItem *item = reportWithPolicy(sample, observe, NO);
    NSDictionary *json = [DiagCore formatJsonReport:@[item]];
    NSDictionary *metrics = json[@"items"][0][@"metrics"];
    NSDictionary *p = metrics[@"chargePolicy"];
    assert([p[@"mode"] isEqual:@"observe"] && [p[@"reason"] isEqual:@"step"]);
    assert([p[@"ceilingMa"] isEqual:@1500] && [p[@"nextMa"] isEqual:@500]);
    assert(!p[@"state"] && !p[@"targetMa"] && item.status == DiagStatusOK);
    assert([item.details containsString:@"只读观察"] && [item.details containsString:@"建议下一档"]);
    assert([metrics[@"inputMa"] isEqual:@390] && [metrics[@"inputLimitRequestMa"] isEqual:@100]);
    assert([NSJSONSerialization isValidJSONObject:json]);

    NSMutableDictionary *active = [@{@"Mode": @"active", @"Reason": @"step", @"State": @"verifying",
        @"ExpectedMa": @500, @"TargetMa": @1000, @"CeilingMa": @1500, @"NextMa": @1500,
        @"Inhibited": @0, @"Supervised": @1, @"Unanswered": @0} mutableCopy];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"state"] isEqual:@"verifying"] && [p[@"targetMa"] isEqual:@1000]);
    assert([p[@"expectedMa"] isEqual:@500] && !p[@"nextMa"]);
    assert([item.details containsString:@"等待读回固件限流"] && [item.details containsString:@"1000 mA"]);
    assert([item.details containsString:@"固件输入限流（ICL）"] && ![item.details containsString:@"输入限流请求（ICL）"]);
    assert([item.metrics[@"inputMa"] isEqual:@390] && [item.metrics[@"inputLimitRequestMa"] isEqual:@100]);

    // Standby can hide the previous host vote while a withdrawal is pending.
    NSDictionary *restoring = @{@"Mode": @"active", @"Reason": @"limit", @"State": @"restoring",
        @"ExpectedMa": @1500, @"TargetMa": @100, @"Inhibited": @1, @"InhibitedBy": @"limit",
        @"Supervised": @1, @"Unanswered": @0};
    item = reportWithPolicy(sample, restoring, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"expectedMa"] isEqual:@1500] && [p[@"targetMa"] isEqual:@100] && [p[@"supervised"] boolValue]);
    assert([item.metrics[@"inputLimitRequestMa"] isEqual:@100] && [item.metrics[@"inputMa"] isEqual:@390]);
    assert([item.details containsString:@"请求恢复基线"] && [item.details containsString:@"待确认的限流请求"]);
    assert([item.details containsString:@"固件输入限流（ICL）"] && item.status == DiagStatusWarn);
    item = reportWithPolicy(@{}, restoring, NO);
    assert(!item.metrics[@"inputLimitRequestMa"] && ![item.details containsString:@"固件输入限流（ICL）"]);
    assert([item.details containsString:@"请求恢复基线"] && [item.details containsString:@"1500 mA"]);
    // A 600 mA ceiling prevents the 1000 mA step. The existing
    // 500 mA request has not itself reached that ceiling.
    [active setObject:@"ceiling" forKey:@"Reason"];
    [active setObject:@"supervising" forKey:@"State"];
    [active setObject:@600 forKey:@"CeilingMa"];
    [active setObject:@0 forKey:@"TargetMa"];
    [active setObject:@0 forKey:@"NextMa"];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"expectedMa"] isEqual:@500] && [p[@"ceilingMa"] isEqual:@600] && !p[@"targetMa"]);
    assert([item.details containsString:@"下一档超过策略上限"] && [item.details containsString:@"600 mA"]);
    [active setObject:@4 forKey:@"Fixed9Object"];
    [active setObject:@2000 forKey:@"Fixed9Ma"];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"fixed9Object"] isEqual:@4] && [p[@"fixed9Ma"] isEqual:@2000]);
    assert([item.details containsString:@"固定 9 V 供电能力"] && [item.details containsString:@"PDO 4"]);
    assert([item.metrics[@"inputMa"] isEqual:@390] && [p[@"ceilingMa"] isEqual:@600]);
    for (id bad in @[@99, @5001, @2001, @YES, @"2000"]) {
        [active setObject:bad forKey:@"Fixed9Ma"];
        item = reportWithPolicy(sample, active, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"fixed9Object"]);
    }
    [active setObject:@2000 forKey:@"Fixed9Ma"];
    for (id bad in @[@1, @8, @0, @2.5]) {
        [active setObject:bad forKey:@"Fixed9Object"];
        item = reportWithPolicy(sample, active, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"fixed9Ma"]);
    }
    [active setObject:@4 forKey:@"Fixed9Object"];
    [active setObject:@"expired" forKey:@"Reason"];
    [active setObject:@0 forKey:@"CeilingMa"];
    [active setObject:@"unanswered" forKey:@"State"];
    [active setObject:@1 forKey:@"Unanswered"];
    [active setObject:@1 forKey:@"Inhibited"];
    [active setObject:@"bus" forKey:@"InhibitedBy"];
    [active setObject:@100 forKey:@"TargetMa"];
    item = reportWithPolicy(@{}, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert(!p[@"fixed9Ma"] && !p[@"fixed9Object"]);
    assert(item.status == DiagStatusWarn && [p[@"unanswered"] boolValue] && [p[@"supervised"] boolValue]);
    assert([p[@"inhibitedBy"] isEqual:@"bus"] && !item.metrics[@"inputMa"]);
    assert([item.details containsString:@"未确认"] && [item.details containsString:@"本次启动禁止提流"]);
    [active setObject:@"inhibited" forKey:@"State"];
    [active setObject:@0 forKey:@"Unanswered"];
    [active setObject:@0 forKey:@"Supervised"];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert(item.status == DiagStatusWarn && !p[@"targetMa"] && !p[@"nextMa"]);
    item = reportWithPolicy(sample, nil, YES);
    assert(item.status == DiagStatusWarn && [item.metrics[@"mcaHandoverUnconfirmed"] boolValue]);
    assert(!item.metrics[@"chargePolicy"] && [item.details containsString:@"曾无法确认"]);
    [active setObject:@"idle" forKey:@"State"];
    [active setObject:@0 forKey:@"Inhibited"];
    [active setObject:@"hold" forKey:@"Reason"];
    item = reportWithPolicy(sample, active, YES);
    p = item.metrics[@"chargePolicy"];
    assert(item.status == DiagStatusWarn && [item.metrics[@"mcaHandoverUnconfirmed"] boolValue]);
    assert([p[@"state"] isEqual:@"idle"] && !p[@"targetMa"] && !p[@"inhibitedBy"]);
    [active setObject:@"confirming" forKey:@"State"];
    [active setObject:@1 forKey:@"Supervised"];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert([p[@"targetMa"] isEqual:@100] && ![p[@"inhibited"] boolValue]);
    [active setObject:@500 forKey:@"TargetMa"];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert(!p[@"targetMa"]);
    [active setObject:@2 forKey:@"Unanswered"];
    item = reportWithPolicy(sample, active, NO);
    p = item.metrics[@"chargePolicy"];
    assert(item.status == DiagStatusWarn && !p[@"targetMa"] && !p[@"unanswered"]);
    for (id invalid in @[@1, @{}, @{@"Mode": @"x"}, @{@"Mode": @[]}])
        assert(![reportWithPolicy(sample, invalid, NO).metrics objectForKey:@"chargePolicy"]);
    for (id bad in @[@YES, @500.0, @500.5, @"500", @(-500), @3000, @{}, [NSNull null]]) {
        NSDictionary *partial = @{@"Mode": @"observe", @"Reason": @"step", @"NextMa": bad, @"CeilingMa": bad};
        item = reportWithPolicy(sample, partial, NO);
        p = item.metrics[@"chargePolicy"];
        assert(!p[@"nextMa"] && !p[@"ceilingMa"]);
    }
    item = reportWithPolicy(sample, @{@"Mode": @"active", @"State": @1, @"Reason": @"untrusted"}, NO);
    assert(item.status == DiagStatusWarn && ![item.details containsString:@"untrusted"]);
    assert([NSJSONSerialization isValidJSONObject:[DiagCore formatJsonReport:@[item]]]);
}

static void checkStockPower(void) {
    NSMutableDictionary *battery = [@{@"CurrentCapacity": @75, @"Temperature": @3160,
        @"AtWarnLevel": @NO, @"AtCriticalLevel": @NO,
        @"PowerTelemetryData": @{@"AppleRawExternalConnected": @YES, @"SystemVoltageIn": @5000,
            @"SystemCurrentIn": @486, @"SystemPowerIn": @2430, @"BatteryPower": @(-1635),
            @"SystemLoad": @4065, @"InputLimitRequestMa": @500}} mutableCopy];
    NSMutableDictionary *policy = [@{@"Mode": @"active", @"Reason": @"demand", @"State": @"supervising",
        @"Supervised": @1, @"Inhibited": @0, @"Unanswered": @0, @"ExpectedMa": @500,
        @"CeilingMa": @1500, @"LpdEnableRaw": @0, @"LpdStatusRaw": @0} mutableCopy];
    NSDictionary *gauges = @{@"GaugePackA": @{@"Ok": @YES}, @"GaugePackB": @{@"Ok": @YES},
                             @"PianoChargePolicy": policy};
    NSMutableDictionary *thermal = [@{@"hottest-cpu-deci-c": @806, @"cpu-speed-limit": @100} mutableCopy];
    DiagItem *(^snapshot)(void) = ^{
        return [DiagCore powerReportWithBattery:battery gauges:gauges thermal:thermal pump:@{}];
    };
    DiagItem *item = snapshot();
    assert(item.status == DiagStatusOK && [item.details containsString:@"检测未启用，无法判断接口是否干燥"]);
    assert(!item.metrics[@"chargePolicy"][@"ceilingMa"]);
    assert([item.metrics[@"batteryNetMw"] isEqual:@(-1635)]);
    for (NSString *key in @[@"AtWarnLevel", @"AtCriticalLevel"]) {
        battery[key] = @YES;
        assert(snapshot().status == DiagStatusWarn);
        battery[key] = @NO;
    }
    for (NSString *key in @[@"LpdStatusRaw", @"Inhibited", @"Unanswered"]) {
        policy[key] = @1;
        assert(snapshot().status == DiagStatusWarn);
        policy[key] = @0;
    }
    // TSENS 3/2 hot trip in envelope_governor.cpp. Fair and Serious both publish level 5.
    thermal[@"thermal-warning-level"] = @5;
    thermal[@"thermal-state"] = @1;
    assert(snapshot().status == DiagStatusOK);
    thermal[@"thermal-state"] = @2;
    item = snapshot();
    assert(item.status == DiagStatusWarn && [item.summary containsString:@"Serious"]);
    thermal[@"thermal-state"] = @3;
    thermal[@"thermal-warning-level"] = @10;
    item = snapshot();
    assert(item.status == DiagStatusWarn && [item.summary containsString:@"Critical"]);
    thermal[@"thermal-state"] = @0;
    thermal[@"thermal-warning-level"] = @0;
    thermal[@"cpu-speed-limit"] = @80;
    assert(snapshot().status == DiagStatusWarn);
}

static void checkCameraJson(NSArray<NSString *> *ids, unsigned others, BOOL pair) {
    DiagCameras counts = {0};
    for (NSString *uid in ids)
        diagCountCamera(&counts, false, pianoCameraMask(uid), [uid isEqual:PIANO_PATTERN_ID]);
    DiagItem *camera = [DiagItem new];
    camera.key = @"camera";
    camera.metrics = diagCameraMetrics(counts);
    NSDictionary *json = [DiagCore formatJsonReport:@[camera]];
    assert([NSJSONSerialization isValidJSONObject:json]);
    NSDictionary *m = json[@"items"][0][@"metrics"];
    assert([m[@"externalVideoDevices"] isEqual:@(ids.count)] && [m[@"builtInVideoDevices"] isEqual:@0]);
    assert([m[@"otherExternalVideoDevices"] isEqual:@(others)] && [m[@"otherBuiltInVideoDevices"] isEqual:@0]);
    assert([m[@"pianoFront"] isEqual:@(pair)] && [m[@"pianoRear"] isEqual:@(pair)]);
}

int main(void) {
    @autoreleasepool {
        // A request and a raw AICL status are independent of the measured current.
        NSMutableDictionary *limits = [@{@"AppleRawExternalConnected": @YES,
            @"SystemPowerIn": @1981, @"SystemVoltageIn": @5080, @"SystemCurrentIn": @390,
            @"BatteryPower": @(-1000), @"SystemLoad": @2981,
            @"InputLimitRequestMa": @100, @"AICLStatusRaw": @100,
            @"USBPowerOperationMode": @3, @"ActiveRDO": @319074604} mutableCopy];
        assert(pianoCameraMask(@"6A1F2A8E-4C2B-4E8F-9B57-50494E4F0002") == 1);
        assert(pianoCameraMask(@"6A1F2A8E-4C2B-4E8F-9B57-50494E4F0003") == 2);
        assert(!pianoCameraMask(PIANO_PATTERN_ID));
        assert(!pianoCameraMask(@"USB Webcam"));
        assert(!pianoCameraMask(@"6A1F2A8E-4C2B-4E8F-9B57-50494E4F0004"));
        checkCameraJson(@[PIANO_FRONT_ID, PIANO_REAR_ID], 0, YES);
        checkCameraJson(@[PIANO_FRONT_ID, PIANO_REAR_ID, @"USB Webcam"], 1, YES);
        checkCameraJson(@[PIANO_PATTERN_ID], 0, NO);
        checkStockPower();
        checkPolicy(limits);
        checkModel(limits);
        DiagItem *bus = report(limits);
        assert(!bus.metrics[@"chargePolicy"] && !bus.metrics[@"mcaHandoverUnconfirmed"]);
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
        for (NSString *key in @[@"USB 输入", @"固件输入限流（ICL）", @"自动限流状态（AICL 原始值）",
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
