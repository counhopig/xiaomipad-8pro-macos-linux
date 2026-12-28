// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple Control Center–style Bento popover implementation for PianoStatus.
#import "StatusPopoverView.h"
#import "PowerDisplayModel.h"
#include <CoreGraphics/CoreGraphics.h>
#include <math.h>
#include <string.h>

#ifndef PIANO_DEVICE_NAME
#define PIANO_DEVICE_NAME "Xiaomi Pad 8 Pro"
#endif
#ifndef PIANO_AUTHOR_PILL
#define PIANO_AUTHOR_PILL "@counhopig"
#endif

static NSString *LPop(NSString *key) {
    return NSLocalizedString(key, nil);
}

static const CGFloat kPopoverWidth = 360.0;
static const CGFloat kPadX         = 12.0;
static const CGFloat kInnerWidth   = 336.0;
static const CGFloat kTileWidth    = 164.0;
static const CGFloat kTileGap      = 8.0;
static const CGFloat kCardRadius   = 12.0;

static BOOL isDarkAppearance(NSAppearance *appearance) {
    NSAppearanceName match = [appearance bestMatchFromAppearancesWithNames:@[
        NSAppearanceNameAqua,
        NSAppearanceNameDarkAqua,
    ]];
    return [match isEqualToString:NSAppearanceNameDarkAqua];
}

static NSColor *accentForegroundColor(void) {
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
        return [NSColor colorWithWhite:1.0 alpha:(hovered ? 0.095 : 0.065)];
    }
    return [NSColor colorWithWhite:1.0 alpha:(hovered ? 0.76 : 0.62)];
}

static NSColor *bentoHairlineColor(void) {
    return [[NSColor separatorColor] colorWithAlphaComponent:0.45];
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

static void addKvRow(NSView *parent, CGFloat y, CGFloat x, CGFloat keyW, CGFloat totalW, CGFloat fontSize,
                     NSString *keyText, NSTextField *__strong *outValLabel) {
    NSTextField *kLbl = makeLabel([NSFont systemFontOfSize:fontSize weight:NSFontWeightRegular],
                                  [NSColor tertiaryLabelColor], NSTextAlignmentLeft);
    kLbl.stringValue = keyText;
    kLbl.frame = NSMakeRect(x, y, keyW, 14.0);
    [parent addSubview:kLbl];

    NSTextField *vLbl = makeLabel([NSFont monospacedDigitSystemFontOfSize:fontSize weight:NSFontWeightMedium],
                                  [NSColor secondaryLabelColor], NSTextAlignmentRight);
    vLbl.stringValue = @"--";
    vLbl.frame = NSMakeRect(x + keyW + 2.0, y, totalW - keyW - 2.0, 14.0);
    [parent addSubview:vLbl];
    if (outValLabel) *outValLabel = vLbl;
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

#pragma mark - Header Squircle Icon View

@interface PianoSquircleIconView : NSView
@end

@implementation PianoSquircleIconView {
    NSImageView *_symbolView;
}

- (instancetype)initWithFrame:(NSRect)frameRect symbolName:(NSString *)symbolName {
    self = [super initWithFrame:frameRect];
    if (!self) return nil;
    _symbolView = makeSymbolView(symbolName, 15.5, NSFontWeightMedium, accentForegroundColor());
    _symbolView.frame = NSMakeRect(5.0, 5.0, frameRect.size.width - 10.0, frameRect.size.height - 10.0);
    [self addSubview:_symbolView];
    return self;
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect r = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:9.0 yRadius:9.0];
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
@property (nonatomic, strong, nullable) NSColor *tintOverlayColor;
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
    if (!self.onClick) {
        _hovered = NO;
        return;
    }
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
    if (!self.onClick) return;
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

    if (self.tintOverlayColor) {
        [self.tintOverlayColor setFill];
        [path fill];
    }

    path.lineWidth = 0.5;
    [bentoHairlineColor() setStroke];
    [path stroke];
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

- (void)setActiveHighlight:(BOOL)activeHighlight {
    _activeHighlight = activeHighlight;
    _iconView.contentTintColor = activeHighlight ? accentForegroundColor() : [NSColor secondaryLabelColor];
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
    if (!_activeHighlight && !_hovered && !_pressed) return;
    NSBezierPath *p = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(self.bounds, 0.5, 0.5)];
    if (_activeHighlight) {
        CGFloat alpha = isDarkAppearance(self.effectiveAppearance) ? (_pressed ? 0.34 : 0.24) : (_pressed ? 0.28 : 0.18);
        [[[NSColor controlAccentColor] colorWithAlphaComponent:alpha] setFill];
    } else {
        [[[NSColor labelColor] colorWithAlphaComponent:(_pressed ? 0.14 : 0.08)] setFill];
    }
    [p fill];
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
            fg = accentForegroundColor();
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
    PianoPillView *_authorPill;
    PianoCircleIconButton *_expandHeaderBtn;
    PianoCircleIconButton *_customizeBtn;
    PianoCircleIconButton *_moreBtn;

    // Dashboard Mode views
    PianoFlippedView *_dashboardGroup;
    PianoBentoCardView *_emptyHintCard;

    PianoFlippedView *_computeRow;
    PianoBentoCardView *_cpuCard;
    NSTextField *_cpuPctLabel;
    PianoSparklineView *_cpuSparkView;
    NSTextField *_cpuFreqLabel;
    PianoFlippedView *_cpuDetailGroup;
    NSTextField *_cpuKvLoadVal;
    NSTextField *_cpuKvSplitVal;
    NSTextField *_cpuKvPrimeVal;
    NSTextField *_cpuKvPerfVal;

    PianoBentoCardView *_memCard;
    NSImageView *_memSymbolView;
    NSTextField *_memPctLabel;
    PianoCapsuleBarView *_memBarView;
    NSTextField *_memUsedLabel;
    PianoDotView *_memPressureDot;
    NSTextField *_memPressureLabel;
    PianoFlippedView *_memDetailGroup;
    NSTextField *_memKvAppVal;
    NSTextField *_memKvWiredVal;
    NSTextField *_memKvCompVal;
    NSTextField *_memKvAvailSwapVal;

    PianoBentoCardView *_netCard;
    NSImageView *_netSymbolView;
    NSTextField *_netTitleLabel;
    PianoPillView *_netKindPill;
    NSTextField *_netSessionLabel;
    NSTextField *_netDownValueLabel;
    NSTextField *_netUpValueLabel;
    PianoSparklineView *_netSparkView;
    PianoFlippedView *_netDetailGroup;
    NSTextField *_netKvIfaceVal;
    NSTextField *_netKvPacketsVal;

    PianoBentoCardView *_powerCard;
    NSImageView *_powerSymbolView;
    NSTextField *_powerStateLabel;
    PianoPillView *_powerBadgePill;
    PianoCapsuleBarView *_powerBarView;
    NSTextField *_powerTimeLabel;
    PianoDotView *_thermalDot;
    NSTextField *_thermalLabel;
    NSSegmentedControl *_segPowerMode;
    NSButton *_restoreCharge;
    PianoFlippedView *_powerDetailGroup;
    NSTextField *_powerKvInKey;
    NSTextField *_powerKvInVal;
    NSTextField *_powerKvProtoKey;
    NSTextField *_powerKvProtoVal;
    NSTextField *_powerKvBattSysVal;
    NSTextField *_powerKvThermVal;
    NSTextField *_modeLabel, *_powerCell, *_packA, *_packB, *_pumpLabel, *_pumpHistory;
    PowerDisplayModel _model;
    unsigned _confirmedLimit;
    BOOL _confirmedManual;

    // Hardware & System Card (revealed when expandAllDetails == YES)
    PianoBentoCardView *_hwCard;
    NSTextField *_hwCommitLabel;
    NSTextField *_hwKvGfxVal;
    NSTextField *_hwKvUfsVal;
    NSTextField *_hwKvSysVal;
    NSTextField *_storageLabel, *_driverLabel, *_usbLabel;

    // Prominent Expand / Collapse Toggle Button
    PianoPillView *_expandToggleBtn;

    PianoBentoCardView *_switchCard;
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
    NSButton *_chkPanelExpandDefault;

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
    _expandAllDetails = prefs.expandAllDetails;
    return self;
}

- (void)loadView {
    NSRect initRect = NSMakeRect(0, 0, kPopoverWidth, 430.0);
    _effectView = [[NSVisualEffectView alloc] initWithFrame:initRect];
    _effectView.material = NSVisualEffectMaterialPopover;
    _effectView.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    _effectView.state = NSVisualEffectStateActive;

    _container = [[PianoFlippedView alloc] initWithFrame:initRect];
    _container.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [_effectView addSubview:_container];

    _scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    _scroll.drawsBackground = NO;
    _scroll.scrollerStyle = NSScrollerStyleOverlay;
    _scroll.hasVerticalScroller = YES;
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
    _macOSField.stringValue = [NSString stringWithFormat:@"%@ ·", _macOSLabel];
    [_macOSField sizeToFit];
    [_headerRow addSubview:_macOSField];

    _authorPill = [[PianoPillView alloc] initWithFrame:NSMakeRect(0, 0, 74.0, 16.0)];
    _authorPill.text = @PIANO_AUTHOR_PILL;
    _authorPill.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium];
    _authorPill.pillStyle = PianoPillStyleAccentSubtle;
    _authorPill.cornerRadius = 5.5;
    _authorPill.horizontalPadding = 6.0;
    _authorPill.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestOpenProjectURL];
    };
    [_headerRow addSubview:_authorPill];

    _expandHeaderBtn = [[PianoCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 86.0, 6.0, 26.0, 26.0)
                                                          symbolName:@"arrow.up.left.and.arrow.down.right"
                                                           pointSize:11.5];
    _expandHeaderBtn.toolTip = LPop(@"header.expand.tip");
    _expandHeaderBtn.activeHighlight = _expandAllDetails;
    _expandHeaderBtn.onAction = ^(NSView *sender) {
        (void)sender;
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.expandAllDetails = !s.expandAllDetails;
    };
    [_headerRow addSubview:_expandHeaderBtn];

    _customizeBtn = [[PianoCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 56.0, 6.0, 26.0, 26.0)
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

    _moreBtn = [[PianoCircleIconButton alloc] initWithFrame:NSMakeRect(kInnerWidth - 26.0, 6.0, 26.0, 26.0)
                                                 symbolName:@"ellipsis.circle"
                                                  pointSize:13.5];
    _moreBtn.toolTip = LPop(@"header.more.tip");
    _moreBtn.onAction = ^(NSView *sender) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestShowAdminMenuFromView:sender];
    };
    [_headerRow addSubview:_moreBtn];
}

