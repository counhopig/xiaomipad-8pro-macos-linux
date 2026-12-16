// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native macOS GUI for Hardware & Sensor Diagnostics (HardwareDiag.app).
#import <AppKit/AppKit.h>
#import <CoreBluetooth/CoreBluetooth.h>
#import "DiagCore.h"

#pragma mark - Interactive Touch Canvas View

@interface TouchCanvasView : NSView
@property (nonatomic, copy, nullable) void (^onEventText)(NSString *text);
- (void)clearCanvas;
@end

@implementation TouchCanvasView {
    NSMutableArray<NSBezierPath *> *_strokes;
    NSMutableArray<NSColor *> *_colors;
    NSBezierPath *_current;
    NSPoint _lastPoint;
    BOOL _hasPoint;
    NSUInteger _taps;
    NSUInteger _scrolls;
    NSUInteger _pinches;
    NSUInteger _rotates;
    NSUInteger _colorIdx;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _strokes = [NSMutableArray array];
        _colors = [NSMutableArray array];
        self.allowedTouchTypes = NSTouchTypeMaskDirect | NSTouchTypeMaskIndirect;
        self.wantsRestingTouches = YES;
    }
    return self;
}

- (BOOL)acceptsFirstResponder { return YES; }

- (void)clearCanvas {
    [_strokes removeAllObjects];
    [_colors removeAllObjects];
    _current = nil;
    _hasPoint = NO;
    _taps = _scrolls = _pinches = _rotates = 0;
    [self setNeedsDisplay:YES];
    if (self.onEventText) self.onEventText(@"画布已清空 — 请用手指或手写笔点击四角靶心、拖动划线、双指滚动或缩放");
}

- (NSColor *)nextColor {
    NSArray<NSColor *> *pal = @[
        [NSColor systemBlueColor], [NSColor systemGreenColor], [NSColor systemOrangeColor],
        [NSColor systemPinkColor], [NSColor systemPurpleColor], [NSColor systemTealColor]
    ];
    return pal[(_colorIdx++) % pal.count];
}

- (void)notify:(NSString *)evt pt:(NSPoint)p {
    if (!self.onEventText) return;
    self.onEventText([NSString stringWithFormat:@"%@  (%.0f, %.0f) | 点击:%lu 滚动:%lu 缩放:%lu 旋转:%lu",
                      evt, p.x, p.y, (unsigned long)_taps, (unsigned long)_scrolls,
                      (unsigned long)_pinches, (unsigned long)_rotates]);
}

- (void)mouseDown:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    _lastPoint = p;
    _hasPoint = YES;
    _taps++;
    _current = [NSBezierPath bezierPath];
    _current.lineWidth = 3.0;
    _current.lineCapStyle = NSLineCapStyleRound;
    _current.lineJoinStyle = NSLineJoinStyleRound;
    [_current moveToPoint:p];
    [_strokes addObject:_current];
    [_colors addObject:[self nextColor]];
    [self notify:@"按下" pt:p];
    [self setNeedsDisplay:YES];
}

- (void)mouseDragged:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    _lastPoint = p;
    _hasPoint = YES;
    if (_current) [_current lineToPoint:p];
    [self notify:@"拖动" pt:p];
    [self setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    _lastPoint = p;
    _current = nil;
    [self notify:@"抬起" pt:p];
    [self setNeedsDisplay:YES];
}

- (void)rightMouseDown:(NSEvent *)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    _lastPoint = p;
    _hasPoint = YES;
    [self notify:@"右键/长按" pt:p];
    [self setNeedsDisplay:YES];
}

- (void)scrollWheel:(NSEvent *)event {
    _scrolls++;
    [self notify:[NSString stringWithFormat:@"滚动 Δ(%.1f, %.1f)", event.scrollingDeltaX, event.scrollingDeltaY]
              pt:_lastPoint];
}

- (void)magnifyWithEvent:(NSEvent *)event {
    _pinches++;
    [self notify:[NSString stringWithFormat:@"双指缩放 %.2f", event.magnification] pt:_lastPoint];
}

- (void)rotateWithEvent:(NSEvent *)event {
    _rotates++;
    [self notify:[NSString stringWithFormat:@"双指旋转 %.1f°", event.rotation] pt:_lastPoint];
}

