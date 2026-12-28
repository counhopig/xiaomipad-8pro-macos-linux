// SPDX-License-Identifier: BSD-2-Clause-Patent
// Retina offscreen CGImage renderer for the PianoStatus menu bar item
// (single-line SF Symbol metrics plus optional dual-row network throughput mode).
#import "MenuBarRenderer.h"
#import "PowerDisplayModel.h"
#include <math.h>

static const CGFloat kBarHeight       = 22.0;
static const CGFloat kOuterMarginX    = 4.0;
static const CGFloat kItemGapX        = 11.0;
static const CGFloat kIconTextGapX    = 4.0;
static const CGFloat kNetIconTextGapX = 3.0;
static const CGFloat kNetDualColWidth = 72.0;

static NSString *formatBarPowerString(StatusPowerDisplay d) {
    if (d.source == StatusPowerUnknown) return @"--";
    if (d.source == StatusPowerNet) {
        return [NSString stringWithFormat:NSLocalizedString(@"bar.power.net", nil), d.watts];
    }
    // At 99.95 W the tenths display would round up to "100.0 W".
    return [NSString stringWithFormat:d.watts < 99.95 ? @"%.1f W" : @"%.0f W", d.watts];
}

static NSImage *makeBarSymbol(NSString *name, CGFloat ptSize, NSFontWeight weight, NSImageSymbolScale scale) {
    NSImageSymbolConfiguration *cfg =
        [NSImageSymbolConfiguration configurationWithPointSize:ptSize weight:weight scale:scale];
    NSImage *img = [[NSImage imageWithSystemSymbolName:name accessibilityDescription:nil]
                    imageWithSymbolConfiguration:cfg];
    img.template = YES;
    return img;
}

@implementation PianoMenuBarRenderer {
    NSFont *_barFont;
    NSFont *_netDualFont;
    NSImage *_cpuIcon;
    NSImage *_memIcon;
    NSImage *_netDownIcon;
    NSImage *_netUpIcon;
    NSImage *_batteryIcon;
    NSImage *_boltIcon;
    NSImage *_boltFillIcon;
    NSImage *_fallbackGaugeIcon;
}

- (instancetype)init {
    self = [super init];
    if (!self) return nil;

    CGFloat barSize = [NSFont menuBarFontOfSize:0].pointSize;
    if (barSize <= 0.0) barSize = 13.0;
    _barFont = [NSFont monospacedDigitSystemFontOfSize:barSize weight:NSFontWeightRegular];
    _netDualFont = [NSFont monospacedDigitSystemFontOfSize:8.5 weight:NSFontWeightSemibold];

    _cpuIcon = makeBarSymbol(@"cpu", barSize, NSFontWeightRegular, NSImageSymbolScaleMedium);
    _memIcon = makeBarSymbol(@"square.stack.3d.up", barSize, NSFontWeightRegular, NSImageSymbolScaleMedium);
    _netDownIcon = makeBarSymbol(@"arrow.down", barSize - 1.5, NSFontWeightSemibold, NSImageSymbolScaleSmall);
    _netUpIcon = makeBarSymbol(@"arrow.up", barSize - 1.5, NSFontWeightSemibold, NSImageSymbolScaleSmall);
    _batteryIcon = makeBarSymbol(@"minus.circle", barSize, NSFontWeightRegular, NSImageSymbolScaleMedium);
    _boltIcon = makeBarSymbol(@"bolt", barSize, NSFontWeightRegular, NSImageSymbolScaleMedium);
    _boltFillIcon = makeBarSymbol(@"bolt.fill", barSize, NSFontWeightMedium, NSImageSymbolScaleMedium);
    _fallbackGaugeIcon = makeBarSymbol(@"gauge.with.dots.needle.33percent",
                                       barSize, NSFontWeightRegular, NSImageSymbolScaleMedium);
    return self;
}

- (BOOL)shouldShowPowerForPrefs:(PianoStatusPrefs)prefs power:(PianoPowerSample)power {
    return prefs.showPower && (prefs.showPowerOnBattery ||
        (power.valid && (power.warn || power.critical || (power.sourceKnown && power.online))));
}

