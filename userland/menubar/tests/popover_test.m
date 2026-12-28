// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "StatusPopoverView.h"
#import "PowerTelemetry.h"
#import "MenuBarRenderer.h"
#include <assert.h>
#include <stdlib.h>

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

typedef struct { CGFloat left, right; } BarSpan;

static void checkBarPixels(const UInt8 *pixels, size_t width, size_t height, size_t stride, CGFloat scale,
                           const BarSpan *spans, size_t count) {
    bool *ink = calloc(width, sizeof(*ink));
    assert(ink && width > 1 && stride >= width * 4);
    for (size_t x = 0; x < width; ++x) {
        for (size_t y = 0; y < height; ++y) {
            if (pixels[y * stride + x * 4 + 3]) {
                ink[x] = true;
                break;
            }
        }
    }
    assert(!ink[0] && !ink[width - 1]);

    // Measure the entire expected symbol or label, including spaces inside the label.
    // Ink in the gap itself must fail even if a later space looks like a plausible gap.
    size_t previousEnd = 0;
    for (size_t i = 0; i < count; ++i) {
        assert(spans[i].left >= 0 && spans[i].right * scale <= width);
        size_t first = (size_t)floor(spans[i].left * scale);
        size_t end = (size_t)ceil(spans[i].right * scale);
        assert(first >= previousEnd && first < end);
        for (size_t x = previousEnd; x < first; ++x) assert(!ink[x]);
        while (first < end && !ink[first]) ++first;
        assert(first < end);
        while (!ink[end - 1]) --end;
        if (i) {
            // At 2x, side bearings can widen the 4 pt gap between a bolt and "100 W" to 7.5 pt of blank pixels.
            CGFloat gap = (first - previousEnd) / scale;
            if (i % 2) assert(gap >= 2.0 && gap <= 8.0);
            else assert(gap >= 9.0 && gap <= 16.0);
        }
        previousEnd = end;
    }
    for (size_t x = previousEnd; x < width; ++x) assert(!ink[x]);
    free(ink);
}

static CGFloat checkBarWidth(PianoMenuBarRenderer *renderer, PianoStatusPrefs prefs, PianoNetSample net,
                             PianoPowerSample power, CGFloat scale, NSArray<NSString *> *icons,
                             NSArray<NSString *> *labels) {
    CGFloat width = 0;
    CGImageRef image = [renderer createBarCGImageForPrefs:prefs cpu:(PianoCpuSample){.valid = YES, .totalPercent = 12}
        memory:(PianoMemSample){.valid = YES, .usedPercent = 45} network:net power:power
        appearance:nil scale:scale outWidth:&width];
    assert(image && width > 0 && CGImageGetWidth(image) == (size_t)(width * scale));
    assert(CGImageGetBitsPerPixel(image) == 32 && CGImageGetAlphaInfo(image) == kCGImageAlphaPremultipliedFirst);
    assert(CGImageGetByteOrderInfo(image) == kCGImageByteOrder32Little);

    // Derive the eight possible ink spans from the configured symbols and font.
    NSDictionary *attrs = @{NSFontAttributeName: [renderer valueForKey:@"barFont"]};
    BarSpan spans[8];
    assert(icons.count == labels.count && icons.count > 0 && icons.count <= 4);
    CGFloat right = width - 4.0;
    for (NSUInteger i = icons.count; i-- > 0;) {
        NSImage *icon = [renderer valueForKey:icons[i]];
        assert(icon && icon.size.width > 0);
        CGFloat textX = right - [labels[i] sizeWithAttributes:attrs].width;
        CGFloat iconEnd = textX - ([icons[i] hasPrefix:@"net"] ? 3.0 : 4.0);
        spans[2 * i + 1] = (BarSpan){textX, right};
        spans[2 * i] = (BarSpan){iconEnd - icon.size.width, iconEnd};
        right = spans[2 * i].left - 11.0;
    }
    assert(spans[0].left >= 4.0);
    size_t stride = CGImageGetBytesPerRow(image), height = CGImageGetHeight(image);
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    assert(data && (size_t)CFDataGetLength(data) >= stride * height);
    checkBarPixels(CFDataGetBytePtr(data), CGImageGetWidth(image), height, stride, scale, spans, 2 * icons.count);
    CFRelease(data);
    CGImageRelease(image);
    return width;
}

static void testMultiItemBar(PianoMenuBarRenderer *renderer) {
    PianoStatusPrefs prefs = {.showCpu = YES, .showMemory = YES, .showBarNetwork = YES, .showPower = YES};
    PianoPowerSample p = {.valid = true, .sourceKnown = true, .online = true};
    const struct {
        PianoNetSample net;
        NSString *icon, *label;
    } rates[] = {
        {{0}, @"netDownIcon", @"--"},
        {{.valid = YES}, @"netDownIcon", @"0 KiB/s"},
        {{.valid = YES, .rxBytesPerSec = 1200 * 1024}, @"netDownIcon", @"1.2 MiB/s"},
        {{.valid = YES, .txBytesPerSec = 999 * 1024}, @"netUpIcon", @"999 KiB/s"},
    };
    const struct { unsigned mw; NSString *label; } readings[] = {
        {2500, @"2.5 W"}, {65000, @"65.0 W"}, {99960, @"100 W"},
    };
    CGFloat first = 0;
    for (int scale = 1; scale <= 2; ++scale) {
        for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
            for (size_t j = 0; j < sizeof(readings) / sizeof(readings[0]); ++j) {
                p.telemetry.inputMw = readings[j].mw;
                CGFloat width = checkBarWidth(renderer, prefs, rates[i].net, p, scale,
                    @[@"cpuIcon", @"memIcon", rates[i].icon, @"boltIcon"],
                    @[@"12%", @"45%", rates[i].label, readings[j].label]);
                if (!first) first = width;
                assert(width == first);
            }
        }
    }
}