- (void)drawTargetAt:(NSPoint)c label:(NSString *)label {
    [[NSColor tertiaryLabelColor] setStroke];
    NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - 16, c.y - 16, 32, 32)];
    ring.lineWidth = 1.2;
    [ring stroke];
    NSBezierPath *cross = [NSBezierPath bezierPath];
    [cross moveToPoint:NSMakePoint(c.x - 22, c.y)];
    [cross lineToPoint:NSMakePoint(c.x + 22, c.y)];
    [cross moveToPoint:NSMakePoint(c.x, c.y - 22)];
    [cross lineToPoint:NSMakePoint(c.x, c.y + 22)];
    [cross stroke];
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor secondaryLabelColor],
    };
    [label drawAtPoint:NSMakePoint(c.x - 12, c.y + 18) withAttributes:attrs];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    [[NSColor controlBackgroundColor] setFill];
    NSBezierPath *bg = [NSBezierPath bezierPathWithRoundedRect:b xRadius:10 yRadius:10];
    [bg fill];
    [[NSColor separatorColor] setStroke];
    [bg stroke];

    // Grid + 4 corners + center calibration targets
    [self drawTargetAt:NSMakePoint(36, b.size.height - 36) label:@"左上"];
    [self drawTargetAt:NSMakePoint(b.size.width - 36, b.size.height - 36) label:@"右上"];
    [self drawTargetAt:NSMakePoint(36, 36) label:@"左下"];
    [self drawTargetAt:NSMakePoint(b.size.width - 36, 36) label:@"右下"];
    [self drawTargetAt:NSMakePoint(b.size.width * 0.5, b.size.height * 0.5) label:@"中心"];

    for (NSUInteger i = 0; i < _strokes.count; ++i) {
        [_colors[i] setStroke];
        [_strokes[i] stroke];
    }

    if (_hasPoint) {
        [[NSColor systemRedColor] setFill];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(_lastPoint.x - 5, _lastPoint.y - 5, 10, 10)] fill];
    }
}

@end

#pragma mark - Full-Screen Display Color & Geometry Test

@interface DisplayTestView : NSView
@property (nonatomic, assign) NSInteger page;
@property (nonatomic, copy, nullable) void (^onAdvance)(void);
@property (nonatomic, copy, nullable) void (^onExit)(void);
@end

@implementation DisplayTestView
- (BOOL)acceptsFirstResponder { return YES; }
- (void)mouseDown:(NSEvent *)event { (void)event; if (self.onAdvance) self.onAdvance(); }
- (void)keyDown:(NSEvent *)event {
    if (event.keyCode == 53) { if (self.onExit) self.onExit(); }
    else { if (self.onAdvance) self.onAdvance(); }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    NSArray<NSColor *> *solids = @[
        [NSColor redColor], [NSColor greenColor], [NSColor blueColor],
        [NSColor whiteColor], [NSColor blackColor]
    ];
    NSString *caption = @"";
    if (self.page < (NSInteger)solids.count) {
        [solids[(NSUInteger)self.page] setFill];
        NSRectFill(b);
        NSArray<NSString *> *names = @[@"纯红 (坏点检测)", @"纯绿 (坏点检测)", @"纯蓝 (坏点检测)", @"纯白 (均匀度)", @"纯黑 (漏光检测)"];
        caption = [NSString stringWithFormat:@"%ld/7 %@ — 点击屏幕切换，按 ESC 退出", (long)(self.page + 1), names[(NSUInteger)self.page]];
    } else if (self.page == 5) {
        NSGradient *g = [[NSGradient alloc] initWithStartingColor:[NSColor blackColor] endingColor:[NSColor whiteColor]];
        [g drawInRect:b angle:0.0];
        caption = @"6/7 灰阶渐变 — 点击屏幕切换，按 ESC 退出";
    } else {
        [[NSColor blackColor] setFill];
        NSRectFill(b);
        [[NSColor colorWithWhite:0.35 alpha:1.0] setStroke];
        NSBezierPath *grid = [NSBezierPath bezierPath];
        for (CGFloat x = 0; x <= b.size.width; x += 80) {
            [grid moveToPoint:NSMakePoint(x, 0)];
            [grid lineToPoint:NSMakePoint(x, b.size.height)];
        }
        for (CGFloat y = 0; y <= b.size.height; y += 80) {
            [grid moveToPoint:NSMakePoint(0, y)];
            [grid lineToPoint:NSMakePoint(b.size.width, y)];
        }
        [grid stroke];
        [[NSColor systemYellowColor] setStroke];
        NSBezierPath *border = [NSBezierPath bezierPathWithRect:NSInsetRect(b, 2, 2)];
        border.lineWidth = 4.0;
        [border stroke];
        caption = @"7/7 几何网格与四边对齐 — 点击屏幕退出";
    }
    NSColor *txtColor = (self.page == 3) ? [NSColor blackColor] : [NSColor whiteColor];
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:18 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: txtColor,
    };
    [caption drawAtPoint:NSMakePoint(36, 36) withAttributes:attrs];
}
@end

#pragma mark - Main App Controller

@interface DiagAppController : NSObject <NSApplicationDelegate, NSTableViewDataSource, NSTableViewDelegate, CBCentralManagerDelegate>
@end

