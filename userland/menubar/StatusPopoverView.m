// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple Control Center–style Bento popover implementation for PianoStatus.
#import "StatusPopoverView.h"
#import "PowerDisplayModel.h"
#import "../osk/OskMessages.h"
#import <QuartzCore/QuartzCore.h>
#include <CoreGraphics/CoreGraphics.h>
#import <IOKit/IOKitLib.h>
#include "FingerprintAvailability.h"
#include <sys/sysctl.h>
#include <errno.h>
#include <math.h>
#include <string.h>

#ifndef PIANO_DEVICE_NAME
#define PIANO_DEVICE_NAME "Xiaomi Pad 8 Pro"
#endif

static NSString *LPop(NSString *key) {
    return NSLocalizedString(key, nil);
}

static int fingerprintHelper(void) {
    NSString *path = @PIANO_FP_STORAGE_BASE "bin/piano-fp-cli";
    struct stat cli;
    if (lstat(path.fileSystemRepresentation, &cli)) return errno == ENOENT ? -1 : FP_FAILED;
    return fingerprintHelperSafe(&cli) ? FP_SUCCESS : FP_FAILED;
}

static NSString *fingerprintStatus(void) {
    size_t size = 0;
    NSMutableData *args = nil;
    if (!sysctlbyname("kern.bootargs", NULL, &size, NULL, 0)) {
        args = [NSMutableData dataWithLength:size + 1];
        if (sysctlbyname("kern.bootargs", args.mutableBytes, &size, NULL, 0)) args = nil;
    }
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(PIANO_FP_SERVICE));
    id abi = nil;
    if (service) {
        abi = CFBridgingRelease(IORegistryEntryCreateCFProperty(service, CFSTR("PianoFingerprintABI"), NULL, 0));
        IOObjectRelease(service);
    }
    BOOL compatible = [abi isEqual:@(PIANO_FP_ABI_VERSION)];
    switch (fingerprintAvailability(args.bytes, service != 0, compatible ? PIANO_FP_ABI_VERSION : 0,
                                    fingerprintHelper)) {
        case FingerprintDisabled: return LPop(@"fp.disabled");
        case FingerprintNoDriver: return LPop(@"fp.driver");
        case FingerprintABI: return LPop(@"fp.abi");
        case FingerprintNoHelper: return LPop(@"fp.helper");
        case FingerprintUnreachable: return LPop(@"fp.unreachable");
        case FingerprintDenied: return LPop(@"fp.denied");
        case FingerprintError: return LPop(@"fp.error");
        case FingerprintReachable: return nil;
    }
}

static const CGFloat kPopoverWidth = 356.0;
static const CGFloat kPadX         = 12.0;
static const CGFloat kInnerWidth   = 332.0;
static const CGFloat kTileWidth    = 161.0;
static const CGFloat kTileGap      = 10.0;
static const CGFloat kCardRadius   = 16.0;

static BOOL isDarkAppearance(NSAppearance *appearance) {
    NSAppearanceName match = [appearance bestMatchFromAppearancesWithNames:@[
        NSAppearanceNameAqua,
        NSAppearanceNameDarkAqua,
    ]];
    return [match isEqualToString:NSAppearanceNameDarkAqua];
}

static NSColor *bentoAccentForegroundColor(void) {
    return [NSColor colorWithName:nil dynamicProvider:^NSColor *(NSAppearance *appearance) {
        if (!isDarkAppearance(appearance)) return [NSColor controlAccentColor];
        __block NSColor *accent;
        [appearance performAsCurrentDrawingAppearance:^{
            accent = [[NSColor controlAccentColor] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
        }];
        return [accent blendedColorWithFraction:0.40 ofColor:NSColor.whiteColor]
            ?: [NSColor colorWithSRGBRed:0.42 green:0.74 blue:1.0 alpha:1.0];
    }];
}

static NSColor *bentoCardFillColor(BOOL hovered) {
    NSAppearance *app = [NSAppearance currentDrawingAppearance] ?: [NSApp effectiveAppearance];
    BOOL dark = isDarkAppearance(app);
    if (dark) {
        return [NSColor colorWithWhite:1.0 alpha:(hovered ? 0.12 : 0.085)];
    }
    return [NSColor colorWithWhite:1.0 alpha:(hovered ? 0.84 : 0.68)];
}

static NSColor *bentoHairlineColor(void) {
    return isDarkAppearance(NSAppearance.currentDrawingAppearance)
        ? [NSColor colorWithWhite:1 alpha:0.12] : [NSColor colorWithWhite:0 alpha:0.08];
}

static NSColor *subtleTrackColor(void) {
    NSAppearance *app = [NSAppearance currentDrawingAppearance] ?: [NSApp effectiveAppearance];
    return isDarkAppearance(app)
        ? [NSColor colorWithWhite:1.0 alpha:0.09]
        : [NSColor colorWithWhite:0.0 alpha:0.075];
}

static NSString *formatBytesCompact(uint64_t bytes) {
    static const double kKiB = 1024.0;
    static const double kMiB = 1024.0 * 1024.0;
    static const double kGiB = 1024.0 * 1024.0 * 1024.0;
    if (bytes == 0) return @"0 MiB";
    if ((double)bytes >= kGiB) {
        double gb = (double)bytes / kGiB;
        return gb >= 100.0
            ? [NSString stringWithFormat:@"%.0f GiB", gb]
            : [NSString stringWithFormat:@"%.1f GiB", gb];
    }
    if ((double)bytes >= kMiB) {
        double mb = (double)bytes / kMiB;
        return mb >= 10.0
            ? [NSString stringWithFormat:@"%.0f MiB", mb]
            : [NSString stringWithFormat:@"%.1f MiB", mb];
    }
    if ((double)bytes >= kKiB) {
        return [NSString stringWithFormat:@"%.0f KiB", (double)bytes / kKiB];
    }
    return [NSString stringWithFormat:@"%llu B", (unsigned long long)bytes];
}

static NSString *formatGiBValue(uint64_t bytes) {
    double gb = (double)bytes / (1024.0 * 1024.0 * 1024.0);
    return [NSString stringWithFormat:@"%.1f", gb];
}

static NSString *formatTimeRemaining(unsigned minutes, BOOL toFull) {
    if (minutes == 0 || minutes >= 65535) return nil;
    unsigned h = minutes / 60;
    unsigned m = minutes % 60;
    if (h == 0) {
        return [NSString stringWithFormat:LPop(toFull ? @"power.timeToFullMin" : @"power.timeToEmptyMin"), m];
    }
    if (m == 0) {
        return [NSString stringWithFormat:LPop(toFull ? @"power.timeToFullHrExact" : @"power.timeToEmptyHrExact"), h];
    }
    return [NSString stringWithFormat:LPop(toFull ? @"power.timeToFullHr" : @"power.timeToEmptyHr"), h, m];
}

static NSString *localizedThermalLabel(NSProcessInfoThermalState state) {
    switch (state) {
        case NSProcessInfoThermalStateNominal:  return LPop(@"thermal.nominal");
        case NSProcessInfoThermalStateFair:     return LPop(@"thermal.fair");
        case NSProcessInfoThermalStateSerious:  return LPop(@"thermal.serious");
        case NSProcessInfoThermalStateCritical: return LPop(@"thermal.critical");
    }
    return LPop(@"thermal.nominal");
}

static NSColor *thermalDotColor(NSProcessInfoThermalState state) {
    switch (state) {
        case NSProcessInfoThermalStateNominal:  return [NSColor systemGreenColor];
        case NSProcessInfoThermalStateFair:     return [NSColor systemYellowColor];
        case NSProcessInfoThermalStateSerious:  return [NSColor systemOrangeColor];
        case NSProcessInfoThermalStateCritical: return [NSColor systemRedColor];
    }
    return [NSColor systemGreenColor];
}

static NSString *localizedPressureShort(int level) {
    if (level >= 4) return LPop(@"mem.pressure.critical");
    if (level >= 2) return LPop(@"mem.pressure.warn");
    return LPop(@"mem.pressure.normal");
}

static NSColor *pressureColorForLevel(int level) {
    if (level >= 4) return [NSColor systemRedColor];
    if (level >= 2) return [NSColor systemOrangeColor];
    return [NSColor systemGreenColor];
}

static NSString *localizedBootTargetName(NSString *target) {
    NSString *lower = target.lowercaseString;
    if ([lower isEqualToString:@"android"]) return LPop(@"switch.target.android");
    if ([lower isEqualToString:@"fastboot"] || [lower isEqualToString:@"bootloader"]) return LPop(@"switch.target.fastboot");
    if ([lower isEqualToString:@"macos"]) return LPop(@"switch.target.macos");
    if ([lower isEqualToString:@"menu"]) return LPop(@"switch.target.menu");
    return target;
}

static NSString *frequency(uint32_t khz) {
    return khz ? [NSString stringWithFormat:@"%.2f", khz / 1000000.0] : @"--";
}

static NSString *clusterLabel(PianoClusterInfo c) {
    return [NSString stringWithFormat:@"%@ / %@ GHz", frequency(c.currentKhz), frequency(c.ceilingKhz)];
}

static NSTextField *makeLabel(NSFont *font, NSColor *color, NSTextAlignment align) {
    NSTextField *lbl = [NSTextField labelWithString:@""];
    lbl.font = font;
    lbl.textColor = color;
    lbl.alignment = align;
    lbl.lineBreakMode = NSLineBreakByTruncatingTail;
    return lbl;
}

static NSString *formatPacketCount(uint64_t n) {
    static NSNumberFormatter *sFmt = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        sFmt = [[NSNumberFormatter alloc] init];
        sFmt.numberStyle = NSNumberFormatterDecimalStyle;
        sFmt.usesGroupingSeparator = YES;
    });
    return [sFmt stringFromNumber:@(n)] ?: [NSString stringWithFormat:@"%llu", (unsigned long long)n];
}

static NSTextField *addLabel(NSView *parent, NSRect frame, NSString *title, NSFont *font,
                             NSColor *color, NSTextAlignment alignment) {
    NSTextField *label = makeLabel(font, color, alignment);
    label.stringValue = title;
    label.frame = frame;
    [parent addSubview:label];
    return label;
}

static NSImageView *makeSymbolView(NSString *symbolName, CGFloat ptSize, NSFontWeight weight, NSColor *tint) {
    NSImageSymbolConfiguration *cfg = [NSImageSymbolConfiguration configurationWithPointSize:ptSize weight:weight];
    NSImage *img = [[NSImage imageWithSystemSymbolName:symbolName accessibilityDescription:nil]
                    imageWithSymbolConfiguration:cfg];
    img.template = YES;
    NSImageView *iv = [[NSImageView alloc] initWithFrame:NSZeroRect];
    iv.image = img;
    iv.imageScaling = NSImageScaleProportionallyDown;
    iv.contentTintColor = tint;
    return iv;
}

#pragma mark - Flipped Layout Container

@interface PianoFlippedView : NSView
@end

@implementation PianoFlippedView
- (BOOL)isFlipped { return YES; }
@end

// Tint the active material once beneath all content, including the scrolling fallback.
@interface PianoGlassBackingView : PianoFlippedView
@end

@implementation PianoGlassBackingView
- (NSColor *)scrimColor {
    return isDarkAppearance(self.effectiveAppearance)
        ? [NSColor colorWithSRGBRed:24/255.0 green:28/255.0 blue:36/255.0 alpha:0.72]
        : [NSColor colorWithSRGBRed:246/255.0 green:248/255.0 blue:252/255.0 alpha:0.80];
}

- (void)drawRect:(NSRect)dirtyRect {
    [self.scrimColor setFill];
    NSRectFillUsingOperation(dirtyRect, NSCompositingOperationSourceOver);
}

- (void)viewDidChangeEffectiveAppearance {
    [super viewDidChangeEffectiveAppearance];
    self.needsDisplay = YES;
}
@end

#pragma mark - Header Squircle Icon View

@interface PianoSquircleIconView : NSView
@end

@implementation PianoSquircleIconView {
    NSImageView *_symbolView;
}

- (instancetype)initWithFrame:(NSRect)frameRect symbolName:(NSString *)symbolName {
    self = [super initWithFrame:frameRect];
    if (!self) return nil;
    _symbolView = makeSymbolView(symbolName, 15.5, NSFontWeightMedium, bentoAccentForegroundColor());
    _symbolView.frame = NSMakeRect(5.0, 5.0, frameRect.size.width - 10.0, frameRect.size.height - 10.0);
    [self addSubview:_symbolView];
    return self;
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:10 yRadius:10];
    BOOL dark = isDarkAppearance(self.effectiveAppearance);
    [[[NSColor controlAccentColor] colorWithAlphaComponent:(dark ? 0.22 : 0.16)] setFill];
    [p fill];
    p.lineWidth = 0.5;
    [[[NSColor controlAccentColor] colorWithAlphaComponent:(dark ? 0.36 : 0.28)] setStroke];
    [p stroke];
}

@end

#pragma mark - Hairline Divider & Status Dot Views

@interface PianoHairlineView : NSView
@end

@implementation PianoHairlineView
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [bentoHairlineColor() setFill];
    NSRectFillUsingOperation(NSMakeRect(0, 0, self.bounds.size.width, 0.5), NSCompositingOperationSourceOver);
}
@end

@interface PianoDotView : NSView
@property (nonatomic, strong) NSColor *dotColor;
@end

@implementation PianoDotView
- (void)setDotColor:(NSColor *)dotColor {
    _dotColor = dotColor;
    [self setNeedsDisplay:YES];
}
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(self.bounds, 0.5, 0.5)];
    [(_dotColor ?: [NSColor systemGreenColor]) setFill];
    [p fill];
}
@end

// Custom controls use the same activation path for keyboard and VoiceOver.
@interface ActionView : NSView
- (BOOL)hasAction;
- (void)activate;
@end

@implementation ActionView
- (BOOL)hasAction { return NO; }
- (void)activate {}
- (BOOL)acceptsFirstResponder { return [self hasAction] && self.isAccessibilityEnabled; }
- (BOOL)isAccessibilityElement { return [self hasAction]; }
- (NSString *)accessibilityRole { return [self hasAction] ? NSAccessibilityButtonRole : NSAccessibilityGroupRole; }
- (BOOL)isAccessibilityEnabled { return YES; }
- (BOOL)accessibilityPerformPress {
    if (![self acceptsFirstResponder]) return NO;
    [self activate];
    return YES;
}
- (BOOL)becomeFirstResponder {
    [self scrollRectToVisible:self.bounds];
    return [super becomeFirstResponder];
}
- (void)drawFocusRingMask { NSRectFill(self.bounds); }
- (NSRect)focusRingMaskBounds { return self.bounds; }
- (void)keyDown:(NSEvent *)event {
    NSString *key = event.charactersIgnoringModifiers;
    if (([key isEqual:@" "] || [key isEqual:@"\r"]) && [self accessibilityPerformPress]) return;
    [super keyDown:event];
}
@end

#pragma mark - Bento Card View

@interface PianoBentoCardView : ActionView
@property (nonatomic, copy, nullable) void (^onClick)(void);
@end

@implementation PianoBentoCardView {
    NSTrackingArea *_trackingArea;
    BOOL _hovered;
    BOOL _pressed;
}
- (BOOL)hasAction { return self.onClick != nil; }
- (void)activate { self.onClick(); }

- (BOOL)isFlipped { return YES; }

- (NSView *)hitTest:(NSPoint)point {
    NSView *hit = [super hitTest:point];
    if (hit && self.onClick) {
        return self;
    }
    return hit;
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_trackingArea) [self removeTrackingArea:_trackingArea];
    NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect;
    _trackingArea = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:opts owner:self userInfo:nil];
    [self addTrackingArea:_trackingArea];
}

