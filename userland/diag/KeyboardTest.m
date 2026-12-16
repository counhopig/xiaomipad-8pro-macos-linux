// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "KeyboardTest.h"

@implementation DiagKeyDisplay {
    id _monitor;
}

- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        self.bezeled = NO;
        self.drawsBackground = NO;
        self.editable = NO;
        self.selectable = NO;
        self.font = [NSFont monospacedSystemFontOfSize:16 weight:NSFontWeightMedium];
    }
    return self;
}

- (NSEvent *)displayEvent:(NSEvent *)event {
    NSWindow *window = self.window;
    if (!window.isKeyWindow) return event;
    BOOL media = event.type == NSEventTypeSystemDefined && event.subtype == 8;
    if (event.window ? event.window != window : !media) return event;

    if (event.type == NSEventTypeKeyDown || event.type == NSEventTypeFlagsChanged) {
        NSString *kind = event.type == NSEventTypeKeyDown ? @"按键" : @"修饰键";
        self.stringValue = [NSString stringWithFormat:@"%@  %u (0x%02x)    修饰键 0x%lx",
                            kind, event.keyCode, event.keyCode, (unsigned long)event.modifierFlags];
    } else if (media && ((event.data1 >> 8) & 0xff) == 0x0a) {
        unsigned code = ((unsigned)event.data1 >> 16) & 0xffff;
        NSString *name = @"媒体键";
        switch (code) {
            case 0: name = @"音量+"; break;
            case 1: name = @"音量-"; break;
            case 2: name = @"亮度+"; break;
            case 3: name = @"亮度-"; break;
            case 7: name = @"静音"; break;
        }
        self.stringValue = [NSString stringWithFormat:@"%@  (%u)", name, code];
    }
    return event;
}

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    if (!self.window) {
        if (_monitor) [NSEvent removeMonitor:_monitor];
        _monitor = nil;
        self.stringValue = @"";
    } else if (!_monitor) {
        __weak DiagKeyDisplay *weakSelf = self;
        _monitor = [NSEvent addLocalMonitorForEventsMatchingMask:
                    NSEventMaskKeyDown | NSEventMaskFlagsChanged | NSEventMaskSystemDefined
                    handler:^NSEvent *(NSEvent *event) {
            DiagKeyDisplay *display = weakSelf;
            return display ? [display displayEvent:event] : event;
        }];
    }
}

- (void)dealloc {
    if (_monitor) [NSEvent removeMonitor:_monitor];
}

@end