@implementation DiagAppController {
    NSWindow *_window;
    NSTableView *_sidebar;
    NSTextField *_headerTitle;
    NSTextField *_headerStats;
    NSTextField *_detailTitle;
    NSTextField *_detailSummary;
    NSTextView *_detailLog;
    NSView *_interactiveHost;

    // Interactive widgets reused per category
    TouchCanvasView *_touchCanvas;
    NSTextField *_touchHud;
    NSTextField *_keyHud;
    NSTextView *_keyLog;
    NSProgressIndicator *_micMeter;
    NSTextField *_micLabel;
    NSTextView *_actionLog;

    NSWindow *_displayTestWin;
    DisplayTestView *_displayTestView;

    DiagAudioEngine *_audio;
    CBCentralManager *_ble;
    NSMutableDictionary<NSString *, NSNumber *> *_bleFound;
    BOOL _bleScanning;
    NSUInteger _scanID;

    NSArray<DiagItem *> *_items;
    NSInteger _selectedIndex;
    NSTimer *_refreshTimer;
    id _keyMonitor;
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    _audio = [DiagAudioEngine new];
    _bleFound = [NSMutableDictionary dictionary];
    if (CBManager.authorization == CBManagerAuthorizationAllowedAlways)
        _ble = [[CBCentralManager alloc] initWithDelegate:self queue:dispatch_get_main_queue()];
    _items = [DiagCore collectAllSnapshots];
    _selectedIndex = 0;

    __weak typeof(self) weakSelf = self;
    _audio.onMicLevel = ^(float rmsDb, float peakDb, BOOL recording) {
        __strong typeof(weakSelf) s = weakSelf;
        if (!s) return;
        if (!s->_audio.isMicRunning) {
            s->_micMeter.doubleValue = 0;
            s->_micLabel.stringValue = @"麦克风监测已关闭";
            return;
        }
        double norm = (rmsDb + 60.0) / 60.0;
        if (norm < 0.0) norm = 0.0;
        if (norm > 1.0) norm = 1.0;
        s->_micMeter.doubleValue = norm * 100.0;
        s->_micLabel.stringValue = [NSString stringWithFormat:@"麦克风实时电平: RMS %.1f dBFS · Peak %.1f dBFS %@",
                                    rmsDb, peakDb, recording ? @" [录音中...]" : @""];
    };
    _audio.onStatus = ^(NSString *msg) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) [s appendActionLog:msg];
    };

    [self buildMenu];
    [self buildWindow];
    [self installKeyMonitor];
    [self refreshSnapshots];
    [self rebuildInteractivePanel];

    _refreshTimer = [NSTimer scheduledTimerWithTimeInterval:1.5
                                                     target:self
                                                   selector:@selector(refreshSnapshots)
                                                   userInfo:nil
                                                    repeats:YES];
    [NSApp activateIgnoringOtherApps:YES];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
    (void)sender;
    return YES;
}

- (void)applicationWillTerminate:(NSNotification *)notification {
    (void)notification;
    [_audio stopMicMonitor];
    if (_keyMonitor) [NSEvent removeMonitor:_keyMonitor];
}

- (void)buildMenu {
    NSMenu *bar = [[NSMenu alloc] init];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    NSMenu *appMenu = [[NSMenu alloc] init];
    [appMenu addItemWithTitle:@"退出 硬件检测" action:@selector(terminate:) keyEquivalent:@"q"];
    appItem.submenu = appMenu;
    [bar addItem:appItem];
    NSApp.mainMenu = bar;
}

