// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
// Synthetic events only. No real key input, real hardware or diagnostic probes.
#import "KeyboardTest.h"
#include <assert.h>

@interface DiagKeyDisplay (Tests)
- (NSEvent *)displayEvent:(NSEvent *)event;
@end

@interface TestWindow : NSWindow
@property(nonatomic) BOOL focused;
@end
@implementation TestWindow
- (BOOL)isKeyWindow { return self.focused; }
@end

// Deliberately supplies no characters or charactersIgnoringModifiers selector.
@interface TestEvent : NSObject
@property(nonatomic) NSEventType type;
@property(nonatomic) short subtype;
@property(nonatomic, weak) NSWindow *window;
@property(nonatomic) unsigned short keyCode;
@property(nonatomic) NSEventModifierFlags modifierFlags;
@property(nonatomic) NSInteger data1;
@end
@implementation TestEvent
@end

static void deliver(DiagKeyDisplay *display, TestEvent *event) {
    NSEvent *input = (NSEvent *)event;
    assert([display displayEvent:input] == input);
}

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSRect frame = NSMakeRect(0, 0, 400, 200);
        TestWindow *window = [[TestWindow alloc] initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless
                                                              backing:NSBackingStoreBuffered defer:YES];
        NSWindow *other = [[NSWindow alloc] initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless
                                                        backing:NSBackingStoreBuffered defer:YES];
        DiagKeyDisplay *display = [[DiagKeyDisplay alloc] initWithFrame:frame];
        TestEvent *event = [TestEvent new];
        event.type = NSEventTypeKeyDown;
        event.keyCode = 42;
        event.window = window;
        assert(![display valueForKey:@"monitor"]);
        for (unsigned visit = 0; visit < 2; ++visit) {
            [window.contentView addSubview:display];
            id monitor = [display valueForKey:@"monitor"];
            assert(monitor);
            [display viewDidMoveToWindow];
            assert([display valueForKey:@"monitor"] == monitor);

            window.focused = NO;
            deliver(display, event);
            window.focused = YES;
            event.window = other;
            deliver(display, event);
            event.window = nil;
            deliver(display, event);
            assert(!display.stringValue.length);

            event.window = window;
            deliver(display, event);
            assert([display.stringValue containsString:@"0x2a"]);
            event.type = NSEventTypeFlagsChanged;
            event.keyCode = 56;
            deliver(display, event);
            assert([display.stringValue containsString:@"0x38"]);
            assert(![display.stringValue containsString:@"0x2a"]);

            event.type = NSEventTypeSystemDefined;
            event.subtype = 8;
            event.data1 = 0x0a00;
            event.window = nil;
            deliver(display, event);
            assert([display.stringValue containsString:@"音量+"]);
            [display removeFromSuperview];
            assert(![display valueForKey:@"monitor"]);
            deliver(display, event);
            assert(!display.stringValue.length);
            event.type = NSEventTypeKeyDown;
            event.keyCode = 42;
            event.window = window;
        }
    }
    return 0;
}
