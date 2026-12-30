// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "StatusPopoverView.h"
#import "../../osk/OskMessages.h"
#import "PowerTelemetry.h"
#import "MenuBarRenderer.h"
#include <assert.h>
#include <stdlib.h>

@interface ChargeRecorder : NSObject
@property (nonatomic) unsigned calls, limit;
@property (nonatomic) BOOL manual;
@property (nonatomic) double interval;
@property (nonatomic, copy) NSString *command;
@end

@implementation ChargeRecorder
- (void)popoverRequestKeyboard:(NSString *)command { self.command = command; self.calls++; }
- (void)popoverDidUpdatePrefs:(PianoStatusPrefs)prefs {
    _interval = prefs.refreshIntervalSec;
}
- (void)popoverRequestSetChargeLimit:(unsigned)limitPct manualBypass:(BOOL)bypass {
    ++_calls;
    _limit = limitPct;
    _manual = bypass;
}
@end

static BOOL hant;

static BOOL checkLocalization(void) {
    NSString *lang = NSProcessInfo.processInfo.environment[@"EXPECTED_LANGUAGE"];
    hant = [lang isEqual:@"zh-Hant"];
    assert(hant || [lang isEqual:@"en"] || [lang isEqual:@"zh-Hans"]);
    assert([NSBundle.mainBundle.preferredLocalizations.firstObject isEqual:lang]);
    BOOL zh = hant || [lang isEqual:@"zh-Hans"];
    assert([NSLocalizedString(@"mode.confirmed", nil) isEqual:(hant ? @"驅動程式設定 · %@" : zh ? @"驱动设置 · %@" : @"Driver setting · %@")]);
    assert([NSLocalizedString(@"panel.switch.cancel", nil) isEqual:(zh ? @"取消" : @"Cancel")]);
    assert([NSLocalizedString(@"panel.power.flow.system", nil) isEqual:(hant ? @"整機估算" : zh ? @"整机估算" : @"Est. system")]);
    assert([NSLocalizedString(@"panel.net.kv.iface", nil) isEqual:(hant ? @"最活躍介面" : zh ? @"最活跃接口" : @"Most active")]);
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
    CGFloat leftMargin = 0;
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
        if (!i) leftMargin = first / scale;
        else {
            // At 2x, side bearings can widen the 4 pt gap between a bolt and "100 W" to 7.5 pt of blank pixels.
            CGFloat gap = (first - previousEnd) / scale;
            if (i % 2) assert(gap >= 2.0 && gap <= 8.0);
            else assert(gap >= 9.0 && gap <= 16.0);
        }
        previousEnd = end;
    }
    for (size_t x = previousEnd; x < width; ++x) assert(!ink[x]);
    CGFloat rightMargin = (width - previousEnd) / scale;
    assert(leftMargin >= 2.0 && leftMargin <= 10.0 && rightMargin >= 2.0);
    assert(fabs(leftMargin - rightMargin) <= 3.0);
    free(ink);
}

static CGFloat checkBarWidth(PianoMenuBarRenderer *renderer, PianoStatusPrefs prefs, unsigned cpu, PianoNetSample net,
                             PianoPowerSample power, CGFloat scale, NSArray<NSString *> *icons,
                             NSArray<NSString *> *labels) {
    CGFloat width = 0;
    CGImageRef image = [renderer createBarCGImageForPrefs:prefs cpu:(PianoCpuSample){.valid = YES, .totalPercent = cpu}
        memory:(PianoMemSample){.valid = YES, .usedPercent = 45} network:net power:power
        appearance:nil scale:scale outWidth:&width];
    assert(image && width > 0 && CGImageGetWidth(image) == (size_t)(width * scale));
    assert(CGImageGetBitsPerPixel(image) == 32 && CGImageGetAlphaInfo(image) == kCGImageAlphaPremultipliedFirst);
    assert(CGImageGetByteOrderInfo(image) == kCGImageByteOrder32Little);

    // Derive the eight possible ink spans from the configured symbols and font.
    NSDictionary *attrs = @{NSFontAttributeName: [renderer valueForKey:@"barFont"]};
    BarSpan spans[8];
    assert(icons.count == labels.count && icons.count > 0 && icons.count <= 4);
    CGFloat contentWidth = 0;
    size_t count = 0;
    for (NSUInteger i = 0; i < icons.count; ++i) {
        if (i) contentWidth += 11.0;
        if (icons[i].length) {
            NSImage *icon = [renderer valueForKey:icons[i]];
            assert(icon && icon.size.width > 0);
            spans[count++] = (BarSpan){contentWidth, contentWidth + icon.size.width};
            contentWidth += icon.size.width + ([icons[i] hasPrefix:@"net"] ? 3.0 : 4.0);
        } else {
            assert(icons.count == 1); // Text-only power sample.
        }
        CGFloat textWidth = [labels[i] sizeWithAttributes:attrs].width;
        spans[count++] = (BarSpan){contentWidth, contentWidth + textWidth};
        contentWidth += textWidth;
    }
    assert(width == ceil(contentWidth + 8.0));
    CGFloat margin = (width - contentWidth) * 0.5;
    for (size_t i = 0; i < count; ++i) {
        spans[i].left += margin;
        spans[i].right += margin;
    }
    assert(spans[0].left >= 4.0 && fabs(spans[0].left - (width - spans[count - 1].right)) <= 0.5);
    size_t stride = CGImageGetBytesPerRow(image), height = CGImageGetHeight(image);
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    assert(data && (size_t)CFDataGetLength(data) >= stride * height);
    checkBarPixels(CFDataGetBytePtr(data), CGImageGetWidth(image), height, stride, scale, spans, count);
    CFRelease(data);
    CGImageRelease(image);
    return width;
}