- (void)buildWindow {
    NSRect frame = NSMakeRect(0, 0, 1060, 720);
    _window = [[NSWindow alloc] initWithContentRect:frame
                                          styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                     NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.title = [NSString stringWithFormat:@"%@ — 外设与传感器综合检测", [DiagCore deviceDisplayName]];
    _window.minSize = NSMakeSize(880, 600);
    [_window center];

    NSView *root = _window.contentView;

    // Top Header Bar
    NSView *topBar = [[NSView alloc] initWithFrame:NSMakeRect(0, frame.size.height - 60, frame.size.width, 60)];
    topBar.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [root addSubview:topBar];

    _headerTitle = [NSTextField labelWithString:[NSString stringWithFormat:@"%@ 硬件与传感器检测", [DiagCore deviceDisplayName]]];
    _headerTitle.font = [NSFont systemFontOfSize:17 weight:NSFontWeightBold];
    _headerTitle.frame = NSMakeRect(20, 30, 420, 22);
    [topBar addSubview:_headerTitle];

    _headerStats = [NSTextField labelWithString:@"正在采集实时遥测..."];
    _headerStats.font = [NSFont systemFontOfSize:12];
    _headerStats.textColor = [NSColor secondaryLabelColor];
    _headerStats.frame = NSMakeRect(20, 10, 500, 18);
    [topBar addSubview:_headerStats];

    NSButton *runAllBtn = [NSButton buttonWithTitle:@"一键全面体检" target:self action:@selector(onRunAllTests:)];
    runAllBtn.bezelStyle = NSBezelStyleRounded;
    runAllBtn.frame = NSMakeRect(frame.size.width - 280, 15, 124, 30);
    runAllBtn.autoresizingMask = NSViewMinXMargin;
    [topBar addSubview:runAllBtn];

    NSButton *exportBtn = [NSButton buttonWithTitle:@"导出报告到桌面" target:self action:@selector(onExportReport:)];
    exportBtn.bezelStyle = NSBezelStyleRounded;
    exportBtn.frame = NSMakeRect(frame.size.width - 146, 15, 130, 30);
    exportBtn.autoresizingMask = NSViewMinXMargin;
    [topBar addSubview:exportBtn];

    NSBox *sepTop = [[NSBox alloc] initWithFrame:NSMakeRect(0, frame.size.height - 61, frame.size.width, 1)];
    sepTop.boxType = NSBoxSeparator;
    sepTop.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [root addSubview:sepTop];

    // Left Sidebar
    CGFloat sideW = 280.0;
    CGFloat bodyH = frame.size.height - 61.0;
    NSScrollView *sideScroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, sideW, bodyH)];
    sideScroll.autoresizingMask = NSViewHeightSizable;
    sideScroll.hasVerticalScroller = YES;
    sideScroll.borderType = NSNoBorder;

    _sidebar = [[NSTableView alloc] initWithFrame:sideScroll.bounds];
    _sidebar.headerView = nil;
    _sidebar.rowHeight = 46.0;
    _sidebar.dataSource = self;
    _sidebar.delegate = self;
    NSTableColumn *col = [[NSTableColumn alloc] initWithIdentifier:@"cat"];
    col.width = sideW - 12;
    [_sidebar addTableColumn:col];
    sideScroll.documentView = _sidebar;
    [root addSubview:sideScroll];

    NSBox *sepSide = [[NSBox alloc] initWithFrame:NSMakeRect(sideW, 0, 1, bodyH)];
    sepSide.boxType = NSBoxSeparator;
    sepSide.autoresizingMask = NSViewHeightSizable;
    [root addSubview:sepSide];

    // Right Detail Area
    NSView *right = [[NSView alloc] initWithFrame:NSMakeRect(sideW + 1, 0, frame.size.width - sideW - 1, bodyH)];
    right.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [root addSubview:right];

    CGFloat rw = right.bounds.size.width;
    CGFloat rh = right.bounds.size.height;

    _detailTitle = [NSTextField labelWithString:@""];
    _detailTitle.font = [NSFont systemFontOfSize:16 weight:NSFontWeightSemibold];
    _detailTitle.frame = NSMakeRect(20, rh - 36, rw - 40, 24);
    _detailTitle.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [right addSubview:_detailTitle];

    _detailSummary = [NSTextField labelWithString:@""];
    _detailSummary.font = [NSFont systemFontOfSize:12.5];
    _detailSummary.textColor = [NSColor secondaryLabelColor];
    _detailSummary.frame = NSMakeRect(20, rh - 58, rw - 40, 20);
    _detailSummary.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [right addSubview:_detailSummary];

    // Upper Interactive Host (320px height)
    _interactiveHost = [[NSView alloc] initWithFrame:NSMakeRect(20, rh - 386, rw - 40, 320)];
    _interactiveHost.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [right addSubview:_interactiveHost];

    // Lower Telemetry Text Log
    NSScrollView *logScroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(20, 16, rw - 40, rh - 414)];
    logScroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    logScroll.hasVerticalScroller = YES;
    logScroll.borderType = NSBezelBorder;

    _detailLog = [[NSTextView alloc] initWithFrame:logScroll.bounds];
    _detailLog.editable = NO;
    _detailLog.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular];
    _detailLog.autoresizingMask = NSViewWidthSizable;
    logScroll.documentView = _detailLog;
    [right addSubview:logScroll];

    // Pre-create reusable widgets
    _touchCanvas = [[TouchCanvasView alloc] initWithFrame:NSMakeRect(0, 36, 700, 280)];
    _touchCanvas.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _touchHud = [NSTextField labelWithString:@"请点击四角靶心、拖动划线、双指滚动/缩放测试触控精度"];
    _touchHud.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightMedium];
    __weak typeof(self) weakSelf = self;
    _touchCanvas.onEventText = ^(NSString *t) {
        __strong typeof(weakSelf) s = weakSelf;
        if (s) s->_touchHud.stringValue = t;
    };

    _keyHud = [NSTextField labelWithString:@"按下键盘盖任意按键，或按下平板实体音量+/音量-键观察实时键值..."];
    _keyHud.font = [NSFont systemFontOfSize:14 weight:NSFontWeightMedium];

    _keyLog = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 700, 220)];
    _keyLog.editable = NO;
    _keyLog.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular];

    _micMeter = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(0, 0, 480, 18)];
    _micMeter.indeterminate = NO;
    _micMeter.minValue = 0.0;
    _micMeter.maxValue = 100.0;

    _micLabel = [NSTextField labelWithString:@"麦克风实时电平: 未启动"];
    _micLabel.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular];

    _actionLog = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 700, 220)];
    _actionLog.editable = NO;
    _actionLog.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular];

    [_sidebar selectRowIndexes:[NSIndexSet indexSetWithIndex:0] byExtendingSelection:NO];
    [_window makeKeyAndOrderFront:nil];
}