- (void)setOnClick:(void (^)(void))onClick {
    _onClick = [onClick copy];
    [self updateTrackingAreas];
    [self setNeedsDisplay:YES];
}

- (void)mouseEntered:(NSEvent *)event {
    (void)event;
    _hovered = YES;
    [self setNeedsDisplay:YES];
}

- (void)mouseExited:(NSEvent *)event {
    (void)event;
    _hovered = NO;
    _pressed = NO;
    [self setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent *)event {
    if (!self.onClick) {
        [super mouseDown:event];
        return;
    }
    _pressed = YES;
    [self setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent *)event {
    if (!self.onClick) {
        [super mouseUp:event];
        return;
    }
    BOOL wasPressed = _pressed;
    _pressed = NO;
    NSPoint loc = [self convertPoint:event.locationInWindow fromView:nil];
    BOOL inside = NSPointInRect(loc, self.bounds);
    _hovered = inside;
    [self setNeedsDisplay:YES];
    if (wasPressed && inside && self.onClick) {
        self.onClick();
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:r xRadius:kCardRadius yRadius:kCardRadius];
    [bentoCardFillColor(_hovered || _pressed) setFill];
    [path fill];

    path.lineWidth = 0.5;
    [bentoHairlineColor() setStroke];
    [path stroke];

    [NSGraphicsContext saveGraphicsState];
    NSRectClip(NSMakeRect(0, 0, NSWidth(r) + 1, 5));
    NSBezierPath *rim = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(r, 0.5, 0.5)
        xRadius:kCardRadius - 0.5 yRadius:kCardRadius - 0.5];
    rim.lineWidth = 0.5;
    [[NSColor colorWithWhite:1 alpha:isDarkAppearance(self.effectiveAppearance) ? 0.16 : 0.9] setStroke];
    [rim stroke];
    [NSGraphicsContext restoreGraphicsState];
}

@end

#pragma mark - Circular Hover Icon Button

@interface PianoCircleIconButton : ActionView
@property (nonatomic, assign) BOOL activeHighlight;
@property (nonatomic, copy, nullable) void (^onAction)(NSView *sender);
- (instancetype)initWithFrame:(NSRect)frame symbolName:(NSString *)symbolName pointSize:(CGFloat)ptSize;
@end

@implementation PianoCircleIconButton {
    NSImageView *_iconView;
    NSTrackingArea *_tracking;
    BOOL _hovered;
    BOOL _pressed;
}

- (BOOL)isFlipped { return YES; }

- (BOOL)hasAction { return self.onAction != nil; }
- (void)activate { self.onAction(self); }
- (NSString *)accessibilityLabel { return self.toolTip; }
- (id)accessibilityValue { return @(self.activeHighlight); }
- (instancetype)initWithFrame:(NSRect)frame symbolName:(NSString *)symbolName pointSize:(CGFloat)ptSize {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    _iconView = makeSymbolView(symbolName, ptSize, NSFontWeightMedium, [NSColor secondaryLabelColor]);
    _iconView.frame = NSMakeRect(4.0, 4.0, frame.size.width - 8.0, frame.size.height - 8.0);
    [self addSubview:_iconView];
    return self;
}

- (NSView *)hitTest:(NSPoint)point {
    return [super hitTest:point] ? self : nil;
}

- (void)setActiveHighlight:(BOOL)activeHighlight {
    _activeHighlight = activeHighlight;
    _iconView.contentTintColor = activeHighlight ? bentoAccentForegroundColor() : [NSColor secondaryLabelColor];
    [self setNeedsDisplay:YES];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect;
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:opts owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)mouseEntered:(NSEvent *)e { (void)e; _hovered = YES; [self setNeedsDisplay:YES]; }
- (void)mouseExited:(NSEvent *)e  { (void)e; _hovered = NO; _pressed = NO; [self setNeedsDisplay:YES]; }
- (void)mouseDown:(NSEvent *)e    { (void)e; _pressed = YES; [self setNeedsDisplay:YES]; }

- (void)mouseUp:(NSEvent *)e {
    BOOL wasPressed = _pressed;
    _pressed = NO;
    NSPoint loc = [self convertPoint:e.locationInWindow fromView:nil];
    BOOL inside = NSPointInRect(loc, self.bounds);
    _hovered = inside;
    [self setNeedsDisplay:YES];
    if (wasPressed && inside && self.onAction) {
        self.onAction(self);
    }
}

- (void)drawFocusRingMask {
    [[NSBezierPath bezierPathWithOvalInRect:self.bounds] fill];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(self.bounds, 0.5, 0.5)];
    if (_activeHighlight) {
        CGFloat alpha = isDarkAppearance(self.effectiveAppearance) ? (_pressed ? 0.34 : 0.24) : (_pressed ? 0.28 : 0.18);
        [[[NSColor controlAccentColor] colorWithAlphaComponent:alpha] setFill];
    } else {
        [bentoCardFillColor(_pressed || _hovered) setFill];
    }
    [p fill];
    p.lineWidth = 0.5;
    [bentoHairlineColor() setStroke];
    [p stroke];
}

@end

#pragma mark - Capsule Pill Badge / Clickable Pill Button

typedef NS_ENUM(NSInteger, PianoPillStyle) {
    PianoPillStyleNeutral = 0,
    PianoPillStyleCard,
    PianoPillStyleAccentSubtle,
    PianoPillStyleAccentSolid,
};

@interface PianoPillView : ActionView
@property (nonatomic, copy) NSString *text;
@property (nonatomic, strong) NSFont *font;
@property (nonatomic, assign) PianoPillStyle pillStyle;
@property (nonatomic, assign) CGFloat cornerRadius;
@property (nonatomic, assign) CGFloat horizontalPadding;
@property (nonatomic, assign) BOOL enabled;
@property (nonatomic, copy, nullable) NSString *symbolName;
@property (nonatomic, copy, nullable) void (^onAction)(void);
- (CGFloat)fittedWidth;
@end

@implementation PianoPillView {
    NSTrackingArea *_tracking;
    BOOL _hovered;
    BOOL _pressed;
}

- (instancetype)initWithFrame:(NSRect)frameRect {
    self = [super initWithFrame:frameRect];
    if (!self) return nil;
    _text = @"";
    _font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium];
    _pillStyle = PianoPillStyleNeutral;
    _cornerRadius = 6.0;
    _horizontalPadding = 7.0;
    _enabled = YES;
    return self;
}

- (BOOL)hasAction { return self.onAction != nil; }
- (void)activate { self.onAction(); }
- (BOOL)isAccessibilityEnabled { return self.enabled; }
- (BOOL)isAccessibilityElement { return YES; }
- (NSString *)accessibilityRole { return self.onAction ? NSAccessibilityButtonRole : NSAccessibilityStaticTextRole; }
- (NSString *)accessibilityLabel { return self.text; }
- (void)setText:(NSString *)text {
    _text = [text copy];
    self.toolTip = text;
    [self setNeedsDisplay:YES];
}

- (CGFloat)fittedWidth {
    NSSize sz = [_text sizeWithAttributes:@{ NSFontAttributeName: _font }];
    CGFloat symExtra = _symbolName.length > 0 ? 15.0 : 0.0;
    return ceil(sz.width + symExtra + _horizontalPadding * 2.0 + 2.0);
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    if (!self.onAction) return;
    NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect;
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:opts owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)setOnAction:(void (^)(void))onAction {
    _onAction = [onAction copy];
    [self updateTrackingAreas];
}

- (void)mouseEntered:(NSEvent *)e { (void)e; if (_enabled && _onAction) { _hovered = YES; [self setNeedsDisplay:YES]; } }
- (void)mouseExited:(NSEvent *)e  { (void)e; _hovered = NO; _pressed = NO; [self setNeedsDisplay:YES]; }

- (void)mouseDown:(NSEvent *)e {
    if (!_enabled || !_onAction) {
        [super mouseDown:e];
        return;
    }
    _pressed = YES;
    [self setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent *)e {
    if (!_enabled || !_onAction) {
        [super mouseUp:e];
        return;
    }
    BOOL wasPressed = _pressed;
    _pressed = NO;
    NSPoint loc = [self convertPoint:e.locationInWindow fromView:nil];
    BOOL inside = NSPointInRect(loc, self.bounds);
    _hovered = inside;
    [self setNeedsDisplay:YES];
    if (wasPressed && inside && _onAction) {
        _onAction();
    }
}

- (void)drawFocusRingMask {
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:_cornerRadius yRadius:_cornerRadius] fill];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:_cornerRadius yRadius:_cornerRadius];

    NSColor *fill = nil;
    NSColor *stroke = nil;
    NSColor *fg = nil;
    BOOL hi = _enabled && (_hovered || _pressed);

    switch (_pillStyle) {
        case PianoPillStyleCard:
            fill = bentoCardFillColor(hi);
            stroke = bentoHairlineColor();
            fg = _enabled ? [NSColor labelColor] : [NSColor tertiaryLabelColor];
            break;
        case PianoPillStyleAccentSolid:
            fill = [[NSColor controlAccentColor] colorWithAlphaComponent:(_pressed ? 0.82 : (hi ? 0.92 : 1.0))];
            fg = [NSColor whiteColor];
            break;
        case PianoPillStyleAccentSubtle: {
            BOOL dark = isDarkAppearance(self.effectiveAppearance);
            CGFloat alpha = dark ? (_pressed ? 0.36 : (hi ? 0.30 : 0.22))
                                 : (_pressed ? 0.26 : (hi ? 0.20 : 0.13));
            fill = [[NSColor controlAccentColor] colorWithAlphaComponent:alpha];
            stroke = [[NSColor controlAccentColor] colorWithAlphaComponent:(dark ? 0.38 : 0.25)];
            fg = bentoAccentForegroundColor();
            break;
        }
        case PianoPillStyleNeutral:
        default:
            fill = [[NSColor labelColor] colorWithAlphaComponent:(_pressed ? 0.14 : (hi ? 0.10 : 0.065))];
            stroke = [[NSColor separatorColor] colorWithAlphaComponent:0.35];
            fg = _enabled ? [NSColor labelColor] : [NSColor tertiaryLabelColor];
            break;
    }

    if (fill) { [fill setFill]; [p fill]; }
    if (stroke) { p.lineWidth = 0.5; [stroke setStroke]; [p stroke]; }

    NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init];
    ps.lineBreakMode = NSLineBreakByTruncatingTail;
    NSDictionary<NSAttributedStringKey, id> *attrs = @{
        NSFontAttributeName: _font,
        NSForegroundColorAttributeName: fg,
        NSParagraphStyleAttributeName: ps,
    };
    NSSize textSz = [_text sizeWithAttributes:attrs];
    CGFloat symW = 0.0;
    NSImage *symImg = nil;
    if (_symbolName.length > 0) {
        NSImageSymbolConfiguration *cfg =
            [NSImageSymbolConfiguration configurationWithPointSize:_font.pointSize - 0.5 weight:NSFontWeightSemibold];
        symImg = [[NSImage imageWithSystemSymbolName:_symbolName accessibilityDescription:nil]
                  imageWithSymbolConfiguration:cfg];
        if (symImg) symW = symImg.size.width + 3.5;
    }

    CGFloat availW = MAX(4.0, self.bounds.size.width - _horizontalPadding * 2.0);
    CGFloat maxTextW = MAX(2.0, availW - symW);
    CGFloat drawTextW = MIN(ceil(textSz.width), maxTextW);
    CGFloat contentW = symW + drawTextW;
    CGFloat startX = _horizontalPadding + (availW - contentW) * 0.5;

    if (symImg) {
        NSSize isz = symImg.size;
        NSRect ir = NSMakeRect(startX, (self.bounds.size.height - isz.height) * 0.5, isz.width, isz.height);
        NSImage *tinted = [NSImage imageWithSize:isz flipped:NO drawingHandler:^BOOL(NSRect dst) {
            [symImg drawInRect:dst fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
            [fg setFill];
            NSRectFillUsingOperation(dst, NSCompositingOperationSourceAtop);
            return YES;
        }];
        [tinted drawInRect:ir];
        startX += symW;
    }
    CGFloat ty = (self.bounds.size.height - textSz.height) * 0.5;
    [_text drawInRect:NSMakeRect(startX, ty, drawTextW, ceil(textSz.height)) withAttributes:attrs];
}

@end

#pragma mark - Smooth CoreGraphics Area Sparkline View

@interface PianoSparklineView : NSView
@property (nonatomic, strong) NSColor *primaryColor;
@property (nonatomic, strong, nullable) NSColor *secondaryColor;
- (void)setPrimarySamples:(const double *)samples count:(unsigned)count maxScale:(double)maxScale;
- (void)setPrimarySamples:(const double *)primary
                secondary:(const double *)secondary
                    count:(unsigned)count
                 maxScale:(double)maxScale;
@end

@implementation PianoSparklineView {
    double _primary[kPianoSparklineCap];
    double _secondary[kPianoSparklineCap];
    unsigned _count;
    BOOL _hasSecondary;
    double _maxScale;
}

- (instancetype)initWithFrame:(NSRect)frameRect {
    self = [super initWithFrame:frameRect];
    if (!self) return nil;
    _primaryColor = [NSColor controlAccentColor];
    _maxScale = 100.0;
    return self;
}

- (void)setPrimarySamples:(const double *)samples count:(unsigned)count maxScale:(double)maxScale {
    _hasSecondary = NO;
    _count = count > kPianoSparklineCap ? kPianoSparklineCap : count;
    if (samples && _count > 0) {
        memcpy(_primary, samples, (size_t)_count * sizeof(double));
    }
    _maxScale = (isfinite(maxScale) && maxScale > 1.0) ? maxScale : 100.0;
    [self setNeedsDisplay:YES];
}

- (void)setPrimarySamples:(const double *)primary
                secondary:(const double *)secondary
                    count:(unsigned)count
                 maxScale:(double)maxScale {
    _hasSecondary = (secondary != NULL);
    _count = count > kPianoSparklineCap ? kPianoSparklineCap : count;
    if (primary && _count > 0) {
        memcpy(_primary, primary, (size_t)_count * sizeof(double));
    }
    if (secondary && _count > 0) {
        memcpy(_secondary, secondary, (size_t)_count * sizeof(double));
    }
    _maxScale = (isfinite(maxScale) && maxScale > 1.0) ? maxScale : 65536.0;
    [self setNeedsDisplay:YES];
}

static void buildNormalizedPoints(const double *src, unsigned count, double maxScale,
                                  NSRect plotRect, CGPoint outPts[kPianoSparklineCap]) {
    double lead = (count > 0) ? src[0] : 0.0;
    unsigned padCount = kPianoSparklineCap - count;
    for (unsigned i = 0; i < kPianoSparklineCap; ++i) {
        double v = (i < padCount) ? lead : src[i - padCount];
        if (!isfinite(v) || v < 0.0) v = 0.0;
        double norm = maxScale > 0.0 ? (v / maxScale) : 0.0;
        if (norm < 0.0) norm = 0.0;
        if (norm > 1.0) norm = 1.0;
        CGFloat x = plotRect.origin.x + ((CGFloat)i / (CGFloat)(kPianoSparklineCap - 1)) * plotRect.size.width;
        CGFloat y = plotRect.origin.y + (CGFloat)norm * plotRect.size.height;
        outPts[i] = CGPointMake(x, y);
    }
}

