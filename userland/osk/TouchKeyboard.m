// SPDX-License-Identifier: BSD-2-Clause-Patent
// The on-screen keyboard, one in each login session and one at the login window, started by launchd. It types as a HID keyboard.
// On a desktop it is an input method of the palette kind as well, which works beside the user's own and hears whenever the focus
// enters or leaves a client. Whether there is a real keyboard, or a locked screen, is piano-osk's business: it sets the mode.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <InputMethodKit/InputMethodKit.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hidsystem/IOHIDUserDevice.h>
#import <QuartzCore/QuartzCore.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <notify.h>
#import <CoreGraphics/CGSession.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/IOMessage.h>
#include "PadDevice.h"
#include "OskSession.h"
#include "TouchLayout.h"

// The system ignores a caps lock shorter than 75 ms (IOHIDFamily IOHIDKeyboardFilter.mm, kCapsLockDelayMS).
static const NSTimeInterval kCapsLockHold = 0.1;

@interface NSEvent (PianoTouchKeyboard)
// Tells when a finger comes down in another process.
+ (id)addBackgroundTouchMonitorWithHandler:(void (^)(void))handler;
@end

// Exported by HIToolbox. TISEnableInputSource asks the user for an input method that is not the system's; option 2 enables it
// directly (macOS 27.3, TSMEnableInputSourceWithOptions).
extern OSStatus TISEnableInputSourceWithOptions(TISInputSourceRef source, uint32_t options);
#include "TouchSource.h"

// SkyLight's.
extern int SLSMainConnectionID(void);
extern uint64_t SLSSpaceCreate(int connection, int one, int zero);
extern CGError SLSSpaceSetAbsoluteLevel(int connection, uint64_t space, int level);
extern CGError SLSShowSpaces(int connection, CFArrayRef spaces);
extern CGError SLSSpaceAddWindowsAndRemoveFromSpaces(int connection, uint64_t space, CFArrayRef windows, int kinds);

// The lock screen is in a space at absolute level 300 (loginwindow, kSLSSpaceAbsoluteLevelScreenLock), before every window of
// the desktop's, whatever that window's own level.
static void putAboveLockScreen(NSArray<NSWindow *> *windows) {
    const int connection = SLSMainConnectionID();
    const uint64_t space = SLSSpaceCreate(connection, 1, 0);
    SLSSpaceSetAbsoluteLevel(connection, space, 400);
    SLSShowSpaces(connection, (__bridge CFArrayRef)@[@(space)]);
    SLSSpaceAddWindowsAndRemoveFromSpaces(connection, space, (__bridge CFArrayRef)[windows valueForKey:@"windowNumber"], 7);
}

static OSStatus selectAsInputMethod(void) {
    NSDictionary *ours = @{(__bridge id)kTISPropertyBundleID: @TOUCH_KEYBOARD_ID,
        (__bridge id)kTISPropertyInputSourceCategory: (__bridge id)kTISCategoryPaletteInputSource};
    NSArray *sources = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)ours, true));
    if (!sources.count) {
        OSStatus error = TISRegisterInputSource((__bridge CFURLRef)[NSURL fileURLWithPath:@TOUCH_KEYBOARD_APP]);
        if (error) return error;
        sources = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)ours, true));
    }
    return touch_select_palette((__bridge TISInputSourceRef)sources.firstObject);
}

static NSString *sourceLabel(void) {
    NSString *name = CFBridgingRelease(touch_copy_source_name(getuid() != 0));
    if (!name) return @"";
    NSUInteger end = touch_source_prefix((__bridge CFStringRef)name);
    if (!end) return @"";
    return end == name.length ? name : [[name substringToIndex:end] stringByAppendingString:@"…"];
}

// What each key says on the current keyboard layout, with these modifiers of HIToolbox down.
static NSArray<NSString *> *legendsWith(UInt32 modifiers, NSString *source) {
    CFDataRef layout = touch_copy_layout();
    NSMutableArray *legends = [NSMutableArray new];
    bool reference = false;
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        const TouchKey k = kTouchKeys[key];
        UniChar text[4];
        const UniCharCount length = k.name ? 0 : touch_legend(layout, k, modifiers, text, &reference);
        if (k.usage == kTouchSpace && source.length)
            [legends addObject:reference ? [source stringByAppendingString:@"  * ANSI"] : source];
        else if (k.usage == kTouchSpace && reference) [legends addObject:@"* ANSI reference"];
        else if (k.usage == kTouchSpace && source) [legends addObject:@""];
        else if (k.name) [legends addObject:@(k.name)];
        else [legends addObject:[NSString stringWithCharacters:text length:length]];
    }
    if (layout) CFRelease(layout);
    return legends;
}

@interface KeyView : NSView
@property TouchPart part;
- (void)touches:(NSEvent *)event;
- (void)forgetFingers;
- (void)cancelFingers;
@end

@interface KeyTouches : NSGestureRecognizer
@end

@interface Keyboard : NSObject
- (NSArray<KeyView *> *)views;
- (void)press:(unsigned)key at:(NSTimeInterval)time;
- (void)dragBy:(NSPoint)delta ended:(BOOL)ended;
- (void)resetInput:(InputBoundary)boundary;
- (void)up:(unsigned)key tapped:(BOOL)tapped;
- (BOOL)padActive;
- (BOOL)canFloat;
- (BOOL)padEligible;
- (BOOL)shown;
- (uint64_t)interaction;
- (uint8_t)padButtons;
- (void)padFrame:(NSData *)frame time:(double)time;
- (void)lift:(unsigned)key at:(NSTimeInterval)time mouse:(BOOL)mouse;
- (void)enter:(id)controller client:(id<IMKTextInput>)client;
- (void)leave:(id)controller;
- (BOOL)isOn:(unsigned)key;
- (NSString *)legend:(unsigned)key;
@end

static Keyboard *keyboard;

@interface TouchKeyboardController : IMKInputController
@end

@implementation TouchKeyboardController
- (void)activateServer:(id)sender {
    [keyboard enter:self client:sender];
}

- (void)deactivateServer:(id)sender {
    (void)sender;
    [keyboard leave:self];
}
@end

// AppKit gives a finger to gesture recognizers only, and to a view without one the clicks it makes of it.
@implementation KeyTouches
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [(KeyView *)self.view touches:event];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
}