- (void)installKeyMonitor {
    __weak typeof(self) weakSelf = self;
    _keyMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskKeyDown | NSEventMaskFlagsChanged | NSEventMaskSystemDefined)
                                                        handler:^NSEvent *(NSEvent *event) {
        __strong typeof(weakSelf) s = weakSelf;
        if (!s) return event;
        NSString *line = nil;
        if (event.type == NSEventTypeKeyDown) {
            NSString *chars = event.charactersIgnoringModifiers ?: @"";
            line = [NSString stringWithFormat:@"[KEY DOWN] keyCode=%u (0x%02x) chars='%@' mods=0x%lx",
                    event.keyCode, event.keyCode, chars, (unsigned long)event.modifierFlags];
        } else if (event.type == NSEventTypeFlagsChanged) {
            line = [NSString stringWithFormat:@"[MODIFIER] keyCode=%u mods=0x%lx",
                    event.keyCode, (unsigned long)event.modifierFlags];
        } else if (event.type == NSEventTypeSystemDefined && event.subtype == 8) {
            int data1 = (int)event.data1;
            int keyCode = (data1 & 0xFFFF0000) >> 16;
            int keyFlags = (data1 & 0x0000FFFF);
            int keyState = (keyFlags & 0xFF00) >> 8;
            if (keyState == 0x0A) {
                const char *mediaName = "Media";
                if (keyCode == 0) mediaName = "Volume Up (音量+)";
                else if (keyCode == 1) mediaName = "Volume Down (音量-)";
                else if (keyCode == 2) mediaName = "Brightness Up (亮度+)";
                else if (keyCode == 3) mediaName = "Brightness Down (亮度-)";
                else if (keyCode == 7) mediaName = "Mute (静音)";
                line = [NSString stringWithFormat:@"[HW/MEDIA KEY] %s (code=%d)", mediaName, keyCode];
            }
        }
        if (line) {
            s->_keyHud.stringValue = line;
            NSString *prev = s->_keyLog.string ?: @"";
            s->_keyLog.string = [NSString stringWithFormat:@"%@\n%@", line, prev];
        }
        return event;
    }];
}

- (void)appendActionLog:(NSString *)msg {
    NSDateFormatter *df = [NSDateFormatter new];
    df.dateFormat = @"HH:mm:ss";
    NSString *line = [NSString stringWithFormat:@"[%@] %@\n", [df stringFromDate:[NSDate date]], msg];
    [_actionLog.textStorage appendAttributedString:[[NSAttributedString alloc] initWithString:line
        attributes:@{
            NSFontAttributeName: [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular],
            NSForegroundColorAttributeName: [NSColor textColor],
        }]];
    [_actionLog scrollRangeToVisible:NSMakeRange(_actionLog.string.length, 0)];
}

- (void)refreshSnapshots {
    _items = [DiagCore collectAllSnapshots];
    NSInteger ok = 0, warn = 0, fail = 0;
    for (DiagItem *it in _items) {
        if ([it.key isEqualToString:@"bluetooth"] && _ble) {
            NSString *state = @"正在初始化";
            switch (_ble.state) {
                case CBManagerStatePoweredOn:
                    state = @"已开启";
                    it.status = DiagStatusOK;
                    it.summary = _bleFound.count ? [NSString stringWithFormat:@"蓝牙已开启 · 发现 %lu 个 BLE 设备", (unsigned long)_bleFound.count] : @"蓝牙已开启 · BLE 就绪";
                    break;
                case CBManagerStatePoweredOff:
                    state = @"蓝牙已关闭";
                    it.status = DiagStatusUnavailable;
                    it.summary = state;
                    break;
                case CBManagerStateUnauthorized: state = @"未授权扫描，请检查隐私与安全性 → 蓝牙"; break;
                case CBManagerStateUnsupported: state = @"系统未提供 BLE 扫描"; break;
                case CBManagerStateResetting: state = @"蓝牙服务正在重启"; break;
                default: break;
            }
            it.details = [it.details stringByAppendingFormat:@"\nCoreBluetooth · %@", state];
        }
        if (it.status == DiagStatusOK) ok++;
        else if (it.status == DiagStatusWarn) warn++;
        else if (it.status == DiagStatusFail) fail++;
    }
    _headerStats.stringValue = [NSString stringWithFormat:@"实时监测 (1.5s 刷新) · 通过 %ld · 提示 %ld · 异常 %ld · 未测 %ld / 共 %lu 项",
                                (long)ok, (long)warn, (long)fail, (long)_items.count - ok - warn - fail, (unsigned long)_items.count];

    NSInteger sel = _selectedIndex;
    [_sidebar reloadData];
    if (sel >= 0 && sel < (NSInteger)_items.count) {
        [_sidebar selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)sel] byExtendingSelection:NO];
        DiagItem *cur = _items[(NSUInteger)sel];
        _detailTitle.stringValue = cur.title;
        _detailSummary.stringValue = cur.summary;
        _detailLog.string = cur.details;
    }
}