- (NSString *)accessibilityValueForPrefs:(PianoStatusPrefs)prefs cpu:(PianoCpuSample)cpu
                                  memory:(PianoMemSample)mem network:(PianoNetSample)net power:(PianoPowerSample)power {
    NSMutableArray *values = [NSMutableArray array];
    if (prefs.showCpu && cpu.valid) [values addObject:[NSString stringWithFormat:@"CPU %.0f%%", cpu.totalPercent]];
    if (prefs.showMemory && mem.valid)
        [values addObject:[NSString stringWithFormat:@"%@ %.0f%%", NSLocalizedString(@"panel.mem.title", nil), mem.usedPercent]];
    if (prefs.showBarNetwork && net.valid) {
        char rx[32], tx[32];
        [values addObject:[NSString stringWithFormat:@"%@ ↓ %s ↑ %s", NSLocalizedString(@"panel.net.title", nil),
                           piano_format_net_rate(net.rxBytesPerSec, rx, sizeof(rx)),
                           piano_format_net_rate(net.txBytesPerSec, tx, sizeof(tx))]];
    }
    if ([self shouldShowPowerForPrefs:prefs power:power]) {
        PowerDisplayModel d = status_resolve(&power);
        if (power.valid && (power.warn || power.critical))
            [values addObject:NSLocalizedString(power.critical ? @"power.critical" : @"power.low", nil)];
        NSString *kind = !power.valid || !power.sourceKnown ? NSLocalizedString(@"panel.power.unknown", nil)
            : d.reserve ? NSLocalizedString(@"power.reserve", nil)
            : d.battery == BatteryDraining ? NSLocalizedString(@"power.draining", nil)
            : d.battery == BatteryBypass ? NSLocalizedString(@"panel.power.bypass", nil)
            : power.online ? NSLocalizedString(@"panel.power.external", nil) : NSLocalizedString(@"panel.power.battery", nil);
        [values addObject:[NSString stringWithFormat:@"%@ %@", kind, formatBarPowerString(d.measured)]];
    }
    return [values componentsJoinedByString:@", "];
}

- (NSString *)signatureForPrefs:(PianoStatusPrefs)prefs
                            cpu:(PianoCpuSample)cpu
                         memory:(PianoMemSample)mem
                        network:(PianoNetSample)net
                          power:(PianoPowerSample)power {
    char rxBuf[24] = "--";
    char txBuf[24] = "--";
    BOOL txDominant = NO;
    if (prefs.showBarNetwork && net.valid) {
        piano_format_net_rate(net.rxBytesPerSec, rxBuf, sizeof(rxBuf));
        piano_format_net_rate(net.txBytesPerSec, txBuf, sizeof(txBuf));
        txDominant = (net.txBytesPerSec > net.rxBytesPerSec && net.txBytesPerSec >= 1024ULL);
    }
    int cpuPct = (prefs.showCpu && cpu.valid) ? (int)llround(piano_clamp_percent(cpu.totalPercent)) : -1;
    int memPct = (prefs.showMemory && mem.valid) ? (int)llround(piano_clamp_percent(mem.usedPercent)) : -1;
    BOOL showPwr = [self shouldShowPowerForPrefs:prefs power:power];
    PowerDisplayModel d = status_resolve(&power);
    NSString *pwrVal = showPwr ? formatBarPowerString(d.measured) : @"";

    return [NSString stringWithFormat:@"ND%d|C%d:%d|M%d:%d|N%d:%d:%s:%s|P%d:%d:%d:%d:%d:%d:%@",
            prefs.barNetDualStacked ? 1 : 0,
            prefs.showCpu ? 1 : 0, cpuPct,
            prefs.showMemory ? 1 : 0, memPct,
            prefs.showBarNetwork ? 1 : 0, txDominant ? 1 : 0, rxBuf, txBuf,
            showPwr ? 1 : 0, d.glyph, d.battery, d.reserve, power.warn, power.critical, pwrVal];
}