- (void)buildDashboardViews {
    _dashboardGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 60.0, kInnerWidth, 340.0)];
    [_body addSubview:_dashboardGroup];

    __weak typeof(self) weakSelf = self;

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

    // 1. Compute Dual-Tile Row (CPU + Memory)
    _computeRow = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 88.0)];
    [_dashboardGroup addSubview:_computeRow];

    _cpuCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kTileWidth, 88.0)];
    [_computeRow addSubview:_cpuCard];

    NSImageView *cpuSym = makeSymbolView(@"cpu", 12.0, NSFontWeightMedium, accentForegroundColor());
    cpuSym.frame = NSMakeRect(11.0, 11.0, 15.0, 15.0);
    [_cpuCard addSubview:cpuSym];

    NSTextField *cpuTitle = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                                      [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    cpuTitle.stringValue = LPop(@"panel.cpu.title");
    cpuTitle.frame = NSMakeRect(29.0, 10.0, 66.0, 16.0);
    [_cpuCard addSubview:cpuTitle];

    _cpuPctLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:16.5 weight:NSFontWeightBold],
                             [NSColor labelColor], NSTextAlignmentRight);
    _cpuPctLabel.stringValue = @"--";
    _cpuPctLabel.frame = NSMakeRect(96.0, 7.0, 57.0, 21.0);
    [_cpuCard addSubview:_cpuPctLabel];

    _cpuSparkView = [[PianoSparklineView alloc] initWithFrame:NSMakeRect(11.0, 33.0, 142.0, 26.0)];
    _cpuSparkView.primaryColor = [NSColor controlAccentColor];
    [_cpuCard addSubview:_cpuSparkView];

    _cpuFreqLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightRegular],
                              [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _cpuFreqLabel.frame = NSMakeRect(11.0, 64.0, 142.0, 15.0);
    [_cpuCard addSubview:_cpuFreqLabel];

    _cpuDetailGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(0, 86.0, kTileWidth, 74.0)];
    PianoHairlineView *cpuSep = [[PianoHairlineView alloc] initWithFrame:NSMakeRect(11.0, 0, kTileWidth - 22.0, 1.0)];
    [_cpuDetailGroup addSubview:cpuSep];
    addKvRow(_cpuDetailGroup, 6.0,  11.0, 26.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.load"),  &_cpuKvLoadVal);
    addKvRow(_cpuDetailGroup, 23.0, 11.0, 26.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.split"), &_cpuKvSplitVal);
    addKvRow(_cpuDetailGroup, 40.0, 11.0, 48.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.prime"), &_cpuKvPrimeVal);
    addKvRow(_cpuDetailGroup, 57.0, 11.0, 48.0, kTileWidth - 22.0, 10.0, LPop(@"panel.cpu.kv.perf"),  &_cpuKvPerfVal);
    [_cpuCard addSubview:_cpuDetailGroup];

    // Memory Tile
    _memCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(kTileWidth + kTileGap, 0, kTileWidth, 88.0)];
    [_computeRow addSubview:_memCard];

    _memSymbolView = makeSymbolView(@"square.stack.3d.up", 12.0, NSFontWeightMedium, [NSColor systemGreenColor]);
    _memSymbolView.frame = NSMakeRect(11.0, 11.0, 15.0, 15.0);
    [_memCard addSubview:_memSymbolView];

    NSTextField *memTitle = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                                      [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    memTitle.stringValue = LPop(@"panel.mem.title");
    memTitle.frame = NSMakeRect(29.0, 10.0, 66.0, 16.0);
    [_memCard addSubview:memTitle];

    _memPctLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:16.5 weight:NSFontWeightBold],
                             [NSColor labelColor], NSTextAlignmentRight);
    _memPctLabel.stringValue = @"--";
    _memPctLabel.frame = NSMakeRect(96.0, 7.0, 57.0, 21.0);
    [_memCard addSubview:_memPctLabel];

    _memBarView = [[PianoCapsuleBarView alloc] initWithFrame:NSMakeRect(11.0, 42.5, 142.0, 7.0)];
    _memBarView.barColor = [NSColor systemGreenColor];
    [_memCard addSubview:_memBarView];

    _memUsedLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightRegular],
                              [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _memUsedLabel.frame = NSMakeRect(11.0, 64.0, 88.0, 15.0);
    [_memCard addSubview:_memUsedLabel];

    _memPressureDot = [[PianoDotView alloc] initWithFrame:NSMakeRect(102.0, 68.0, 6.5, 6.5)];
    _memPressureDot.dotColor = [NSColor systemGreenColor];
    [_memCard addSubview:_memPressureDot];

    _memPressureLabel = makeLabel([NSFont systemFontOfSize:10.5 weight:NSFontWeightRegular],
                                  [NSColor secondaryLabelColor], NSTextAlignmentRight);
    _memPressureLabel.frame = NSMakeRect(104.0, 64.0, 49.0, 15.0);
    [_memCard addSubview:_memPressureLabel];

    _memDetailGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(0, 86.0, kTileWidth, 74.0)];
    PianoHairlineView *memSep = [[PianoHairlineView alloc] initWithFrame:NSMakeRect(11.0, 0, kTileWidth - 22.0, 1.0)];
    [_memDetailGroup addSubview:memSep];
    addKvRow(_memDetailGroup, 6.0,  11.0, 56.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.app"),       &_memKvAppVal);
    addKvRow(_memDetailGroup, 23.0, 11.0, 56.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.wired"),     &_memKvWiredVal);
    addKvRow(_memDetailGroup, 40.0, 11.0, 56.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.comp"),      &_memKvCompVal);
    addKvRow(_memDetailGroup, 57.0, 11.0, 60.0, kTileWidth - 22.0, 10.0, LPop(@"panel.mem.kv.availSwap"), &_memKvAvailSwapVal);
    [_memCard addSubview:_memDetailGroup];

    // 2. Live Network Card (336 x 78 collapsed / 120 expanded)
    _netCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 78.0)];
    [_dashboardGroup addSubview:_netCard];

    _netSymbolView = makeSymbolView(@"wifi", 12.0, NSFontWeightMedium, accentForegroundColor());
    _netSymbolView.frame = NSMakeRect(12.0, 11.0, 15.0, 15.0);
    [_netCard addSubview:_netSymbolView];

    _netTitleLabel = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                               [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _netTitleLabel.stringValue = LPop(@"panel.net.title");
    [_netTitleLabel sizeToFit];
    _netTitleLabel.frame = NSMakeRect(30.0, 10.0, _netTitleLabel.frame.size.width + 2.0, 16.0);
    [_netCard addSubview:_netTitleLabel];

    _netKindPill = [[PianoPillView alloc] initWithFrame:NSMakeRect(NSMaxX(_netTitleLabel.frame) + 6.0, 10.0, 42.0, 15.0)];
    _netKindPill.font = [NSFont systemFontOfSize:9.5 weight:NSFontWeightMedium];
    _netKindPill.cornerRadius = 4.5;
    _netKindPill.horizontalPadding = 5.5;
    [_netCard addSubview:_netKindPill];

    _netSessionLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.0 weight:NSFontWeightRegular],
                                 [NSColor tertiaryLabelColor], NSTextAlignmentRight);
    _netSessionLabel.frame = NSMakeRect(146.0, 11.0, 178.0, 14.0);
    [_netCard addSubview:_netSessionLabel];

    NSTextField *dnArrow = makeLabel([NSFont systemFontOfSize:13.0 weight:NSFontWeightBold],
                                     [NSColor systemCyanColor], NSTextAlignmentLeft);
    dnArrow.stringValue = @"↓";
    dnArrow.frame = NSMakeRect(12.0, 41.0, 13.0, 18.0);
    [_netCard addSubview:dnArrow];

    _netDownValueLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:14.5 weight:NSFontWeightBold],
                                   [NSColor labelColor], NSTextAlignmentLeft);
    _netDownValueLabel.stringValue = @"--";
    _netDownValueLabel.frame = NSMakeRect(26.0, 40.0, 96.0, 20.0);
    [_netCard addSubview:_netDownValueLabel];

    NSTextField *upArrow = makeLabel([NSFont systemFontOfSize:13.0 weight:NSFontWeightBold],
                                     [NSColor systemGreenColor], NSTextAlignmentLeft);
    upArrow.stringValue = @"↑";
    upArrow.frame = NSMakeRect(124.0, 41.0, 13.0, 18.0);
    [_netCard addSubview:upArrow];

    _netUpValueLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:14.5 weight:NSFontWeightBold],
                                 [NSColor labelColor], NSTextAlignmentLeft);
    _netUpValueLabel.stringValue = @"--";
    _netUpValueLabel.frame = NSMakeRect(138.0, 40.0, 92.0, 20.0);
    [_netCard addSubview:_netUpValueLabel];

    _netSparkView = [[PianoSparklineView alloc] initWithFrame:NSMakeRect(234.0, 36.0, 90.0, 28.0)];
    _netSparkView.primaryColor = [NSColor systemCyanColor];
    _netSparkView.secondaryColor = [NSColor systemGreenColor];
    [_netCard addSubview:_netSparkView];

    _netDetailGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(0, 78.0, kInnerWidth, 42.0)];
    PianoHairlineView *netSep = [[PianoHairlineView alloc] initWithFrame:NSMakeRect(12.0, 0, kInnerWidth - 24.0, 1.0)];
    [_netDetailGroup addSubview:netSep];
    addKvRow(_netDetailGroup, 6.0,  12.0, 68.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.net.kv.iface"),   &_netKvIfaceVal);
    addKvRow(_netDetailGroup, 23.0, 12.0, 68.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.net.kv.packets"), &_netKvPacketsVal);
    [_netCard addSubview:_netDetailGroup];

    // 3. Power, charge controls and individual measurement sources
    _powerCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 106.0)];
    [_dashboardGroup addSubview:_powerCard];

    _powerSymbolView = makeSymbolView(@"questionmark.circle", 13.0, NSFontWeightMedium, [NSColor secondaryLabelColor]);
    _powerSymbolView.frame = NSMakeRect(12.0, 10.0, 18.0, 18.0);
    [_powerCard addSubview:_powerSymbolView];

    _powerStateLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:13.0 weight:NSFontWeightSemibold],
                                 [NSColor labelColor], NSTextAlignmentLeft);
    _powerStateLabel.frame = NSMakeRect(34.0, 10.0, 146.0, 18.0);
    [_powerCard addSubview:_powerStateLabel];

    _powerBadgePill = [[PianoPillView alloc] initWithFrame:NSMakeRect(184.0, 10.0, 140.0, 18.0)];
    _powerBadgePill.font = [NSFont monospacedDigitSystemFontOfSize:10.0 weight:NSFontWeightSemibold];
    _powerBadgePill.cornerRadius = 6.0;
    _powerBadgePill.horizontalPadding = 6.5;
    [_powerCard addSubview:_powerBadgePill];

    _powerBarView = [[PianoCapsuleBarView alloc] initWithFrame:NSMakeRect(12.0, 38.0, kInnerWidth - 24.0, 6.0)];
    _powerBarView.barColor = [NSColor systemGreenColor];
    [_powerCard addSubview:_powerBarView];

    _powerTimeLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:11.0 weight:NSFontWeightRegular],
                                [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    _powerTimeLabel.frame = NSMakeRect(12.0, 53.0, 158.0, 16.0);
    [_powerCard addSubview:_powerTimeLabel];

    _thermalDot = [[PianoDotView alloc] initWithFrame:NSMakeRect(175.0, 57.5, 6.5, 6.5)];
    _thermalDot.dotColor = [NSColor systemGreenColor];
    [_powerCard addSubview:_thermalDot];

    _thermalLabel = makeLabel([NSFont monospacedDigitSystemFontOfSize:11.0 weight:NSFontWeightRegular],
                              [NSColor secondaryLabelColor], NSTextAlignmentRight);
    _thermalLabel.frame = NSMakeRect(182.0, 53.0, 142.0, 16.0);
    [_powerCard addSubview:_thermalLabel];

    _segPowerMode = [NSSegmentedControl segmentedControlWithLabels:@[
        LPop(@"panel.power.mode.100"),
        LPop(@"panel.power.mode.80"),
        LPop(@"panel.power.mode.85"),
        LPop(@"panel.power.mode.bypass"),
    ] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(onPowerModeChanged:)];
    _segPowerMode.controlSize = NSControlSizeSmall;
    _segPowerMode.segmentDistribution = NSSegmentDistributionFillEqually;
    _segPowerMode.frame = NSMakeRect(12.0, 92.0, kInnerWidth - 24.0, 22.0);
    [_powerCard addSubview:_segPowerMode];
    _segPowerMode.accessibilityLabel = LPop(@"mode.title");
    _modeLabel = makeLabel([NSFont systemFontOfSize:10.5], NSColor.secondaryLabelColor, NSTextAlignmentCenter);
    _modeLabel.frame = NSMakeRect(12, 118, kInnerWidth - 24, 16);
    [_powerCard addSubview:_modeLabel];
    _restoreCharge = [NSButton buttonWithTitle:@"" target:self action:@selector(restoreSavedCharge:)];
    _restoreCharge.frame = NSMakeRect(12, 136, kInnerWidth - 24, 26);
    _restoreCharge.hidden = YES;
    [_powerCard addSubview:_restoreCharge];
    [self syncPowerModeControl];

    _powerDetailGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(0, 140.0, kInnerWidth, 162.0)];
    PianoHairlineView *pwrSep = [[PianoHairlineView alloc] initWithFrame:NSMakeRect(12.0, 0, kInnerWidth - 24.0, 1.0)];
    [_powerDetailGroup addSubview:pwrSep];

    _powerKvInKey = makeLabel([NSFont systemFontOfSize:10.5 weight:NSFontWeightRegular],
                              [NSColor tertiaryLabelColor], NSTextAlignmentLeft);
    _powerKvInKey.stringValue = LPop(@"panel.power.kv.input");
    _powerKvInKey.frame = NSMakeRect(12.0, 6.0, 74.0, 14.0);
    [_powerDetailGroup addSubview:_powerKvInKey];

    _powerKvInVal = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium],
                              [NSColor secondaryLabelColor], NSTextAlignmentRight);
    _powerKvInVal.stringValue = @"--";
    _powerKvInVal.frame = NSMakeRect(88.0, 6.0, kInnerWidth - 100.0, 14.0);
    [_powerDetailGroup addSubview:_powerKvInVal];

    _powerKvProtoKey = makeLabel([NSFont systemFontOfSize:10.5 weight:NSFontWeightRegular],
                                 [NSColor tertiaryLabelColor], NSTextAlignmentLeft);
    _powerKvProtoKey.stringValue = LPop(@"panel.power.kv.proto");
    _powerKvProtoKey.frame = NSMakeRect(12.0, 23.0, 74.0, 14.0);
    [_powerDetailGroup addSubview:_powerKvProtoKey];

    _powerKvProtoVal = makeLabel([NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium],
                                 [NSColor secondaryLabelColor], NSTextAlignmentRight);
    _powerKvProtoVal.stringValue = @"--";
    _powerKvProtoVal.frame = NSMakeRect(88.0, 23.0, kInnerWidth - 100.0, 14.0);
    [_powerDetailGroup addSubview:_powerKvProtoVal];

    addKvRow(_powerDetailGroup, 40.0, 12.0, 74.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.power.kv.battSys"), &_powerKvBattSysVal);
    addKvRow(_powerDetailGroup, 57.0, 12.0, 74.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.power.kv.thermal"), &_powerKvThermVal);
    addKvRow(_powerDetailGroup, 74, 12, 74, 312, 10.5, LPop(@"panel.power.kv.cell"), &_powerCell);
    addKvRow(_powerDetailGroup, 91, 12, 74, 312, 10.5, LPop(@"power.packA"), &_packA);
    addKvRow(_powerDetailGroup, 108, 12, 74, 312, 10.5, LPop(@"power.packB"), &_packB);
    addKvRow(_powerDetailGroup, 125, 12, 74, 312, 10.5, LPop(@"power.pump"), &_pumpLabel);
    addKvRow(_powerDetailGroup, 142, 12, 74, 312, 10.5, LPop(@"power.lastExit"), &_pumpHistory);
    [_powerCard addSubview:_powerDetailGroup];

    // 4. Hardware & System Telemetry Card (revealed when _expandAllDetails == YES)
    _hwCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 94.0)];
    [_dashboardGroup addSubview:_hwCard];

    NSImageView *hwSym = makeSymbolView(@"desktopcomputer", 12.0, NSFontWeightMedium, accentForegroundColor());
    hwSym.frame = NSMakeRect(12.0, 10.0, 15.0, 15.0);
    [_hwCard addSubview:hwSym];

    NSTextField *hwTitle = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                                     [NSColor secondaryLabelColor], NSTextAlignmentLeft);
    hwTitle.stringValue = LPop(@"panel.hw.title");
    hwTitle.frame = NSMakeRect(30.0, 10.0, 120.0, 16.0);
    [_hwCard addSubview:hwTitle];

    _hwCommitLabel = makeLabel([NSFont monospacedSystemFontOfSize:10.0 weight:NSFontWeightRegular],
                               [NSColor tertiaryLabelColor], NSTextAlignmentRight);
    _hwCommitLabel.frame = NSMakeRect(156.0, 10.0, 168.0, 15.0);
    _hwCommitLabel.stringValue = _commitShort.length > 0
        ? [NSString stringWithFormat:@"v%@ · %@", _appVersion, _commitShort]
        : [NSString stringWithFormat:@"v%@", _appVersion];
    [_hwCard addSubview:_hwCommitLabel];

    PianoHairlineView *hwSep = [[PianoHairlineView alloc] initWithFrame:NSMakeRect(12.0, 31.0, kInnerWidth - 24.0, 1.0)];
    [_hwCard addSubview:hwSep];
    addKvRow(_hwCard, 37.0, 12.0, 72.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.hw.kv.gfx"), &_hwKvGfxVal);
    addKvRow(_hwCard, 54.0, 12.0, 72.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.hw.kv.ufs"), &_hwKvUfsVal);
    addKvRow(_hwCard, 71.0, 12.0, 72.0, kInnerWidth - 24.0, 10.5, LPop(@"panel.hw.kv.sys"), &_hwKvSysVal);

    addKvRow(_hwCard, 88, 12, 72, 312, 10.5, LPop(@"panel.hw.storage"), &_storageLabel);
    addKvRow(_hwCard, 105, 12, 72, 312, 10.5, LPop(@"panel.hw.driver"), &_driverLabel);
    addKvRow(_hwCard, 122, 12, 72, 312, 10.5, LPop(@"panel.hw.reset"), &_usbLabel);

    // Prominent Expand / Collapse Toggle Button
    _expandToggleBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 28.0)];
    _expandToggleBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _expandToggleBtn.pillStyle = PianoPillStyleCard;
    _expandToggleBtn.cornerRadius = 9.0;
    _expandToggleBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s.expandAllDetails = !s.expandAllDetails;
    };
    [_dashboardGroup addSubview:_expandToggleBtn];

    // 5. Multi-OS Quick Switch Bar
    _switchCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 0, kInnerWidth, 48.0)];
    [_dashboardGroup addSubview:_switchCard];

    _pendingBanner = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(12.0, 8.0, kInnerWidth - 24.0, 24.0)];
    _pendingLabel = makeLabel([NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                              accentForegroundColor(), NSTextAlignmentLeft);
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

    _androidBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(12.0, 9.0, 152.0, 30.0)];
    _androidBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _androidBtn.cornerRadius = 8.0;
    _androidBtn.symbolName = @"power.circle";
    _androidBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestSwitchOS:@"android"];
    };
    [_switchCard addSubview:_androidBtn];

    _fastbootBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(172.0, 9.0, 152.0, 30.0)];
    _fastbootBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    _fastbootBtn.cornerRadius = 8.0;
    _fastbootBtn.symbolName = @"arrow.clockwise.circle";
    _fastbootBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverRequestSwitchOS:@"fastboot"];
    };
    [_switchCard addSubview:_fastbootBtn];

    [self refreshBootSwitchCard];
}