- (void)touchesEndedWithEvent:(NSEvent *)event {
    [(KeyView *)self.view touches:event];
    if (![event touchesMatchingPhase:NSTouchPhaseTouching inView:self.view].count) self.state = NSGestureRecognizerStateEnded;
}

- (void)touchesCancelledWithEvent:(NSEvent *)event {
    (void)event;
    [keyboard resetInput:kInputCancel];
    self.state = NSGestureRecognizerStateCancelled;
}

- (void)touchesMovedWithEvent:(NSEvent *)event {
    [(KeyView *)self.view touches:event];
}

- (void)reset {
    [(KeyView *)self.view cancelFingers];
    [super reset];
}
@end

@implementation KeyView {
    NSMutableDictionary<id<NSCopying>, NSNumber *> *fingers;  // the key under each
    TouchDrag drag;
    NSPoint grip;
    NSEvent *seen;
    PadRole mouseRole;
    uint64_t nextFinger;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    fingers = [NSMutableDictionary new];
    self.wantsLayer = YES;
    KeyTouches *touches = [[KeyTouches alloc] initWithTarget:nil action:nil];
    touches.allowedTouchTypes = NSTouchTypeMaskDirect;
    [self addGestureRecognizer:touches];
    self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    return self;
}

- (BOOL)isFlipped {
    return YES;
}

- (void)cancelFingers {
    for (id finger in fingers.allKeys)
        if (![finger isEqual:@"mouse"]) return [keyboard resetInput:kInputCancel];
}

- (void)forgetFingers {
    mouseRole = kPadNone;
    touch_drag_cancel(&drag);
    [fingers removeAllObjects];
}

- (unsigned)hit:(NSPoint)p {
    return touch_contact_hit(&drag, p.x, p.y, self.part, self.bounds.size.width, self.bounds.size.height);
}

- (void)track:(id<NSCopying>)finger point:(NSPoint)p end:(BOOL)end at:(NSTimeInterval)time {
    NSNumber *number = fingers[finger];
    if (!number) return;
    if (number.unsignedLongLongValue >= kTouchKeyCount) {
        if (!touch_drag_track(&drag, number.unsignedLongLongValue, end)) return;
        // The flipped view moves with the panel. Measure the residual from the original grab point.
        if (end) [fingers removeObjectForKey:finger];
        return [keyboard dragBy:NSMakePoint(p.x - grip.x, grip.y - p.y) ended:end];
    }
    const unsigned key = number.unsignedIntValue;
    const BOOL cancel = touch_local(key) && touch_cancel_control(key, [self hit:p], kTouchKeys[key].usage != kTouchPad || !end || keyboard.padEligible);
    if (!end && !cancel) return;
    [fingers removeObjectForKey:finger];
    if (cancel) [keyboard up:key tapped:NO];
    else [keyboard lift:key at:time mouse:[(id)finger isEqual:@"mouse"]];
}

- (void)grab:(id)finger point:(NSPoint)p {
    NSSize size = self.bounds.size;
    if (!touch_grip(self.part, p.x, p.y, size.width, size.height)) return;
    // Grip tokens occupy a disjoint range above all key indices.
    if (!touch_drag_claim(&drag, kTouchKeyCount + ++nextFinger, fingers.count != 0)) return;
    fingers[finger] = @(drag.owner);
    grip = p;
}

- (void)press:(id<NSCopying>)finger key:(unsigned)key at:(NSTimeInterval)time {
    if (fingers[finger] || key == kTouchKeyCount || (kTouchKeys[key].usage == kTouchPad && !keyboard.padEligible)) return;
    fingers[finger] = @(key);
    [keyboard press:key at:time];
}

// One event can carry a finger that lifts and one that lands, and then comes twice.
- (void)touches:(NSEvent *)event {
    if (event == seen) return;
    if (!keyboard.shown) return;
    // Consume one event across both panels synchronously, whichever recognizer runs first.
    NSArray<KeyView *> *parts = self.part == kTouchWhole || self.part == kTouchFloating ? @[self] : keyboard.views;
    for (KeyView *view in parts) view->seen = event;
    for (KeyView *view in parts) {
        if (!(view.window.occlusionState & NSWindowOcclusionStateVisible)) return [keyboard resetInput:kInputCancel];
        if ([event touchesMatchingPhase:NSTouchPhaseCancelled inView:view].count) return [keyboard resetInput:kInputCancel];
    }
    const uint64_t began = keyboard.interaction;
    if (keyboard.padActive) {
        if (self.part != kTouchWhole) return;
        const NSSize size = self.bounds.size;
        const NSTouchPhase phases[] = {NSTouchPhaseBegan, NSTouchPhaseMoved, NSTouchPhaseEnded};
        NSMutableData *frame = [NSMutableData data];
        // Vacate a role before assigning its next finger in the same event.
        for (int i = kPadEnded; i >= kPadBegan; --i) {
            for (NSTouch *t in [event touchesMatchingPhase:phases[i] inView:self]) {
                if (i == kPadBegan && !fingers[t.identity]) fingers[t.identity] = @(++nextFinger);
                const uint64_t finger = fingers[t.identity].unsignedLongLongValue;
                if (!finger) continue;
                if (i == kPadEnded) [fingers removeObjectForKey:t.identity];
                const NSPoint p = [t locationInView:self];
                const PadSample sample = {finger, (PadPhase)i, pad_hit(p.x, p.y, size.width, size.height), p.x, p.y};
                [frame appendBytes:&sample length:sizeof(sample)];
            }
        }
        [keyboard padFrame:frame time:event.timestamp];
        return;
    }
    touch_drag_frame(&drag);
    for (KeyView *view in parts) {
        for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseEnded inView:view]) {
            [view track:t.identity point:[t locationInView:view] end:YES at:event.timestamp];
            if (began != keyboard.interaction) return;
        }
        for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseMoved inView:view])
            [view track:t.identity point:[t locationInView:view] end:NO at:event.timestamp];
    }
    if (self.part == kTouchFloating)
        for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseBegan inView:self])
            [self grab:t.identity point:[t locationInView:self]];
    for (unsigned i = 0; i < sizeof(kTouchStartPasses) / sizeof(*kTouchStartPasses); ++i) {
        const TouchStartPass pass = kTouchStartPasses[i];
        if (pass.view >= parts.count) continue;
        KeyView *view = parts[pass.view];
        for (NSTouch *t in [event touchesMatchingPhase:NSTouchPhaseBegan inView:view]) {
            const unsigned key = [view hit:[t locationInView:view]];
            if (key < kTouchKeyCount && touch_first(key) == pass.modifier) [view press:t.identity key:key at:event.timestamp];
        }
    }
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    (void)event;
    return YES;
}