- (void)rebuildInteractivePanel {
    for (NSView *sub in [_interactiveHost.subviews copy]) [sub removeFromSuperview];
    if (_selectedIndex < 0 || _selectedIndex >= (NSInteger)_items.count) return;
    DiagItem *cur = _items[(NSUInteger)_selectedIndex];
    CGFloat w = _interactiveHost.bounds.size.width;
    CGFloat h = _interactiveHost.bounds.size.height;

    if ([cur.key isEqualToString:@"touch"]) {
        _touchCanvas.frame = NSMakeRect(0, 36, w, h - 40);
        [_interactiveHost addSubview:_touchCanvas];
        _touchHud.frame = NSMakeRect(0, 6, w - 100, 22);
        _touchHud.autoresizingMask = NSViewWidthSizable;
        [_interactiveHost addSubview:_touchHud];
        NSButton *clr = [NSButton buttonWithTitle:@"清空画布" target:self action:@selector(onClearTouch:)];
        clr.bezelStyle = NSBezelStyleRounded;
        clr.frame = NSMakeRect(w - 92, 2, 90, 28);
        clr.autoresizingMask = NSViewMinXMargin;
        [_interactiveHost addSubview:clr];
        return;
    }

    if ([cur.key isEqualToString:@"keyboard"]) {
        _keyHud.frame = NSMakeRect(0, h - 32, w, 26);
        _keyHud.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        [_interactiveHost addSubview:_keyHud];
        NSScrollView *ks = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, w, h - 42)];
        ks.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        ks.hasVerticalScroller = YES;
        ks.borderType = NSBezelBorder;
        _keyLog.frame = ks.bounds;
        ks.documentView = _keyLog;
        [_interactiveHost addSubview:ks];
        return;
    }

    // Standard Action Bar + Action Log for all other categories
    CGFloat y = h - 36;
    if ([cur.key isEqualToString:@"display"]) {
        NSButton *b1 = [NSButton buttonWithTitle:@"全屏坏点 / 色彩 / 几何网格测试" target:self action:@selector(onStartDisplayTest:)];
        b1.bezelStyle = NSBezelStyleRounded;
        b1.frame = NSMakeRect(0, y, 250, 30);
        [_interactiveHost addSubview:b1];
    } else if ([cur.key isEqualToString:@"gpu"]) {
        NSButton *b1 = [NSButton buttonWithTitle:@"运行 Metal 4 MiB GPU 往返自检" target:self action:@selector(onRunMetalTest:)];
        b1.bezelStyle = NSBezelStyleRounded;
        b1.frame = NSMakeRect(0, y, 250, 30);
        [_interactiveHost addSubview:b1];
    } else if ([cur.key isEqualToString:@"audio"]) {
        NSButton *bL = [NSButton buttonWithTitle:@"左声道 (440Hz)" target:self action:@selector(onPlayLeft:)];
        bL.bezelStyle = NSBezelStyleRounded; bL.frame = NSMakeRect(0, y, 128, 30);
        NSButton *bR = [NSButton buttonWithTitle:@"右声道 (554Hz)" target:self action:@selector(onPlayRight:)];
        bR.bezelStyle = NSBezelStyleRounded; bR.frame = NSMakeRect(136, y, 128, 30);
        NSButton *bS = [NSButton buttonWithTitle:@"双声道扫频" target:self action:@selector(onPlaySweep:)];
        bS.bezelStyle = NSBezelStyleRounded; bS.frame = NSMakeRect(272, y, 108, 30);
        NSButton *bM = [NSButton buttonWithTitle:@"开关麦克风电平" target:self action:@selector(onToggleMic:)];
        bM.bezelStyle = NSBezelStyleRounded; bM.frame = NSMakeRect(388, y, 128, 30);
        NSButton *bRec = [NSButton buttonWithTitle:@"录音3秒并回放" target:self action:@selector(onRecordLoopback:)];
        bRec.bezelStyle = NSBezelStyleRounded; bRec.frame = NSMakeRect(524, y, 124, 30);
        [_interactiveHost addSubview:bL];
        [_interactiveHost addSubview:bR];
        [_interactiveHost addSubview:bS];
        [_interactiveHost addSubview:bM];
        [_interactiveHost addSubview:bRec];

        _micLabel.frame = NSMakeRect(0, y - 28, w, 18);
        _micLabel.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        [_interactiveHost addSubview:_micLabel];
        _micMeter.frame = NSMakeRect(0, y - 50, w, 16);
        _micMeter.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        [_interactiveHost addSubview:_micMeter];
        y -= 56;
    } else if ([cur.key isEqualToString:@"wifi"]) {
        NSButton *b1 = [NSButton buttonWithTitle:@"扫描附近 Wi-Fi 热点" target:self action:@selector(onScanWifi:)];
        b1.bezelStyle = NSBezelStyleRounded;
        b1.frame = NSMakeRect(0, y, 180, 30);
        [_interactiveHost addSubview:b1];
    } else if ([cur.key isEqualToString:@"bluetooth"]) {
        NSButton *b1 = [NSButton buttonWithTitle:@"扫描附近蓝牙 BLE 设备 (8秒)" target:self action:@selector(onScanBle:)];
        b1.bezelStyle = NSBezelStyleRounded;
        b1.frame = NSMakeRect(0, y, 220, 30);
        [_interactiveHost addSubview:b1];
    } else if ([cur.key isEqualToString:@"camera"] || [cur.key isEqualToString:@"torch"]) {
        NSButton *b1 = [NSButton buttonWithTitle:@"重新检测摄像头与闪光灯" target:self action:@selector(onRefreshCamera:)];
        b1.bezelStyle = NSBezelStyleRounded;
        b1.frame = NSMakeRect(0, y, 200, 30);
        [_interactiveHost addSubview:b1];
    } else if ([cur.key isEqualToString:@"storage"]) {
        NSButton *b1 = [NSButton buttonWithTitle:@"运行 64 MiB UFS 顺序读写测速" target:self action:@selector(onRunStorageBench:)];
        b1.bezelStyle = NSBezelStyleRounded;
        b1.frame = NSMakeRect(0, y, 230, 30);
        [_interactiveHost addSubview:b1];
    } else {
        NSTextField *hint = [NSTextField labelWithString:@"实时传感器遥测每 1.5 秒自动刷新：遮挡前置光感观察 Lux 变化，旋转平板观察 Orientation Edge 变化，吸附键盘盖观察霍尔变化。手写笔显示启动时的探测结果。"];
        hint.font = [NSFont systemFontOfSize:12];
        hint.textColor = [NSColor secondaryLabelColor];
        hint.maximumNumberOfLines = 2;
        hint.frame = NSMakeRect(0, y - 10, w, 40);
        hint.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
        [_interactiveHost addSubview:hint];
        y -= 12;
    }

    NSScrollView *as = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, w, MAX(60.0, y - 10))];
    as.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    as.hasVerticalScroller = YES;
    as.borderType = NSBezelBorder;
    _actionLog.frame = as.bounds;
    as.documentView = _actionLog;
    [_interactiveHost addSubview:as];
}