- (NSButton *)makePrefCheckbox:(NSString *)title frame:(NSRect)frame action:(SEL)action {
    NSButton *btn = [NSButton checkboxWithTitle:title target:self action:action];
    btn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
    btn.frame = frame;
    return btn;
}

- (void)buildCustomizeViews {
    _customizeGroup = [[PianoFlippedView alloc] initWithFrame:NSMakeRect(kPadX, 60.0, kInnerWidth, 354.0)];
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
    _segNetStyle.frame = NSMakeRect(106.0, 104.0, 218.0, 22.0);
    [_segNetStyle setWidth:106.0 forSegment:0];
    [_segNetStyle setWidth:106.0 forSegment:1];
    [barCard addSubview:_segNetStyle];

    // Card 2: Panel Modules (height 102, y = 142)
    PianoBentoCardView *panelCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 142.0, kInnerWidth, 102.0)];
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
    _chkPanelExpandDefault = [self makePrefCheckbox:LPop(@"cust.panel.expandDefault")
                                              frame:NSMakeRect(12.0, 74.0, kInnerWidth - 24.0, 18.0)
                                             action:@selector(onCustomizeControlChanged:)];
    [panelCard addSubview:_chkPanelCompute];
    [panelCard addSubview:_chkPanelNetwork];
    [panelCard addSubview:_chkPanelPower];
    [panelCard addSubview:_chkPanelSwitch];
    [panelCard addSubview:_chkPanelExpandDefault];

    // Card 3: Refresh Interval (height 64, y = 252)
    PianoBentoCardView *refCard = [[PianoBentoCardView alloc] initWithFrame:NSMakeRect(0, 252.0, kInnerWidth, 64.0)];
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
    for (NSInteger s = 0; s < 4; ++s) {
        [_segRefresh setWidth:75.0 forSegment:s];
    }
    [refCard addSubview:_segRefresh];

    // Footer Row (Reset Defaults + Done, y = 326, height 28)
    __weak typeof(self) weakSelf = self;

    PianoPillView *resetBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(0, 326.0, 102.0, 28.0)];
    resetBtn.text = LPop(@"cust.reset");
    resetBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium];
    resetBtn.pillStyle = PianoPillStyleCard;
    resetBtn.cornerRadius = 8.0;
    resetBtn.onAction = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s.delegate popoverDidResetDefaultPrefs];
    };
    [_customizeGroup addSubview:resetBtn];

    PianoPillView *doneBtn = [[PianoPillView alloc] initWithFrame:NSMakeRect(kInnerWidth - 94.0, 326.0, 94.0, 28.0)];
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
}