static void testDualNetwork(PianoMenuBarRenderer *renderer, CGFloat scale) {
    PianoStatusPrefs prefs = {.showBarNetwork = YES, .barNetDualStacked = YES};
    NSDictionary *attrs = @{NSFontAttributeName: [renderer valueForKey:@"netDualFont"]};
    uint64_t large = 1234ULL * (1ULL << 30) / 100;
    for (int mode = 0; mode < 3; ++mode) {
        PianoNetSample net = {.valid = YES, .txBytesPerSec = mode == 1 ? large : 0,
            .rxBytesPerSec = mode == 2 ? large : 0};
        CGFloat width = 0;
        CGImageRef image = [renderer createBarCGImageForPrefs:prefs cpu:(PianoCpuSample){0}
            memory:(PianoMemSample){0} network:net power:(PianoPowerSample){0}
            appearance:nil scale:scale outWidth:&width];
        assert(image && CGImageGetWidth(image) == width * scale);
        NSString *up = mode == 1 ? @"↑ 12.34 GiB/s" : @"↑ 0 KiB/s";
        NSString *down = mode == 2 ? @"↓ 12.34 GiB/s" : @"↓ 0 KiB/s";
        CGFloat column = MAX([up sizeWithAttributes:attrs].width, [down sizeWithAttributes:attrs].width);
        assert(width == ceil(column + 8.0));
        if (!mode) assert(width < 72.0);
        BarSpan span = {(width - column) * 0.5, (width + column) * 0.5};
        CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
        size_t stride = CGImageGetBytesPerRow(image), height = CGImageGetHeight(image);
        assert(data && (size_t)CFDataGetLength(data) >= stride * height);
        const UInt8 *pixels = CFDataGetBytePtr(data);
        checkBarPixels(pixels, CGImageGetWidth(image), height, stride, scale, &span, 1);
        // Both rows must reach the same right edge, even when only one rate is large.
        for (size_t row = 0; row < 2; ++row) {
            size_t end = 0;
            for (size_t y = row * height / 2; y < (row + 1) * height / 2; ++y)
                for (size_t x = end; x < CGImageGetWidth(image); ++x)
                    if (pixels[y * stride + 4 * x + 3]) end = x + 1;
            assert(fabs(end / scale - span.right) <= 3.0);
        }
        CFRelease(data);
        CGImageRelease(image);
    }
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
    for (int scale = 1; scale <= 2; ++scale) {
        for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); ++i) {
            for (size_t j = 0; j < sizeof(readings) / sizeof(readings[0]); ++j) {
                p.telemetry.inputMw = readings[j].mw;
                checkBarWidth(renderer, prefs, 12, rates[i].net, p, scale,
                    @[@"cpuIcon", @"memIcon", rates[i].icon, @"boltIcon"],
                    @[@"12%", @"45%", rates[i].label, readings[j].label]);
            }
        }
        NSArray *icons = @[@"cpuIcon", @"memIcon", @"netDownIcon", @"boltIcon"];
        PianoNetSample net = {.valid = YES};
        p.telemetry.inputMw = 2500;
        CGFloat idle = checkBarWidth(renderer, prefs, 12, net, p, scale, icons, @[@"12%", @"45%", @"0 KiB/s", @"2.5 W"]);
        net.rxBytesPerSec = 120 * 1024;
        CGFloat first = checkBarWidth(renderer, prefs, 12, net, p, scale, icons, @[@"12%", @"45%", @"120 KiB/s", @"2.5 W"]);
        net.rxBytesPerSec = 999 * 1024;
        CGFloat busy = checkBarWidth(renderer, prefs, 12, net, p, scale, icons, @[@"12%", @"45%", @"999 KiB/s", @"2.5 W"]);
        CGFloat cpuOnly = checkBarWidth(renderer, prefs, 89, net, p, scale, icons,
                                        @[@"89%", @"45%", @"999 KiB/s", @"2.5 W"]);
        p.telemetry.inputMw = 8900;
        CGFloat next = checkBarWidth(renderer, prefs, 89, net, p, scale, icons, @[@"89%", @"45%", @"999 KiB/s", @"8.9 W"]);
        assert(idle < busy && first == busy && busy == cpuOnly && cpuOnly == next);
        PianoBarLayerState state = {0};
        assert(piano_bar_commit_needs_resize(&state, first, scale));
        assert(!piano_bar_commit_needs_resize(&state, next, scale));
        testDualNetwork(renderer, scale);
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
        widths[warn] = checkBarWidth(renderer, prefs, 12, (PianoNetSample){0}, p, scale,
                                    @[warn ? @"batteryIcon" : @""], @[@"2.5 W"]);
    }
    assert(widths[0] < widths[1]);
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
    assert([spoken containsString:(hant ? @"低電量保護" : zh ? @"低电量保护" : @"Battery reserve")]);
    assert([spoken containsString:(hant ? @"電量極低" : zh ? @"电量极低" : @"Battery critically low")]);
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
    NSString *netLabel = hant ? @"電池 -3.0 W" : zh ? @"电池 -3.0 W" : @"Batt -3.0 W";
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
    for (int scale = 1; scale <= 2; ++scale) {
        for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
            PianoPowerSample sample = states[i].sample;
            CGFloat single = 0, two = 0;
            for (NSNumber *mw in @[@500, @2500, @8900, @12500, @99900]) {
                if (sample.online) sample.telemetry.inputMw = mw.unsignedIntValue;
                else sample.telemetry.loadMw = mw.unsignedIntValue;
                PowerDisplayModel d = status_resolve(&sample);
                assert(d.glyph == states[i].glyph);
                assert(d.measured.source == (sample.online ? StatusPowerInput : StatusPowerLoad));
                NSString *label = [NSString stringWithFormat:@"%.1f W", d.measured.watts];
                CGFloat width = checkBarWidth(renderer, prefs, 12, noNet, sample, scale, @[states[i].icon], @[label]);
                CGFloat *reference = mw.unsignedIntValue < 10000 ? &single : &two;
                if (!*reference) *reference = width;
                assert(width == *reference);
            }
            assert(single < two);
            // The last sample was 99.9 W. Rounding must not briefly allocate space for "100.0 W".
            if (sample.online) sample.telemetry.inputMw = 99960;
            else sample.telemetry.loadMw = 99960;
            spoken = [renderer accessibilityValueForPrefs:prefs cpu:(PianoCpuSample){0}
                memory:(PianoMemSample){0} network:noNet power:sample];
            assert([spoken hasSuffix:@" 100 W"]);
            CGFloat roundedWidth = checkBarWidth(renderer, prefs, 12, noNet, sample, scale, @[states[i].icon], @[@"100 W"]);
            assert(roundedWidth <= two);
        }
        testMissingPowerIcons(prefs, scale);
        CGFloat missingWidth = checkBarWidth(renderer, prefs, 12, noNet, states[0].sample, scale, @[@"boltIcon"], @[@"--"]);

        PianoPowerSample unknown = {.valid = true, .sourceKnown = false};
        assert(status_resolve(&unknown).glyph == GlyphUnknown);
        checkBarWidth(renderer, prefs, 12, noNet, unknown, scale, @[@"fallbackGaugeIcon"], @[@"--"]);
        CGFloat netWidth = checkBarWidth(renderer, prefs, 12, noNet, p, scale, @[@"batteryIcon"], @[netLabel]);
        assert(missingWidth < netWidth);
        PianoPowerSample limit = p;
        limit.telemetry.batteryMw = -160000;
        CGFloat limitWidth = checkBarWidth(renderer, prefs, 12, noNet, limit, scale, @[@"batteryIcon"],
                                           @[hant ? @"電池 -160.0 W" : zh ? @"电池 -160.0 W" : @"Batt -160.0 W"]);
        assert(limitWidth > netWidth);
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