// A pen comes as a mouse, and a mouse may type as well.
- (PadRole)role:(NSPoint)p {
    return pad_hit(p.x, p.y, self.bounds.size.width, self.bounds.size.height);
}

- (void)mouseDown:(NSEvent *)event {
    if (!keyboard.shown || !(self.window.occlusionState & NSWindowOcclusionStateVisible)) return;
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (keyboard.padActive) mouseRole = [self role:p];
    else {
        touch_drag_frame(&drag);
        [self grab:@"mouse" point:p];
        [self press:@"mouse" key:[self hit:p] at:event.timestamp];
    }
}

- (void)mouseDragged:(NSEvent *)event {
    [self track:@"mouse" point:[self convertPoint:event.locationInWindow fromView:nil] end:NO at:event.timestamp];
}

- (void)mouseUp:(NSEvent *)event {
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    const PadRole action = pad_exit(mouseRole, [self role:p]);
    mouseRole = kPadNone;
    if (action) return [keyboard resetInput:action == kPadHide ? kInputHide : kInputReturn];
    [self track:@"mouse" point:p end:YES at:event.timestamp];
}

- (void)drawRect:(NSRect)dirty {
    const float width = (float)self.bounds.size.width, height = (float)self.bounds.size.height;
    const CGFloat rows = touch_rows_height(self.part, height), unit = rows / kTouchRows;
    [NSColor.unemphasizedSelectedContentBackgroundColor setFill];
    NSRectFill(dirty);
    if (self.part == kTouchFloating) {
        [NSColor.secondaryLabelColor setFill];
        NSRect pill = NSMakeRect(width / 2 - 45, (rows + height) / 2 - 3, 90, 6);
        [[NSBezierPath bezierPathWithRoundedRect:pill xRadius:3 yRadius:3] fill];
    }
    const BOOL pad = keyboard.padActive;
    NSArray *labels = pad ? @[@"L", @"R", @"keyboard", @"keyboard.chevron.compact.down"] : nil;
    for (unsigned key = pad ? kPadPrimary : 0; key < (pad ? (unsigned)kPadOther : kTouchKeyCount); ++key) {
        const TouchRect r = pad ? pad_rect((PadRole)key, width, height) : touch_rect(key, self.part, width, height);
        if (!r.w) continue;
        const NSRect cap = NSInsetRect(NSMakeRect(r.x, r.y, r.w, r.h), unit * 0.05, unit * 0.05);
        if (!NSIntersectsRect(cap, dirty)) continue;
        NSString *label = pad ? labels[key - kPadPrimary] : [keyboard legend:key];
        const BOOL on = pad ? (keyboard.padButtons & (1u << (key - kPadPrimary))) != 0 : [keyboard isOn:key];
        [on ? NSColor.controlAccentColor : NSColor.controlColor setFill];
        [[NSBezierPath bezierPathWithRoundedRect:cap xRadius:unit * 0.12 yRadius:unit * 0.12] fill];
        if (!label.length) continue;

        NSColor *ink = on ? NSColor.alternateSelectedControlTextColor : NSColor.controlTextColor;
        if (!pad && kTouchKeys[key].usage == kTouchPad && !keyboard.padEligible) ink = NSColor.disabledControlTextColor;
        if (!pad && kTouchKeys[key].usage == kTouchFloat && !keyboard.canFloat) ink = NSColor.disabledControlTextColor;
        const CGFloat size = unit * (!pad && kTouchKeys[key].name ? 0.24 : 0.4);
        if (pad ? key >= kPadReturn : touch_is_symbol(key)) {
            NSImageSymbolConfiguration *look = [[NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightRegular]
                configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithHierarchicalColor:ink]];
            NSImage *image = [[NSImage imageWithSystemSymbolName:label accessibilityDescription:nil]
                imageWithSymbolConfiguration:look];
            const NSSize extent = image.size;
            [image drawInRect:NSMakeRect(NSMidX(cap) - extent.width / 2, NSMidY(cap) - extent.height / 2, extent.width, extent.height)
                     fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
        } else {
            NSDictionary *look = @{NSFontAttributeName: [NSFont systemFontOfSize:size], NSForegroundColorAttributeName: ink};
            NSSize extent = [label sizeWithAttributes:look];
            if (extent.width > cap.size.width) {
                look = @{NSFontAttributeName: [NSFont systemFontOfSize:size * cap.size.width / extent.width],
                         NSForegroundColorAttributeName: ink};
                extent = [label sizeWithAttributes:look];
            }
            [label drawAtPoint:NSMakePoint(NSMidX(cap) - extent.width / 2, NSMidY(cap) - extent.height / 2)
                                withAttributes:look];
        }
    }
}
@end

@implementation Keyboard {
    IMKServer *server;
    IOHIDUserDeviceRef device;
    id fingers, mice;  // the monitors of presses in other applications
    int modeToken, seenToken;
    TouchState state;
    TouchPad pad;
    IOHIDUserDeviceRef pointer;
    uint64_t interaction;
    unsigned blocked;
    IONotificationPortRef arrivals;
    io_iterator_t keyboards;
    io_object_t buttonInterest;
    uint32_t screenshots;
    NSTimeInterval since[kTouchKeyCount];
    BOOL capsLock;
    NSArray<NSString *> *legends;

    uint64_t generation;
    // The whole keyboard or its left half, and the right half.
    NSArray<NSPanel *> *panels;
    NSArray<KeyView *> *views;
    PianoOskLayout layout;
    PianoOskRect travelFrame;
    BOOL shown, screenPending;
    PianoOskPlacement placement;
    NSTimer *tracking;
    NSTimeInterval highlight[kTouchKeyCount];
    BOOL mousePad;

    PianoOskRise rise;
    id<IMKTextInput> verifying;
    BOOL checking;
    __weak id focus;  // the controller of the client that has it
    NSRect caret;     // where, empty when the client does not tell
}