#pragma mark - Sidebar Table DataSource / Delegate

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView {
    (void)tableView;
    return (NSInteger)_items.count;
}

- (NSView *)tableView:(NSTableView *)tableView viewForTableColumn:(NSTableColumn *)tableColumn row:(NSInteger)row {
    (void)tableColumn;
    NSTableCellView *cell = [tableView makeViewWithIdentifier:@"Cell" owner:self];
    if (!cell) {
        cell = [[NSTableCellView alloc] initWithFrame:NSMakeRect(0, 0, 260, 44)];
        cell.identifier = @"Cell";
        NSTextField *t = [NSTextField labelWithString:@""];
        t.tag = 1;
        t.font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold];
        t.frame = NSMakeRect(22, 22, 238, 18);
        [cell addSubview:t];

        NSTextField *sub = [NSTextField labelWithString:@""];
        sub.tag = 2;
        sub.font = [NSFont systemFontOfSize:10.5];
        sub.textColor = [NSColor secondaryLabelColor];
        sub.lineBreakMode = NSLineBreakByTruncatingTail;
        sub.frame = NSMakeRect(22, 4, 238, 16);
        [cell addSubview:sub];

        NSTextField *dot = [NSTextField labelWithString:@"●"];
        dot.tag = 3;
        dot.font = [NSFont systemFontOfSize:11];
        dot.frame = NSMakeRect(4, 15, 16, 16);
        [cell addSubview:dot];
    }
    DiagItem *it = _items[(NSUInteger)row];
    ((NSTextField *)[cell viewWithTag:1]).stringValue = it.title;
    ((NSTextField *)[cell viewWithTag:2]).stringValue = it.summary;
    NSTextField *dot = (NSTextField *)[cell viewWithTag:3];
    switch (it.status) {
        case DiagStatusOK: dot.textColor = [NSColor systemGreenColor]; break;
        case DiagStatusWarn: dot.textColor = [NSColor systemOrangeColor]; break;
        case DiagStatusFail: dot.textColor = [NSColor systemRedColor]; break;
        default: dot.textColor = [NSColor systemGrayColor]; break;
    }
    return cell;
}

- (void)tableViewSelectionDidChange:(NSNotification *)notification {
    (void)notification;
    NSInteger row = _sidebar.selectedRow;
    if (row >= 0 && row < (NSInteger)_items.count && row != _selectedIndex) {
        _selectedIndex = row;
        DiagItem *cur = _items[(NSUInteger)row];
        _detailTitle.stringValue = cur.title;
        _detailSummary.stringValue = cur.summary;
        _detailLog.string = cur.details;
        [self rebuildInteractivePanel];
    }
}

#pragma mark - Actions

- (void)onClearTouch:(id)sender { (void)sender; [_touchCanvas clearCanvas]; }

- (void)onStartDisplayTest:(id)sender {
    (void)sender;
    NSScreen *scr = _window.screen ?: [NSScreen mainScreen];
    _displayTestWin = [[NSWindow alloc] initWithContentRect:scr.frame
                                                  styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
    _displayTestWin.level = NSScreenSaverWindowLevel;
    _displayTestView = [[DisplayTestView alloc] initWithFrame:scr.frame];
    _displayTestView.page = 0;
    __weak typeof(self) weakSelf = self;
    _displayTestView.onAdvance = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (!s) return;
        s->_displayTestView.page++;
        if (s->_displayTestView.page >= 7) {
            [s->_displayTestWin orderOut:nil];
            s->_displayTestWin = nil;
        } else {
            [s->_displayTestView setNeedsDisplay:YES];
        }
    };
    _displayTestView.onExit = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (!s) return;
        [s->_displayTestWin orderOut:nil];
        s->_displayTestWin = nil;
    };
    _displayTestWin.contentView = _displayTestView;
    [_displayTestWin makeKeyAndOrderFront:nil];
    [_displayTestWin makeFirstResponder:_displayTestView];
}

- (void)onRunMetalTest:(id)sender {
    (void)sender;
    [self appendActionLog:@"正在执行 Metal GPU 4 MiB Blit 自检..."];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *res = [DiagCore runMetalSelfTest];
        dispatch_async(dispatch_get_main_queue(), ^{ [self appendActionLog:res]; });
    });
}

- (void)onRunStorageBench:(id)sender {
    (void)sender;
    [self appendActionLog:@"正在执行 UFS 4.0 64 MiB 无缓存顺序读写测速..."];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *res = [DiagCore runStorageBenchmark];
        dispatch_async(dispatch_get_main_queue(), ^{ [self appendActionLog:res]; });
    });
}