static void checkChargeCaption(PianoStatusPopoverController *controller, BOOL visible, NSString *expected) {
    for (NSString *key in @[@"modeLabel", @"modeLabelDetail"]) {
        NSTextField *label = [controller valueForKey:key];
        NSButton *restore = [controller valueForKey:[key isEqual:@"modeLabel"] ? @"restoreCharge" : @"restoreChargeDetail"];
        assert(label.hidden == !visible && NSHeight(label.frame) == (visible ? 16 : 0));
        if (visible) assert(label.alignment == NSTextAlignmentLeft && NSMinX(label.frame) == 12);
        assert([label.stringValue containsString:expected]);
        CGFloat height = (visible ? 142 : 122) + (restore.hidden ? 0 : 30);
        assert(NSHeight(label.superview.frame) == height);
        if (!restore.hidden) assert(NSMaxY(restore.frame) == height - 10);
    }
}

static void checkNetworkRows(PianoStatusPopoverController *controller) {
    NSTextField *overview = [controller valueForKey:@"netInterfaceLabel"];
    NSTextField *hardware = [controller valueForKey:@"netKvIfaceVal"];
    NSView *packets = [[controller valueForKey:@"netKvPacketsVal"] superview];
    controller.selectedTab = PianoPopoverTabHardware;
    CGFloat idleHeight = controller.preferredContentSize.height;
    NSArray *names = @[@"", @"--", @"en0", @"en0", @""];
    for (NSUInteger i = 0; i < names.count; ++i) {
        NSString *name = names[i];
        PianoNetSample net = {.valid = YES, .activeLink = name.length > 0};
        strcpy(net.primaryInterface, name.UTF8String);
        PianoMenuDetails details = {0};
        BOOL active = [name isEqual:@"en0"];
        BOOL withAddress = i == 3;
        if (withAddress) strcpy(details.primaryIpv4, "192.168.31.33");
        double history[1] = {0};
        [controller updateWithCpu:(PianoCpuSample){0} cpuSparkline:history cpuCount:0
            memory:(PianoMemSample){0} details:details network:net rxSparkline:history txSparkline:history
            netCount:0 power:(PianoPowerSample){0} thermalState:NSProcessInfoThermalStateNominal];
        assert(hardware.hidden == !active && hardware.superview.hidden == !active);
        assert(controller.preferredContentSize.height == idleHeight + (active ? 14 : 0));
        assert(NSMinY(packets.frame) == NSMinY(hardware.superview.frame) + (active ? 14 : 0));
        controller.selectedTab = PianoPopoverTabOverview;
        assert(overview.hidden == !active && [overview.stringValue isEqual:hardware.stringValue]);
        assert([overview.stringValue isEqual:(withAddress ? @"en0 · 192.168.31.33" : active ? @"en0" : @"")]);
        controller.selectedTab = PianoPopoverTabHardware;
    }
}

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        BOOL zh = checkLocalization();
        testTelemetry();
        testBar(zh);
        PianoStatusPrefs prefs = {.showCpu = YES, .showPanelCompute = YES, .showPanelPower = YES,
            .showPanelNetwork = YES, .showPanelBootSwitch = YES};
        PianoStatusPopoverController *controller = [[PianoStatusPopoverController alloc]
            initWithAppVersion:@"1" macOSLabel:@"macOS" commitShort:nil prefs:prefs];
        NSView *root = controller.view;
        NSSegmentedControl *tabs = [controller valueForKey:@"tabControl"];
        NSScrollView *scroll = [controller valueForKey:@"scroll"];
        ChargeRecorder *keyboard = [ChargeRecorder new];
        controller.delegate = (id)keyboard;
        NSButton *toggle = [controller valueForKey:@"keyboardButton"];
        NSTextField *fingerprint = [controller valueForKey:@"fingerprint"];
        NSView *hardware = [controller valueForKey:@"hwCard"];
        assert(fingerprint.superview.superview == hardware && !fingerprint.superview.hidden);
        assert([fingerprint.stringValue isEqual:@"--"]);
        NSButton *manage = [controller valueForKey:@"manage"];
        assert(manage.hidden && manage.superview == fingerprint.superview);
        assert(NSEqualRects(manage.frame, fingerprint.frame));
        assert(manage.target == controller && manage.action == NSSelectorFromString(@"manageFingerprint:"));
        NSButton *automatic = [controller valueForKey:@"automaticKeyboard"];
        NSTextField *status = [controller valueForKey:@"keyboardStatus"];
        for (NSButton *button in @[toggle, automatic]) {
            assert(NSHeight(button.frame) >= 36);
            assert(NSContainsRect(toggle.superview.bounds, button.frame));
            assert(NSMaxY(button.frame) <= NSMinY(status.frame));
        }
        assert(NSMinX(automatic.frame) - NSMaxX(toggle.frame) >= 10);
        assert(NSContainsRect(toggle.superview.bounds, status.frame));
        assert(!toggle.enabled && !automatic.enabled);
        [controller updateKeyboard:(KeyboardState){true, false, false, false}];
        assert([toggle.title isEqual:NSLocalizedString(@"osk.show", nil)]);
        [toggle performClick:nil];
        assert([keyboard.command isEqual:OSK_SHOW]);
        assert([status.stringValue containsString:NSLocalizedString(@"osk.wait", nil)]);
        assert(!toggle.enabled && !automatic.enabled);
        [controller updateKeyboard:(KeyboardState){true, false, false, false}];
        [toggle performClick:nil];
        assert(keyboard.calls == 1 && !toggle.enabled);
        [controller updateKeyboard:(KeyboardState){true, true, false, false}];
        assert(toggle.enabled && automatic.enabled);
        [automatic performClick:nil];
        assert([keyboard.command isEqual:OSK_AUTO]);
        [controller updateKeyboard:(KeyboardState){true, true, true, false}];
        assert([toggle.title isEqual:NSLocalizedString(@"osk.hide", nil)]);
        [toggle performClick:nil];
        assert([keyboard.command isEqual:OSK_HIDE]);
        assert([status.stringValue containsString:NSLocalizedString(@"osk.shown", nil)]);
        [toggle performClick:nil];
        assert(keyboard.calls == 3 && !toggle.enabled);
        [controller updateKeyboard:(KeyboardState){true, false, true, false}];
        assert([status.stringValue containsString:NSLocalizedString(@"osk.hidden", nil)]);
        assert([status.stringValue containsString:NSLocalizedString(@"osk.paused", nil)]);
        [controller updatePhysicalKeyboard:YES];
        assert([status.stringValue containsString:NSLocalizedString(@"osk.attachedPause", nil)]);
        [controller updatePhysicalKeyboard:NO];
        assert([status.stringValue containsString:NSLocalizedString(@"osk.resume", nil)]);
        [automatic performClick:nil];
        assert([keyboard.command isEqual:OSK_MANUAL]);
        [controller updateKeyboard:(KeyboardState){true, true, true, true}];
        assert(!toggle.enabled && !automatic.enabled);
        controller.delegate = nil;
        NSSize overview = controller.preferredContentSize;
        assert(overview.width == 356 && overview.height >= 440 && overview.height <= 520);
        assert(controller.selectedTab == PianoPopoverTabOverview && tabs.segmentCount == 3);
        assert(NSHeight(scroll.documentView.frame) <= NSHeight(scroll.frame));
        NSArray *sections = @[@"computeRow", @"flowCard", @"gfxCard"];
        for (NSInteger i = 0; i < 3; i++) {
            tabs.selectedSegment = i;
            assert([tabs sendAction:tabs.action to:tabs.target]);
            assert(controller.selectedTab == i && !tabs.hidden);
            assert(toggle.superview.hidden == (i != 0));
            assert(hardware.hidden == (i != PianoPopoverTabHardware));
            NSSize size = controller.preferredContentSize;
            assert(size.width == 356 && size.height <= 520 && NSEqualSizes(root.frame.size, size));
            for (NSInteger j = 0; j < 3; j++) {
                NSView *section = [controller valueForKey:sections[j]];
                assert(section.hidden == (i != j));
            }
            controller.customizeMode = YES;
            assert(tabs.hidden);
            controller.customizeMode = NO;
            assert(!tabs.hidden && controller.selectedTab == i && NSEqualSizes(controller.preferredContentSize, size));
        }
        assert([(NSVisualEffectView *)root state] == NSVisualEffectStateActive);
        for (NSAppearanceName name in @[NSAppearanceNameDarkAqua, NSAppearanceNameAqua]) {
            root.appearance = [NSAppearance appearanceNamed:name];
            NSColor *scrim = [root.subviews.firstObject valueForKey:@"scrimColor"];
            BOOL dark = [name isEqual:NSAppearanceNameDarkAqua];
            assert(fabs(scrim.alphaComponent - (dark ? 0.72 : 0.80)) < 0.001);
            assert(dark ? scrim.redComponent < 0.1 : scrim.redComponent > 0.95);
        }
        root.appearance = nil;
        checkNetworkRows(controller);
        NSView *reset = [controller valueForKey:@"usbLabel"];
        CGFloat hardwareHeight = controller.preferredContentSize.height;
        assert(hardwareHeight >= 360 && hardwareHeight <= 420);
        assert(reset.hidden && reset.superview.hidden);
        PianoMenuDetails details = {.gpuMaxMhz = 1100,
            .displayValid = YES, .displayWidthPx = 3200, .displayHeightPx = 2136};
        NSArray *gpuLabels = @[
            hant ? @"未限頻 · 最高 1100 MHz" : zh ? @"未限频 · 最高 1100 MHz" : @"Uncapped · Max 1100 MHz",
            hant ? @"使用者限頻 700 MHz · 最高 1100 MHz" : zh ? @"用户限频 700 MHz · 最高 1100 MHz" : @"User cap 700 MHz · Max 1100 MHz",
            zh ? @"最高 1100 MHz" : @"Max 1100 MHz", @"--"
        ];
        const int levels[] = {1, 2, 4, 0};
        NSArray *colors = @[NSColor.systemGreenColor, NSColor.systemOrangeColor,
                            NSColor.systemRedColor, NSColor.secondaryLabelColor];
        for (NSUInteger i = 0; i < gpuLabels.count; ++i) {
            details.pressureValid = levels[i] != 0;
            details.pressureLevel = levels[i];
            details.lastResetUsbStep = i == 1 ? 7 : 0;
            details.turnipMetal = i == 1;
            details.gpuCeilingMhz = i ? 700 : 0;
            details.gpuCeilingValid = i < 2;
            details.gpuValid = i < 3;
            details.displayRefreshHz = i ? 59.94 : 120.000;
            double history[1] = {0};
            [controller updateWithCpu:(PianoCpuSample){0} cpuSparkline:history cpuCount:0
                memory:(PianoMemSample){0} details:details network:(PianoNetSample){0}
                rxSparkline:history txSparkline:history netCount:0 power:(PianoPowerSample){0}
                thermalState:NSProcessInfoThermalStateNominal];
            assert([[controller valueForKeyPath:@"memPressureDot.dotColor"] isEqual:colors[i]]);
            assert([[controller valueForKeyPath:@"memPressureLabel.textColor"] isEqual:colors[i]]);
            assert(NSMaxY(fingerprint.superview.frame) == NSMinY(reset.superview.frame));
            NSView *lastRow = reset.hidden ? fingerprint.superview : reset.superview;
            assert(NSHeight(hardware.frame) == NSMaxY(lastRow.frame) + 6);
            assert(reset.hidden == (i != 1) && reset.superview.hidden == reset.hidden);
            assert(controller.preferredContentSize.height == hardwareHeight + (i == 1 ? 14 : 0));
            if (i == 1) {
                assert([[controller valueForKeyPath:@"usbLabel.stringValue"]
                    isEqual:(hant ? @"上次重設於 USB 第 7 步" : zh ? @"上次复位于 USB 第 7 步" : @"last reset at USB step 7")]);
            }
            assert([[controller valueForKeyPath:@"macOSField.stringValue"] containsString:@"TurnipMetal"] == (i == 1));
            assert([[controller valueForKeyPath:@"hwKvGfxVal.stringValue"] isEqual:gpuLabels[i]]);
            assert([[controller valueForKeyPath:@"hwKvUfsVal.stringValue"]
                isEqual:(i ? @"3200×2136 @ 59.94 Hz" : @"3200×2136 @ 120 Hz")]);
        }

        [controller setPrefs:(PianoStatusPrefs){0}];
        controller.selectedTab = PianoPopoverTabOverview;
        assert(![[controller valueForKeyPath:@"emptyHintCard.hidden"] boolValue]);
        [controller setPrefs:prefs];
        assert(NSEqualSizes(controller.preferredContentSize, overview));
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
        // its window when switching tabs and clips the top).
        NSPopover *popover = [[NSPopover alloc] init];
        PianoStatusPopoverController *hosted = [[PianoStatusPopoverController alloc]
            initWithAppVersion:@"1" macOSLabel:@"macOS" commitShort:nil prefs:prefs];
        hosted.selectedTab = PianoPopoverTabPower;
        popover.contentViewController = hosted;
        hosted.owningPopover = popover;
        NSView *hostedRoot = hosted.view;
        NSSize collapsed = hosted.preferredContentSize;
        assert(NSEqualSizes(popover.contentSize, collapsed));
        [hostedRoot setFrameOrigin:NSMakePoint(13, 9)];
        NSRect beforeExpand = hostedRoot.frame;
        hosted.selectedTab = PianoPopoverTabHardware;
        assert(hosted.preferredContentSize.height > collapsed.height);
        assert(NSEqualSizes(popover.contentSize, hosted.preferredContentSize));
        assert(NSEqualPoints(hostedRoot.frame.origin, beforeExpand.origin));
        assert(NSEqualSizes(hostedRoot.frame.size, beforeExpand.size));

        prefs.showPanelPower = YES;
        prefs.showPanelBootSwitch = NO;
        [controller setPrefs:prefs];
        controller.maximumHeight = 360;
        [controller updateBootMailbox:@{@"pending-next": @"android"}];
        assert(controller.preferredContentSize.height == 360);
        NSView *pending = [controller valueForKey:@"pendingBanner"];
        NSView *cancel = [controller valueForKey:@"pendingCancelPill"];
        for (NSInteger i = 0; i < 3; ++i) {
            controller.selectedTab = i;
            assert(!pending.hidden && NSMaxY(pending.frame) <= NSMinY(tabs.frame));
        }
        controller.selectedTab = PianoPopoverTabOverview;
        assert(!pending.hidden && pending.superview == container && NSMaxY(pending.frame) <= NSMinY(scroll.frame));
        assert(scroll.hasVerticalScroller && scroll.documentView.frame.size.height > scroll.frame.size.height);
        assert(cancel.acceptsFirstResponder && [cancel.accessibilityRole isEqual:NSAccessibilityButtonRole]);
        assert(cancel.accessibilityLabel.length);
        controller.customizeMode = YES;
        assert(!pending.hidden);
        controller.customizeMode = NO;
        [controller updateBootMailbox:@{}];
        assert(pending.hidden);
        NSView *header = [controller valueForKey:@"headerRow"];
        NSView *dashboardGroup = [controller valueForKey:@"dashboardGroup"];
        for (NSNumber *height in @[@120, @90]) {
            controller.maximumHeight = height.doubleValue;
            for (NSDictionary *snapshot in @[@{}, @{@"pending-next": @"android"}]) {
                [controller updateBootMailbox:snapshot];
                for (NSInteger i = 0; i < 3; ++i) {
                    controller.selectedTab = i;
                    NSView *document = scroll.documentView;
                    assert(NSHeight(root.frame) == height.doubleValue);
                    assert(controller.preferredContentSize.height == height.doubleValue);
                    assert(NSEqualRects(scroll.frame, container.bounds));
                    assert(header.superview == document && tabs.superview == document);
                    assert(pending.superview == document && pending.hidden == (snapshot.count == 0));
                    assert(NSMaxY(header.frame) <= NSMinY(tabs.frame));
                    if (!pending.hidden) assert(NSMaxY(pending.frame) <= NSMinY(tabs.frame));
                    assert(NSMaxY(tabs.frame) <= NSMinY(dashboardGroup.frame));
                    assert(NSHeight(dashboardGroup.frame) > 0 && NSHeight(document.frame) > NSHeight(scroll.frame));
                    assert(NSMaxY(dashboardGroup.frame) < NSHeight(document.frame));
                    [document scrollPoint:NSMakePoint(0, NSHeight(document.frame))];
                    assert(NSMaxY(scroll.contentView.bounds) >= NSMaxY(dashboardGroup.frame));
                }
            }
        }
        [controller updateBootMailbox:@{}];
        controller.maximumHeight = 0;
        controller.selectedTab = PianoPopoverTabOverview;
        assert(header.superview == container && tabs.superview == container && pending.superview == container);
        assert(NSMinY(dashboardGroup.frame) == 0 && NSMinY(scroll.contentView.bounds) == 0);
        PianoPowerSample p = {.valid = true, .sourceKnown = true, .online = true, .controlsKnown = true,
            .mode = "active", .chargeLimitPct = 75, .percentValid = true, .percent = 0};
        showSample(controller, p, YES);
        NSSegmentedControl *mode = [controller valueForKey:@"segPowerMode"];
        assert(mode.enabled && mode.selectedSegment == -1);
        NSTextField *driver = [controller valueForKey:@"modeLabel"];
        assert([driver.stringValue isEqual:(hant ? @"驅動程式設定 · 75%" : zh ? @"驱动设置 · 75%" : @"Driver setting · 75%")]);
        checkChargeCaption(controller, YES, @"75%");
        p.chargeLimitPct = 90;
        showSample(controller, p, YES);
        checkChargeCaption(controller, YES, @"90%");
        p.chargeLimitPct = 75;
        ChargeRecorder *recorder = [ChargeRecorder new];
        controller.delegate = (id)recorder;
        NSButton *restore = [controller valueForKey:@"restoreCharge"];
        assert(restore.hidden);
        controller.savedCharge = (ChargeSetting){80, false, true};
        p.manualBypass = true;
        showSample(controller, p, YES);
        assert(mode.selectedSegment == -1 && [driver.stringValue containsString:@"75%"]);
        assert([driver.stringValue containsString:(zh ? @"旁路" : @"Bypass")]);
        assert(!restore.hidden && [restore.title isEqual:(hant ? @"恢復已儲存的設定 · 80%" : zh ? @"恢复已保存的设置 · 80%" : @"Restore saved setting · 80%")]);
        assert(recorder.calls == 0);
        prefs.showPanelBootSwitch = YES;
        [controller setPrefs:prefs];
        [controller updateBootMailbox:@{@"pending-next": @"fastboot"}];
        // The keyboard row adds one section gap to the full dashboard.
        assert(controller.preferredContentSize.height <= 520 + NSHeight(toggle.superview.frame) + 6 && !pending.hidden);
        assert(NSHeight(scroll.documentView.frame) <= NSHeight(scroll.frame));
        [controller updateBootMailbox:@{}];
        [restore performClick:nil];
        assert(recorder.calls == 1 && recorder.limit == 80 && !recorder.manual);
        NSSegmentedControl *detail = [controller valueForKey:@"segPowerModeDetail"];
        NSSegmentedControl *refresh = [controller valueForKey:@"segRefresh"];
        NSButton *restoreDetail = [controller valueForKey:@"restoreChargeDetail"];
        assert(!restoreDetail.hidden && [restoreDetail.title isEqual:restore.title]);
        controller.selectedTab = PianoPopoverTabPower;
        [restoreDetail performClick:nil];
        assert(recorder.calls == 2 && recorder.limit == 80 && !recorder.manual);

        // Charge feedback must not disable interval changes or lose the selected interval.
        const ChargeIntent intents[] = {
            {.limit = 80, .pending = true}, {.error = 42}, {.timedOut = true}, {0}
        };
        NSArray *feedback = @[hant ? @"正在請求" : zh ? @"正在请求" : @"Requesting", @"0x2a",
                              hant ? @"請求未確認" : zh ? @"请求未确认" : @"Unconfirmed", hant ? @"驅動程式設定" : zh ? @"驱动设置" : @"Driver setting"];
        const double intervals[] = {1, 2, 5, 10};
        p.manualBypass = false;
        p.chargeLimitPct = 85;
        for (NSInteger i = 0; i < 4; ++i) {
            controller.chargeIntent = intents[i];
            showSample(controller, p, YES);
            checkChargeCaption(controller, i != 3, feedback[i]);
            assert([driver.stringValue containsString:@"85%"]);
            assert([[controller valueForKeyPath:@"modeLabelDetail.stringValue"] isEqual:driver.stringValue]);
            assert(restore.hidden == intents[i].pending && restoreDetail.hidden == restore.hidden);
            controller.customizeMode = YES;
            assert(refresh.enabled);
            refresh.selectedSegment = i;
            assert([refresh sendAction:refresh.action to:refresh.target]);
            assert(recorder.interval == intervals[i]);
            controller.customizeMode = NO;
            assert(refresh.selectedSegment == i && recorder.calls == 2);
            for (NSSegmentedControl *charge in @[mode, detail])
                assert(charge.enabled && charge.selectedSegment == 1);
        }
        p.chargeLimitPct = 80;
        showSample(controller, p, YES);
        assert(restore.hidden && restoreDetail.hidden && mode.selectedSegment == 0 && detail.selectedSegment == 0);
        const unsigned limits[] = {80, 85, 0, 0};
        NSArray *labels = @[@"80%", @"85%", @"100%", zh ? @"旁路" : @"Bypass"];
        for (NSSegmentedControl *control in @[mode, detail]) {
            controller.selectedTab = control == mode ? PianoPopoverTabOverview : PianoPopoverTabPower;
            for (NSInteger i = 0; i < 4; ++i) {
                assert([[control labelForSegment:i] isEqual:labels[i]]);
                unsigned calls = recorder.calls;
                control.selectedSegment = i;
                assert([control sendAction:control.action to:control.target]);
                assert(recorder.calls == calls + 1 && recorder.limit == limits[i] && recorder.manual == (i == 3));
                assert(mode.selectedSegment == i && detail.selectedSegment == i);
                p.chargeLimitPct = limits[i];
                p.manualBypass = i == 3;
                showSample(controller, p, YES);
                assert(mode.selectedSegment == i && detail.selectedSegment == i);
                checkChargeCaption(controller, NO, labels[i]);
                assert(restore.hidden == (i == 0) && restoreDetail.hidden == restore.hidden);
                assert([[controller valueForKeyPath:@"modeLabelDetail.stringValue"] isEqual:driver.stringValue]);
            }
        }
        p.manualBypass = false;
        p.chargeLimitPct = 100;
        showSample(controller, p, YES);
        checkChargeCaption(controller, NO, @"100%");
        controller.savedCharge = (ChargeSetting){0};
        showSample(controller, p, YES);
        NSView *adc = [controller valueForKey:@"pumpLabel"];
        NSView *history = [controller valueForKey:@"pumpHistory"];
        NSView *telemetry = [controller valueForKey:@"powerDetailGroup"];
        CGFloat idle = controller.preferredContentSize.height;
        assert(idle >= 350 && idle <= 430 && adc.hidden && history.hidden);
        PianoPowerSample pump = p;
        pump.pumpKnown = pump.pumpEnabled = pump.pumpPresent = pump.pumpSwitching = true;
        strcpy(pump.pumpState, "cc");
        pump.adcValid = true;
        pump.pumpVbusMv = 9000;
        pump.pumpIbusMa = 2000;
        pump.faults = 1;
        strcpy(pump.exitReason, "fault");
        showSample(controller, pump, YES);
        assert(!adc.hidden && !history.hidden && controller.preferredContentSize.height == idle + 40);
        assert([[controller valueForKeyPath:@"pumpLabel.stringValue"] containsString:@"18.0 W"]);
        assert([[controller valueForKeyPath:@"pumpHistory.stringValue"] containsString:@"fault"]);
        assert(NSMaxY(adc.superview.frame) <= NSMinY(history.superview.frame));
        assert(NSMaxY(history.superview.frame) <= NSHeight(telemetry.frame));
        CGFloat adcY = NSMinY(adc.superview.frame);
        pump.adcValid = false;
        showSample(controller, pump, YES);
        assert(adc.hidden && !history.hidden && NSMinY(history.superview.frame) == adcY);
        assert(controller.preferredContentSize.height == idle + 20);
        showSample(controller, p, YES);
        assert(adc.hidden && history.hidden && controller.preferredContentSize.height == idle);
        controller.selectedTab = PianoPopoverTabOverview;
        p.chargeLimitPct = 75;
        p.telemetry.batteryKnown = p.policyKnown = p.supervised = p.bypassActive = p.chargingKnown = true;
        p.telemetry.batteryMw = -4;
        strcpy(p.state, "bypass");
        strcpy(p.bypassReason, "limit");
        showSample(controller, p, YES);
        NSTextField *subtitle = [controller valueForKey:@"powerTimeLabel"];
        assert([subtitle.stringValue containsString:@"75%"]);
        assert([[[controller valueForKey:@"flowBattery"] stringValue] containsString:@"-4 mW"]);
        p.bypassFailed = true;
        showSample(controller, p, YES);
        assert([subtitle.stringValue containsString:(hant ? @"旁路失敗" : zh ? @"旁路失败" : @"Bypass failed")]);
        assert([[[controller valueForKey:@"flowBattery"] stringValue] containsString:@"-4 mW"]);
        assert(recorder.calls == 10);
        NSView *used = [controller valueForKey:@"memUsedLabel"];
        NSView *dot = [controller valueForKey:@"memPressureDot"];
        assert([[dot valueForKey:@"dotColor"] isEqual:NSColor.systemRedColor]);
        assert(NSMaxY(dot.frame) < NSMinY(used.frame));
        assert([[[controller valueForKey:@"cpuKvPrimeVal"] stringValue] hasPrefix:@"--"]);
        assert([[[controller valueForKey:@"cpuKvPerfVal"] stringValue] hasPrefix:@"1.80 / --"]);
        assert([[[controller valueForKey:@"powerStateLabel"] stringValue] containsString:@"0%"]);
        showSample(controller, (PianoPowerSample){0}, NO);
        checkChargeCaption(controller, YES, zh ? @"不可用" : @"Unavailable");
        assert(!mode.enabled && mode.selectedSegment == -1);
        assert(!detail.enabled && detail.selectedSegment == -1);
        assert(restore.hidden && restoreDetail.hidden);
        controller.customizeMode = YES;
        assert(refresh.enabled && refresh.selectedSegment == 3);
        refresh.selectedSegment = 1;
        assert([refresh sendAction:refresh.action to:refresh.target]);
        controller.customizeMode = NO;
        assert(recorder.interval == 2 && recorder.calls == 10 && !detail.enabled && !mode.enabled);
        assert([[[controller valueForKey:@"hwKvUfsVal"] stringValue] isEqual:@"0%"]);
        assert([[controller valueForKeyPath:@"memBarView.primaryFraction"] doubleValue] == 0);
        assert([[controller valueForKeyPath:@"powerBadgePill.hidden"] boolValue]);
        assert(![[[controller valueForKey:@"powerStateLabel"] stringValue] containsString:@"0%"]);
    }
    return 0;
}