- (instancetype)init {
    self = [super init];
    const BOOL desktop = getuid() != 0;  // launchd runs the login window's as root
    [self publish];
    if (desktop) {
        server = [[IMKServer alloc] initWithName:@TOUCH_KEYBOARD_ID "_Connection" bundleIdentifier:@TOUCH_KEYBOARD_ID];
        if (!server) NSLog(@"AUTO unavailable: IMK server initialization failed");
        else {
            OSStatus error = selectAsInputMethod();
            if (error) {
                server = nil;
                NSLog(@"AUTO unavailable: palette error %d", (int)error);
            }
        }
    }
    panels = @[[self newPanel], [self newPanel]];
    views = @[panels[0].contentView.subviews[0], panels[1].contentView.subviews[0]];
    putAboveLockScreen(panels);
    for (NSPanel *panel in panels)
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(occlusion:)
                                                   name:NSWindowDidChangeOcclusionStateNotification object:panel];
    NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
    layout = piano_osk_restore([defaults boolForKey:@"split"], desktop && [defaults boolForKey:@"floating"],
                               [defaults objectForKey:@"floatX"] && [defaults objectForKey:@"floatY"],
                               [defaults doubleForKey:@"floatX"], [defaults doubleForKey:@"floatY"]);

    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(screenChanged)
                                               name:NSApplicationDidChangeScreenParametersNotification object:nil];
    NSNotificationCenter *workspace = NSWorkspace.sharedWorkspace.notificationCenter;
    for (NSString *name in @[NSWorkspaceWillSleepNotification, NSWorkspaceDidWakeNotification,
                             NSWorkspaceSessionDidResignActiveNotification, NSWorkspaceSessionDidBecomeActiveNotification])
        [workspace addObserver:self selector:@selector(sessionChanged:) name:name object:nil];
    for (NSString *name in @[@"com.apple.screenIsLocked", @"com.apple.screenIsUnlocked"])
        [NSDistributedNotificationCenter.defaultCenter addObserver:self selector:@selector(sessionChanged:) name:name object:nil
                                                suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    [workspace addObserver:self selector:@selector(clearLatch:) name:NSWorkspaceDidActivateApplicationNotification object:nil];
    [self watchKeyboards];
    if (desktop && arrivals) [self watchButtons];
    [workspace addObserver:self selector:@selector(tellSeen) name:NSWorkspaceScreensDidWakeNotification object:nil];
    // AppKit holds these back from an application that is not active, and this one never is.
    [NSDistributedNotificationCenter.defaultCenter addObserver:self selector:@selector(sourceChanged:)
                                                          name:(__bridge NSString *)kTISNotifySelectedKeyboardInputSourceChanged object:nil
                                            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    [NSDistributedNotificationCenter.defaultCenter addObserver:self selector:@selector(sourceChanged:)
                                                          name:(__bridge NSString *)kTISNotifyEnabledKeyboardInputSourcesChanged object:nil
                                            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    [self relabel];
    fingers = [NSEvent addBackgroundTouchMonitorWithHandler:^{ [self touchedElsewhere]; }];
    // A pen comes as a mouse. A press while the focus is being looked at is what an application makes of the finger.
    mice = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown handler:^(NSEvent *event) {
        if (self->mousePad) [self resetInput:kInputHide];
        [self clearLatch:nil];
        if (event.subtype == NSEventSubtypeTabletPoint) [self touchedElsewhere];
        else if (!self->rise.looks) piano_osk_pressed(&self->rise, true);
    }];
    notify_register_check([NSString stringWithFormat:@PIANO_OSK_SEEN_FORMAT, getuid()].UTF8String, &seenToken);
    notify_register_dispatch([NSString stringWithFormat:@PIANO_OSK_MODE_FORMAT, getuid()].UTF8String, &modeToken, dispatch_get_main_queue(), ^(int token) {
        (void)token;
        [self readMode];
    });
    [self readMode];
    return self;
}


- (NSPanel *)newPanel {
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSZeroRect styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                                  backing:NSBackingStoreBuffered defer:NO];
    panel.level = kCGAssistiveTechHighWindowLevel;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                               NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    panel.hidesOnDeactivate = NO;
    panel.canBecomeVisibleWithoutLogin = YES;
    panel.animationBehavior = NSWindowAnimationBehaviorNone;
    panel.opaque = NO;
    panel.backgroundColor = NSColor.clearColor;
    panel.contentView.wantsLayer = YES;
    [panel.contentView addSubview:[[KeyView alloc] initWithFrame:panel.contentView.bounds]];
    return panel;
}

#pragma mark Trackpad

- (BOOL)shown {
    // A queued tap can precede the main-queue focus check. Verify now, never replay it later.
    if (verifying && !pointer) [self verifyFocus:rise.focusGeneration];
    return piano_osk_accepts_input(&rise, shown, pointer != NULL);
}
- (NSArray<KeyView *> *)views { return views; }
- (BOOL)canFloat { return getuid() != 0 && !blocked; }
- (BOOL)padActive { return pointer != NULL; }
- (uint8_t)padButtons { return pad.buttons; }
- (uint64_t)interaction { return interaction; }

- (void)resetInput:(InputBoundary)boundary {
    const BOOL restore = self.padActive;
    if (restore && (boundary == kInputReturn || boundary == kInputHide)) [self invalidateFocus];
    [self letGo:boundary];
    if (restore) [self settle];
}

- (void)occlusion:(NSNotification *)note {
    NSWindow *window = note.object;
    if (!(window.occlusionState & NSWindowOcclusionStateVisible) &&
        (window == panels[0] || views[0].part == kTouchLeftHalf)) [self resetInput:kInputOccluded];
    if (window == panels[0]) [self tellSeen];
}

// A second external keyboard can arrive without a mode change from piano-osk.
static void keyboardAdded(void *context, io_iterator_t iterator) {
    BOOL added = NO;
    for (io_service_t service; (service = IOIteratorNext(iterator)); ) {
        IOObjectRelease(service);
        added = YES;
    }
    if (added) [(__bridge Keyboard *)context resetInput:kInputAttached];
}

static uint32_t screenshotCount(io_service_t buttons) {
    NSNumber *count = CFBridgingRelease(IORegistryEntryCreateCFProperty(buttons, CFSTR("piano-buttons-screenshots"), NULL, 0));
    return count.unsignedIntValue;
}

static void buttonsChanged(void *context, io_service_t service, natural_t type, void *argument) {
    (void)argument;
    if (type != kIOMessageServicePropertyChange) return;
    Keyboard *owner = (__bridge Keyboard *)context;
    const uint32_t count = screenshotCount(service);
    if (!count || count == owner->screenshots) return;
    owner->screenshots = count;  // Discard locked or inactive events, even across unlock.
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    if (!desktop_session_allowed((__bridge CFDictionaryRef)session, (__bridge CFNumberRef)@(getuid()), owner->blocked)) return;
    // Leave a live trackpad and the keyboard's visibility alone.
    if (!owner.padActive) [owner letGo:kInputCancel];
    [owner send:touch_screenshot()];
}