- (void)setExpandAllDetails:(BOOL)expandAllDetails {
    if (_expandAllDetails == expandAllDetails) return;
    _expandAllDetails = expandAllDetails;
    if (self.isViewLoaded) {
        _expandHeaderBtn.activeHighlight = expandAllDetails;
        [self relayoutPopover];
    }
}

- (void)setPrefs:(PianoStatusPrefs)prefs {
    _prefs = prefs;
    _expandAllDetails = prefs.expandAllDetails;
    if (!self.isViewLoaded) return;
    _expandHeaderBtn.activeHighlight = _expandAllDetails;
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
    _chkPanelExpandDefault.state = _prefs.expandAllDetails ? NSControlStateValueOn : NSControlStateValueOff;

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
    _segPowerMode.enabled = _model.writable;
    _segPowerMode.selectedSegment = _model.writable ? _model.segment : -1;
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
    _modeLabel.stringValue = text;
    _modeLabel.toolTip = text;
    _segPowerMode.accessibilityValue = text;
    _segPowerMode.toolTip = LPop(@"mode.help");
    BOOL restore = [self canRestoreCharge];
    if (restore) {
        _restoreCharge.title = [NSString stringWithFormat:LPop(@"mode.restore"),
            chargeSettingName(_savedCharge.limit, _savedCharge.manual)];
    }
    if (_restoreCharge.hidden == restore) {
        _restoreCharge.hidden = !restore;
        [self relayoutPopover];
    }
}