static void testMissingPowerIcons(PianoStatusPrefs prefs, CGFloat scale) {
    PianoMenuBarRenderer *renderer = [PianoMenuBarRenderer new];
    [renderer setValue:nil forKey:@"boltIcon"];
    [renderer setValue:nil forKey:@"fallbackGaugeIcon"];
    assert([renderer valueForKey:@"batteryIcon"]);

    PianoPowerSample p = {.valid = true, .sourceKnown = true, .online = true, .telemetry = {.inputMw = 2500}};
    CGFloat widths[2] = {0};
    for (int warn = 0; warn <= 1; ++warn) {
        p.warn = warn;
        assert(status_resolve(&p).glyph == (warn ? GlyphBattery : GlyphExternal));
        NSString *spoken = [renderer accessibilityValueForPrefs:prefs cpu:(PianoCpuSample){0}
            memory:(PianoMemSample){0} network:(PianoNetSample){0} power:p];
        assert([spoken hasSuffix:@" 2.5 W"]);
        CGImageRef image = [renderer createBarCGImageForPrefs:prefs cpu:(PianoCpuSample){0}
            memory:(PianoMemSample){0} network:(PianoNetSample){0} power:p
            appearance:nil scale:scale outWidth:&widths[warn]];
        assert(image && widths[warn] > 0 && CGImageGetWidth(image) == (size_t)(widths[warn] * scale));
        CGImageRelease(image);
    }
    assert(widths[0] == widths[1]);
}

static void testBar(BOOL zh) {
    PianoMenuBarRenderer *renderer = [PianoMenuBarRenderer new];
    testMultiItemBar(renderer);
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

    p.telemetry.inputMw = 0;
    assert(status_resolve(&p).measured.source == StatusPowerNet);
    spoken = [renderer accessibilityValueForPrefs:prefs cpu:(PianoCpuSample){0}
        memory:(PianoMemSample){0} network:(PianoNetSample){0} power:p];
    NSString *netLabel = zh ? @"电池 -3.0 W" : @"Batt -3.0 W";
    assert([spoken hasSuffix:netLabel]);

    const struct {
        PowerGlyph glyph;
        NSString *icon;
        PianoPowerSample sample;
    } states[] = {
        {GlyphExternal, @"boltIcon", {.valid = true, .sourceKnown = true, .online = true}},
        {GlyphFast, @"boltFillIcon", {.valid = true, .sourceKnown = true, .online = true,
            .chargingKnown = true, .charging = true, .mode = "active", .pumpKnown = true,
            .pumpPresent = true, .pumpEnabled = true, .pumpSwitching = true, .pumpState = "cc"}},
        {GlyphBattery, @"batteryIcon", {.valid = true, .sourceKnown = true}},
    };
    PianoNetSample noNet = {0};
    CGFloat first = 0;
    for (int scale = 1; scale <= 2; ++scale) {
        for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
            PianoPowerSample sample = states[i].sample;
            for (NSNumber *mw in @[@500, @2500, @12500, @99900]) {
                if (sample.online) sample.telemetry.inputMw = mw.unsignedIntValue;
                else sample.telemetry.loadMw = mw.unsignedIntValue;
                PowerDisplayModel d = status_resolve(&sample);
                assert(d.glyph == states[i].glyph);
                assert(d.measured.source == (sample.online ? StatusPowerInput : StatusPowerLoad));
                NSString *label = [NSString stringWithFormat:@"%.1f W", d.measured.watts];
                CGFloat width = checkBarWidth(renderer, prefs, noNet, sample, scale, @[states[i].icon], @[label]);
                if (!first) first = width;
                assert(width == first);
            }
            // The last sample was 99.9 W. Rounding must not briefly allocate space for "100.0 W".
            if (sample.online) sample.telemetry.inputMw = 99960;
            else sample.telemetry.loadMw = 99960;
            spoken = [renderer accessibilityValueForPrefs:prefs cpu:(PianoCpuSample){0}
                memory:(PianoMemSample){0} network:noNet power:sample];
            assert([spoken hasSuffix:@" 100 W"]);
            CGFloat roundedWidth = checkBarWidth(renderer, prefs, noNet, sample, scale, @[states[i].icon], @[@"100 W"]);
            assert(roundedWidth == first);
        }
        testMissingPowerIcons(prefs, scale);
        CGFloat missingWidth = checkBarWidth(renderer, prefs, noNet, states[0].sample, scale, @[@"boltIcon"], @[@"--"]);
        assert(missingWidth == first);
        PianoPowerSample unknown = {.valid = true, .sourceKnown = false};
        assert(status_resolve(&unknown).glyph == GlyphUnknown);
        checkBarWidth(renderer, prefs, noNet, unknown, scale, @[@"fallbackGaugeIcon"], @[@"--"]);
        CGFloat netWidth = checkBarWidth(renderer, prefs, noNet, p, scale, @[@"batteryIcon"], @[netLabel]);
        assert(first < netWidth);
        PianoPowerSample limit = p;
        limit.telemetry.batteryMw = -160000;
        CGFloat limitWidth = checkBarWidth(renderer, prefs, noNet, limit, scale, @[@"batteryIcon"],
                                           @[zh ? @"电池 -160.0 W" : @"Batt -160.0 W"]);
        assert(limitWidth == netWidth);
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