static void appendSmoothCurve(CGContextRef ctx, const CGPoint pts[kPianoSparklineCap]) {
    CGContextMoveToPoint(ctx, pts[0].x, pts[0].y);
    for (unsigned i = 1; i + 1 < kPianoSparklineCap; ++i) {
        CGFloat midX = (pts[i].x + pts[i + 1].x) * 0.5;
        CGFloat midY = (pts[i].y + pts[i + 1].y) * 0.5;
        CGContextAddQuadCurveToPoint(ctx, pts[i].x, pts[i].y, midX, midY);
    }
    CGPoint prev = pts[kPianoSparklineCap - 2];
    CGPoint last = pts[kPianoSparklineCap - 1];
    CGContextAddQuadCurveToPoint(ctx, prev.x, prev.y, last.x, last.y);
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    NSBezierPath *track = [NSBezierPath bezierPathWithRoundedRect:b xRadius:4.5 yRadius:4.5];
    [[[NSColor labelColor] colorWithAlphaComponent:0.038] setFill];
    [track fill];

    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    if (!ctx) return;

    CGContextSaveGState(ctx);
    [track addClip];

    // Subtle 50% horizontal reference hairline.
    [[[NSColor separatorColor] colorWithAlphaComponent:0.20] setStroke];
    NSBezierPath *midLine = [NSBezierPath bezierPath];
    CGFloat midY = floor(b.size.height * 0.5) + 0.5;
    [midLine moveToPoint:NSMakePoint(2.0, midY)];
    [midLine lineToPoint:NSMakePoint(b.size.width - 2.0, midY)];
    midLine.lineWidth = 0.5;
    [midLine stroke];

    NSRect plot = NSMakeRect(2.5, 2.5, b.size.width - 5.5, b.size.height - 5.5);
    if (plot.size.width <= 4.0 || plot.size.height <= 4.0) {
        CGContextRestoreGState(ctx);
        return;
    }

    if (_hasSecondary && _secondaryColor) {
        CGPoint secPts[kPianoSparklineCap];
        buildNormalizedPoints(_secondary, _count, _maxScale, plot, secPts);
        CGContextSaveGState(ctx);
        CGContextBeginPath(ctx);
        appendSmoothCurve(ctx, secPts);
        CGContextSetStrokeColorWithColor(ctx, [[_secondaryColor colorWithAlphaComponent:0.78] CGColor]);
        CGContextSetLineWidth(ctx, 1.25);
        CGContextSetLineCap(ctx, kCGLineCapRound);
        CGContextSetLineJoin(ctx, kCGLineJoinRound);
        CGContextStrokePath(ctx);
        CGContextRestoreGState(ctx);
    }

    CGPoint pts[kPianoSparklineCap];
    buildNormalizedPoints(_primary, _count, _maxScale, plot, pts);
    NSColor *pColor = _primaryColor ?: [NSColor controlAccentColor];

    // Area gradient fill under primary curve.
    CGContextSaveGState(ctx);
    CGContextBeginPath(ctx);
    appendSmoothCurve(ctx, pts);
    CGContextAddLineToPoint(ctx, pts[kPianoSparklineCap - 1].x, 0.0);
    CGContextAddLineToPoint(ctx, pts[0].x, 0.0);
    CGContextClosePath(ctx);
    CGContextClip(ctx);

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    NSColor *topC = [[pColor colorWithAlphaComponent:0.25] colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]]
        ?: [NSColor colorWithDeviceRed:0.2 green:0.5 blue:1.0 alpha:0.25];
    NSColor *botC = [[pColor colorWithAlphaComponent:0.02] colorUsingColorSpace:[NSColorSpace deviceRGBColorSpace]]
        ?: [NSColor colorWithDeviceRed:0.2 green:0.5 blue:1.0 alpha:0.02];
    const void *vals[2] = { topC.CGColor, botC.CGColor };
    CFArrayRef colors = CFArrayCreate(kCFAllocatorDefault, vals, 2, &kCFTypeArrayCallBacks);
    const CGFloat locs[2] = { 0.0, 1.0 };
    CGGradientRef grad = cs && colors ? CGGradientCreateWithColors(cs, colors, locs) : NULL;
    if (grad) {
        CGContextDrawLinearGradient(ctx, grad, CGPointMake(0, b.size.height), CGPointMake(0, 0), 0);
        CGGradientRelease(grad);
    }
    if (colors) CFRelease(colors);
    if (cs) CGColorSpaceRelease(cs);
    CGContextRestoreGState(ctx);

    // Crisp 1.5 pt primary curve stroke + live endpoint dot.
    CGContextBeginPath(ctx);
    appendSmoothCurve(ctx, pts);
    CGContextSetStrokeColorWithColor(ctx, pColor.CGColor);
    CGContextSetLineWidth(ctx, 1.5);
    CGContextSetLineCap(ctx, kCGLineCapRound);
    CGContextSetLineJoin(ctx, kCGLineJoinRound);
    CGContextStrokePath(ctx);

    CGPoint last = pts[kPianoSparklineCap - 1];
    CGContextSetFillColorWithColor(ctx, pColor.CGColor);
    CGContextFillEllipseInRect(ctx, CGRectMake(last.x - 2.0, last.y - 2.0, 4.0, 4.0));

    CGContextRestoreGState(ctx);
}

@end

#pragma mark - Capsule Progress Bar Views (Memory & Battery)

@interface PianoCapsuleBarView : NSView
@property (nonatomic, assign) double primaryFraction;
@property (nonatomic, assign) double secondaryFraction;
@property (nonatomic, strong) NSColor *barColor;
@end

@implementation PianoCapsuleBarView

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    CGFloat r = b.size.height * 0.5;
    NSBezierPath *capsule = [NSBezierPath bezierPathWithRoundedRect:b xRadius:r yRadius:r];
    [subtleTrackColor() setFill];
    [capsule fill];

    double p = _primaryFraction;
    double s = _secondaryFraction;
    if (!isfinite(p) || p < 0.0) p = 0.0;
    if (!isfinite(s) || s < 0.0) s = 0.0;
    if (p > 1.0) p = 1.0;
    if (p + s > 1.0) s = 1.0 - p;
    if (p <= 0.0 && s <= 0.0) return;

    [NSGraphicsContext saveGraphicsState];
    [capsule addClip];
    NSColor *c = _barColor ?: [NSColor systemGreenColor];
    CGFloat totalW = (CGFloat)(p + s) * b.size.width;
    if (totalW > 0.0 && totalW < b.size.height) totalW = b.size.height;
    CGFloat primW = (CGFloat)p * b.size.width;
    if (s > 0.002) {
        [[c colorWithAlphaComponent:0.45] setFill];
        NSRectFillUsingOperation(NSMakeRect(0, 0, totalW, b.size.height), NSCompositingOperationSourceOver);
    }
    if (p > 0.0) {
        CGFloat drawW = s > 0.002 ? primW : totalW;
        [c setFill];
        NSRectFillUsingOperation(NSMakeRect(0, 0, drawW, b.size.height), NSCompositingOperationSourceOver);
    }
    [NSGraphicsContext restoreGraphicsState];
}

@end

#pragma mark - PianoStatusPopoverController

@implementation PianoStatusPopoverController {
    NSString *_appVersion;
    NSString *_macOSLabel;
    NSString *_commitShort;
    PianoStatusPrefs _prefs;

    BOOL _mailboxAvailable;
    BOOL _haveAndroid;
    BOOL _haveFastboot;
    NSString *_pendingNext;
    PianoUpdateState _updateState;
    NSString *_latestVersion;

    NSVisualEffectView *_effectView;
    PianoFlippedView *_container;
    NSScrollView *_scroll;
    PianoFlippedView *_body;

    // Top Header
    PianoFlippedView *_headerRow;
    NSTextField *_titleLabel;
    PianoPillView *_versionPill;
    NSTextField *_macOSField;
    PianoCircleIconButton *_customizeBtn;
    PianoCircleIconButton *_moreBtn;

    NSSegmentedControl *_tabControl;
    NSTextField *_cpuTempLabel;
    PianoBentoCardView *_flowCard, *_gfxCard, *_computeCard;
    PianoPillView *_flowBadge, *_driverPill;
    NSTextField *_flowInput, *_flowBattery, *_flowSystem;
    NSSegmentedControl *_segPowerModeDetail;
    NSTextField *_modeLabelDetail;
    NSButton *_restoreChargeDetail;

    // Overview
    NSTextField *_fingerprint;
    NSUInteger _fingerprintRequest;
    NSButton *_manage;
    NSDictionary<NSNumber *, NSString *> *_fingers;
    unsigned _fpFlags;
    NSTask *_fpTask;
    NSAlert *_fpProgress;
    PianoFlippedView *_dashboardGroup, *_keyboardRow;
    NSButton *_keyboardButton, *_automaticKeyboard;
    KeyboardState _keyboard;
    KeyboardRequest _request;
    NSTextField *_keyboardStatus;
    BOOL _physicalKeyboard, _menuPaused;
    PianoBentoCardView *_emptyHintCard;

    PianoFlippedView *_computeRow;
    PianoBentoCardView *_cpuCard;
    NSTextField *_cpuPctLabel;
    PianoSparklineView *_cpuSparkView;
    NSTextField *_cpuFreqLabel;
    NSTextField *_cpuKvLoadVal;
    NSTextField *_cpuKvSplitVal;
    NSTextField *_cpuKvPrimeVal;
    NSTextField *_cpuKvPerfVal;

    PianoBentoCardView *_memCard;
    NSTextField *_memPctLabel;
    PianoCapsuleBarView *_memBarView;
    NSTextField *_memUsedLabel;
    PianoDotView *_memPressureDot;
    NSTextField *_memPressureLabel;
    NSTextField *_memKvAppVal;
    NSTextField *_memKvWiredVal;
    NSTextField *_memKvCompVal;
    NSTextField *_memKvAvailSwapVal;

    PianoBentoCardView *_netCard;
    NSTextField *_netTitleLabel;
    PianoPillView *_netKindPill;
    NSTextField *_netInterfaceLabel;
    NSTextField *_netDownValueLabel;
    NSTextField *_netUpValueLabel;
    PianoSparklineView *_netSparkView;
    NSTextField *_netKvIfaceVal;
    NSTextField *_netKvPacketsVal;

    PianoBentoCardView *_powerCard;
    NSTextField *_powerStateLabel;
    PianoPillView *_powerBadgePill;
    PianoCapsuleBarView *_powerBarView;
    NSTextField *_powerTimeLabel;
    PianoDotView *_thermalDot;
    NSTextField *_thermalLabel;
    NSSegmentedControl *_segPowerMode;
    NSButton *_restoreCharge;
    PianoBentoCardView *_powerDetailGroup;
    NSTextField *_powerKvInKey;
    NSTextField *_powerKvInVal;
    NSTextField *_powerKvProtoVal;
    NSTextField *_powerKvThermVal;
    NSTextField *_modeLabel, *_powerCell, *_packA, *_packB, *_pumpLabel, *_pumpHistory;
    PowerDisplayModel _model;
    unsigned _confirmedLimit;
    BOOL _confirmedManual;

    // Hardware
    PianoBentoCardView *_hwCard;
    NSTextField *_hwCommitLabel;
    NSTextField *_hwKvGfxVal;
    NSTextField *_hwKvUfsVal;
    NSTextField *_hwKvSysVal;
    NSTextField *_storageLabel, *_driverLabel, *_usbLabel;

    PianoFlippedView *_pendingBanner;
    NSTextField *_pendingLabel;
    PianoPillView *_pendingCancelPill;
    PianoPillView *_androidBtn;
    PianoPillView *_fastbootBtn;

    // Customize Mode views
    PianoFlippedView *_customizeGroup;
    NSButton *_chkBarCpu;
    NSButton *_chkBarMem;
    NSButton *_chkBarNetwork;
    NSButton *_chkBarPower;
    NSButton *_chkBarPowerBatt;
    NSSegmentedControl *_segNetStyle;

    NSButton *_chkPanelCompute;
    NSButton *_chkPanelNetwork;
    NSButton *_chkPanelPower;
    NSButton *_chkPanelSwitch;

    NSSegmentedControl *_segRefresh;
}

- (instancetype)initWithAppVersion:(NSString *)appVersion
                        macOSLabel:(NSString *)macOSLabel
                       commitShort:(NSString *)commitShort
                             prefs:(PianoStatusPrefs)prefs {
    self = [super initWithNibName:nil bundle:nil];
    if (!self) return nil;
    _appVersion = [appVersion copy] ?: @"0.0.0";
    _macOSLabel = [macOSLabel copy] ?: @"macOS";
    _commitShort = [commitShort copy];
    _prefs = prefs;
    return self;
}

- (void)loadView {
    NSRect initRect = NSMakeRect(0, 0, kPopoverWidth, 430.0);
    _effectView = [[NSVisualEffectView alloc] initWithFrame:initRect];
    _effectView.material = NSVisualEffectMaterialPopover;
    _effectView.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    _effectView.state = NSVisualEffectStateActive;

    _container = [[PianoGlassBackingView alloc] initWithFrame:initRect];
    _container.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [_effectView addSubview:_container];

    _scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    _scroll.drawsBackground = NO;
    _scroll.scrollerStyle = NSScrollerStyleOverlay;
    _scroll.hasVerticalScroller = YES;
    _scroll.verticalScrollElasticity = NSScrollElasticityNone;
    _scroll.autohidesScrollers = YES;
    _body = [[PianoFlippedView alloc] initWithFrame:NSZeroRect];
    _scroll.documentView = _body;
    [_container addSubview:_scroll];
    [self buildHeaderRow];
    [self buildDashboardViews];
    [self buildCustomizeViews];
    [self syncCustomizeControlsFromPrefs];
    [self refreshHeaderLayout];
    [self refreshVersionPill];

    self.view = _effectView;
    [self relayoutPopover];
}

#pragma mark - UI Construction

- (void)buildHeaderRow {
    _headerRow = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 12.0, kInnerWidth, 38.0)];
    [_container addSubview:_headerRow];

    PianoSquircleIconView *squircle =
        [[PianoSquircleIconView alloc] initWithFrame:NSMakeRect(0, 2.0, 34.0, 34.0)
                                          symbolName:@"ipad.landscape"];
    [_headerRow addSubview:squircle];

    _titleLabel = makeLabel([NSFont systemFontOfSize:13.5 weight:NSFontWeightSemibold],
                            [NSColor labelColor], NSTextAlignmentLeft);
    _titleLabel.stringValue = @PIANO_DEVICE_NAME;
    [_titleLabel sizeToFit];
    [_headerRow addSubview:_titleLabel];

    __weak typeof(self) weakSelf = self;

    _versionPill = [[PianoPillView alloc] initWithFrame:NSMakeRect(0, 0, 50.0, 16.0)];
    _versionPill.font = [NSFont monospacedSystemFontOfSize:10.0 weight:NSFontWeightMedium];
    _versionPill.cornerRadius = 5.5;
    _versionPill.horizontalPadding = 6.0;
    _versionPill.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestShowChangelog];
    };
    [_headerRow addSubview:_versionPill];

    _macOSField = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular],
                            [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _macOSField.stringValue = _macOSLabel;
    [_macOSField sizeToFit];
    [_headerRow addSubview:_macOSField];

    _customizeBtn = [[PianoCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 62, 5, 28, 28)
                                                      symbolName:@"slider.horizontal.3"
                                                       pointSize:12.5];
    _customizeBtn.toolTip = LPop(@"header.customize.tip");
    _customizeBtn.activeHighlight = _customizeMode;
    _customizeBtn.onAction = ^(NSView *sender) {
        (void)sender;
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.customizeMode = !s.customizeMode;
    };
    [_headerRow addSubview:_customizeBtn];

    _moreBtn = [[PianoCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 28, 5, 28, 28)
                                                 symbolName:@"ellipsis"
                                                  pointSize:13.5];
    _moreBtn.toolTip = LPop(@"header.more.tip");
    _moreBtn.onAction = ^(NSView *sender) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestShowAdminMenuFromView:sender];
    };
    [_headerRow addSubview:_moreBtn];
}