- (void)watchButtons {
    io_service_t buttons = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoButtons"));
    if (!buttons) return;
    screenshots = screenshotCount(buttons);
    IOServiceAddInterestNotification(arrivals, buttons, kIOGeneralInterest, buttonsChanged, (__bridge void *)self, &buttonInterest);
    IOObjectRelease(buttons);
}

- (void)watchKeyboards {
    arrivals = IONotificationPortCreate(kIOMainPortDefault);
    if (!arrivals) return;
    IONotificationPortSetDispatchQueue(arrivals, dispatch_get_main_queue());
    NSMutableDictionary *match = CFBridgingRelease(IOServiceMatching("IOHIDDevice"));
    match[@kIOPropertyMatchKey] = @{@kIOHIDPrimaryUsagePageKey: @(PIANO_OSK_HID_PAGE_GENERIC_DESKTOP),
                                    @kIOHIDPrimaryUsageKey: @(PIANO_OSK_HID_USAGE_GD_KEYBOARD)};
    if (IOServiceAddMatchingNotification(arrivals, kIOFirstMatchNotification, (__bridge_retained CFDictionaryRef)match,
                                         keyboardAdded, (__bridge void *)self, &keyboards) == KERN_SUCCESS)
        keyboardAdded(NULL, keyboards);
}

- (void)sessionChanged:(NSNotification *)note {
    if (!NSThread.isMainThread) {
        dispatch_async(dispatch_get_main_queue(), ^{ [self sessionChanged:note]; });
        return;
    }
    [self invalidateFocus];
    NSString *name = note.name;
    if ([name isEqual:NSWorkspaceWillSleepNotification]) [self resetInput:kInputSleep];
    else if ([name isEqual:NSWorkspaceDidWakeNotification]) [self resetInput:kInputWake];
    else if ([name isEqual:NSWorkspaceSessionDidResignActiveNotification]) [self resetInput:kInputResign];
    else if ([name isEqual:NSWorkspaceSessionDidBecomeActiveNotification]) [self resetInput:kInputActivate];
    else [self resetInput:[name isEqual:@"com.apple.screenIsLocked"] ? kInputLock : kInputUnlock];
    if (shown && (!rise.up || layout.mode == kOskFloating)) [self settle];
}

- (BOOL)padEligible {
    if (!getuid() || !shown || !keyboards || !(panels[0].occlusionState & NSWindowOcclusionStateVisible)) return NO;
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    return pad_session_allowed((__bridge CFDictionaryRef)session, (__bridge CFNumberRef)@(getuid()), blocked, rise.mode);
}

static bool sendPad(void *context, PadReport report) {
    if ((report.buttons || report.x || report.y || report.wheel) && !keyboard.padEligible) return false;
    IOReturn error = IOHIDUserDeviceHandleReportWithTimeStamp(context, mach_absolute_time(),
                                                             (const uint8_t *)&report, sizeof(report));
    if (error) NSLog(@"pointer report unconfirmed: %#x", (unsigned)error);
    return !error;
}

- (void)startPad:(BOOL)mouse {
    if (!self.padEligible) return;
    const uint64_t began = interaction;
    NSDictionary *properties = @{@kIOHIDReportDescriptorKey: [NSData dataWithBytes:kPadDescriptor length:sizeof(kPadDescriptor)],
                                 @kIOHIDProductKey: @TOUCH_KEYBOARD_PRODUCT " Pointer",
                                 @kIOHIDSerialNumberKey: @(getuid()).stringValue};
    IOHIDUserDeviceRef next = IOHIDUserDeviceCreateWithProperties(NULL, (__bridge CFDictionaryRef)properties, 0);
    if (!next) return NSLog(@"the system refused the HID pointer");
    IOHIDUserDeviceSetDispatchQueue(next, dispatch_queue_create(TOUCH_KEYBOARD_ID ".pointer", DISPATCH_QUEUE_SERIAL));
    IOHIDUserDeviceSetCancelHandler(next, ^{ CFRelease(next); });
    IOHIDUserDeviceActivate(next);
    if (!sendPad(next, (PadReport){0}) || !self.padEligible || interaction != began) return IOHIDUserDeviceCancel(next);
    [self letGo:kInputSwitch];
    mousePad = mouse;
    pointer = next;
    [self settle];
}

- (void)padFrame:(NSData *)frame time:(double)time {
    if (!pointer || !self.padEligible) return [self resetInput:kInputCancel];
    mousePad = NO;  // From here the pad itself can generate outside clicks.
    const uint8_t before = pad.buttons;
    const PadRole action = pad_frame(&pad, frame.bytes, frame.length / sizeof(PadSample), time,
                                     NSEvent.doubleClickInterval, NSFont.systemFontSize, sendPad, pointer);
    if (action == kPadReturn) return [self resetInput:kInputReturn];
    if (action == kPadHide) return [self resetInput:kInputHide];
    if (action != kPadNone) return [self resetInput:kInputCancel];
    if (pad.buttons != before) views[0].needsDisplay = YES;
}

#pragma mark Keys

- (void)publish {
    NSDictionary *properties = @{
        @kIOHIDReportDescriptorKey: [NSData dataWithBytes:kTouchDescriptor length:sizeof(kTouchDescriptor)],
        @kIOHIDProductKey: @TOUCH_KEYBOARD_PRODUCT,
        // Every login session has a keyboard, and all of them see each other's.
        @kIOHIDSerialNumberKey: @(getuid()).stringValue,
        @kIOHIDBuiltInKey: @YES,
        // IOHIDEventDriver::parseKeyboardElement takes the Globe key only from a keyboard with this property.
        @"AppleVendorSupported": @YES,
    };
    device = IOHIDUserDeviceCreateWithProperties(NULL, (__bridge CFDictionaryRef)properties, IOHIDUserDeviceOptionsCreateOnActivate);
    if (!device) {
        NSLog(@"the system refused the HID keyboard");
        exit(1);
    }
    IOHIDUserDeviceRegisterSetReportBlock(device, ^(IOHIDReportType type, uint32_t identifier, const uint8_t *report, CFIndex length) {
        (void)type, (void)identifier;
        const BOOL lit = length > 0 && report[0] & 1;
        dispatch_async(dispatch_get_main_queue(), ^{
            self->capsLock = lit;
            [self relabel];
        });
        return kIOReturnSuccess;
    });
    // Not the main queue: the system waits for the answer to a report, and the main thread may be waiting for an application.
    IOHIDUserDeviceSetDispatchQueue(device, dispatch_queue_create(TOUCH_KEYBOARD_ID, DISPATCH_QUEUE_SERIAL));
    IOHIDUserDeviceActivate(device);
}