- (void)onPowerModeChanged:(id)sender {
    (void)sender;
    NSInteger seg = _segPowerMode.selectedSegment;
    unsigned limit = 0;
    BOOL bypass = NO;
    if (seg == 1) limit = 80;
    else if (seg == 2) limit = 85;
    else if (seg == 3) bypass = YES;
    if (seg < 0 || seg > 3 || !_model.writable) return;
    [self.delegate popoverRequestSetChargeLimit:limit manualBypass:bypass];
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
    BOOL newExpand = (_chkPanelExpandDefault.state == NSControlStateValueOn);
    if (_prefs.expandAllDetails != newExpand) {
        _prefs.expandAllDetails = newExpand;
        _expandAllDetails = newExpand;
        _expandHeaderBtn.activeHighlight = newExpand;
    }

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
    CGFloat maxRight = kInnerWidth - 94.0;
    CGFloat maxVW = MAX(28.0, maxRight - pillX);
    CGFloat vW = MIN([_versionPill fittedWidth], maxVW);
    _versionPill.frame = NSMakeRect(pillX, 0, vW, 20);
    [_versionPill setNeedsDisplay:YES];

    _macOSField.hidden = NO;
    _authorPill.hidden = NO;
    [_macOSField sizeToFit];
    _macOSField.frame = NSMakeRect(44.0, 20.0, _macOSField.frame.size.width, 16.0);
    CGFloat aW = [_authorPill fittedWidth];
    _authorPill.frame = NSMakeRect(NSMaxX(_macOSField.frame) + 4.0, 20.0, MIN(aW, maxRight - NSMaxX(_macOSField.frame) - 4), 18.0);
    [_authorPill setNeedsDisplay:YES];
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
    _pendingBanner.frame = NSMakeRect(kPadX + 12, 56, kInnerWidth - 24, 28);
    CGFloat contentTop = pending ? 92 : 60;
    CGFloat bodyH = 0.0;

    if (_customizeMode) {
        _dashboardGroup.hidden = YES;
        _customizeGroup.hidden = NO;
        bodyH = 354.0;
        _customizeGroup.frame = NSMakeRect(kPadX, 0, kInnerWidth, bodyH);
    } else {
        _customizeGroup.hidden = YES;
        _dashboardGroup.hidden = NO;

        CGFloat y = 0.0;
        unsigned visibleSections = 0;

        _computeRow.hidden = !_prefs.showPanelCompute;
        if (_prefs.showPanelCompute) {
            CGFloat computeH = _expandAllDetails ? 162.0 : 88.0;
            _cpuDetailGroup.hidden = !_expandAllDetails;
            _memDetailGroup.hidden = !_expandAllDetails;
            _computeRow.frame = NSMakeRect(0, y, kInnerWidth, computeH);
            _cpuCard.frame = NSMakeRect(0, 0, kTileWidth, computeH);
            _memCard.frame = NSMakeRect(kTileWidth + kTileGap, 0, kTileWidth, computeH);
            y += computeH;
            ++visibleSections;
        }

        _netCard.hidden = !_prefs.showPanelNetwork;
        if (_prefs.showPanelNetwork) {
            if (visibleSections++) y += 8.0;
            CGFloat netH = _expandAllDetails ? 120.0 : 78.0;
            _netDetailGroup.hidden = !_expandAllDetails;
            _netCard.frame = NSMakeRect(0, y, kInnerWidth, netH);
            y += netH;
        }

        _powerCard.hidden = !_prefs.showPanelPower;
        if (_prefs.showPanelPower) {
            if (visibleSections++) y += 8.0;
            CGFloat restoreH = _restoreCharge.hidden ? 0 : 30;
            CGFloat pwrH = (_expandAllDetails ? 306.0 : 140.0) + restoreH;
            [_powerDetailGroup setFrameOrigin:NSMakePoint(0, 140 + restoreH)];
            _powerDetailGroup.hidden = !_expandAllDetails;
            _powerCard.frame = NSMakeRect(0, y, kInnerWidth, pwrH);
            y += pwrH;
        }

        _hwCard.hidden = !_expandAllDetails;
        if (_expandAllDetails) {
            if (visibleSections++) y += 8.0;
            const CGFloat hwH = 142.0;
            _hwCard.frame = NSMakeRect(0, y, kInnerWidth, hwH);
            y += hwH;
        }

        if (visibleSections++) y += 8.0;
        _expandToggleBtn.hidden = NO;
        _expandToggleBtn.text = LPop(_expandAllDetails ? @"panel.expand.less" : @"panel.expand.more");
        _expandToggleBtn.symbolName = _expandAllDetails ? @"chevron.up" : @"chevron.down";
        _expandToggleBtn.frame = NSMakeRect(0, y, kInnerWidth, 28.0);
        [_expandToggleBtn setNeedsDisplay:YES];
        y += 28.0;

        _switchCard.hidden = !_prefs.showPanelBootSwitch;
        if (_prefs.showPanelBootSwitch) {
            if (visibleSections++) y += 8.0;
            CGFloat swH = 48.0;
            CGFloat btnY = 9.0;
            _androidBtn.frame = NSMakeRect(12.0, btnY, 152.0, 30.0);
            _fastbootBtn.frame = NSMakeRect(172.0, btnY, 152.0, 30.0);
            _switchCard.frame = NSMakeRect(0, y, kInnerWidth, swH);
            y += swH;
        }

        _emptyHintCard.hidden = (visibleSections > 1 || _expandAllDetails || _prefs.showPanelBootSwitch);
        if (!_emptyHintCard.hidden) {
            _emptyHintCard.frame = NSMakeRect(0, y + 8.0, kInnerWidth, 58.0);
            y += 66.0;
        }

        bodyH = y;
        _dashboardGroup.frame = NSMakeRect(kPadX, 0, kInnerWidth, bodyH);
    }

    CGFloat totalH = contentTop + bodyH + 12.0;
    if (_maximumHeight > 0) totalH = MIN(totalH, _maximumHeight);
    [_body setFrameSize:NSMakeSize(kPopoverWidth, bodyH)];
    _scroll.frame = NSMakeRect(0, contentTop, kPopoverWidth, MAX(0, totalH - contentTop - 12));
    NSSize targetSize = NSMakeSize(kPopoverWidth, totalH);
    // Let NSPopover resize both its window and content view; mutating _effectView size first
    // leaves NSPopover believing the size already matches, so expanding clips the top.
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
    if (!_switchCard) return;
    if (_pendingNext.length > 0) {
        _pendingLabel.stringValue = [NSString stringWithFormat:LPop(@"panel.switch.pending"),
                                     localizedBootTargetName(_pendingNext)];
        CGFloat cancelW = MAX(52.0, [_pendingCancelPill fittedWidth]);
        _pendingCancelPill.frame = NSMakeRect((kInnerWidth - 24.0) - cancelW, 0, cancelW, 26);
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

    // 1. CPU Tile + Expanded Telemetry
    if (cpu.valid) {
        _cpuPctLabel.stringValue = [NSString stringWithFormat:@"%d%%",
                                    (int)llround(piano_clamp_percent(cpu.totalPercent))];
    } else {
        _cpuPctLabel.stringValue = @"--";
    }
    [_cpuSparkView setPrimarySamples:cpuHistory count:cpuCount maxScale:100.0];

    PianoClusterInfo prime = details.clusters[1], perf = details.clusters[0];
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
    _memSymbolView.contentTintColor = pColor;
    _memPressureDot.dotColor = pColor;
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

    CGFloat pRight = 153.0;
    CGFloat pW = MIN(88.0, ceil([_memPressureLabel sizeThatFits:NSMakeSize(CGFLOAT_MAX, 20.0)].width) + 2.0);
    _memPressureLabel.frame = NSMakeRect(pRight - pW, 64.0, pW, 15.0);
    _memPressureDot.frame = NSMakeRect(NSMinX(_memPressureLabel.frame) - 8.5, 68.0, 6.5, 6.5);
    CGFloat availUsedW = MAX(0.0, NSMinX(_memPressureDot.frame) - 13.0);
    _memUsedLabel.frame = NSMakeRect(11.0, 64.0, availUsedW, 15.0);

    if (mem.valid && mem.totalBytes > 0) {
        _memUsedLabel.stringValue = [NSString stringWithFormat:@"%@/%@ GiB",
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

    // 3. Live Network Card + Expanded Interface/Packet Rows
    char rxBuf[24] = "--";
    char txBuf[24] = "--";
    if (net.valid) {
        piano_format_net_rate(net.rxBytesPerSec, rxBuf, sizeof(rxBuf));
        piano_format_net_rate(net.txBytesPerSec, txBuf, sizeof(txBuf));
    }
    _netDownValueLabel.stringValue = [NSString stringWithUTF8String:rxBuf];
    _netUpValueLabel.stringValue = [NSString stringWithUTF8String:txBuf];

    NSString *symName = @"network";
    NSString *kindText = net.valid ? LPop(@"panel.net.offline") : @"--";
    if (net.activeLink) {
        switch (net.primaryKind) {
            case PianoNetLinkWiFi:
                symName = @"wifi";
                kindText = LPop(@"panel.net.wifi");
                break;
            case PianoNetLinkCellular:
                symName = @"antenna.radiowaves.left.and.right";
                kindText = LPop(@"panel.net.cellular");
                break;
            case PianoNetLinkEthernet:
            default:
                symName = @"network";
                kindText = LPop(@"panel.net.ethernet");
                break;
        }
    }
    NSImageSymbolConfiguration *netSymCfg =
        [NSImageSymbolConfiguration configurationWithPointSize:12.0 weight:NSFontWeightMedium];
    NSImage *netImg = [[NSImage imageWithSystemSymbolName:symName accessibilityDescription:nil]
                       imageWithSymbolConfiguration:netSymCfg];
    netImg.template = YES;
    _netSymbolView.image = netImg;
    _netSymbolView.contentTintColor = net.activeLink ? accentForegroundColor() : [NSColor tertiaryLabelColor];

    _netKindPill.text = kindText;
    _netKindPill.pillStyle = net.activeLink ? PianoPillStyleAccentSubtle : PianoPillStyleNeutral;
    CGFloat kindW = [_netKindPill fittedWidth];
    _netKindPill.frame = NSMakeRect(NSMaxX(_netTitleLabel.frame) + 6.0, 10.0, kindW, 15.0);
    [_netKindPill setNeedsDisplay:YES];

    CGFloat sessionX = NSMaxX(_netKindPill.frame) + 4;
    _netSessionLabel.frame = NSMakeRect(sessionX, 11, MAX(0, kInnerWidth - 12 - sessionX), 14);
    _netSessionLabel.font = [NSFont monospacedDigitSystemFontOfSize:9.5 weight:NSFontWeightRegular];
    _netSessionLabel.stringValue = !net.valid ? @"--" : [NSString stringWithFormat:LPop(@"panel.net.session"),
                                    formatBytesCompact(net.sessionRxBytes),
                                    formatBytesCompact(net.sessionTxBytes)];

    if (net.truncated) _netSessionLabel.stringValue = [@"≥ " stringByAppendingString:_netSessionLabel.stringValue];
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
    _netKvIfaceVal.stringValue = net.activeLink ? [NSString stringWithFormat:@"%s · %@",
        net.primaryInterface, ipText ?: @"IPv4 --"] : @"--";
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
                                  _netSessionLabel, _netKvPacketsVal, _hwCommitLabel, _hwKvUfsVal,
                                  _hwKvSysVal, _powerKvProtoVal, _powerKvBattSysVal, _pumpHistory]) {
        field.toolTip = field.stringValue;
        field.accessibilityValue = field.stringValue;
    }
}

- (void)refreshHardwareCardWithDetails:(PianoMenuDetails)details {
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
    _storageLabel.stringValue = details.storageValid ? [NSString stringWithFormat:@"%@ / %@",
        formatBytesCompact(details.storageUsedBytes), formatBytesCompact(details.storageTotalBytes)] : @"--";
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
    _usbLabel.stringValue = @"--";
    if (details.lastResetUsbStep) {
        // The step number and whether the kernel panicked: what a report of the reset needs (the log has the whole line).
        NSString *reset = [NSString stringWithFormat:LPop((details.lastResetUsbStep & 0x80) ? @"panel.hw.usbResetPanicFmt"
                                                                                            : @"panel.hw.usbResetFmt"),
                           details.lastResetUsbStep & 0x3f];
        _usbLabel.stringValue = reset;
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
    // Reserve one line each for the ETA and thermal status in both languages.
    _thermalDot.frame = NSMakeRect(12, 74, 6.5, 6.5);
    _thermalLabel.alignment = NSTextAlignmentLeft;
    _thermalLabel.frame = NSMakeRect(24, 69, 300, 16);
    _powerTimeLabel.frame = NSMakeRect(12, 50, 312, 16);
    NSString *temp = details.cpuTempValid ? [NSString stringWithFormat:@"%.0f°C", details.cpuTempC] : @"--";
    NSString *cap = details.speedLimitValid ? [NSString stringWithFormat:@"%u%%", details.cpuSpeedLimitPct] : @"--";
    _powerKvThermVal.stringValue = [NSString stringWithFormat:LPop(@"panel.power.val.therm"), temp, cap];

    NSString *title = LPop(@"panel.power.unavailable");
    NSString *subtitle = nil;
    NSString *symbol = @"questionmark.circle";
    NSColor *tint = NSColor.secondaryLabelColor;
    switch (d.battery) {
        case BatteryCharging:
            title = LPop(@"panel.power.charging");
            symbol = @"battery.100percent.bolt";
            tint = d.glyph == GlyphFast ? accentForegroundColor() : NSColor.systemGreenColor;
            break;
        case BatteryFull:
        case BatteryPlugged:
        case BatteryBypass:
            title = d.battery == BatteryBypass ? LPop(@"panel.power.bypass") :
                d.battery == BatteryFull ? LPop(@"panel.power.full") : LPop(@"panel.power.external");
            symbol = @"powerplug";
            break;
        case BatteryDraining:
        case BatteryOffline:
            title = d.battery == BatteryDraining ? LPop(@"power.draining") : LPop(@"panel.power.battery");
            if (p.percentValid) {
                symbol = p.percent < 15 ? @"battery.0percent" : p.percent < 25 ? @"battery.25percent" :
                         p.percent < 60 ? @"battery.50percent" : p.percent < 85 ? @"battery.75percent" : @"battery.100percent";
            }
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
    _powerSymbolView.image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:title];
    _powerSymbolView.contentTintColor = tint;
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
    _powerBadgePill.hidden = !badge;
    _powerBadgePill.text = badge ?: @"";
    _powerBadgePill.symbolName = d.glyph == GlyphFast ? @"bolt.fill" : nil;
    _powerBadgePill.pillStyle = d.glyph == GlyphFast ? PianoPillStyleAccentSubtle : PianoPillStyleNeutral;
    CGFloat width = badge ? MIN(152, [_powerBadgePill fittedWidth]) : 0;
    _powerBadgePill.frame = NSMakeRect(324 - width, 10, width, 18);
    _powerStateLabel.frame = NSMakeRect(34, 10, 284 - width, 18);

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
    _powerKvBattSysVal.stringValue = [NSString stringWithFormat:LPop(@"panel.power.val.battSys"), battery, load];
    NSString *volt = p.valid && p.voltageValid ? [NSString stringWithFormat:@"%.3f V", p.voltageMv / 1000.] : @"--";
    NSString *amp = p.valid && p.amperageValid ? [NSString stringWithFormat:@"%+.3f A", p.amperageMa / 1000.] : @"--";
    _powerCell.stringValue = [NSString stringWithFormat:@"%@ · %@", volt, amp];
    _packA.stringValue = p.valid ? packReading(p.pack[0]) : @"--";
    _packB.stringValue = p.valid ? packReading(p.pack[1]) : @"--";
    _pumpLabel.stringValue = pumpReading(d, p);
    _pumpHistory.stringValue = p.valid && (p.faults || (p.exitReason[0] && strcmp(p.exitReason, "none")))
        ? [NSString stringWithFormat:@"%s · 0x%x", p.exitReason[0] ? p.exitReason : "--", p.faults] : @"--";
}

@end
