// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "StatusPopoverView.h"
#import "PowerTelemetry.h"
#import "MenuBarRenderer.h"
#include <assert.h>

@interface ChargeRecorder : NSObject
@property (nonatomic) unsigned calls, limit;
@property (nonatomic) BOOL manual;
@end

@implementation ChargeRecorder
- (void)popoverRequestSetChargeLimit:(unsigned)limitPct manualBypass:(BOOL)bypass {
    ++_calls;
    _limit = limitPct;
    _manual = bypass;
}
@end

static BOOL checkLocalization(void) {
    NSString *lang = NSProcessInfo.processInfo.environment[@"EXPECTED_LANGUAGE"];
    assert([lang isEqual:@"en"] || [lang isEqual:@"zh-Hans"]);
    assert([NSBundle.mainBundle.preferredLocalizations.firstObject isEqual:lang]);
    BOOL zh = [lang isEqual:@"zh-Hans"];
    assert([NSLocalizedString(@"mode.confirmed", nil) isEqual:(zh ? @"驱动设置 · %@" : @"Driver setting · %@")]);
    assert([NSLocalizedString(@"panel.switch.cancel", nil) isEqual:(zh ? @"取消" : @"Cancel")]);
    return zh;
}

static void testTelemetry(void) {
    NSDictionary *values = @{@"AppleRawExternalConnected": @NO, @"BatteryPower": @(-3000), @"SystemLoad": @3000};
    PianoPowerSample p = status_read_power((__bridge CFDictionaryRef)values);
    assert(p.valid && p.telemetry.batteryMw == -3000 && status_resolve(&p).glyph == GlyphBattery);
    for (NSNumber *n in @[@(-500), @(0xfffffe0cu), @((int64_t)0xfffffffffffffe0cULL)]) {
        p = status_read_power((__bridge CFDictionaryRef)@{@"BatteryPower": n});
        assert(p.telemetry.batteryKnown && p.telemetry.batteryMw == -500);
    }
    p = status_read_power((__bridge CFDictionaryRef)@{@"BatteryPower": @"bad"});
    assert(!p.valid);
    p = status_read_power((__bridge CFDictionaryRef)@{@"BatteryPower": @0});
    assert(p.valid && p.telemetry.batteryKnown && !p.telemetry.batteryMw);
}

static void testBar(BOOL zh) {
    PianoMenuBarRenderer *renderer = [PianoMenuBarRenderer new];
    PianoStatusPrefs prefs = {.showPower = YES, .showPowerOnBattery = YES};
    PianoPowerSample p = {.valid = true, .sourceKnown = true, .online = true,
        .telemetry = {.inputMw = 5000, .loadMw = 3000, .batteryKnown = true, .batteryMw = -3000}};
    p.chargingKnown = p.effectiveKnown = p.warn = p.critical = true;
    NSString *spoken = [renderer accessibilityValueForPrefs:prefs cpu:(PianoCpuSample){0}
        memory:(PianoMemSample){0} network:(PianoNetSample){0} power:p];
    assert([spoken containsString:(zh ? @"低电量保护" : @"Battery reserve")]);
    assert([spoken containsString:(zh ? @"电量极低" : @"Battery critically low")]);
    assert(status_resolve(&p).glyph == GlyphBattery);
    NSString *reserve = [renderer signatureForPrefs:prefs cpu:(PianoCpuSample){0}
        memory:(PianoMemSample){0} network:(PianoNetSample){0} power:p];
    p.external = true;
    p.critical = p.warn = false;
    NSString *drain = [renderer signatureForPrefs:prefs cpu:(PianoCpuSample){0}
        memory:(PianoMemSample){0} network:(PianoNetSample){0} power:p];
    assert(![drain isEqual:reserve]);
    for (int scale = 1; scale <= 2; ++scale) {
        CGFloat first = 0;
        for (int state = 0; state < 3; ++state) {
            p.online = state != 2;
            p.telemetry.inputMw = state ? 0 : 5000;
            CGFloat width = 0;
            CGImageRef image = [renderer createBarCGImageForPrefs:prefs cpu:(PianoCpuSample){0}
                memory:(PianoMemSample){0} network:(PianoNetSample){0} power:p appearance:nil scale:scale outWidth:&width];
            assert(image && width > 0 && CGImageGetWidth(image) == (size_t)(width * scale));
            if (!state) first = width;
            assert(width == first);
            CGImageRelease(image);
        }
    }
}