- (void)send:(TouchReports)out {
    for (unsigned i = 0; i < out.count; ++i) {
        if (IOHIDUserDeviceHandleReportWithTimeStamp(device, mach_absolute_time(), (const uint8_t *)&out.report[i], sizeof(TouchReport))) {
            // The last accepted report may still hold a modifier. Retire the keyboard with its process.
            NSLog(@"keyboard report unconfirmed");
            exit(1);
        }
    }
}

- (void)press:(unsigned)key at:(NSTimeInterval)time {
    since[key] = time;
    const uint8_t before = state.now.modifiers;
    [self send:touch_down(&state, key)];
    // Extend only the cap fill. HID release and modifier state stay synchronous.
    highlight[key] = time;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 70 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        if (self->highlight[key] != time) return;
        self->highlight[key] = 0;
        [self redraw:key from:self->state.now.modifiers];
    });
    [self redraw:key from:before];
}

- (void)lift:(unsigned)key at:(NSTimeInterval)time mouse:(BOOL)mouse {
    const NSTimeInterval held = time - since[key];
    // The time after which AppKit's press gesture takes a press for more than a click.
    const BOOL tapped = held < NSEvent.doubleClickInterval;
    if (touch_local(key)) [self up:key tapped:NO];
    if (kTouchKeys[key].usage == kTouchPad) return [self startPad:mouse];
    const BOOL floatKey = kTouchKeys[key].usage == kTouchFloat;
    if (floatKey && !self.canFloat) return;
    const BOOL hideKey = kTouchKeys[key].usage == kTouchHide;
    if (floatKey || hideKey || kTouchKeys[key].usage == kTouchSplit) {
        if (hideKey && tapped) {
            rise.up = false;
        } else {
            layout.mode = piano_osk_toggle(layout.mode, floatKey ? kOskFloating : kOskSplit);
            [NSUserDefaults.standardUserDefaults setBool:layout.mode == kOskSplit forKey:@"split"];
            [NSUserDefaults.standardUserDefaults setBool:layout.mode == kOskFloating forKey:@"floating"];
            [self letGo:kInputSwitch];
        }
        [self settle];
        return;
    }
    const uint64_t began = interaction;
    if (kTouchKeys[key].usage == kTouchCapsLock && held < kCapsLockHold)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((kCapsLockHold - held) * NSEC_PER_SEC)), dispatch_get_main_queue(),
                       ^{ if (self->interaction == began) [self up:key tapped:tapped]; });
    else
        [self up:key tapped:tapped];
}

- (void)up:(unsigned)key tapped:(BOOL)tapped {
    const uint8_t before = state.now.modifiers;
    [self send:touch_up(&state, key, tapped)];
    [self redraw:key from:before];
}

- (void)letGo:(InputBoundary)boundary {
    mousePad = NO;
    ++interaction;
    memset(highlight, 0, sizeof(highlight));
    [self send:pad_disconnect(boundary, &rise, &blocked, &pointer, &pad, &state, sendPad)];
    for (KeyView *view in views) [view forgetFingers];
    [self relabel];
}

- (void)redraw:(unsigned)key from:(uint8_t)modifiers {
    if (modifiers != state.now.modifiers) {
        [self relabel];
        return;
    }
    for (KeyView *view in views) {
        const TouchRect r = touch_rect(key, view.part, (float)view.bounds.size.width, (float)view.bounds.size.height);
        [view setNeedsDisplayInRect:NSMakeRect(r.x, r.y, r.w, r.h)];
    }
}

- (void)sourceChanged:(NSNotification *)notification {
    (void)notification;
    [self relabel];
}

- (void)relabel {
    const uint8_t down = state.now.modifiers;
    // Bits 1 and 5, 2 and 6: the left and right shift and option.
    legends = legendsWith((down & 0x22 ? shiftKey : 0) | (down & 0x44 ? optionKey : 0) | (capsLock ? alphaLock : 0), sourceLabel());
    for (KeyView *view in views) view.needsDisplay = YES;
}

- (BOOL)isOn:(unsigned)key {
    return touch_cap_on(&state, key, highlight[key] != 0, capsLock);
}

- (NSString *)legend:(unsigned)key {
    if (kTouchKeys[key].usage == kTouchFloat && self.canFloat && layout.mode == kOskFloating) return @"Dock";
    if (kTouchKeys[key].usage == kTouchSplit && layout.mode == kOskSplit) return @"Join";
    return legends[key];
}

#pragma mark Coming and going

- (void)clearLatch:(NSNotification *)note {
    (void)note;
    if (!state.latched || state.taken) return;
    TouchReports out = {0};
    touch_unlatch(&state, &out);
    [self send:out];
    [self relabel];
}

// AppKit looks for a new text field after an event of the application's queue, and what a finger does never passes through that:
// a web page, one view with many fields, would keep the focus change to itself until the next key. An event without a meaning, the
// one a script launches a running application with, makes AppKit look. A tap ends before the press gesture takes it for more than
// a click, most of them long before that.
- (void)touchedElsewhere {
    [self clearLatch:nil];
    piano_osk_pressed(&rise, false);
    if (rise.up != shown) [self settle];
    if (rise.mode != PIANO_OSK_AUTO) return;
    IMKInputController *controller = focus;
    const uint64_t token = rise.focusGeneration;
    const BOOL asks = !rise.up && rise.text;
    const NSRange before = asks ? controller.client.selectedRange : NSMakeRange(NSNotFound, 0);
    for (NSNumber *after in @[@0.25, @(NSEvent.doubleClickInterval + 0.1)]) {
        ++rise.looks;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(after.doubleValue * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
            NSAppleEventDescriptor *nothing = [NSAppleEventDescriptor
                appleEventWithEventClass:kASAppleScriptSuite eventID:kASLaunchEvent
                        targetDescriptor:[NSAppleEventDescriptor descriptorWithProcessIdentifier:front]
                                returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
            [nothing sendEventWithOptions:NSAppleEventSendNoReply | NSAppleEventSendNeverInteract timeout:0 error:nil];
            if (asks && token == self->rise.focusGeneration && !self->rise.up && self->focus == controller) {
                const NSRange now = controller.client.selectedRange;
                piano_osk_looked(&self->rise, now.length, !NSEqualRanges(now, before), !controller.client.length);
                if (self->rise.up) [self settle];
            }
            piano_osk_finish_look(&self->rise);
        });
    }
}