- (void)updateKeyboard:(KeyboardState)state {
    if (!state.available || state.shown || !state.automatic) _menuPaused = NO;
    else if (_request.pending == KeyboardVisibility && _keyboard.shown && !state.blocked) _menuPaused = YES;
    keyboard_reply(&_request, _keyboard, state);
    _keyboard = state;
    [self renderKeyboard];
}

- (void)updatePhysicalKeyboard:(BOOL)attached {
    if (_physicalKeyboard != attached) _menuPaused = NO;
    _physicalKeyboard = attached;
    [self renderKeyboard];
}

- (void)renderKeyboard {
    KeyboardState state = _keyboard;
    _keyboardButton.enabled = keyboard_can_toggle(state) && !_request.pending;
    _keyboardButton.title = LPop(!state.available ? @"osk.unavailable" : state.blocked ? @"osk.protected" :
                                 state.shown ? @"osk.hide" : @"osk.show");
    _automaticKeyboard.enabled = _keyboardButton.enabled;
    if (_request.pending != KeyboardMode)
        _automaticKeyboard.state = state.automatic ? NSControlStateValueOn : NSControlStateValueOff;
    NSString *detail = LPop(state.blocked ? @"osk.protected" : _request.failed ? @"osk.retry" :
        _request.pending ? @"osk.wait" : _physicalKeyboard ? (state.automatic ? @"osk.attachedPause" : @"osk.attached") :
        _menuPaused ? @"osk.paused" : !state.automatic ? @"osk.off" : state.shown ? @"osk.on" : @"osk.resume");
    _keyboardStatus.stringValue = state.available ? [NSString stringWithFormat:@"%@ · %@",
        LPop(state.shown ? @"osk.shown" : @"osk.hidden"), detail] : LPop(@"osk.unavailable");
}

- (void)keyboardClicked:(NSButton *)sender {
    KeyboardPending action = sender == _keyboardButton ? KeyboardVisibility : KeyboardMode;
    if (!keyboard_begin(_keyboard, &_request.pending, action)) return;
    _request.failed = KeyboardIdle;
    unsigned generation = ++_request.generation;
    [self renderKeyboard];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (keyboard_current(&self->_request, generation))
            [self.delegate popoverRequestKeyboard:OSK_QUERY];
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 6 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (keyboard_expire(&self->_request, generation)) [self renderKeyboard];
    });
    NSString *command = sender == _keyboardButton ? (_keyboard.shown ? OSK_HIDE : OSK_SHOW) :
        (sender.state == NSControlStateValueOn ? OSK_AUTO : OSK_MANUAL);
    [self.delegate popoverRequestKeyboard:command];
}

- (void)buildDashboardViews {
    _dashboardGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 60.0, kInnerWidth, 340.0)];
    [_body addSubview:_dashboardGroup];

    __weak typeof(self) weakSelf = self;

    _keyboardRow = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 50)];
    _keyboardStatus = addLabel(_keyboardRow, NSMakeRect(0, 36, kInnerWidth, 14), @"",
        [NSFont systemFontOfSize:11], NSColor.secondaryLabelColor, NSTextAlignmentCenter);
    _keyboardButton = [NSButton buttonWithTitle:@"" target:self action:@selector(keyboardClicked:)];
    _keyboardButton.image = [NSImage imageWithSystemSymbolName:@"keyboard" accessibilityDescription:nil];
    _keyboardButton.imagePosition = NSImageLeft;
    _keyboardButton.bezelStyle = NSBezelStyleFlexiblePush;
    _keyboardButton.frame = NSMakeRect(0, 0, kTileWidth, 36);
    _automaticKeyboard = [self makePrefCheckbox:LPop(@"osk.auto") frame:NSMakeRect(kTileWidth + kTileGap, 0, kTileWidth, 36)
                                         action:@selector(keyboardClicked:)];
    _automaticKeyboard.toolTip = LPop(@"osk.hint");
    [_keyboardRow addSubview:_keyboardButton];
    [_keyboardRow addSubview:_automaticKeyboard];
    [_dashboardGroup addSubview:_keyboardRow];
    [self updateKeyboard:(KeyboardState){0}];

    // Empty fallback card when user unchecks all panel modules.
    _emptyHintCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 58.0)];
    NSTextField *emptyLbl = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular],
                                      [NSColor secondaryLabelColor], NSTextAlignmentCenter);
    emptyLbl.stringValue = LPop(@"panel.empty.hint");
    emptyLbl.frame = NSMakeRect(12.0, 20.0, kInnerWidth - 24.0, 18.0);
    [_emptyHintCard addSubview:emptyLbl];
    _emptyHintCard.accessibilityLabel = emptyLbl.stringValue;
    _emptyHintCard.onClick = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.customizeMode = YES;
    };
    [_dashboardGroup addSubview:_emptyHintCard];

    _tabControl = [NSSegmentedControl segmentedControlWithLabels:@[
        LPop(@"tab.overview"), LPop(@"tab.power"), LPop(@"tab.hardware")]
        trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(onTabChanged:)];
    _tabControl.accessibilityLabel = @PIANO_DEVICE_NAME;
    _tabControl.segmentDistribution = NSSegmentDistributionFillEqually;
    _tabControl.selectedSegment = _selectedTab;
    [_container addSubview:_tabControl];

    [self buildOverview];
    [self buildPowerDetails];
    [self buildHardware];
    [self buildBootControls];
}

static PianoBentoCardView *addCard(NSView *parent, CGFloat height, NSString *title) {
    PianoBentoCardView *card = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, height)];
    [parent addSubview:card];
    if (title) addLabel(card, NSMakeRect(12, 7, 156, 16), title,
        [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold], NSColor.labelColor, NSTextAlignmentLeft);
    return card;
}

static PianoPillView *addBadge(NSView *parent) {
    PianoPillView *pill = [[PianoPillView alloc] initWithFrame:NSZeroRect];
    pill.font = [NSFont systemFontOfSize:10 weight:NSFontWeightMedium];
    [parent addSubview:pill];
    return pill;
}

static PianoDotView *addDot(NSView *parent, CGFloat y, NSColor *color) {
    PianoDotView *dot = [[PianoDotView alloc] initWithFrame:NSMakeRect(12, y, 6, 6)];
    dot.dotColor = color;
    [parent addSubview:dot];
    return dot;
}

- (void)addChargeControls:(NSView *)card {
    NSSegmentedControl *mode = [NSSegmentedControl segmentedControlWithLabels:@[
        LPop(@"panel.power.mode.80"), LPop(@"panel.power.mode.85"),
        LPop(@"panel.power.mode.100"), LPop(@"panel.power.mode.bypass")]
        trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(onPowerModeChanged:)];
    mode.segmentDistribution = NSSegmentDistributionFillEqually;
    mode.frame = NSMakeRect(12, 86, 308, 25);
    mode.accessibilityLabel = LPop(@"mode.title");
    [card addSubview:mode];
    NSTextField *label = addLabel(card, NSMakeRect(12, 116, 308, 16), @"",
        [NSFont systemFontOfSize:10.5], NSColor.secondaryLabelColor, NSTextAlignmentLeft);
    NSButton *restore = [NSButton buttonWithTitle:@"" target:self action:@selector(restoreSavedCharge:)];
    restore.frame = NSMakeRect(12, 136, 308, 26);
    restore.hidden = YES;
    [card addSubview:restore];
    if (card == _powerCard) {
        _segPowerMode = mode;
        _modeLabel = label;
        _restoreCharge = restore;
    } else {
        _segPowerModeDetail = mode;
        _modeLabelDetail = label;
        _restoreChargeDetail = restore;
    }
}

- (void)checkFingerprint {
    if (!_fpProgress) [self runFingerprint:@[@"summary"]];
}
- (void)manageFingerprint:(NSButton *)sender {
    NSAlert *panel = [NSAlert new];
    panel.messageText = sender.title;
    NSPopUpButton *list = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 260, 26)];
    for (NSNumber *fid in _fingers) {
        [list addItemWithTitle:[NSString stringWithFormat:@"%@ · %@", fid, _fingers[fid]]];
        list.lastItem.representedObject = fid.stringValue;
    }
    if (_fingers.count) panel.accessoryView = list;
    [panel addButtonWithTitle:LPop(@"cust.done")];
    [panel addButtonWithTitle:LPop(@"fp.enroll")];
    [panel addButtonWithTitle:LPop(@"fp.verify")].enabled = _fingers.count > 0;
    [panel addButtonWithTitle:LPop(@"fp.rename")].enabled = _fingers.count > 0;
    [panel addButtonWithTitle:LPop(@"fp.delete")].enabled = _fingers.count > 0;
    BOOL enabled = _fpFlags & FP_SUDO_ENABLED;
    [panel addButtonWithTitle:LPop(enabled ? @"fp.disable" : @"fp.enable")].enabled = fpCanToggle(_fpFlags, _fingers.count);
    NSUInteger ticket = _fingerprintRequest;
    NSInteger choice = [panel runModal] - NSAlertFirstButtonReturn;
    if (choice < 1 || choice > 5 || ticket != _fingerprintRequest) return;
    NSArray *commands = @[@"", @"enroll", @"verify", @"rename", @"delete", enabled ? @"sudo-off" : @"sudo-on"];
    NSMutableArray *args = [NSMutableArray arrayWithObject:commands[choice]];
    if (choice == 3 || choice == 4) {
        NSAlert *confirm = [NSAlert new];
        confirm.messageText = list.titleOfSelectedItem;
        NSTextField *name = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
        if (choice == 3) confirm.accessoryView = name;
        [confirm addButtonWithTitle:LPop(@"switch.cancelButton")];
        [confirm addButtonWithTitle:panel.buttons[choice].title];
        [args addObject:list.selectedItem.representedObject];
        for (;;) {
            if ([confirm runModal] != NSAlertSecondButtonReturn || ticket != _fingerprintRequest) return;
            if (choice == 4) break;
            NSString *value = name.stringValue;
            NSData *utf8 = [value dataUsingEncoding:NSUTF8StringEncoding];
            if ([value stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet].length &&
                fpRenameValid(utf8.bytes, utf8.length)) break;
            confirm.informativeText = LPop(@"fp.invalidName");
        }
        if (choice == 3) [args addObject:name.stringValue];
    }
    [self runFingerprint:args];
}
- (void)cancelFingerprint:(NSButton *)sender {
    if (_fpTask.running) [_fpTask terminate];
    sender.hidden = YES;
}
- (void)runFingerprint:(NSArray *)args {
    BOOL summary = [args.firstObject isEqual:@"summary"];
    NSUInteger request = ++_fingerprintRequest;
    _manage.hidden = YES;
    _fingerprint.stringValue = LPop(@"fp.checking");
    NSTask *task = _fpTask = [NSTask new];
    if (!summary) {
        _fpProgress = [NSAlert new];
        _fpProgress.messageText = LPop(@"fp.title");
        _fpProgress.accessoryView = [NSTextField labelWithString:LPop(@"fp.checking")];
        [_fpProgress.accessoryView setFrameSize:NSMakeSize(310, 24)];
        NSButton *cancel = [_fpProgress addButtonWithTitle:LPop(@"switch.cancelButton")];
        cancel.enabled = NO;
        cancel.target = self;
        cancel.action = @selector(cancelFingerprint:);
        [_fpProgress.window makeKeyAndOrderFront:nil];
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        NSString *status = fingerprintStatus();
        NSMutableDictionary *fingers = [NSMutableDictionary dictionary];
        task.executableURL = [NSURL fileURLWithPath:@PIANO_FP_STORAGE_BASE "bin/piano-fp-cli"];
        task.arguments = [@[@"--frames"] arrayByAddingObjectsFromArray:args];
        NSPipe *pipe = task.standardOutput = [NSPipe pipe];
        FpReply result = {0};
        if (!status && [task launchAndReturnError:NULL]) {
            for (;;) {
                FpReply frame;
                NSData *data = [pipe.fileHandleForReading readDataOfLength:sizeof(frame)];
                if (data.length != sizeof(frame)) break;
                [data getBytes:&frame length:sizeof(frame)];
                if (frame.version != FP_VERSION) break;
                if (frame.frame == FP_RESULT) { result = frame; break; }
                if (frame.frame == FP_FINGER) fingers[@(frame.fid)] = @(frame.name);
                else dispatch_async(dispatch_get_main_queue(), ^{
                    if (request != self->_fingerprintRequest) return;
                    self->_fpProgress.buttons.firstObject.enabled = frame.flags != FP_SAVING;
                    NSTextField *label = (id)self->_fpProgress.accessoryView;
                    label.stringValue = frame.frame == FP_PROMPT ? LPop(@"fp.touch") :
                        frame.flags == FP_RETRY ? LPop(@"fp.retry") : frame.flags == FP_SAVING ? LPop(@"fp.saving") :
                        [NSString stringWithFormat:LPop(@"fp.lift"), frame.value];
                });
            }
            [task waitUntilExit];
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            int code = fpCompletion(request, self->_fingerprintRequest, result, summary, fingers.count);
            if (code < 0) return;
            NSString *message = status ?: (code == FP_BUSY ? LPop(@"fp.busy") :
                code == FP_UNAVAILABLE ? LPop(@"fp.unreachable") : code == FP_DENIED ? LPop(@"fp.denied") :
                code == FP_SUCCESS ? LPop(@"cust.done") : LPop(@"fp.error"));
            if (!summary) {
                BOOL cancelled = self->_fpProgress.buttons.firstObject.hidden;
                [self->_fpProgress.window orderOut:nil];
                self->_fpProgress = nil;
                [self checkFingerprint];
                if (cancelled) return;
                NSAlert *alert = [NSAlert new];
                alert.messageText = message;
                if (result.name[0]) alert.informativeText = @(result.name);
                [alert runModal];
            } else if (code == FP_SUCCESS) {
                self->_fingers = fingers;
                self->_fpFlags = result.flags;
                self->_fingerprint.stringValue = @"";
                self->_manage.title = [NSString stringWithFormat:LPop(@"fp.summary"), result.value,
                    !fpCanToggle(result.flags, result.value) ? @"—" : result.flags & FP_SUDO_ENABLED ? LPop(@"hw.active") : LPop(@"hw.off")];
                self->_manage.hidden = NO;
            } else self->_fingerprint.stringValue = message;
        });
    });
}