static void drawTintedIcon(CGContextRef cgCtx, NSImage *icon, CGRect rect, CGColorRef fgColor) {
    CGContextSaveGState(cgCtx);
    CGContextBeginTransparencyLayerWithRect(cgCtx, rect, NULL);
    [icon drawInRect:NSRectFromCGRect(rect)
            fromRect:NSZeroRect
           operation:NSCompositingOperationSourceOver
            fraction:1.0
      respectFlipped:YES
               hints:nil];
    CGContextSetBlendMode(cgCtx, kCGBlendModeSourceIn);
    CGContextSetFillColorWithColor(cgCtx, fgColor);
    CGContextFillRect(cgCtx, rect);
    CGContextEndTransparencyLayer(cgCtx);
    CGContextRestoreGState(cgCtx);
}

static CGImageRef _Nullable createOffscreenBarImage(
    CGFloat width, CGFloat height, CGFloat scale, NSAppearance *_Nullable appearance,
    void (^drawBlock)(CGContextRef cgCtx, NSColor *fgColor)) {
    if (!isfinite(width) || !isfinite(height) || !isfinite(scale) ||
        width <= 0.0 || height <= 0.0 || scale < 1.0) return NULL;
    size_t pxW = (size_t)llround(width * scale);
    size_t pxH = (size_t)llround(height * scale);
    if (pxW == 0 || pxH == 0) return NULL;

    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) return NULL;
    CGContextRef cgCtx = CGBitmapContextCreate(
        NULL, pxW, pxH, 8, 0, cs,
        (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGColorSpaceRelease(cs);
    if (!cgCtx) return NULL;

    // Match AppKit flipped:YES coordinates (origin at top-left in points).
    CGContextTranslateCTM(cgCtx, 0.0, (CGFloat)pxH);
    CGContextScaleCTM(cgCtx, scale, -scale);

    NSGraphicsContext *gc = [NSGraphicsContext graphicsContextWithCGContext:cgCtx flipped:YES];
    if (!gc) { CGContextRelease(cgCtx); return NULL; }
    NSGraphicsContext *prevGC = [NSGraphicsContext currentContext];
    [NSGraphicsContext setCurrentContext:gc];

    NSAppearance *effective = appearance ?: [NSAppearance currentDrawingAppearance];
    [effective performAsCurrentDrawingAppearance:^{ drawBlock(cgCtx, [NSColor labelColor]); }];

    [NSGraphicsContext setCurrentContext:prevGC];
    CGImageRef image = CGBitmapContextCreateImage(cgCtx);
    CGContextRelease(cgCtx);
    return image;
}

- (nullable CGImageRef)createBarCGImageForPrefs:(PianoStatusPrefs)prefs
                                            cpu:(PianoCpuSample)cpu
                                         memory:(PianoMemSample)mem
                                        network:(PianoNetSample)net
                                          power:(PianoPowerSample)power
                                     appearance:(nullable NSAppearance *)appearance
                                          scale:(CGFloat)scale
                                       outWidth:(CGFloat *)outWidth {
    BOOL showPowerNow = [self shouldShowPowerForPrefs:prefs power:power];
    BOOL anyItem = prefs.showCpu || prefs.showMemory || prefs.showBarNetwork || showPowerNow;
    if (!anyItem) {
        if (_fallbackGaugeIcon) {
            NSSize isz = _fallbackGaugeIcon.size;
            CGFloat totalWidth = ceil(isz.width) + 2.0 * kOuterMarginX;
            if (outWidth) *outWidth = totalWidth;
            NSImage *icon = _fallbackGaugeIcon;
            return createOffscreenBarImage(totalWidth, kBarHeight, scale, appearance,
                                           ^(CGContextRef cgCtx, NSColor *fgColor) {
                CGFloat ix = (totalWidth - isz.width) * 0.5;
                CGFloat iy = (kBarHeight - isz.height) * 0.5;
                drawTintedIcon(cgCtx, icon, CGRectMake(ix, iy, isz.width, isz.height), fgColor.CGColor);
            });
        }
        CGFloat totalWidth = 18.0;
        if (outWidth) *outWidth = totalWidth;
        return createOffscreenBarImage(totalWidth, kBarHeight, scale, appearance,
                                       ^(CGContextRef cgCtx, NSColor *fgColor) {
            (void)cgCtx;
            NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(5.0, 7.0, 8.0, 8.0)];
            [fgColor setFill];
            [p fill];
        });
    }

    char rxBuf[24] = "--";
    char txBuf[24] = "--";
    BOOL txDominant = NO;
    if (net.valid) {
        piano_format_net_rate(net.rxBytesPerSec, rxBuf, sizeof(rxBuf));
        piano_format_net_rate(net.txBytesPerSec, txBuf, sizeof(txBuf));
        txDominant = (net.txBytesPerSec > net.rxBytesPerSec && net.txBytesPerSec >= 1024ULL);
    }
    NSString *rxText = [NSString stringWithUTF8String:rxBuf];
    NSString *txText = [NSString stringWithUTF8String:txBuf];
    NSString *singleNetText = txDominant ? txText : rxText;
    NSImage *netIcon = txDominant ? _netUpIcon : _netDownIcon;

    NSString *cpuStr = cpu.valid
        ? [NSString stringWithFormat:@"%d%%", (int)llround(piano_clamp_percent(cpu.totalPercent))]
        : @"--";
    NSString *memStr = mem.valid
        ? [NSString stringWithFormat:@"%d%%", (int)llround(piano_clamp_percent(mem.usedPercent))]
        : @"--";
    PowerDisplayModel d = status_resolve(&power);
    NSString *pwrStr = formatBarPowerString(d.measured);
    NSImage *pwrIcon = d.glyph == GlyphFast ? _boltFillIcon : d.glyph == GlyphExternal ? _boltIcon :
        d.glyph == GlyphBattery ? _batteryIcon : _fallbackGaugeIcon;

    NSDictionary<NSAttributedStringKey, id> *valAttrs = @{
        NSFontAttributeName: _barFont,
    };
    // Half a KiB/s rounds down to the idle bucket below 512 B/s.
    BOOL rxIdle = net.valid && net.rxBytesPerSec < 512;
    BOOL txIdle = net.valid && net.txBytesPerSec < 512;

    // Only the status item length uses reserved widths. Draw at the actual sizes below.
    CGFloat cpuIconW = _cpuIcon ? ceil(_cpuIcon.size.width) : 0.0;
    CGFloat cpuValW = MAX(ceil([cpuStr sizeWithAttributes:valAttrs].width),
                          ceil([@"99%" sizeWithAttributes:valAttrs].width));
    CGFloat cpuSlotW = cpuIconW + (cpuIconW > 0.0 ? kIconTextGapX : 0.0) + cpuValW;

    CGFloat memIconW = _memIcon ? ceil(_memIcon.size.width) : 0.0;
    CGFloat memValW = MAX(ceil([memStr sizeWithAttributes:valAttrs].width),
                          ceil([@"99%" sizeWithAttributes:valAttrs].width));
    CGFloat memSlotW = memIconW + (memIconW > 0.0 ? kIconTextGapX : 0.0) + memValW;

    CGFloat netIconW = ceil(MAX(_netDownIcon.size.width, _netUpIcon.size.width));
    CGFloat netMinW = MAX([@"999 KiB/s" sizeWithAttributes:valAttrs].width,
                          [@"0.0 MiB/s" sizeWithAttributes:valAttrs].width);
    CGFloat netSingleW = netIconW + (netIconW > 0.0 ? kNetIconTextGapX : 0.0) +
                         ceil(MAX([singleNetText sizeWithAttributes:valAttrs].width, netMinW));
    CGFloat netSlotW = prefs.barNetDualStacked ? kNetDualColWidth : netSingleW;

    CGFloat pwrIconW = ceil(d.glyph == GlyphUnknown ? pwrIcon.size.width :
                            MAX(MAX(_boltIcon.size.width, _boltFillIcon.size.width), _batteryIcon.size.width));
    // Only signed net readings need the localized label and two-pack limit (PowerTelemetry.h).
    NSString *pwrSample = d.measured.source == StatusPowerNet
        ? [NSString stringWithFormat:NSLocalizedString(@"bar.power.net", nil), -160.0] : @"99.9 W";
    CGFloat pwrValW = MAX(ceil([pwrStr sizeWithAttributes:valAttrs].width),
                          ceil([pwrSample sizeWithAttributes:valAttrs].width));
    CGFloat pwrSlotW = pwrIconW + (pwrIconW > 0.0 ? kIconTextGapX : 0.0) + pwrValW;

    CGFloat totalX = kOuterMarginX;
    unsigned cols = 0;
    if (prefs.showCpu)        { totalX += cpuSlotW; ++cols; }
    if (prefs.showMemory)     { if (cols++) totalX += kItemGapX; totalX += memSlotW; }
    if (prefs.showBarNetwork) { if (cols++) totalX += kItemGapX; totalX += netSlotW; }
    if (showPowerNow)         { if (cols++) totalX += kItemGapX; totalX += pwrSlotW; }
    CGFloat totalWidth = ceil(totalX + kOuterMarginX);
    if (outWidth) *outWidth = totalWidth;

    CGFloat lineH = [@"99%" sizeWithAttributes:valAttrs].height;
    CGFloat textY = (kBarHeight - lineH) * 0.5;

    NSImage *cpuImg = _cpuIcon;
    NSImage *memImg = _memIcon;
    NSFont *barFont = _barFont;
    NSFont *netDualFont = _netDualFont;

    return createOffscreenBarImage(totalWidth, kBarHeight, scale, appearance,
                                   ^(CGContextRef cgCtx, NSColor *fgColor) {
        CGColorRef fgCG = fgColor.CGColor;
        NSDictionary<NSAttributedStringKey, id> *drawAttrs =
            @{ NSFontAttributeName: barFont, NSForegroundColorAttributeName: fgColor };
        NSDictionary<NSAttributedStringKey, id> *netDualAttrs =
            @{ NSFontAttributeName: netDualFont, NSForegroundColorAttributeName: fgColor };
        NSDictionary<NSAttributedStringKey, id> *netDualIdleAttrs = @{
            NSFontAttributeName: netDualFont,
            NSForegroundColorAttributeName: [fgColor colorWithAlphaComponent:CGColorGetAlpha(fgCG) * 0.65],
        };

        // Pack from the right so all unused reserve stays before the first item.
        CGFloat (^drawIconText)(CGFloat, NSImage *, CGFloat, NSString *) =
            ^CGFloat(CGFloat right, NSImage *icon, CGFloat gap, NSString *val) {
                CGFloat textOffset = icon ? icon.size.width + gap : 0.0;
                CGFloat contentWidth = textOffset + [val sizeWithAttributes:drawAttrs].width;
                CGFloat slotX = right - contentWidth;
                if (icon) {
                    NSSize isz = icon.size;
                    CGFloat iy = (kBarHeight - isz.height) * 0.5;
                    drawTintedIcon(cgCtx, icon, CGRectMake(slotX, iy, isz.width, isz.height), fgCG);
                }
                [val drawAtPoint:NSMakePoint(slotX + textOffset, textY) withAttributes:drawAttrs];
                return slotX - kItemGapX;
            };

        CGFloat rightEdge = totalWidth - kOuterMarginX;
        if (showPowerNow) rightEdge = drawIconText(rightEdge, pwrIcon, kIconTextGapX, pwrStr);
        if (prefs.showBarNetwork) {
            if (prefs.barNetDualStacked) {
                NSString *upLine = [NSString stringWithFormat:@"↑ %@", txText];
                NSString *dnLine = [NSString stringWithFormat:@"↓ %@", rxText];
                NSDictionary<NSAttributedStringKey, id> *upAttr = txIdle ? netDualIdleAttrs : netDualAttrs;
                NSDictionary<NSAttributedStringKey, id> *dnAttr = rxIdle ? netDualIdleAttrs : netDualAttrs;
                NSSize upSz = [upLine sizeWithAttributes:upAttr];
                NSSize dnSz = [dnLine sizeWithAttributes:dnAttr];
                [upLine drawAtPoint:NSMakePoint(rightEdge - upSz.width, 1.0) withAttributes:upAttr];
                [dnLine drawAtPoint:NSMakePoint(rightEdge - dnSz.width, 11.0) withAttributes:dnAttr];
                rightEdge -= kNetDualColWidth + kItemGapX;
            } else {
                rightEdge = drawIconText(rightEdge, netIcon, kNetIconTextGapX, singleNetText);
            }
        }
        if (prefs.showMemory) rightEdge = drawIconText(rightEdge, memImg, kIconTextGapX, memStr);
        if (prefs.showCpu) drawIconText(rightEdge, cpuImg, kIconTextGapX, cpuStr);
    });
}

@end