- (void)enter:(id)controller client:(id<IMKTextInput>)client {
    if (!pointer && focus != controller) [self letGo:kInputCancel];
    focus = controller;
    const uint64_t token = piano_osk_depart(&rise);
    verifying = client;
    // The client is still busy with the focus change it reports.
    dispatch_async(dispatch_get_main_queue(), ^{ [self verifyFocus:token]; });
}

- (NSRect)insertion:(id<IMKTextInput>)client {
    if (!getuid() || blocked || pointer || !client) return NSZeroRect;
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    if (!desktop_session_allowed((__bridge CFDictionaryRef)session, (__bridge CFNumberRef)@(getuid()), blocked)) return NSZeroRect;
    const NSRange selection = client.selectedRange;
    // The range is document-relative. IMK warns that polling document length can be expensive.
    const NSUInteger index = piano_osk_insertion(selection.location, selection.length, NSNotFound - 1);
    if (index == SIZE_MAX) return NSZeroRect;
    NSRect line = [client firstRectForCharacterRange:NSMakeRange(index, 0) actualRange:NULL];
    // IMKInputSession.h: attributes takes an inline-relative index, zero for current selection.
    if (line.size.height <= 0) [client attributesForCharacterIndex:0 lineHeightRectangle:&line];
    return CGRectStandardize(line);
}

// Scrolling need not change selectedRange or activate a new controller.
- (void)trackInsertion {
    if (screenPending) return [self screenChanged];
    if (!getuid() || blocked || checking || verifying || pointer || !shown || rise.pending || touch_held(&state)) return;
    const uint64_t token = rise.focusGeneration;
    IMKInputController *controller = focus;
    checking = YES;
    NSRect line = rise.text ? [self insertion:controller.client] : NSZeroRect;
    checking = NO;
    if (verifying) return [self verifyFocus:rise.focusGeneration];
    if (token != rise.focusGeneration || controller != focus || !shown || pointer) return;
    caret = line;
    [self settle];
}

- (void)verifyFocus:(uint64_t)token {
    if (checking || !verifying || token != rise.focusGeneration) return;
    id<IMKTextInput> client = verifying;
    checking = YES;
    NSRect line = NSZeroRect;
    // Finder icons accept type-to-select but have no insertion point.
    const BOOL text = focus && client.length != INT_MAX &&
                      ![client.validAttributesForMarkedText containsObject:@"__NSUsesFloatingInputWindow"];
    if (text) line = [self insertion:client];
    checking = NO;
    if (token != rise.focusGeneration) {
        if (verifying) [self verifyFocus:rise.focusGeneration];
        return;
    }
    verifying = nil;
    caret = line;
    piano_osk_focused(&rise, text);
    [self settle];
}

- (void)invalidateFocus {
    caret = NSZeroRect;
    const uint64_t token = piano_osk_boundary(&rise);
    if (verifying) dispatch_async(dispatch_get_main_queue(), ^{ [self verifyFocus:token]; });
}

- (void)leave:(id)controller {
    // The next client may enter before this one leaves.
    if (focus != controller) return;
    focus = nil;
    verifying = nil;
    caret = NSZeroRect;
    if (!pointer) [self letGo:kInputCancel];
    const uint64_t token = piano_osk_depart(&rise);
    if (!rise.pending) return [self settle];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kOskTransferMs * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        if (piano_osk_expire(&self->rise, token)) [self settle];
    });
}

- (void)readMode {
    uint64_t asked = 0;
    notify_get_state(modeToken, &asked);
    if (!asked || asked == generation) return;
    generation = asked;
    [self invalidateFocus];
    piano_osk_set_mode(&rise, piano_osk_panel_mode(asked, server != nil));
    [self letGo:kInputMode];
    [self settle];
    // Recheck after the lock screen appears.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [self tellSeen]; });
}

// To piano-osk, which takes the system's keyboard for one that does not show: the window list is in order from the front.
- (void)tellSeen {
    uint64_t asked = 0;
    notify_get_state(modeToken, &asked);
    if (!generation || asked != generation) return;
    BOOL inFront = rise.mode == PIANO_OSK_AUTO;
    if (shown && !inFront) {
        for (NSDictionary *window in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID))) {
            if ([window[(__bridge id)kCGWindowOwnerName] isEqual:@"loginwindow"]) break;
            if ([window[(__bridge id)kCGWindowNumber] integerValue] != panels[0].windowNumber) continue;
            inFront = YES;
            break;
        }
    }
    // A degraded AUTO request must reach the existing system fallback.
    uint64_t reply = piano_osk_panel_reply(generation, &rise, shown, inFront);
    notify_set_state(seenToken, reply);
    notify_post([NSString stringWithFormat:@PIANO_OSK_SEEN_FORMAT, getuid()].UTF8String);
}

- (void)dragBy:(NSPoint)delta ended:(BOOL)ended {
    PianoOskRect card = placement.left;
    card.x = panels[0].frame.origin.x;
    card.y = panels[0].frame.origin.y;
    piano_osk_drag(&layout, travelFrame, card, delta.x, delta.y);
    placement.left = piano_osk_float(layout, travelFrame);
    [panels[0] setFrameOrigin:NSMakePoint(placement.left.x, placement.left.y)];
    if (ended) {
        [NSUserDefaults.standardUserDefaults setDouble:layout.x forKey:@"floatX"];
        [NSUserDefaults.standardUserDefaults setDouble:layout.y forKey:@"floatY"];
    }
}

- (void)screenChanged {
    screenPending = shown && touch_held(&state);
    if (screenPending) return;
    [self invalidateFocus];
    [self letGo:kInputSwitch];
    if (shown && getuid() && !blocked && !verifying && !checking && !rise.pending) return [self trackInsertion];
    [self settle];
}