- (void)buildOverview {
    NSFont *title = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    NSFont *hero = [NSFont monospacedSystemFontOfSize:23 weight:NSFontWeightBold];
    NSFont *small = [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium];
    NSFont *rate = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightBold];
    NSColor *secondary = NSColor.secondaryLabelColor;
    _computeRow = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 106)];
    [_dashboardGroup addSubview:_computeRow];
    _cpuCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kTileWidth, 106)];
    _memCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(kTileWidth + kTileGap, 0, kTileWidth, 106)];
    [_computeRow addSubview:_cpuCard];
    [_computeRow addSubview:_memCard];
    addDot(_cpuCard, 14, NSColor.systemBlueColor);
    _memPressureDot = addDot(_memCard, 14, NSColor.secondaryLabelColor);
    addLabel(_cpuCard, NSMakeRect(22, 9, 66, 16), LPop(@"panel.cpu.title"), title, NSColor.labelColor, NSTextAlignmentLeft);
    addLabel(_memCard, NSMakeRect(22, 9, 66, 16), LPop(@"panel.mem.title"), title, NSColor.labelColor, NSTextAlignmentLeft);
    NSRect top = NSMakeRect(88, 10, 62, 15);
    NSRect middle = NSMakeRect(11, 25, 139, 30);
    NSRect bottom = NSMakeRect(11, 83, 139, 16);
    _cpuTempLabel = addLabel(_cpuCard, top, @"", small, secondary, NSTextAlignmentRight);
    _memPressureLabel = addLabel(_memCard, top, @"", small, secondary, NSTextAlignmentRight);
    _cpuPctLabel = addLabel(_cpuCard, middle, @"", hero, NSColor.labelColor, NSTextAlignmentLeft);
    _memPctLabel = addLabel(_memCard, middle, @"", hero, NSColor.labelColor, NSTextAlignmentLeft);
    _cpuFreqLabel = addLabel(_cpuCard, bottom, @"", small, secondary, NSTextAlignmentLeft);
    _memUsedLabel = addLabel(_memCard, bottom, @"", small, secondary, NSTextAlignmentLeft);
    _cpuSparkView = [[PianoSparklineView alloc] initWithFrame:NSMakeRect(12, 56, 137, 24)];
    _cpuSparkView.primaryColor = NSColor.systemBlueColor;
    [_cpuCard addSubview:_cpuSparkView];
    _memBarView = [[PianoCapsuleBarView alloc] initWithFrame:NSMakeRect(12, 65, 137, 6)];
    [_memCard addSubview:_memBarView];

    _netCard = addCard(_dashboardGroup, 68, nil);
    _netTitleLabel = addLabel(_netCard, NSMakeRect(12, 9, 100, 16), LPop(@"panel.net.title"),
        title, NSColor.labelColor, NSTextAlignmentLeft);
    [_netTitleLabel sizeToFit];
    _netKindPill = addBadge(_netCard);
    _netInterfaceLabel = addLabel(_netCard, NSZeroRect, @"", small, secondary, NSTextAlignmentRight);
    _netDownValueLabel = addLabel(_netCard, NSMakeRect(12, 36, 101, 19), @"", rate,
        bentoAccentForegroundColor(), NSTextAlignmentLeft);
    _netUpValueLabel = addLabel(_netCard, NSMakeRect(114, 36, 101, 19), @"", rate,
        NSColor.systemGreenColor, NSTextAlignmentLeft);
    _netSparkView = [[PianoSparklineView alloc] initWithFrame:NSMakeRect(218, 32, 102, 26)];
    _netSparkView.primaryColor = NSColor.systemBlueColor;
    _netSparkView.secondaryColor = NSColor.systemGreenColor;
    [_netCard addSubview:_netSparkView];

    _powerCard = addCard(_dashboardGroup, 142, nil);
    _powerStateLabel = addLabel(_powerCard, NSZeroRect, @"", [NSFont systemFontOfSize:13 weight:NSFontWeightBold],
        NSColor.labelColor, NSTextAlignmentLeft);
    _powerBadgePill = addBadge(_powerCard);
    _powerBarView = [[PianoCapsuleBarView alloc] initWithFrame:NSMakeRect(12, 38, 308, 6)];
    [_powerCard addSubview:_powerBarView];
    _thermalDot = addDot(_powerCard, 62, NSColor.systemGreenColor);
    _thermalLabel = addLabel(_powerCard, NSMakeRect(22, 57, 164, 16), @"", small, secondary, NSTextAlignmentLeft);
    _powerTimeLabel = addLabel(_powerCard, NSMakeRect(186, 57, 134, 16), @"", small, secondary, NSTextAlignmentRight);
    [self addChargeControls:_powerCard];
}

// Each row owns its key and value so conditional rows collapse as a unit.
static NSTextField *addRow(NSView *card, CGFloat y, NSString *key, NSTextField *__strong *outKey) {
    PianoFlippedView *row = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(12, y, 308, 14)];
    [card addSubview:row];
    NSTextField *name = addLabel(row, NSMakeRect(0, 0, 110, 15), key, [NSFont systemFontOfSize:10.5],
        NSColor.secondaryLabelColor, NSTextAlignmentLeft);
    [name sizeToFit];
    [name setFrameSize:NSMakeSize(outKey ? 90 : ceil(NSWidth(name.frame)), 14)];
    if (outKey) *outKey = name;
    CGFloat x = outKey ? 92 : ceil(NSWidth(name.frame)) + 5;
    return addLabel(row, NSMakeRect(x, 0, 308 - x, 14), @"--",
        [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium], NSColor.labelColor, NSTextAlignmentRight);
}

static void addDivider(NSView *card, CGFloat y) {
    [card addSubview:[[PianoHairlineView alloc] initWithFrame:NSMakeRect(12, y, 308, 1)]];
}

static NSTextField *addMetric(NSView *parent, CGFloat x, NSString *name, NSColor *color) {
    PianoFlippedView *box = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(x, 32, 98, 48)];
    box.wantsLayer = YES;
    box.layer.cornerRadius = 10;
    box.layer.backgroundColor = [NSColor colorWithWhite:0.5 alpha:0.10].CGColor;
    [parent addSubview:box];
    addLabel(box, NSMakeRect(2, 5, 94, 15), name, [NSFont systemFontOfSize:10.5],
        NSColor.secondaryLabelColor, NSTextAlignmentCenter);
    return addLabel(box, NSMakeRect(2, 22, 94, 19), @"--",
        [NSFont monospacedSystemFontOfSize:13.5 weight:NSFontWeightSemibold], color, NSTextAlignmentCenter);
}

- (void)buildPowerDetails {
    _flowCard = addCard(_dashboardGroup, 142, LPop(@"panel.power.flow.title"));
    _flowBadge = addBadge(_flowCard);
    _flowInput = addMetric(_flowCard, 12, LPop(@"panel.power.flow.input"), bentoAccentForegroundColor());
    _flowBattery = addMetric(_flowCard, 117, LPop(@"panel.power.flow.battery"), NSColor.systemGreenColor);
    _flowSystem = addMetric(_flowCard, 222, LPop(@"panel.power.flow.system"), NSColor.labelColor);
    [self addChargeControls:_flowCard];

    _powerDetailGroup = addCard(_dashboardGroup, 142, nil);
    _powerKvInVal = addRow(_powerDetailGroup, 10, LPop(@"panel.power.kv.input"), &_powerKvInKey);
    _powerKvProtoVal = addRow(_powerDetailGroup, 30, LPop(@"panel.power.kv.proto"), NULL);
    _powerKvThermVal = addRow(_powerDetailGroup, 50, LPop(@"panel.power.kv.thermal"), NULL);
    addDivider(_powerDetailGroup, 70);
    _powerCell = addRow(_powerDetailGroup, 77, LPop(@"panel.power.kv.cell"), NULL);
    _packA = addRow(_powerDetailGroup, 97, LPop(@"power.packA"), NULL);
    _packB = addRow(_powerDetailGroup, 117, LPop(@"power.packB"), NULL);
    _pumpLabel = addRow(_powerDetailGroup, 137, LPop(@"power.pump"), NULL);
    _pumpHistory = addRow(_powerDetailGroup, 157, LPop(@"power.lastExit"), NULL);
    _pumpLabel.hidden = _pumpLabel.superview.hidden = YES;
    _pumpHistory.hidden = _pumpHistory.superview.hidden = YES;
}

- (void)buildHardware {
    _gfxCard = addCard(_dashboardGroup, 72, LPop(@"panel.hw.gfxSection"));
    _driverPill = addBadge(_gfxCard);
    _driverPill.text = @"TurnipMetal";
    _driverPill.pillStyle = PianoPillStyleAccentSubtle;
    _driverPill.frame = NSMakeRect(232, 6, 88, 17);
    _driverPill.hidden = YES;
    _hwKvGfxVal = addRow(_gfxCard, 24, LPop(@"panel.hw.kv.gfx"), NULL);
    _driverLabel = addRow(_gfxCard, 38, LPop(@"panel.hw.driver"), NULL);
    _hwKvUfsVal = addRow(_gfxCard, 52, LPop(@"panel.hw.kv.ufs"), NULL);

    _computeCard = addCard(_dashboardGroup, 180, LPop(@"panel.hw.computeSection"));
    _cpuKvPrimeVal = addRow(_computeCard, 24, LPop(@"panel.cpu.kv.prime"), NULL);
    _cpuKvPerfVal = addRow(_computeCard, 38, LPop(@"panel.cpu.kv.perf"), NULL);
    _cpuKvLoadVal = addRow(_computeCard, 52, LPop(@"panel.cpu.kv.load"), NULL);
    _cpuKvSplitVal = addRow(_computeCard, 66, LPop(@"panel.cpu.kv.split"), NULL);
    addDivider(_computeCard, 82);
    _memKvAppVal = addRow(_computeCard, 85, LPop(@"panel.mem.kv.app"), NULL);
    _memKvWiredVal = addRow(_computeCard, 99, LPop(@"panel.mem.kv.wired"), NULL);
    _memKvCompVal = addRow(_computeCard, 113, LPop(@"panel.mem.kv.comp"), NULL);
    _memKvAvailSwapVal = addRow(_computeCard, 127, LPop(@"panel.mem.kv.availSwap"), NULL);
    addDivider(_computeCard, 143);
    _netKvIfaceVal = addRow(_computeCard, 146, LPop(@"panel.net.kv.iface"), NULL);
    _netInterfaceLabel.hidden = _netKvIfaceVal.hidden = _netKvIfaceVal.superview.hidden = YES;
    _netKvPacketsVal = addRow(_computeCard, 160, LPop(@"panel.net.kv.packets"), NULL);

    _hwCard = addCard(_dashboardGroup, 72, LPop(@"panel.hw.sysSection"));
    NSString *version = [NSString stringWithFormat:@"v%@", _appVersion];
    if (_commitShort.length) version = [version stringByAppendingFormat:@" · %@", _commitShort];
    _hwCommitLabel = addLabel(_hwCard, NSMakeRect(168, 8, 152, 15), version,
        [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightRegular], NSColor.secondaryLabelColor, NSTextAlignmentRight);
    _storageLabel = addRow(_hwCard, 24, LPop(@"panel.hw.storage"), NULL);
    _hwKvSysVal = addRow(_hwCard, 38, LPop(@"panel.hw.kv.sys"), NULL);
    _fingerprint = addRow(_hwCard, 52, LPop(@"fp.title"), NULL);
    _manage = [NSButton buttonWithTitle:@"" target:self action:@selector(manageFingerprint:)];
    _manage.bordered = NO;
    _manage.hidden = YES;
    _manage.frame = _fingerprint.frame;
    _manage.font = _fingerprint.font;
    _manage.toolTip = LPop(@"fp.reachable");
    [_fingerprint.superview addSubview:_manage];
    _usbLabel = addRow(_hwCard, 66, LPop(@"panel.hw.reset"), NULL);
    _usbLabel.hidden = _usbLabel.superview.hidden = YES;
}

- (void)buildBootControls {
    __weak typeof(self) weakSelf = self;
    _pendingBanner = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(12.0, 8.0, kInnerWidth - 24.0, 24.0)];
    _pendingLabel = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                              bentoAccentForegroundColor(), NSTextAlignmentLeft);
    _pendingLabel.frame = NSMakeRect(2.0, 4.0, 236.0, 16.0);
    [_pendingBanner addSubview:_pendingLabel];

    _pendingCancelPill = [[PianoPillView alloc] initWithFrame:NSMakeRect(254.0, 2.0, 58.0, 20.0)];
    _pendingCancelPill.text = LPop(@"panel.switch.cancel");
    _pendingCancelPill.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium];
    _pendingCancelPill.pillStyle = PianoPillStyleAccentSubtle;
    _pendingCancelPill.cornerRadius = 6.0;
    _pendingCancelPill.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestCancelPendingSwitch];
    };
    [_pendingBanner addSubview:_pendingCancelPill];
    [_container addSubview:_pendingBanner];

    _androidBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(0, 0, kTileWidth, 36)];
    _androidBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _androidBtn.cornerRadius = 12;
    _androidBtn.pillStyle = PianoPillStyleCard;
    _androidBtn.symbolName = @"power.circle";
    _androidBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestSwitchOS:@"android"];
    };
    [_dashboardGroup addSubview:_androidBtn];

    _fastbootBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(kTileWidth + kTileGap, 0, kTileWidth, 36)];
    _fastbootBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _fastbootBtn.cornerRadius = 12;
    _fastbootBtn.pillStyle = PianoPillStyleCard;
    _fastbootBtn.symbolName = @"arrow.clockwise.circle";
    _fastbootBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestSwitchOS:@"fastboot"];
    };
    [_dashboardGroup addSubview:_fastbootBtn];

    [self refreshBootSwitchCard];
}

- (NSButton *)makePrefCheckbox:(NSString *)title frame:(NSRect)frame action:(SEL)action {
    NSButton *btn = [NSButton checkboxWithTitle:title target:self action:action];
    btn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
    btn.frame = frame;
    return btn;
}