static void showSample(PianoStatusPopoverController *controller, PianoPowerSample p, BOOL valid) {
    double history[1] = {0};
    PianoMenuDetails details = {.pressureValid = YES, .pressureLevel = 4};
    details.clusters[0].currentKhz = 1800000;
    details.backlightValid = YES;
    details.backlightOff = valid;
    [controller updateWithCpu:(PianoCpuSample){0} cpuSparkline:history cpuCount:0
        memory:(PianoMemSample){.valid = valid, .totalBytes = 10000, .usedBytes = 8000}
        details:details network:(PianoNetSample){0} rxSparkline:history txSparkline:history netCount:0
        power:p thermalState:NSProcessInfoThermalStateNominal];
}

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        BOOL zh = checkLocalization();
        testTelemetry();
        testBar(zh);
        PianoStatusPrefs prefs = { .showCpu = YES, .showPanelCompute = YES };
        PianoStatusPopoverController *controller = [[PianoStatusPopoverController alloc]
            initWithAppVersion:@"1" macOSLabel:@"macOS" commitShort:nil prefs:prefs];
        NSView *root = controller.view;
        NSView *container = root.subviews.firstObject;
        NSSize dashboard = root.frame.size;
        controller.customizeMode = YES;

        // Stand in for the origin assigned by NSPopover after the mode switch.
        [root setFrameOrigin:NSMakePoint(13, 9)];
        NSRect customize = root.frame;
        assert(!NSEqualSizes(customize.size, dashboard));
        prefs.showCpu = NO;
        [controller setPrefs:prefs];
        assert(NSEqualRects(root.frame, customize));
        assert(NSEqualRects(container.frame, root.bounds));

        controller.customizeMode = NO;
        assert(NSEqualSizes(root.frame.size, dashboard));
        assert(NSEqualPoints(root.frame.origin, customize.origin));
        assert(NSEqualRects(container.frame, root.bounds));

        // When hosted in an NSPopover, relayout must drive NSPopover.contentSize without
        // mutating the content view frame directly (which prevents NSPopover from growing
        // its window when expanding details and clips the top).
        NSPopover *popover = [[NSPopover alloc] init];
        PianoStatusPopoverController *hosted = [[PianoStatusPopoverController alloc]
            initWithAppVersion:@"1" macOSLabel:@"macOS" commitShort:nil prefs:prefs];
        popover.contentViewController = hosted;
        hosted.owningPopover = popover;
        NSView *hostedRoot = hosted.view;
        NSSize collapsed = hosted.preferredContentSize;
        assert(NSEqualSizes(popover.contentSize, collapsed));
        [hostedRoot setFrameOrigin:NSMakePoint(13, 9)];
        NSRect beforeExpand = hostedRoot.frame;
        hosted.expandAllDetails = YES;
        assert(hosted.preferredContentSize.height > collapsed.height);
        assert(NSEqualSizes(popover.contentSize, hosted.preferredContentSize));
        assert(NSEqualPoints(hostedRoot.frame.origin, beforeExpand.origin));
        assert(NSEqualSizes(hostedRoot.frame.size, beforeExpand.size));

        prefs.showPanelPower = YES;
        prefs.showPanelBootSwitch = NO;
        prefs.expandAllDetails = YES;
        [controller setPrefs:prefs];
        controller.maximumHeight = 360;
        [controller updateBootMailbox:@{@"pending-next": @"android"}];
        assert(controller.preferredContentSize.height == 360);
        NSScrollView *scroll = [controller valueForKey:@"scroll"];
        NSView *pending = [controller valueForKey:@"pendingBanner"];
        NSView *cancel = [controller valueForKey:@"pendingCancelPill"];
        assert(!pending.hidden && pending.superview == container && NSMaxY(pending.frame) <= NSMinY(scroll.frame));
        assert(scroll.hasVerticalScroller && scroll.documentView.frame.size.height > scroll.frame.size.height);
        assert(cancel.acceptsFirstResponder && [cancel.accessibilityRole isEqual:NSAccessibilityButtonRole]);
        assert(cancel.accessibilityLabel.length);
        controller.customizeMode = YES;
        assert(!pending.hidden);
        controller.customizeMode = NO;
        [controller updateBootMailbox:@{}];
        assert(pending.hidden);
        PianoPowerSample p = {.valid = true, .sourceKnown = true, .online = true, .controlsKnown = true,
            .mode = "active", .chargeLimitPct = 75, .percentValid = true, .percent = 0};
        showSample(controller, p, YES);
        NSSegmentedControl *mode = [controller valueForKey:@"segPowerMode"];
        assert(mode.enabled && mode.selectedSegment == -1);
        NSTextField *driver = [controller valueForKey:@"modeLabel"];
        assert([driver.stringValue isEqual:(zh ? @"驱动设置 · 75%" : @"Driver setting · 75%")]);
        ChargeRecorder *recorder = [ChargeRecorder new];
        controller.delegate = (id)recorder;
        NSButton *restore = [controller valueForKey:@"restoreCharge"];
        assert(restore.hidden);
        controller.savedCharge = (ChargeSetting){80, false, true};
        p.manualBypass = true;
        showSample(controller, p, YES);
        assert(mode.selectedSegment == -1 && [driver.stringValue containsString:@"75%"]);
        assert([driver.stringValue containsString:(zh ? @"旁路" : @"Bypass")]);
        assert(!restore.hidden && [restore.title isEqual:(zh ? @"恢复已保存的设置 · 80%" : @"Restore saved setting · 80%")]);
        assert(recorder.calls == 0);
        [restore performClick:nil];
        assert(recorder.calls == 1 && recorder.limit == 80 && !recorder.manual);
        controller.chargeIntent = (ChargeIntent){.limit = 80, .pending = true};
        showSample(controller, p, YES);
        assert(restore.hidden);
        controller.chargeIntent = (ChargeIntent){0};
        p.chargeLimitPct = 80;
        p.manualBypass = false;
        showSample(controller, p, YES);
        assert(restore.hidden && mode.selectedSegment == 1 && recorder.calls == 1);
        p.chargeLimitPct = 75;
        p.telemetry.batteryKnown = p.policyKnown = p.supervised = p.bypassActive = p.chargingKnown = true;
        p.telemetry.batteryMw = -4;
        strcpy(p.state, "bypass");
        strcpy(p.bypassReason, "limit");
        showSample(controller, p, YES);
        NSTextField *subtitle = [controller valueForKey:@"powerTimeLabel"];
        assert([subtitle.stringValue containsString:@"75%"]);
        assert([[[controller valueForKey:@"powerKvBattSysVal"] stringValue] containsString:@"-4 mW"]);
        p.bypassFailed = true;
        showSample(controller, p, YES);
        assert([subtitle.stringValue containsString:(zh ? @"旁路失败" : @"Bypass failed")]);
        assert([[[controller valueForKey:@"powerKvBattSysVal"] stringValue] containsString:@"-4 mW"]);
        assert(recorder.calls == 1);
        NSView *used = [controller valueForKey:@"memUsedLabel"];
        NSView *dot = [controller valueForKey:@"memPressureDot"];
        assert(NSMaxX(used.frame) < NSMinX(dot.frame));
        assert([[[controller valueForKey:@"cpuKvPrimeVal"] stringValue] hasPrefix:@"--"]);
        assert([[[controller valueForKey:@"cpuKvPerfVal"] stringValue] hasPrefix:@"1.80 / --"]);
        assert([[[controller valueForKey:@"powerStateLabel"] stringValue] containsString:@"0%"]);
        showSample(controller, (PianoPowerSample){0}, NO);
        assert(!mode.enabled && mode.selectedSegment == -1);
        assert([[[controller valueForKey:@"hwKvUfsVal"] stringValue] isEqual:@"0%"]);
        assert([[controller valueForKeyPath:@"memBarView.primaryFraction"] doubleValue] == 0);
        assert([[controller valueForKeyPath:@"powerBadgePill.hidden"] boolValue]);
        assert(![[[controller valueForKey:@"powerStateLabel"] stringValue] containsString:@"0%"]);
    }
    return 0;
}