- (void)onPlayLeft:(id)sender { (void)sender; [_audio playToneChannel:0 freq:440.0 duration:1.2]; }
- (void)onPlayRight:(id)sender { (void)sender; [_audio playToneChannel:1 freq:554.37 duration:1.2]; }
- (void)onPlaySweep:(id)sender { (void)sender; [_audio playToneChannel:2 freq:220.0 duration:2.0]; }

- (void)onToggleMic:(id)sender {
    (void)sender;
    if (_audio.isMicRunning) [_audio stopMicMonitor];
    else [_audio startMicMonitor];
}

- (void)onRecordLoopback:(id)sender { (void)sender; [_audio recordAndPlaybackSeconds:3.0]; }

- (void)onScanWifi:(id)sender {
    (void)sender;
    [self appendActionLog:@"正在扫描附近 Wi-Fi 热点..."];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *res = [DiagCore scanWifiNetworks];
        dispatch_async(dispatch_get_main_queue(), ^{ [self appendActionLog:res]; });
    });
}

- (void)onScanBle:(id)sender {
    (void)sender;
    if (_bleScanning) return;
    [_bleFound removeAllObjects];
    if (!_ble) {
        _ble = [[CBCentralManager alloc] initWithDelegate:self queue:dispatch_get_main_queue()];
        _bleScanning = YES;
        [self appendActionLog:@"正在初始化 CoreBluetooth 并扫描 BLE 外设 (8 秒)..."];
    } else if (_ble.state == CBManagerStatePoweredOn) {
        [self startBleScanNow];
    } else {
        _bleScanning = YES;
        [self centralManagerDidUpdateState:_ble];
    }
}

- (void)startBleScanNow {
    _bleScanning = YES;
    NSUInteger scanID = ++_scanID;
    [_ble scanForPeripheralsWithServices:nil options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @NO}];
    [self appendActionLog:@"开始扫描附近 BLE 设备 (8 秒)..."];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(8.0 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        if (self->_bleScanning && self->_scanID == scanID) {
            [self->_ble stopScan];
            self->_bleScanning = NO;
            [self appendActionLog:[NSString stringWithFormat:@"BLE 扫描结束，共发现 %lu 台设备。", (unsigned long)self->_bleFound.count]];
        }
    });
}

- (void)centralManagerDidUpdateState:(CBCentralManager *)central {
    if (central.state != CBManagerStatePoweredOn) [_bleFound removeAllObjects];
    [self refreshSnapshots];
    if (!_bleScanning || central.state == CBManagerStateUnknown || central.state == CBManagerStateResetting) return;
    if (central.state == CBManagerStatePoweredOn) {
        [self startBleScanNow];
    } else {
        [self appendActionLog:central.state == CBManagerStateUnauthorized ? @"未授权 BLE 扫描，请在系统设置中允许蓝牙权限" :
            central.state == CBManagerStatePoweredOff ? @"蓝牙已关闭" : @"系统未提供 BLE 扫描"];
        _bleScanning = NO;
    }
}

- (void)centralManager:(CBCentralManager *)central
 didDiscoverPeripheral:(CBPeripheral *)peripheral
     advertisementData:(NSDictionary<NSString *, id> *)advertisementData
                  RSSI:(NSNumber *)RSSI {
    (void)central;
    NSString *uid = peripheral.identifier.UUIDString;
    if (_bleFound[uid]) return;
    _bleFound[uid] = RSSI;
    NSString *name = peripheral.name ?: advertisementData[CBAdvertisementDataLocalNameKey] ?: @"<未命名 BLE>";
    [self appendActionLog:[NSString stringWithFormat:@"  BLE %@ dBm  %@ (%@)", RSSI, name, [uid substringToIndex:8]]];
}

- (void)onRefreshCamera:(id)sender {
    (void)sender;
    [self refreshSnapshots];
    [self appendActionLog:_items[(NSUInteger)_selectedIndex].summary];
}

- (void)onRunAllTests:(id)sender {
    (void)sender;
    [self refreshSnapshots];
    [self appendActionLog:@"=== 开始一键全面硬件自检 ==="];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *gpu = [DiagCore runMetalSelfTest];
        NSString *ufs = [DiagCore runStorageBenchmark];
        NSString *wifi = [DiagCore scanWifiNetworks];
        dispatch_async(dispatch_get_main_queue(), ^{
            [self appendActionLog:gpu];
            [self appendActionLog:ufs];
            [self appendActionLog:wifi];
            [self appendActionLog:@"=== 自动体检完成（触控/键盘/屏幕坏点/扬声器与麦克风请在左侧对应栏交互验证）==="];
        });
    });
}

- (void)onExportReport:(id)sender {
    (void)sender;
    NSError *err = nil;
    NSString *path = [DiagCore exportReportToDesktop:_items error:&err];
    if (path) {
        [self appendActionLog:[NSString stringWithFormat:@"检测快照已导出到 %@。分享前请检查设备信息。", path]];
    } else {
        [self appendActionLog:[NSString stringWithFormat:@"导出失败: %@", err.localizedDescription]];
    }
}

@end

int main(int argc, const char *argv[]) {
    (void)argc; (void)argv;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        DiagAppController *ctrl = [DiagAppController new];
        app.delegate = ctrl;
        [app run];
    }
    return 0;
}