- (void)settle {
    NSScreen *screen = nil;
    for (NSScreen *s in NSScreen.screens)
        if (CGDisplayIsBuiltin([s.deviceDescription[@"NSScreenNumber"] unsignedIntValue])) screen = s;
    const BOOL raise = screen && (pointer || rise.up);
    if (!raise && shown) [self letGo:kInputCancel];
    if (raise) {
        if (!shown) {
            placement = (PianoOskPlacement){0};
            [self relabel];
        }
        const BOOL desktop = getuid() != 0;
        const NSRect usable = desktop ? screen.visibleFrame : screen.frame;
        const CGFloat across = usable.size.width, tall = usable.size.height;
        PianoOskLayout active = layout;
        active.mode = piano_osk_layout(layout.mode, self.canFloat, pointer, across > tall);
        const BOOL halves = active.mode == kOskSplit;
        const TouchPart part = halves ? kTouchLeftHalf : active.mode == kOskFloating ? kTouchFloating : kTouchWhole;
        // Preserve LoginWindow sizing and its previous top edge.
        const PianoOskRect frame = {usable.origin.x, usable.origin.y, across, NSMaxY(screen.visibleFrame) - usable.origin.y};
        const PianoOskRect line = {caret.origin.x, caret.origin.y, caret.size.width, caret.size.height};
        const CGFloat height = touch_height((float)(halves ? tall : across), (float)tall);
        const CGFloat left = halves ? tall * kTouchPartQuarters[kTouchLeftHalf] / kTouchRowQuarters : across;
        const CGFloat right = halves ? tall * kTouchPartQuarters[kTouchRightHalf] / kTouchRowQuarters : 0;
        if (!piano_osk_place(&placement, frame, rise.text ? line : (PianoOskRect){0}, height, left, right,
                             desktop, rise.mode, pointer, shown && touch_held(&state), active)) return;
        travelFrame = frame;
        const PianoOskRect a = placement.left, b = placement.right;
        const NSRect place = NSMakeRect(a.x, a.y, a.width, a.height);
        const NSRect second = NSMakeRect(b.x, b.y, b.width, b.height);
        if (shown && views[0].part == part &&
            NSEqualRects(panels[0].frame, place) && (!halves || NSEqualRects(panels[1].frame, second))) return;
        views[0].part = part;
        views[0].layer.cornerRadius = part == kTouchFloating ? 14 : 0;
        views[0].layer.masksToBounds = part == kTouchFloating;
        views[1].part = kTouchRightHalf;
        [panels[0] setFrame:place display:YES];
        if (halves) [panels[1] setFrame:second display:YES];
        if (shown && !halves) [panels[1] orderOut:nil];
        else if (shown) [panels[1] orderFrontRegardless];
    }
    if (raise == shown) return;
    shown = raise;
    [tracking invalidate];
    tracking = nil;
    if (shown) tracking = [NSTimer scheduledTimerWithTimeInterval:0.2 repeats:YES block:^(NSTimer *timer) {
        if (timer == self->tracking) [self trackInsertion];
    }];

    // Immediate placement keeps every displayed key at its hit target, including with Reduce Motion.
    if (!shown) {
        for (NSPanel *panel in panels) [panel orderOut:nil];
    } else {
        [panels[0] orderFrontRegardless];
        if (views[0].part == kTouchLeftHalf) [panels[1] orderFrontRegardless];
    }
    [self tellSeen];
}
@end

// Where the running keyboard has its keys, in points from the top left corner of the main display, for a test to touch them. The
// halves are two windows.
static int printLayout(void) {
    CGDirectDisplayID displays[8];
    uint32_t count = 0;
    CGGetActiveDisplayList(8, displays, &count);
    for (uint32_t i = 0; i < count; ++i) {
        const CGRect r = CGDisplayBounds(displays[i]);
        if (!CGDisplayIsBuiltin(displays[i])) continue;
        printf("display %g %g %g %g rotation %g\n", r.origin.x, r.origin.y, r.size.width, r.size.height,
               CGDisplayRotation(displays[i]));
    }
    NSSize usable = NSZeroSize;
    for (NSScreen *screen in NSScreen.screens)
        if (CGDisplayIsBuiltin([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue])) usable = screen.visibleFrame.size;
    NSArray *plain = legendsWith(0, nil), *shifted = legendsWith(shiftKey, nil);
    unsigned found = 0;
    CGRect at[2] = {CGRectZero, CGRectZero};
    for (NSDictionary *window in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID))) {
        const pid_t owner = [window[(__bridge id)kCGWindowOwnerPID] intValue];
        if (found < 2 && [window[(__bridge id)kCGWindowLayer] intValue] == kCGAssistiveTechHighWindowLevel &&
            [[NSRunningApplication runningApplicationWithProcessIdentifier:owner].bundleIdentifier isEqual:@TOUCH_KEYBOARD_ID])
            CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)window[(__bridge id)kCGWindowBounds], &at[found++]);
    }
    for (unsigned i = 0; i < found; ++i) {
        const BOOL compact = found == 1 && piano_osk_compact(at[i].size.width, at[i].size.height, usable.width, usable.height);
        const TouchPart part = compact ? kTouchFloating : found == 1 ? kTouchWhole : at[i].origin.x < at[1 - i].origin.x ? kTouchLeftHalf : kTouchRightHalf;
        printf("keyboard %g %g %g %g\n", at[i].origin.x, at[i].origin.y, at[i].size.width, at[i].size.height);
        for (unsigned key = 0; key < kTouchKeyCount; ++key) {
            const TouchRect r = touch_rect(key, part, (float)at[i].size.width, (float)at[i].size.height);
            if (!r.w) continue;
            printf("key %#x %.1f %.1f %s %s\n", kTouchKeys[key].usage, at[i].origin.x + r.x + r.w / 2, at[i].origin.y + r.y + r.h / 2,
                   [plain[key] UTF8String], [shifted[key] UTF8String]);
        }
    }
    if (found) return 0;
    puts("keyboard hidden");
    return 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--layout")) return printLayout();
        // A racing input method launch must exit before AppKit or HID setup. Keep the lock until process exit.
        NSString *lock = [NSTemporaryDirectory() stringByAppendingPathComponent:@TOUCH_KEYBOARD_ID];
        if (open(lock.fileSystemRepresentation, O_CREAT | O_EXLOCK | O_NONBLOCK | O_CLOEXEC, 0600) < 0)
            return errno == EWOULDBLOCK ? 0 : 1;
        [NSApplication sharedApplication];
        keyboard = [Keyboard new];
        [NSApp run];
    }
}