- (void)buildCustomizeViews {
    _customizeGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 60.0, kInnerWidth, 332.0)];
    _customizeGroup.hidden = YES;
    [_body addSubview:_customizeGroup];

    NSFont *secFont = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];

    // Card 1: Menu Bar (height 134) — no identity/signature checkboxes per owner spec
    PianoBentoCardView *barCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 134.0)];
    [_customizeGroup addSubview:barCard];

    NSTextField *barSecLbl = makeLabel(secFont, [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    barSecLbl.stringValue = LPop(@"cust.bar.section");
    barSecLbl.frame = NSMakeRect(12.0, 9.0, kInnerWidth - 24.0, 16.0);
    [barCard addSubview:barSecLbl];

    _chkBarCpu = [self makePrefCheckbox:LPop(@"cust.bar.cpu")
                                  frame:NSMakeRect(12.0, 30.0, 154.0, 18.0)
                                 action:@selector(onCustomizeControlChanged:)];
    _chkBarMem = [self makePrefCheckbox:LPop(@"cust.bar.memory")
                                  frame:NSMakeRect(172.0, 30.0, 152.0, 18.0)
                                 action:@selector(onCustomizeControlChanged:)];
    _chkBarNetwork = [self makePrefCheckbox:LPop(@"cust.bar.network")
                                      frame:NSMakeRect(12.0, 52.0, 154.0, 18.0)
                                     action:@selector(onCustomizeControlChanged:)];
    _chkBarPower = [self makePrefCheckbox:LPop(@"cust.bar.power")
                                    frame:NSMakeRect(172.0, 52.0, 152.0, 18.0)
                                   action:@selector(onCustomizeControlChanged:)];
    _chkBarPowerBatt = [self makePrefCheckbox:LPop(@"cust.bar.powerBattery")
                                        frame:NSMakeRect(12.0, 74.0, kInnerWidth - 24.0, 18.0)
                                       action:@selector(onCustomizeControlChanged:)];
    [barCard addSubview:_chkBarCpu];
    [barCard addSubview:_chkBarMem];
    [barCard addSubview:_chkBarNetwork];
    [barCard addSubview:_chkBarPower];
    [barCard addSubview:_chkBarPowerBatt];

    PianoHairlineView *barSep = [[PianoHairlineView alloc] initWithFrame:NSMakeRect(12.0, 98.0, kInnerWidth - 24.0, 1.0)];
    [barCard addSubview:barSep];

    NSTextField *styleLbl = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular],
                                      [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    styleLbl.stringValue = LPop(@"cust.bar.netStyle");
    styleLbl.frame = NSMakeRect(12.0, 107.0, 88.0, 17.0);
    [barCard addSubview:styleLbl];

    _segNetStyle = [NSSegmentedControl segmentedControlWithLabels:@[
        LPop(@"cust.bar.netSingle"),
        LPop(@"cust.bar.netDual"),
    ] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(onCustomizeControlChanged:)];
    _segNetStyle.accessibilityLabel = LPop(@"cust.bar.netStyle");
    _segNetStyle.controlSize = NSControlSizeSmall;
    _segNetStyle.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightRegular];
    _segNetStyle.frame = NSMakeRect(106.0, 104.0, 214.0, 22.0);
    _segNetStyle.segmentDistribution = NSSegmentDistributionFillEqually;
    [barCard addSubview:_segNetStyle];

    // Card 2: Overview Modules (height 80, y = 142)
    PianoBentoCardView *panelCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 142.0, kInnerWidth, 80.0)];
    [_customizeGroup addSubview:panelCard];

    NSTextField *panelSecLbl = makeLabel(secFont, [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    panelSecLbl.stringValue = LPop(@"cust.panel.section");
    panelSecLbl.frame = NSMakeRect(12.0, 9.0, kInnerWidth - 24.0, 16.0);
    [panelCard addSubview:panelSecLbl];

    _chkPanelCompute = [self makePrefCheckbox:LPop(@"cust.panel.compute")
                                        frame:NSMakeRect(12.0, 30.0, 154.0, 18.0)
                                       action:@selector(onCustomizeControlChanged:)];
    _chkPanelNetwork = [self makePrefCheckbox:LPop(@"cust.panel.network")
                                        frame:NSMakeRect(172.0, 30.0, 152.0, 18.0)
                                       action:@selector(onCustomizeControlChanged:)];
    _chkPanelPower = [self makePrefCheckbox:LPop(@"cust.panel.power")
                                      frame:NSMakeRect(12.0, 52.0, 154.0, 18.0)
                                     action:@selector(onCustomizeControlChanged:)];
    _chkPanelSwitch = [self makePrefCheckbox:LPop(@"cust.panel.switch")
                                       frame:NSMakeRect(172.0, 52.0, 152.0, 18.0)
                                      action:@selector(onCustomizeControlChanged:)];
    [panelCard addSubview:_chkPanelCompute];
    [panelCard addSubview:_chkPanelNetwork];
    [panelCard addSubview:_chkPanelPower];
    [panelCard addSubview:_chkPanelSwitch];

    // Card 3: Refresh Interval (height 64, y = 230)
    PianoBentoCardView *refCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 230.0, kInnerWidth, 64.0)];
    [_customizeGroup addSubview:refCard];

    NSTextField *refSecLbl = makeLabel(secFont, [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    refSecLbl.stringValue = LPop(@"cust.refresh.section");
    refSecLbl.frame = NSMakeRect(12.0, 8.0, kInnerWidth - 24.0, 16.0);
    [refCard addSubview:refSecLbl];

    _segRefresh = [NSSegmentedControl segmentedControlWithLabels:@[
        LPop(@"cust.refresh.1s"),
        LPop(@"cust.refresh.2s"),
        LPop(@"cust.refresh.5s"),
        LPop(@"cust.refresh.10s"),
    ] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(onCustomizeControlChanged:)];
    _segRefresh.accessibilityLabel = LPop(@"cust.refresh.section");
    _segRefresh.controlSize = NSControlSizeSmall;
    _segRefresh.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightRegular];
    _segRefresh.frame = NSMakeRect(12.0, 31.0, kInnerWidth - 24.0, 24.0);
    _segRefresh.segmentDistribution = NSSegmentDistributionFillEqually;
    [refCard addSubview:_segRefresh];

    // Footer Row (Reset Defaults + Done, y = 304, height 28)
    __weak typeof(self) weakSelf = self;

    PianoPillView *resetBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(0, 304.0, 102.0, 28.0)];
    resetBtn.text = LPop(@"cust.reset");
    resetBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    resetBtn.pillStyle = PianoPillStyleCard;
    resetBtn.cornerRadius = 8.0;
    resetBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverDidResetDefaultPrefs];
    };
    [_customizeGroup addSubview:resetBtn];

    PianoPillView *doneBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(kInnerWidth - 94.0, 304.0, 94.0, 28.0)];
    doneBtn.text = LPop(@"cust.done");
    doneBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];
    doneBtn.pillStyle = PianoPillStyleAccentSolid;
    doneBtn.cornerRadius = 8.0;
    doneBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.customizeMode = NO;
    };
    [_customizeGroup addSubview:doneBtn];
}

#pragma mark - Layout & Mode Switching

- (void)setCustomizeMode:(BOOL)customizeMode {
    if (_customizeMode == customizeMode) return;
    _customizeMode = customizeMode;
    _customizeBtn.activeHighlight = customizeMode;
    [self syncCustomizeControlsFromPrefs];
    [self relayoutPopover];
    [_body scrollPoint:NSZeroPoint];
}

- (void)setSelectedTab:(PianoPopoverTab)tab {
    if (tab < PianoPopoverTabOverview || tab > PianoPopoverTabHardware) return;
    _selectedTab = tab;
    _tabControl.selectedSegment = tab;
    [self relayoutPopover];
    [_body scrollPoint:NSZeroPoint];
}

- (void)onTabChanged:(NSSegmentedControl *)sender {
    self.selectedTab = sender.selectedSegment;
    NSEventType type = NSApp.currentEvent.type;
    if (type == NSEventTypeLeftMouseDown || type == NSEventTypeLeftMouseUp)
        [sender.window makeFirstResponder:nil];
}

- (void)setPrefs:(PianoStatusPrefs)prefs {
    _prefs = prefs;
    if (!self.isViewLoaded) return;
    [self syncCustomizeControlsFromPrefs];
    [self refreshHeaderLayout];
    [self relayoutPopover];
}

- (void)syncCustomizeControlsFromPrefs {
    if (!_chkBarCpu) return;
    _chkBarCpu.state = _prefs.showCpu ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarMem.state = _prefs.showMemory ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarNetwork.state = _prefs.showBarNetwork ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarPower.state = _prefs.showPower ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarPowerBatt.state = _prefs.showPowerOnBattery ? NSControlStateValueOn : NSControlStateValueOff;
    _chkBarPowerBatt.enabled = _prefs.showPower;
    _segNetStyle.selectedSegment = _prefs.barNetDualStacked ? 1 : 0;

    _chkPanelCompute.state = _prefs.showPanelCompute ? NSControlStateValueOn : NSControlStateValueOff;
    _chkPanelNetwork.state = _prefs.showPanelNetwork ? NSControlStateValueOn : NSControlStateValueOff;
    _chkPanelPower.state = _prefs.showPanelPower ? NSControlStateValueOn : NSControlStateValueOff;
    _chkPanelSwitch.state = _prefs.showPanelBootSwitch ? NSControlStateValueOn : NSControlStateValueOff;

    double iv = piano_clamp_refresh_interval(_prefs.refreshIntervalSec);
    NSInteger idx = 1;
    if (iv <= 1.2) idx = 0;
    else if (iv <= 3.0) idx = 1;
    else if (iv <= 7.0) idx = 2;
    else idx = 3;
    _segRefresh.selectedSegment = idx;
    [self syncPowerModeControl];
}

static NSString *chargeSettingName(unsigned limit, BOOL manual) {
    if (!manual) return [NSString stringWithFormat:@"%u%%", limit ?: 100];
    NSString *bypass = LPop(@"panel.power.mode.bypass");
    // External CHLS can install a real limit without clearing manual bypass.
    return limit && limit < 100 ? [bypass stringByAppendingFormat:@" · %u%%", limit] : bypass;
}

- (BOOL)canRestoreCharge {
    return status_can_restore(_savedCharge, _model.writable, _chargeIntent.pending,
                              _confirmedLimit, _confirmedManual);
}

- (void)restoreSavedCharge:(id)sender {
    (void)sender;
    if ([self canRestoreCharge])
        [self.delegate popoverRequestSetChargeLimit:_savedCharge.limit manualBypass:_savedCharge.manual];
}

- (void)syncPowerModeControl {
    // The shared model orders presets as unlimited, 80, 85, bypass.
    static const NSInteger displayOrder[] = {2, 0, 1, 3};
    NSInteger segment = _model.writable && _model.segment >= 0 && _model.segment < 4
        ? displayOrder[_model.segment] : -1;
    NSString *confirmed = _model.writable ? chargeSettingName(_confirmedLimit, _confirmedManual)
                                           : LPop(@"mode.unavailable");
    NSString *text = [NSString stringWithFormat:LPop(@"mode.confirmed"), confirmed];
    if (_chargeIntent.pending) {
        NSString *wanted = chargeSettingName(_chargeIntent.limit, _chargeIntent.manual);
        text = [NSString stringWithFormat:LPop(@"mode.pending"), wanted, confirmed];
    } else if (_chargeIntent.error) {
        text = [NSString stringWithFormat:LPop(@"mode.error"), _chargeIntent.error, confirmed];
    } else if (_chargeIntent.timedOut) {
        text = [NSString stringWithFormat:LPop(@"mode.timeout"), confirmed];
    }
    BOOL caption = segment < 0 || _chargeIntent.pending || _chargeIntent.error || _chargeIntent.timedOut;
    BOOL captionChanged = _modeLabel.hidden != !caption;
    for (NSTextField *label in @[_modeLabel, _modeLabelDetail]) {
        if (captionChanged) {
            label.hidden = !caption;
            [label setFrameSize:NSMakeSize(308, caption ? 16 : 0)];
        }
        label.stringValue = text;
        label.toolTip = text;
    }
    for (NSSegmentedControl *mode in @[_segPowerMode, _segPowerModeDetail]) {
        mode.enabled = _model.writable;
        mode.selectedSegment = segment;
        mode.accessibilityValue = text;
        mode.toolTip = LPop(@"mode.help");
    }
    BOOL restore = [self canRestoreCharge];
    if (restore) {
        _restoreChargeDetail.title = _restoreCharge.title = [NSString stringWithFormat:LPop(@"mode.restore"),
            chargeSettingName(_savedCharge.limit, _savedCharge.manual)];
    }
    if (captionChanged || _restoreCharge.hidden == restore) {
        _restoreChargeDetail.hidden = _restoreCharge.hidden = !restore;
        [self relayoutPopover];
    }
}

- (void)onPowerModeChanged:(NSSegmentedControl *)sender {
    NSInteger seg = sender.selectedSegment;
    if (seg < 0 || seg > 3 || !_model.writable) return;
    static const unsigned limits[] = {80, 85, 0, 0};
    _segPowerMode.selectedSegment = _segPowerModeDetail.selectedSegment = seg;
    [self.delegate popoverRequestSetChargeLimit:limits[seg] manualBypass:seg == 3];
}

- (void)onCustomizeControlChanged:(id)sender {
    (void)sender;
    _prefs.showCpu = (_chkBarCpu.state == NSControlStateValueOn);
    _prefs.showMemory = (_chkBarMem.state == NSControlStateValueOn);
    _prefs.showBarNetwork = (_chkBarNetwork.state == NSControlStateValueOn);
    _prefs.showPower = (_chkBarPower.state == NSControlStateValueOn);
    _prefs.showPowerOnBattery = (_chkBarPowerBatt.state == NSControlStateValueOn);
    _chkBarPowerBatt.enabled = _prefs.showPower;
    _prefs.barNetDualStacked = (_segNetStyle.selectedSegment == 1);

    _prefs.showPanelCompute = (_chkPanelCompute.state == NSControlStateValueOn);
    _prefs.showPanelNetwork = (_chkPanelNetwork.state == NSControlStateValueOn);
    _prefs.showPanelPower = (_chkPanelPower.state == NSControlStateValueOn);
    _prefs.showPanelBootSwitch = (_chkPanelSwitch.state == NSControlStateValueOn);

    static const double kRefreshChoices[4] = { 1.0, 2.0, 5.0, 10.0 };
    NSInteger rIdx = _segRefresh.selectedSegment;
    if (rIdx < 0 || rIdx >= 4) rIdx = 1;
    _prefs.refreshIntervalSec = kRefreshChoices[rIdx];

    [self refreshHeaderLayout];
    [self relayoutPopover];
    [self.delegate popoverDidUpdatePrefs:_prefs];
}

- (void)refreshHeaderLayout {
    if (!_headerRow) return;
    [_titleLabel sizeToFit];
    _titleLabel.frame = NSMakeRect(44.0, 1.0, _titleLabel.frame.size.width, 18.0);

    CGFloat pillX = NSMaxX(_titleLabel.frame) + 6.0;
    CGFloat maxRight = kInnerWidth - 68.0;
    CGFloat maxVW = MAX(28.0, maxRight - pillX);
    CGFloat vW = MIN([_versionPill fittedWidth], maxVW);
    _versionPill.frame = NSMakeRect(pillX, 0, vW, 20);
    [_versionPill setNeedsDisplay:YES];

    _macOSField.frame = NSMakeRect(44, 20, maxRight - 44, 16);
}

- (void)refreshVersionPill {
    if (!_versionPill) return;
    if (_updateState == PianoUpdateStateAvailable && _latestVersion.length > 0) {
        _versionPill.text = [NSString stringWithFormat:@"↑ v%@", _latestVersion];
        _versionPill.pillStyle = PianoPillStyleAccentSolid;
    } else {
        _versionPill.text = [NSString stringWithFormat:@"v%@", _appVersion];
        _versionPill.pillStyle = PianoPillStyleNeutral;
    }
    [self refreshHeaderLayout];
}

- (void)setMaximumHeight:(CGFloat)maximumHeight {
    _maximumHeight = maximumHeight;
    [self relayoutPopover];
}

- (void)relayoutPopover {
    if (!_container) return;
    BOOL pending = _pendingNext.length > 0;
    _pendingBanner.hidden = !pending;
    _pendingBanner.frame = NSMakeRect(kPadX + 12, 52, kInnerWidth - 24, 24);
    CGFloat contentTop = pending ? 80 : 54;
    _tabControl.hidden = _customizeMode;
    _tabControl.frame = NSMakeRect(kPadX, contentTop, kInnerWidth, 26);
    _dashboardGroup.hidden = _customizeMode;
    _customizeGroup.hidden = !_customizeMode;
    CGFloat bodyH;
    if (_customizeMode) {
        bodyH = NSHeight(_customizeGroup.frame);
    } else {
        contentTop += 32;
        BOOL overview = _selectedTab == PianoPopoverTabOverview;
        BOOL power = _selectedTab == PianoPopoverTabPower;
        BOOL hardware = _selectedTab == PianoPopoverTabHardware;
        _keyboardRow.hidden = !overview;
        _computeRow.hidden = !overview || !_prefs.showPanelCompute;
        _netCard.hidden = !overview || !_prefs.showPanelNetwork;
        _powerCard.hidden = !overview || !_prefs.showPanelPower;
        _androidBtn.hidden = _fastbootBtn.hidden = !overview || !_prefs.showPanelBootSwitch;
        _emptyHintCard.hidden = !overview || !_computeRow.hidden || !_netCard.hidden ||
            !_powerCard.hidden || !_androidBtn.hidden;
        _flowCard.hidden = _powerDetailGroup.hidden = !power;
        _gfxCard.hidden = _computeCard.hidden = _hwCard.hidden = !hardware;

        CGFloat baseHeroHeight = NSMaxY(_segPowerMode.frame) + 11 + (_modeLabel.hidden ? 0 : 20);
        for (NSButton *restore in @[_restoreCharge, _restoreChargeDetail])
            [restore setFrameOrigin:NSMakePoint(12, baseHeroHeight - 6)];
        NSSize hero = NSMakeSize(kInnerWidth, baseHeroHeight + (_restoreCharge.hidden ? 0 : 30));
        [_powerCard setFrameSize:hero];
        [_flowCard setFrameSize:hero];
        CGFloat telemetryHeight = 142;
        for (NSTextField *field in @[_pumpLabel, _pumpHistory]) {
            if (field.hidden) continue;
            [field.superview setFrameOrigin:NSMakePoint(12, telemetryHeight - 5)];
            telemetryHeight += 20;
        }
        [_powerDetailGroup setFrameSize:NSMakeSize(kInnerWidth, telemetryHeight)];
        NSRect interfaceRow = _netKvIfaceVal.superview.frame;
        CGFloat packetsY = _netKvIfaceVal.hidden ? NSMinY(interfaceRow) : NSMaxY(interfaceRow);
        [_netKvPacketsVal.superview setFrameOrigin:NSMakePoint(12, packetsY)];
        [_computeCard setFrameSize:NSMakeSize(kInnerWidth, NSMaxY(_netKvPacketsVal.superview.frame) + 6)];
        NSView *lastRow = _usbLabel.hidden ? _fingerprint.superview : _usbLabel.superview;
        [_hwCard setFrameSize:NSMakeSize(kInnerWidth, NSMaxY(lastRow.frame) + 6)];

        bodyH = 0;
        for (NSView *section in @[_keyboardRow, _computeRow, _netCard, _powerCard, _androidBtn, _emptyHintCard,
                                 _flowCard, _powerDetailGroup, _gfxCard, _computeCard, _hwCard]) {
            if (section.hidden) continue;
            if (bodyH) bodyH += 6;
            [section setFrameOrigin:NSMakePoint(0, bodyH)];
            bodyH += NSHeight(section.frame);
        }
        [_fastbootBtn setFrameOrigin:NSMakePoint(kTileWidth + kTileGap, NSMinY(_androidBtn.frame))];
    }

    const CGFloat footer = 8;
    CGFloat fullHeight = contentTop + bodyH + footer;
    CGFloat totalH = _maximumHeight > 0 ? MIN(fullHeight, _maximumHeight) : fullHeight;
    // Pin the controls only if there is room for at least one quick-switch row.
    BOOL scrollAll = totalH - contentTop - footer < MIN(bodyH, 36);
    NSView *chrome = scrollAll ? _body : _container;
    BOOL moved = _headerRow.superview != chrome;
    if (moved) {
        for (NSView *view in @[_headerRow, _pendingBanner, _tabControl]) {
            [view removeFromSuperview];
            [chrome addSubview:view];
        }
    }
    NSView *active = _customizeMode ? _customizeGroup : _dashboardGroup;
    active.frame = NSMakeRect(kPadX, scrollAll ? contentTop : 0, kInnerWidth, bodyH);
    [_body setFrameSize:NSMakeSize(kPopoverWidth, scrollAll ? fullHeight : bodyH)];
    _scroll.frame = scrollAll ? NSMakeRect(0, 0, kPopoverWidth, totalH)
                              : NSMakeRect(0, contentTop, kPopoverWidth, totalH - contentTop - footer);
    if (moved) [_body scrollPoint:NSZeroPoint];
    NSSize targetSize = NSMakeSize(kPopoverWidth, totalH);
    // Let NSPopover resize both its window and content view; mutating _effectView size first
    // leaves NSPopover believing the size already matches, so growing the popover clips the top.
    self.preferredContentSize = targetSize;
    if (self.owningPopover) {
        self.owningPopover.contentSize = targetSize;
    } else {
        [_effectView setFrameSize:targetSize];
    }
}

#pragma mark - Live Telemetry Updates

- (void)updateReleaseState:(PianoUpdateState)state latestVersion:(NSString *)latestVersion {
    _updateState = state;
    _latestVersion = [latestVersion copy];
    if (self.isViewLoaded) {
        [self refreshVersionPill];
    }
}

- (void)updateBootMailbox:(NSDictionary *)snapshot {
    NSString *next = snapshot ? snapshot[@"pending-next"] : _pendingNext;
    BOOL pendingChanged = ![(_pendingNext ?: @"") isEqual:(next ?: @"")];
    _mailboxAvailable = snapshot != nil;
    _haveAndroid = [snapshot[@"have-android"] boolValue];
    _haveFastboot = [snapshot[@"have-fastboot"] boolValue];
    _pendingNext = [next copy];
    if (!self.isViewLoaded) return;
    [self refreshBootSwitchCard];
    if (pendingChanged) {
        [self relayoutPopover];
    }
}

- (void)refreshBootSwitchCard {
    if (!_androidBtn) return;
    if (_pendingNext.length > 0) {
        _pendingLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.switch.pending"),
                                     localizedBootTargetName(_pendingNext)];
        CGFloat cancelW = MAX(52.0, [_pendingCancelPill fittedWidth]);
        _pendingCancelPill.frame = NSMakeRect((kInnerWidth - 24.0) - cancelW, 0, cancelW, 24);
        _pendingCancelPill.enabled = _mailboxAvailable;
        _pendingLabel.frame = NSMakeRect(2, 4, NSMinX(_pendingCancelPill.frame) - 6, 16);
        [_pendingCancelPill setNeedsDisplay:YES];
    }

    _androidBtn.enabled = _haveAndroid;
    _androidBtn.text = !_mailboxAvailable ? LPop(@"switch.unavailable") : _haveAndroid ? LPop(@"panel.switch.android") : LPop(@"panel.switch.androidMissing");
    [_androidBtn setNeedsDisplay:YES];

    _fastbootBtn.enabled = _haveFastboot;
    _fastbootBtn.text = !_mailboxAvailable ? LPop(@"switch.unavailable") : _haveFastboot ? LPop(@"panel.switch.fastboot") : LPop(@"panel.switch.fastbootMissing");
    [_fastbootBtn setNeedsDisplay:YES];
}

- (void)updateWithCpu:(PianoCpuSample)cpu
         cpuSparkline:(const double *)cpuHistory
             cpuCount:(unsigned)cpuCount
               memory:(PianoMemSample)mem
              details:(PianoMenuDetails)details
              network:(PianoNetSample)net
          rxSparkline:(const double *)rxHistory
          txSparkline:(const double *)txHistory
             netCount:(unsigned)netCount
                power:(PianoPowerSample)power
         thermalState:(NSProcessInfoThermalState)thermalState {
    if (!self.isViewLoaded) return;

    // 1. CPU Tile + Hardware Telemetry
    if (cpu.valid) {
        _cpuPctLabel.stringValue = [NSString stringWithFormat:@"%d%%",
                                    (int)llround(piano_clamp_percent(cpu.totalPercent))];
    } else {
        _cpuPctLabel.stringValue = @"--";
    }
    [_cpuSparkView setPrimarySamples:cpuHistory count:cpuCount maxScale:100.0];

    PianoClusterInfo prime = details.clusters[1], perf = details.clusters[0];
    _cpuTempLabel.stringValue = details.cpuTempValid ? [NSString stringWithFormat:@"%.0f°C", details.cpuTempC] : @"";
    _cpuFreqLabel.stringValue = [NSString stringWithFormat:@"%@ / %@ GHz",
                                  frequency(prime.currentKhz), frequency(perf.currentKhz)];
    _cpuFreqLabel.toolTip = [NSString stringWithFormat:@"%@ / %@", LPop(@"panel.cpu.kv.prime"), LPop(@"panel.cpu.kv.perf")];

    if (details.loadValid) {
        BOOL highLoad = (details.load1m >= 10.0 || details.load5m >= 10.0 || details.load15m >= 10.0);
        _cpuKvLoadVal.stringValue = [NSString stringWithFormat:(highLoad ? @"%.1f / %.1f / %.1f" : @"%.2f / %.2f / %.2f"),
                                     details.load1m, details.load5m, details.load15m];
    } else {
        _cpuKvLoadVal.stringValue = @"--";
    }
    if (cpu.valid) {
        _cpuKvSplitVal.stringValue = [NSString stringWithFormat:LPop(@"panel.cpu.userSys"),
                                      (int)llround(cpu.userPercent), (int)llround(cpu.systemPercent)];
    } else {
        _cpuKvSplitVal.stringValue = @"--";
    }
    _cpuKvPrimeVal.stringValue = clusterLabel(prime);
    _cpuKvPerfVal.stringValue = clusterLabel(perf);

    // 2. Swap and pressure remain independent of the VM and page-size sample.
    int pLevel = details.pressureValid ? details.pressureLevel : 0;
    NSColor *pColor = pLevel ? pressureColorForLevel(pLevel) : NSColor.secondaryLabelColor;
    _memPressureDot.dotColor = pColor;
    _memPressureLabel.textColor = pColor;
    _memBarView.barColor = pColor;

    _memPressureLabel.stringValue = pLevel ? localizedPressureShort(pLevel) : @"--";
    if (mem.valid && mem.totalBytes > 0) {
        _memPctLabel.stringValue = [NSString stringWithFormat:@"%d%%",
                                    (int)llround(piano_clamp_percent(mem.usedPercent))];
        uint64_t activeUsed = mem.usedBytes > mem.compressedBytes ? (mem.usedBytes - mem.compressedBytes) : 0;
        _memBarView.primaryFraction = (double)activeUsed / (double)mem.totalBytes;
        _memBarView.secondaryFraction = (double)mem.compressedBytes / (double)mem.totalBytes;
        [_memBarView setNeedsDisplay:YES];

    } else {
        _memPctLabel.stringValue = @"--";
        _memBarView.primaryFraction = _memBarView.secondaryFraction = 0;
        [_memBarView setNeedsDisplay:YES];
    }

    if (mem.valid && mem.totalBytes > 0) {
        _memUsedLabel.stringValue = [NSString stringWithFormat:@"%@ / %@ GiB",
            formatGiBValue(mem.usedBytes), formatGiBValue(mem.totalBytes)];
        _memKvAppVal.stringValue = formatBytesCompact(mem.appBytes);
        _memKvWiredVal.stringValue = formatBytesCompact(mem.wiredBytes);
        _memKvCompVal.stringValue = formatBytesCompact(mem.compressedBytes);
    } else {
        _memUsedLabel.stringValue = @"--";
        _memKvAppVal.stringValue = @"--";
        _memKvWiredVal.stringValue = @"--";
        _memKvCompVal.stringValue = @"--";
    }
    NSString *swap = details.swapValid ? formatBytesCompact(details.swapUsedBytes) : @"--";
    _memKvAvailSwapVal.stringValue = [NSString stringWithFormat:@"%@ / %@",
        mem.valid ? formatBytesCompact(mem.availableBytes) : @"--", swap];

    // 3. Live Network Card + Hardware Interface/Packet Rows
    char rxBuf[24] = "--";
    char txBuf[24] = "--";
    if (net.valid) {
        piano_format_net_rate(net.rxBytesPerSec, rxBuf, sizeof(rxBuf));
        piano_format_net_rate(net.txBytesPerSec, txBuf, sizeof(txBuf));
    }
    _netDownValueLabel.stringValue = [NSString stringWithFormat:@"↓ %s", rxBuf];
    _netUpValueLabel.stringValue = [NSString stringWithFormat:@"↑ %s", txBuf];

    NSString *kindText = net.valid ? LPop(@"panel.net.offline") : @"--";
    if (net.activeLink) {
        switch (net.primaryKind) {
            case PianoNetLinkWiFi:
                kindText = LPop(@"panel.net.wifi");
                break;
            case PianoNetLinkCellular:
                kindText = LPop(@"panel.net.cellular");
                break;
            case PianoNetLinkEthernet:
            default:
                kindText = LPop(@"panel.net.ethernet");
                break;
        }
    }
    _netKindPill.text = kindText;
    _netKindPill.pillStyle = net.activeLink ? PianoPillStyleAccentSubtle : PianoPillStyleNeutral;
    CGFloat kindW = [_netKindPill fittedWidth];
    _netKindPill.frame = NSMakeRect(NSMaxX(_netTitleLabel.frame) + 6.0, 10.0, kindW, 15.0);
    [_netKindPill setNeedsDisplay:YES];

    CGFloat sessionX = NSMaxX(_netKindPill.frame) + 4;
    _netInterfaceLabel.frame = NSMakeRect(sessionX, 11, MAX(0, kInnerWidth - 12 - sessionX), 14);
    double rxPeak = piano_sparkline_peak(rxHistory, netCount, 65536.0);
    double txPeak = piano_sparkline_peak(txHistory, netCount, 65536.0);
    [_netSparkView setPrimarySamples:rxHistory
                           secondary:txHistory
                              count:netCount
                           maxScale:(rxPeak >= txPeak ? rxPeak : txPeak)];

    NSString *ifText = details.activeIfList[0] != '\0'
        ? [NSString stringWithUTF8String:details.activeIfList] : nil;
    NSString *ipText = details.primaryIpv4[0] != '\0'
        ? [NSString stringWithUTF8String:details.primaryIpv4] : nil;
    NSString *iface = net.activeLink ? [NSString stringWithUTF8String:net.primaryInterface] : nil;
    BOOL idle = !iface.length || [iface isEqual:@"--"];
    NSString *interfaceText = idle ? @"" : iface;
    if (!idle && ipText.length && ![ipText isEqual:@"--"])
        interfaceText = [iface stringByAppendingFormat:@" · %@", ipText];
    _netInterfaceLabel.stringValue = _netKvIfaceVal.stringValue = interfaceText;
    if (_netKvIfaceVal.hidden != idle) {
        _netInterfaceLabel.hidden = _netKvIfaceVal.hidden = _netKvIfaceVal.superview.hidden = idle;
        [self relayoutPopover];
    }
    _netKvIfaceVal.toolTip = ifText;
    _netKvPacketsVal.stringValue = !net.valid ? @"--" : [NSString stringWithFormat:LPop(@"panel.net.packets.val"),
                                    formatPacketCount(net.totalRxPackets),
                                    formatPacketCount(net.totalTxPackets),
                                    formatPacketCount(net.totalErrors)];

    // 4. Power, Fast-Charge & Thermal Card
    [self refreshPowerCardWithPower:power details:details thermalState:thermalState];

    // 5. Hardware & System Card
    [self refreshHardwareCardWithDetails:details];
    for (NSTextField *field in @[_cpuKvLoadVal, _cpuKvSplitVal, _memUsedLabel, _memKvAvailSwapVal,
                                  _netInterfaceLabel, _netKvPacketsVal, _hwCommitLabel, _hwKvUfsVal,
                                  _hwKvSysVal, _powerKvProtoVal, _flowBattery, _pumpHistory]) {
        field.toolTip = field.stringValue;
        field.accessibilityValue = field.stringValue;
    }
}

- (void)refreshHardwareCardWithDetails:(PianoMenuDetails)details {
    _driverPill.hidden = !details.turnipMetal;
    _macOSField.stringValue = details.turnipMetal ? [_macOSLabel stringByAppendingString:@" · TurnipMetal"] : _macOSLabel;
    NSString *available = details.gpuValid ? [NSString stringWithFormat:@"%u MHz", details.gpuMaxMhz] : @"--";
    if (!details.gpuCeilingValid) {
        _hwKvGfxVal.stringValue = details.gpuValid ?
            [NSString stringWithFormat:LPop(@"panel.hw.gpu.maxOnly"), available] : @"--";
    } else if (details.gpuCeilingMhz) {
        _hwKvGfxVal.stringValue = [NSString stringWithFormat:LPop(@"panel.hw.gpu.capped"),
                                   details.gpuCeilingMhz, available];
    } else {
        _hwKvGfxVal.stringValue = [NSString stringWithFormat:LPop(@"panel.hw.gpu.uncapped"), available];
    }
    NSString *irq = !details.gpuIrqValid ? @"--" : details.gpuIrqActive ? LPop(@"hw.active") : LPop(@"hw.idle");
    _driverLabel.stringValue = [NSString stringWithFormat:@"%@ · IRQ %@", details.turnipMetal ? @"TurnipMetal" : @"--", irq];

    NSMutableArray<NSString *> *ufsParts = [NSMutableArray arrayWithCapacity:3];
    if (details.displayValid) {
        if (details.displayRefreshHz > 0) {
            double hz = details.displayRefreshHz;
            NSString *format = fabs(hz - round(hz)) < 0.005 ? @"%u×%u @ %.0f Hz" : @"%u×%u @ %.2f Hz";
            [ufsParts addObject:[NSString stringWithFormat:format,
                                 details.displayWidthPx, details.displayHeightPx, hz]];
        } else {
            [ufsParts addObject:[NSString stringWithFormat:@"%u×%u",
                                 details.displayWidthPx, details.displayHeightPx]];
        }
    }
    if (details.backlightValid) {
        [ufsParts addObject:details.backlightOff ? LPop(@"hw.off") :
            [NSString stringWithFormat:@"%d%%", details.backlightPct]];
    }
    _storageLabel.stringValue = details.storageValid ? [NSString stringWithFormat:@"%.1f / %.1f GB",
        piano_storage_gb(details.storageUsedBytes), piano_storage_gb(details.storageTotalBytes)] : @"--";
    _hwKvUfsVal.stringValue = ufsParts.count > 0 ? [ufsParts componentsJoinedByString:@" · "] : @"--";

    if (details.uptimeValid) {
        char upBuf[48] = "";
        NSString *fmt = LPop(@"panel.hw.uptimeFmt");
        BOOL zh = [NSBundle.mainBundle.preferredLocalizations.firstObject hasPrefix:@"zh"];
        if (zh) {
            piano_format_uptime_zh(details.uptimeSeconds, upBuf, sizeof(upBuf));
        } else {
            piano_format_uptime_en(details.uptimeSeconds, upBuf, sizeof(upBuf));
        }
        const char *rel = details.kernelRelease[0] != '\0' ? details.kernelRelease : "?";
        NSString *upStr = [NSString stringWithUTF8String:upBuf] ?: @"--";
        NSString *relStr = [NSString stringWithUTF8String:rel] ?: @"?";
        _hwKvSysVal.stringValue = [NSString stringWithFormat:fmt, upStr, relStr];
    } else {
        _hwKvSysVal.stringValue = @"--";
    }
    _usbLabel.stringValue = @"";
    if (details.lastResetUsbStep) {
        // The step number and whether the kernel panicked: what a report of the reset needs (the log has the whole line).
        NSString *reset = [NSString stringWithFormat:LPop((details.lastResetUsbStep & 0x80) ? @"panel.hw.usbResetPanicFmt"
                                                                                            : @"panel.hw.usbResetFmt"),
                           details.lastResetUsbStep & 0x3f];
        _usbLabel.stringValue = reset;
    }
    BOOL hideReset = details.lastResetUsbStep == 0;
    if (_usbLabel.hidden != hideReset) {
        _usbLabel.hidden = _usbLabel.superview.hidden = hideReset;
        [self relayoutPopover];
    }
}


static NSString *packReading(GaugePack pack) {
    return pack.valid ? [NSString stringWithFormat:@"%.3f V · %+.3f A", pack.mv / 1000., pack.ma / 1000.] : @"--";
}

static NSString *pathLabel(PowerDisplayModel d, PianoPowerSample p) {
    NSString *path = @"--";
    switch (d.path) {
        case PathHV: path = [NSString stringWithFormat:@"%.4gV %s", p.hvMv / 1000., d.protocol]; break;
        case PathPump: path = [NSString stringWithUTF8String:d.protocol]; break;
        case PathBuck: path = LPop(@"power.buck"); break;
        case PathTransition: path = LPop(@"power.transition"); break;
        case PathInhibited: path = LPop(@"power.inhibited"); break;
        case PathFailed: path = LPop(@"power.failed"); break;
        case PathUnknown: break;
    }
    return path;
}

static NSString *pumpReading(PowerDisplayModel d, PianoPowerSample p) {
    switch (d.pump) {
        case PumpFault: return LPop(@"pump.fault");
        case PumpLatched: return LPop(@"pump.latched");
        case PumpStopping: return LPop(@"pump.stopping");
        case PumpOpening: return LPop(@"pump.opening");
        case PumpLost: return LPop(@"pump.lost");
        case PumpPending: return LPop(@"power.transition");
        case PumpOff: return @"--";
        case PumpRunning: {
            NSString *watts = d.pumpWattsKnown ? [NSString stringWithFormat:@"%.1f W", d.pumpMw / 1000.] : @"--";
            NSString *temp = p.pumpTdieValid ? [NSString stringWithFormat:@" · %.1f°C", p.pumpTdieC] : @"";
            return [NSString stringWithFormat:@"%@ · %@%@", [NSString stringWithUTF8String:p.pumpState].uppercaseString,
                    watts, temp];
        }
    }
}

static NSString *bypassLabel(PowerDisplayModel d, PianoPowerSample p) {
    switch (d.bypass) {
        case BypassFailed: return LPop(@"bypass.failed");
        case BypassInhibited: return LPop(@"bypass.inhibited");
        case BypassUnconfirmed: return LPop(@"bypass.unconfirmed");
        case BypassPending: return LPop(@"bypass.transition");
        case BypassHeld: return LPop(@"bypass.held");
        case BypassLimit: return [NSString stringWithFormat:LPop(@"panel.power.bypass.limit"), p.chargeLimitPct];
        case BypassFull: return LPop(@"panel.power.bypass.full");
        case BypassManual: return LPop(@"panel.power.bypass.manual");
        case BypassThermal: return LPop(@"panel.power.bypass.thermal");
        case NoBypass: return nil;
    }
}

- (void)refreshPowerCardWithPower:(PianoPowerSample)p
                          details:(PianoMenuDetails)details
                     thermalState:(NSProcessInfoThermalState)thermalState {
    PowerDisplayModel d = status_resolve(&p);
    _model = d;
    _confirmedLimit = p.chargeLimitPct;
    _confirmedManual = p.manualBypass;
    [self syncPowerModeControl];

    NSString *thermal = localizedThermalLabel(thermalState);
    _thermalDot.dotColor = thermalDotColor(thermalState);
    _thermalLabel.stringValue = p.valid && p.thermalValid
        ? [NSString stringWithFormat:LPop(@"panel.thermal.withTemp"), thermal, p.temperatureC]
        : [NSString stringWithFormat:LPop(@"panel.thermal.only"), thermal];
    NSString *temp = details.cpuTempValid ? [NSString stringWithFormat:@"%.0f°C", details.cpuTempC] : @"--";
    NSString *cap = details.speedLimitValid ? [NSString stringWithFormat:@"%u%%", details.cpuSpeedLimitPct] : @"--";
    _powerKvThermVal.stringValue = [NSString stringWithFormat:LPop(@"panel.power.val.therm"), temp, cap];

    NSString *title = LPop(@"panel.power.unavailable");
    NSString *subtitle = nil;
    NSColor *tint = NSColor.secondaryLabelColor;
    switch (d.battery) {
        case BatteryCharging:
            title = LPop(@"panel.power.charging");
            tint = d.glyph == GlyphFast ? bentoAccentForegroundColor() : NSColor.systemGreenColor;
            break;
        case BatteryFull:
        case BatteryPlugged:
        case BatteryBypass:
            title = d.battery == BatteryBypass ? LPop(@"panel.power.bypass") :
                d.battery == BatteryFull ? LPop(@"panel.power.full") : LPop(@"panel.power.external");
            break;
        case BatteryDraining:
        case BatteryOffline:
            title = d.battery == BatteryDraining ? LPop(@"power.draining") : LPop(@"panel.power.battery");
            tint = NSColor.systemOrangeColor;
            break;
        case BatteryUnknown:
            if (p.valid) title = LPop(@"panel.power.unknown");
            break;
    }
    if (p.valid && (p.warn || p.critical || (d.low && (d.battery == BatteryOffline || d.battery == BatteryDraining))))
        tint = p.critical || (p.percentValid && p.percent < 15) ? NSColor.systemRedColor : NSColor.systemOrangeColor;
    if (p.valid && p.percentValid) title = [title stringByAppendingFormat:@" · %d%%", p.percent];
    _powerStateLabel.stringValue = title;
    _powerStateLabel.toolTip = title;
    _powerBarView.barColor = tint;
    _powerBarView.primaryFraction = p.valid && p.percentValid ? p.percent / 100. : 0;
    _powerBarView.secondaryFraction = 0;
    _powerBarView.hidden = !p.valid || !p.percentValid;
    [_powerBarView setNeedsDisplay:YES];

    NSString *bypass = bypassLabel(d, p);
    NSString *eta = formatTimeRemaining(d.etaMinutes, d.battery == BatteryCharging);
    if (p.valid && (p.critical || p.warn || d.reserve || d.battery == BatteryDraining)) {
        NSMutableArray *parts = [NSMutableArray array];
        if (p.critical || p.warn) [parts addObject:LPop(p.critical ? @"power.critical" : @"power.low")];
        if (d.reserve) [parts addObject:LPop(@"power.reserve")];
        if (bypass) [parts addObject:bypass];
        if (eta) [parts addObject:eta];
        subtitle = parts.count ? [parts componentsJoinedByString:@" · "] : LPop(@"power.discharging");
    } else if (bypass || eta) subtitle = bypass ?: eta;
    else if (d.battery == BatteryCharging) subtitle = LPop(@"panel.power.chargingSub");
    else if (d.battery == BatteryOffline) subtitle = LPop(@"panel.power.batterySub");
    else if (p.online && p.valid) subtitle = LPop(@"panel.power.externalSub");
    _powerTimeLabel.stringValue = subtitle ?: @"--";
    _powerTimeLabel.toolTip = subtitle;

    NSString *path = pathLabel(d, p);
    NSString *badge = nil;
    if (d.adapter) {
        NSString *tag = d.path == PathHV || d.path == PathPump ? path : [NSString stringWithUTF8String:d.adapter];
        NSString *input = d.measured.source == StatusPowerInput ? [NSString stringWithFormat:@"%.1f W", d.measured.watts]
            : LPop(@"panel.power.noInput");
        badge = [NSString stringWithFormat:@"%@ · %@", tag, input];
    } else if (d.battery == BatteryOffline && d.measured.showLoad) {
        badge = [NSString stringWithFormat:LPop(@"panel.power.drawBadge"),
                 [NSString stringWithFormat:@"%.1f W", d.measured.watts]];
    }
    for (PianoPillView *pill in @[_powerBadgePill, _flowBadge]) {
        pill.hidden = !badge;
        pill.text = badge ?: @"";
        pill.symbolName = d.glyph == GlyphFast ? @"bolt.fill" : nil;
        pill.pillStyle = d.glyph == GlyphFast ? PianoPillStyleAccentSubtle : PianoPillStyleNeutral;
        CGFloat width = badge ? MIN(150, [pill fittedWidth]) : 0;
        pill.frame = NSMakeRect(320 - width, 9, width, 18);
        [pill setNeedsDisplay:YES];
    }
    _powerStateLabel.frame = NSMakeRect(12, 9, 302 - NSWidth(_powerBadgePill.frame), 18);

    _powerKvInKey.stringValue = LPop(d.measured.showContract ? @"panel.power.kv.contract" : @"panel.power.kv.input");
    _powerKvInVal.stringValue = @"--";
    if (d.measured.showContract) {
        _powerKvInVal.stringValue = [NSString stringWithFormat:@"%.2f V · %.2f A",
            p.telemetry.contractMv / 1000., p.telemetry.contractMa / 1000.];
    } else if (d.adapter && p.systemVoltageInMv && p.systemCurrentInMa) {
        _powerKvInVal.stringValue = [NSString stringWithFormat:@"%.2f V · %.2f A",
            p.systemVoltageInMv / 1000., p.systemCurrentInMa / 1000.];
    }
    if (d.showVote) path = [NSString stringWithFormat:LPop(d.requested ? @"power.request" : @"power.policy"),
                            path, d.voteMa / 1000.];
    _powerKvProtoVal.stringValue = path;
    NSString *battery = @"--";
    if (p.valid && p.telemetry.batteryKnown) {
        int64_t mw = p.telemetry.batteryMw;
        battery = mw && mw > -50 && mw < 50 ? [NSString stringWithFormat:@"%+lld mW", (long long)mw]
                                              : [NSString stringWithFormat:@"%+.1f W", mw / 1000.];
    }
    NSString *load = d.measured.showLoad ? [NSString stringWithFormat:@"%.1f W", p.telemetry.loadMw / 1000.] : @"--";
    _flowInput.stringValue = d.measured.source == StatusPowerInput ?
        [NSString stringWithFormat:@"%.1f W", d.measured.watts] : @"--";
    _flowBattery.stringValue = battery;
    _flowBattery.textColor = !p.valid || !p.telemetry.batteryKnown ? NSColor.secondaryLabelColor :
        p.telemetry.batteryMw < 0 ? NSColor.systemOrangeColor : NSColor.systemGreenColor;
    _flowSystem.stringValue = load;
    if (p.valid && p.telemetry.batteryKnown && !bypass && !p.critical && !p.warn && !d.reserve) {
        _powerTimeLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.power.net"), battery];
    }
    NSString *volt = p.valid && p.voltageValid ? [NSString stringWithFormat:@"%.3f V", p.voltageMv / 1000.] : @"--";
    NSString *amp = p.valid && p.amperageValid ? [NSString stringWithFormat:@"%+.3f A", p.amperageMa / 1000.] : @"--";
    _powerCell.stringValue = [NSString stringWithFormat:@"%@ · %@", volt, amp];
    _packA.stringValue = p.valid ? packReading(p.pack[0]) : @"--";
    _packB.stringValue = p.valid ? packReading(p.pack[1]) : @"--";
    _pumpLabel.stringValue = d.pumpWattsKnown ? pumpReading(d, p) : @"--";
    if (!d.pumpWattsKnown && d.pump != PumpOff && d.pump != PumpRunning)
        _powerKvProtoVal.stringValue = pumpReading(d, p);
    BOOL hasExit = p.exitReason[0] && strcmp(p.exitReason, "none") && strcmp(p.exitReason, "--");
    _pumpHistory.stringValue = p.valid && hasExit ? [NSString stringWithUTF8String:p.exitReason] : @"--";
    if (p.valid && p.faults) {
        NSString *fault = [NSString stringWithFormat:@"0x%x", p.faults];
        _pumpHistory.stringValue = hasExit ? [_pumpHistory.stringValue stringByAppendingFormat:@" · %@", fault] : fault;
    }
    BOOL changed = NO;
    for (NSTextField *field in @[_pumpLabel, _pumpHistory]) {
        BOOL hidden = [field.stringValue isEqual:@"--"];
        if (field.hidden != hidden) changed = YES;
        field.hidden = field.superview.hidden = hidden;
    }
    if (changed) [self relayoutPopover];
}

@end
