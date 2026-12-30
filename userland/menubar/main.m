// SPDX-License-Identifier: BSD-2-Clause-Patent
// PianoStatus: lightweight macOS menu bar utility for Xiaomi Pad 8 Pro.
// Displays live CPU/memory/network/charging telemetry in a Retina menu bar
// item and Apple Control Center–style Bento popover, switches OS via
// PianoBootMailbox, checks project changelogs for updates, and shows notices.
#import <AppKit/AppKit.h>
#import <IOKit/ps/IOPowerSources.h>
#import <QuartzCore/QuartzCore.h>
#import "BootSwitch.h"
#import "DiagnosticsSanitizer.h"
#import "DisplayRefreshPolicy.h"
#import "MenuBarRenderer.h"
#import "RotationPreference.h"
#import "StatusFormat.h"
#import "StatusPopoverView.h"
#import "../osk/OskMessages.h"
#import "../osk/OskPolicy.h"
#import <IOKit/IOKitLib.h>
#import "StatusPrefs.h"
#import "SystemMetrics.h"
#import "UpdateChecker.h"
#include <math.h>
#include <notify.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>

#ifndef PIANO_PROJECT_NAME
#define PIANO_PROJECT_NAME "xiaomipad-8pro-macos-linux"
#endif
#ifndef PIANO_PROJECT_REPO
#define PIANO_PROJECT_REPO "counhopig/xiaomipad-8pro-macos-linux"
#endif

static NSString *const kIdentityVersionPath = @"/Library/Application Support/xiaomipad-8pro-macos-linux/VERSION";
static NSString *const kIdentityNoticePath  = @"/Library/Application Support/xiaomipad-8pro-macos-linux/NOTICE";
static NSString *const kProjectName         = @PIANO_PROJECT_NAME;
static NSString *const kProjectRepo         = @PIANO_PROJECT_REPO;
static NSString *const kProjectURLString    = @"https://github.com/" @PIANO_PROJECT_REPO;

static NSString *L(NSString *key) {
    return NSLocalizedString(key, nil);
}

static NSString *readInstalledCommit(void) {
    NSString *text = [NSString stringWithContentsOfFile:kIdentityVersionPath
                                               encoding:NSUTF8StringEncoding
                                                  error:nil];
    if (!text) return nil;
    for (NSString *rawLine in [text componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]]) {
        NSString *line = [rawLine stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        if ([line hasPrefix:@"commit="]) {
            NSString *val = [line substringFromIndex:7];
            if (val.length > 7) val = [val substringToIndex:7];
            return val.length > 0 ? val : nil;
        }
    }
    return nil;
}

static NSString *shortMacOSVersion(void) {
    NSOperatingSystemVersion v = [NSProcessInfo processInfo].operatingSystemVersion;
    NSString *num = v.patchVersion
        ? [NSString stringWithFormat:@"%ld.%ld.%ld", (long)v.majorVersion, (long)v.minorVersion, (long)v.patchVersion]
        : [NSString stringWithFormat:@"%ld.%ld", (long)v.majorVersion, (long)v.minorVersion];
    return [@"macOS " stringByAppendingString:num];
}

static NSString *localizedTargetName(NSString *target) {
    NSString *lower = target.lowercaseString;
    if ([lower isEqualToString:@"android"]) return L(@"switch.target.android");
    if ([lower isEqualToString:@"fastboot"] || [lower isEqualToString:@"bootloader"]) return L(@"switch.target.fastboot");
    if ([lower isEqualToString:@"macos"]) return L(@"switch.target.macos");
    if ([lower isEqualToString:@"menu"]) return L(@"switch.target.menu");
    return target;
}

static ChargeSetting savedChargeSetting(NSUserDefaults *defaults) {
    // Do not register fallback values for these two keys. An unset preference
    // must not offer to overwrite someone else's live CHLS setting with 100%.
    id limit = [defaults objectForKey:kPrefChargeLimitPct];
    id manual = [defaults objectForKey:kPrefManualBypass];
    if (![limit isKindOfClass:NSNumber.class] || ![manual isKindOfClass:NSNumber.class] ||
        ![limit isEqual:@([limit unsignedIntValue])] || !status_valid_limit([limit unsignedIntValue]) ||
        (![manual isEqual:@YES] && ![manual isEqual:@NO])) return (ChargeSetting){0};
    return (ChargeSetting){[limit unsignedIntValue], [manual boolValue], true};
}

static PianoStatusPrefs defaultStatusPrefs(void) {
    PianoStatusPrefs p;
    p.showCpu = YES;
    p.showMemory = YES;
    p.showBarNetwork = YES;
    p.showPower = YES;
    p.showPowerOnBattery = NO;
    p.barNetDualStacked = NO;
    p.showPanelCompute = YES;
    p.showPanelNetwork = YES;
    p.showPanelPower = YES;
    p.showPanelBootSwitch = YES;
    p.refreshIntervalSec = 2.0;
    return p;
}

static NSDictionary<NSString *, id> *defaultPrefsDictionary(void) {
    return @{
        kPrefShowCpu:            @YES,
        kPrefShowMemory:         @YES,
        kPrefShowBarNetwork:     @YES,
        kPrefShowPower:          @YES,
        kPrefShowPowerOnBattery: @NO,
        kPrefBarNetDualStacked:  @NO,
        kPrefShowPanelCompute:    @YES,
        kPrefShowPanelNetwork:    @YES,
        kPrefShowPanelPower:      @YES,
        kPrefShowPanelBootSwitch: @YES,
        kPrefRefreshIntervalSec:  @(2.0),
    };
}

static PianoStatusPrefs loadStatusPrefs(NSUserDefaults *d) {
    PianoStatusPrefs p;
    p.showCpu = [d boolForKey:kPrefShowCpu];
    p.showMemory = [d boolForKey:kPrefShowMemory];
    p.showBarNetwork = [d boolForKey:kPrefShowBarNetwork];
    p.showPower = [d boolForKey:kPrefShowPower];
    p.showPowerOnBattery = [d boolForKey:kPrefShowPowerOnBattery];
    p.barNetDualStacked = [d boolForKey:kPrefBarNetDualStacked];
    p.showPanelCompute = [d boolForKey:kPrefShowPanelCompute];
    p.showPanelNetwork = [d boolForKey:kPrefShowPanelNetwork];
    p.showPanelPower = [d boolForKey:kPrefShowPanelPower];
    p.showPanelBootSwitch = [d boolForKey:kPrefShowPanelBootSwitch];
    p.refreshIntervalSec = piano_clamp_refresh_interval([d doubleForKey:kPrefRefreshIntervalSec]);
    return p;
}

static void saveStatusPrefs(NSUserDefaults *d, PianoStatusPrefs p) {
    [d setBool:p.showCpu forKey:kPrefShowCpu];
    [d setBool:p.showMemory forKey:kPrefShowMemory];
    [d setBool:p.showBarNetwork forKey:kPrefShowBarNetwork];
    [d setBool:p.showPower forKey:kPrefShowPower];
    [d setBool:p.showPowerOnBattery forKey:kPrefShowPowerOnBattery];
    [d setBool:p.barNetDualStacked forKey:kPrefBarNetDualStacked];
    [d setBool:p.showPanelCompute forKey:kPrefShowPanelCompute];
    [d setBool:p.showPanelNetwork forKey:kPrefShowPanelNetwork];
    [d setBool:p.showPanelPower forKey:kPrefShowPanelPower];
    [d setBool:p.showPanelBootSwitch forKey:kPrefShowPanelBootSwitch];
    [d setDouble:piano_clamp_refresh_interval(p.refreshIntervalSec) forKey:kPrefRefreshIntervalSec];
}

// OSK_STATE carries only visibility, preference and Switch Control. Check positive
// attachment evidence on the collector using the daemon's HID policy.
static id keyboardProperty(io_service_t service, CFStringRef key) {
    return CFBridgingRelease(IORegistryEntryCreateCFProperty(service, key, NULL, 0));
}

static BOOL physicalKeyboard(void) {
    io_service_t device = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoKeyboard"));
    if (device) {
        BOOL cover = [keyboardProperty(device, CFSTR("piano-keyboard-attached")) isEqual:@YES];
        IOObjectRelease(device);
        if (cover) return YES;
    }
    io_iterator_t devices;
    NSMutableDictionary *match = CFBridgingRelease(IOServiceMatching("IOHIDDevice"));
    match[@"IOPropertyMatch"] = @{@"PrimaryUsagePage": @1, @"PrimaryUsage": @6};
    if (IOServiceGetMatchingServices(kIOMainPortDefault, CFBridgingRetain(match), &devices)) return NO;
    BOOL found = NO;
    while (!found && (device = IOIteratorNext(devices))) {
        NSString *bus = keyboardProperty(device, CFSTR("Transport"));
        BOOL builtIn = [keyboardProperty(device, CFSTR("Built-In")) isEqual:@YES];
        NSData *report = keyboardProperty(device, CFSTR("ReportDescriptor"));
        found = [bus isKindOfClass:NSString.class] && bus.length &&
            piano_osk_is_external_keyboard(builtIn, bus.UTF8String, false, 1, 6) &&
            (![report isKindOfClass:NSData.class] || !report.length || piano_osk_types_letters(report.bytes, report.length));
        IOObjectRelease(device);
    }
    IOObjectRelease(devices);
    return found;
}

static void limitedPowerCallback(void *context);
static void *kAppearanceKVOContext = &kAppearanceKVOContext;

@interface PianoStatusApp : NSObject <NSApplicationDelegate, NSPopoverDelegate, PianoStatusPopoverDelegate>
@property (nonatomic, strong) NSStatusItem *statusItem;
@property (nonatomic, strong) NSPopover *popover;
@property (nonatomic, strong) NSMenu *adminMenu;
@end

@implementation PianoStatusApp {
    dispatch_queue_t _collector;
    PianoMetricsCollector *_metrics;
    uint64_t _epoch, _mailboxGeneration;
    ActionGate _chargeGate, _bootGate;
    BOOL _collecting, _collectAgain, _forcePower, _systemAsleep, _suspended, _terminating;
    double _lastPowerRead;
    ChargeIntent _intent;
    NSDictionary *_mailbox;
    PianoMenuBarRenderer *_barRenderer;
    PianoStatusPopoverController *_popoverController;
    PianoUpdateController *_updater;
    NSString *_appVersion;
    NSString *_commitShort;

    PianoStatusPrefs _prefs;
    NSString *_lastBarSignature;
    CALayer *_barContentLayer;
    PianoBarLayerState _barState;
    NSAppearanceName _lastAppearanceName;
    NSStatusBarButton *_observedButton;

    PianoCpuSample _cpu;
    PianoMemSample _mem;
    PianoNetSample _net;
    PianoMenuDetails _details;
    PianoPowerSample _power;
    NSProcessInfoThermalState _thermalState;

    double _cpuHistory[kPianoSparklineCap];
    unsigned _cpuHistoryCount;
    double _rxHistory[kPianoSparklineCap];
    double _txHistory[kPianoSparklineCap];
    unsigned _netHistoryCount;

    BOOL _popoverOpen;
    unsigned _keyboardSnapshot;
    BOOL _screenAsleep;
    BOOL _sessionActive;
    uint64_t _lastPopoverCloseTick;
    NSTimer *_launchOpenTimer;
    unsigned _launchOpenStepsLeft;
    BOOL _launchOpenCustomize;
    PianoPopoverTab _launchTab;
    NSTimer *_idleTimer;
    double _idleTimerInterval;
    NSTimer *_popoverTimer;
    CFRunLoopSourceRef _limitedPowerSource;

    NSMenuItem *_updateMenuItem;
    NSMenuItem *_changelogMenuItem;
    NSMenuItem *_customizeMenuItem;
    NSMenuItem *_rotationLockMenuItem;
    NSMenuItem *_refreshMenuItem;
    NSMenuItem *_aboutMenuItem;
}

- (void)refreshSuspensionState {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    _sessionActive = session ? [session[(__bridge NSString *)kCGSessionOnConsoleKey] boolValue] : YES;
    _screenAsleep = CGDisplayIsAsleep(CGMainDisplayID());
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    [defaults registerDefaults:defaultPrefsDictionary()];
    _prefs = loadStatusPrefs(defaults);
    atomic_init(&_chargeGate, 0);
    atomic_init(&_bootGate, 0);

    _collector = dispatch_queue_create("org.piano.status.metrics", DISPATCH_QUEUE_SERIAL);
    dispatch_async(_collector, ^{ self->_metrics = [[PianoMetricsCollector alloc] init]; });
    _barRenderer = [[PianoMenuBarRenderer alloc] init];
    _appVersion = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"--";
    _commitShort = readInstalledCommit();
    _thermalState = [NSProcessInfo processInfo].thermalState;

    _updater = [[PianoUpdateController alloc] initWithCurrentVersion:_appVersion];
    __weak typeof(self) weakSelf = self;
    _updater.onRestartToUpdate = ^{
        [weakSelf confirmAndSwitchTo:@"menu"];
    };
    _updater.onStateChange = ^{
        [weakSelf refreshUpdateState];
    };

    [self buildStatusBarAndPopover];
    _popoverController.savedCharge = savedChargeSetting(defaults);
    [self buildAdminMenu];

    // Register sleep/wake and console-session observers before reading the initial state so a
    // launch-time transition during auto-login cannot be missed and leave isSuspended stuck YES.
    NSNotificationCenter *ws = [NSWorkspace sharedWorkspace].notificationCenter;
    [ws addObserver:self selector:@selector(onScreenSleep:) name:NSWorkspaceScreensDidSleepNotification object:nil];
    [ws addObserver:self selector:@selector(onScreenWake:) name:NSWorkspaceScreensDidWakeNotification object:nil];
    [ws addObserver:self selector:@selector(onWillSleep:) name:NSWorkspaceWillSleepNotification object:nil];
    [ws addObserver:self selector:@selector(onDidWake:) name:NSWorkspaceDidWakeNotification object:nil];
    [ws addObserver:self selector:@selector(onSessionResign:) name:NSWorkspaceSessionDidResignActiveNotification object:nil];
    [ws addObserver:self selector:@selector(onSessionBecome:) name:NSWorkspaceSessionDidBecomeActiveNotification object:nil];

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(onThermalChange:)
                                                 name:NSProcessInfoThermalStateDidChangeNotification
                                               object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(onScreenParametersChange:)
                                                 name:NSApplicationDidChangeScreenParametersNotification
                                               object:nil];

    [self refreshSuspensionState];

    // The live driver (including CHLS changes) wins on launch and rematch.
    // Saved intent is only updated after an explicit, acknowledged selection.
    [self updateStatusBarImage];
    [self updateActiveSubscriptions];
    [self requestSample:YES];
    if ([self isSuspended]) return;

    BOOL openMenu = [defaults boolForKey:@"OpenMenuAtLaunch"];
    BOOL openCust = [defaults boolForKey:@"OpenCustomizeAtLaunch"];
    BOOL openExpanded = [defaults boolForKey:@"OpenExpandedAtLaunch"];
    NSString *tab = ([defaults stringForKey:@"OpenTabAtLaunch"] ?: [defaults stringForKey:@"OpenTab"]).lowercaseString;
    BOOL openAbout = [defaults boolForKey:@"OpenAboutAtLaunch"];
    if (openAbout) {
        dispatch_async(dispatch_get_main_queue(), ^{
            [self showAbout:nil];
        });
    } else if (openMenu || openCust || openExpanded || tab.length) {
        _launchOpenCustomize = openCust;
        _launchTab = [tab isEqual:@"power"] ? PianoPopoverTabPower :
            ([tab isEqual:@"hardware"] || (!tab.length && openExpanded)) ? PianoPopoverTabHardware : PianoPopoverTabOverview;
        _launchOpenStepsLeft = 12;
        _launchOpenTimer = [NSTimer scheduledTimerWithTimeInterval:0.25
                                                            target:self
                                                          selector:@selector(stepLaunchOpenPopover:)
                                                          userInfo:nil
                                                           repeats:YES];
    }
}

- (void)applicationWillTerminate:(NSNotification *)notification {
    (void)notification;
    _terminating = YES;
    [self cancelQueuedActions];
    _updater.onStateChange = nil;
    _updater = nil;
    [self stopAllTimersAndPowerSources];
    if (_observedButton) {
        [_observedButton removeObserver:self forKeyPath:@"effectiveAppearance" context:kAppearanceKVOContext];
        _observedButton = nil;
    }
    [[NSWorkspace sharedWorkspace].notificationCenter removeObserver:self];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)buildStatusBarAndPopover {
    self.statusItem = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    NSStatusBarButton *btn = self.statusItem.button;
    btn.title = @"";
    btn.accessibilityLabel = L(@"bar.status");
    btn.imagePosition = NSImageOnly;
    if (btn) {
        btn.wantsLayer = YES;
        _barContentLayer = [CALayer layer];
        _barContentLayer.contentsGravity = kCAGravityCenter;
        _barContentLayer.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
        _barContentLayer.frame = btn.bounds;
        [btn.layer addSublayer:_barContentLayer];
        [btn addObserver:self forKeyPath:@"effectiveAppearance" options:0 context:kAppearanceKVOContext];
        _observedButton = btn;
    }
    btn.target = self;
    btn.action = @selector(togglePopover:);
    [btn sendActionOn:(NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown)];

    _popoverController = [[PianoStatusPopoverController alloc] initWithAppVersion:_appVersion
                                                                       macOSLabel:shortMacOSVersion()
                                                                      commitShort:_commitShort
                                                                            prefs:_prefs];
    _popoverController.delegate = self;

    self.popover = [[NSPopover alloc] init];
    self.popover.behavior = NSPopoverBehaviorTransient;
    self.popover.animates = YES;
    self.popover.delegate = self;
    self.popover.contentViewController = _popoverController;
    _popoverController.owningPopover = self.popover;
}

- (void)buildAdminMenu {
    self.adminMenu = [[NSMenu alloc] initWithTitle:@""];
    self.adminMenu.autoenablesItems = NO;

    _updateMenuItem = [[NSMenuItem alloc] initWithTitle:L(@"update.check")
                                                 action:@selector(handleUpdateAction:)
                                          keyEquivalent:@""];
    _updateMenuItem.target = self;
    [self.adminMenu addItem:_updateMenuItem];

    _changelogMenuItem = [[NSMenuItem alloc] initWithTitle:L(@"update.changelog")
                                                    action:@selector(showChangelog:)
                                             keyEquivalent:@""];
    _changelogMenuItem.target = self;
    [self.adminMenu addItem:_changelogMenuItem];

    _customizeMenuItem = [[NSMenuItem alloc] initWithTitle:L(@"admin.customize")
                                                    action:@selector(openCustomizeFromMenu:)
                                             keyEquivalent:@""];
    _customizeMenuItem.target = self;
    [self.adminMenu addItem:_customizeMenuItem];

    _rotationLockMenuItem = [[NSMenuItem alloc] initWithTitle:L(@"admin.lockRotation")
                                                       action:@selector(toggleRotationLock:)
                                                keyEquivalent:@""];
    _rotationLockMenuItem.target = self;
    [self.adminMenu addItem:_rotationLockMenuItem];

    _refreshMenuItem = [self.adminMenu addItemWithTitle:L(@"admin.refreshRate") action:nil keyEquivalent:@""];
    NSMenuItem *exportItem = [self.adminMenu addItemWithTitle:L(@"admin.export")
        action:@selector(exportDiagnostics:) keyEquivalent:@""];
    exportItem.target = self;

    NSString *aboutTitle = [L(@"about.menu") stringByReplacingOccurrencesOfString:@"xiaomipad-8pro-macos-linux"
                                                                       withString:kProjectName];
    _aboutMenuItem = [[NSMenuItem alloc] initWithTitle:aboutTitle
                                                action:@selector(showAbout:)
                                         keyEquivalent:@""];
    _aboutMenuItem.target = self;
    [self.adminMenu addItem:_aboutMenuItem];
    NSMenuItem *project = [[NSMenuItem alloc] initWithTitle:L(@"admin.project")
        action:@selector(openProject:) keyEquivalent:@""];
    project.target = self;
    [self.adminMenu addItem:project];

    [self.adminMenu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *quitItem = [[NSMenuItem alloc] initWithTitle:L(@"app.quit")
                                                      action:@selector(quitApp:)
                                               keyEquivalent:@"q"];
    quitItem.target = self;
    [self.adminMenu addItem:quitItem];
}

// Snapshot the same main-thread values as the popover. Never collect logs,
// interface names, private paths or arbitrary files for export.
- (void)exportDiagnostics:(id)sender {
    (void)sender;
    Diagnostics report = {0};
    if (_cpu.valid && _cpu.totalPercent >= 0 && _cpu.totalPercent <= 100)
        diagAdd(&report, "cpu_percent", (uint64_t)round(_cpu.totalPercent));
    if (_mem.valid) {
        diagAdd(&report, "memory_used_bytes", _mem.usedBytes);
        diagAdd(&report, "memory_total_bytes", _mem.totalBytes);
    }
    if (_details.speedLimitValid) diagAdd(&report, "cpu_limit_percent", _details.cpuSpeedLimitPct);
    if (_details.gpuValid) diagAdd(&report, "gpu_max_mhz", _details.gpuMaxMhz);
    if (_details.gpuCeilingValid) diagAdd(&report, "gpu_ceiling_mhz", _details.gpuCeilingMhz);
    if (_details.displayValid) {
        diagAdd(&report, "display_width", _details.displayWidthPx);
        diagAdd(&report, "display_height", _details.displayHeightPx);
    }
    if (_power.percentValid && _power.percent >= 0) diagAdd(&report, "battery_percent", _power.percent);
    if (_power.voltageValid && _power.voltageMv > 0) diagAdd(&report, "battery_mv", _power.voltageMv);
    if (_net.valid) diagAdd(&report, "network_errors", _net.totalErrors);
    if (_details.uptimeValid) diagAdd(&report, "uptime_seconds", _details.uptimeSeconds);

    time_t now = time(NULL);
    struct tm date;
    char name[64];
    bool saved = false;
    if (report.used && localtime_r(&now, &date) &&
        strftime(name, sizeof(name), "PianoStatus-%Y%m%d-%H%M%S.txt", &date)) {
        NSString *desktop = [NSHomeDirectory() stringByAppendingPathComponent:@"Desktop"];
        int fd = open(desktop.fileSystemRepresentation, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd >= 0) {
            saved = diagPublish(fd, name, &report);
            close(fd);
        }
    }
    NSAlert *alert = [NSAlert new];
    alert.messageText = L(saved ? @"export.saved" : @"export.failed");
    if (saved) alert.informativeText = [NSString stringWithUTF8String:name];
    [alert runModal];
}

#pragma mark - Sparklines & Bar Image

- (void)pushCpuSparklineSample {
    if (!_cpu.valid) return;
    piano_sparkline_push(_cpuHistory, kPianoSparklineCap, &_cpuHistoryCount,
                         piano_clamp_percent(_cpu.totalPercent));
}

- (void)pushNetSparklineSample {
    if (!_net.valid) return;
    unsigned rxCount = _netHistoryCount;
    unsigned txCount = _netHistoryCount;
    piano_sparkline_push(_rxHistory, kPianoSparklineCap, &rxCount, (double)_net.rxBytesPerSec);
    piano_sparkline_push(_txHistory, kPianoSparklineCap, &txCount, (double)_net.txBytesPerSec);
    _netHistoryCount = rxCount;
}

- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context {
    if (context == kAppearanceKVOContext) {
        __weak typeof(self) weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            PianoStatusApp *strongSelf = weakSelf;
            if (!strongSelf || [strongSelf isSuspended]) return;
            [strongSelf updateStatusBarImage];
        });
        return;
    }
    [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
}

- (void)onScreenParametersChange:(NSNotification *)notification {
    (void)notification;
    if ([self isSuspended]) return;
    [self sizeForScreen:self.statusItem.button.window.screen];
    [self updateStatusBarImage];
}

- (void)updateStatusBarImage {
    NSStatusBarButton *btn = self.statusItem.button;
    if (!btn || !_barContentLayer) return;

    NSString *sig = [_barRenderer signatureForPrefs:_prefs
                                                cpu:_cpu
                                             memory:_mem
                                            network:_net
                                              power:_power];
    NSAppearance *appearance = btn.effectiveAppearance ?: [NSAppearance currentDrawingAppearance];
    NSAppearanceName appearanceName = appearance.name ?: @"";
    CGFloat scale = btn.window.backingScaleFactor;
    if (scale < 1.0) scale = [NSScreen mainScreen].backingScaleFactor;
    if (scale < 1.0) scale = 1.0;

    if (!piano_bar_should_render(&_barState,
                                 [sig isEqualToString:_lastBarSignature],
                                 [appearanceName isEqualToString:_lastAppearanceName],
                                 scale)) {
        return;
    }

    CGFloat newWidth = 0.0;
    CGImageRef cgImg = [_barRenderer createBarCGImageForPrefs:_prefs
                                                          cpu:_cpu
                                                       memory:_mem
                                                      network:_net
                                                        power:_power
                                                   appearance:appearance
                                                        scale:scale
                                                     outWidth:&newWidth];
    if (!cgImg) return;

    btn.accessibilityValue = [_barRenderer accessibilityValueForPrefs:_prefs cpu:_cpu memory:_mem network:_net power:_power];
    _lastBarSignature = sig;
    _lastAppearanceName = [appearanceName copy];

    if (piano_bar_commit_needs_resize(&_barState, newWidth, scale)) {
        self.statusItem.length = newWidth;
    }

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _barContentLayer.contentsScale = scale;
    _barContentLayer.contents = (__bridge id)cgImg;
    [CATransaction commit];
    CGImageRelease(cgImg);
}

- (void)refreshPopoverTelemetry {
    _popoverController.chargeIntent = _intent;
    [_popoverController updateWithCpu:_cpu
                         cpuSparkline:_cpuHistory
                             cpuCount:_cpuHistoryCount
                               memory:_mem
                              details:_details
                              network:_net
                          rxSparkline:_rxHistory
                          txSparkline:_txHistory
                             netCount:_netHistoryCount
                                power:_power
                         thermalState:_thermalState];
}

- (void)applyMailbox:(NSDictionary *)snapshot epoch:(uint64_t)epoch request:(uint64_t)request {
    if ([self isSuspended] || !mailbox_current(epoch, request, _epoch, _mailboxGeneration)) return;
    _mailbox = snapshot;
    NSString *pending = snapshot[@"pending-next"];
    _updater.updateBootAvailable = snapshot && (!pending.length || [pending isEqual:@"menu"]);
    [_popoverController updateBootMailbox:snapshot];
}

- (void)refreshPopoverBootSwitch {
    // All requests are numbered on main, including refreshes after a write.
    if ([self isSuspended]) return;
    uint64_t epoch = _epoch, request = ++_mailboxGeneration;
    dispatch_async(_collector, ^{
        NSDictionary *snapshot = bootMailboxSnapshot();
        dispatch_async(dispatch_get_main_queue(), ^{
            [self applyMailbox:snapshot epoch:epoch request:request];
        });
    });
}

- (void)applicationDidBecomeActive:(NSNotification *)notification {
    (void)notification;
    if (_collector && ![self isSuspended]) [self refreshPopoverBootSwitch];
}

- (void)refreshUpdateState {
    switch (_updater.state) {
        case PianoUpdateStateIdle:
            _updateMenuItem.title = L(@"update.check");
            _updateMenuItem.enabled = YES;
            break;
        case PianoUpdateStateChecking:
            _updateMenuItem.title = L(@"update.checking");
            _updateMenuItem.enabled = NO;
            break;
        case PianoUpdateStateUpToDate:
            _updateMenuItem.title = L(@"update.upToDate");
            _updateMenuItem.enabled = YES;
            break;
        case PianoUpdateStateAvailable:
            _updateMenuItem.title = [NSString stringWithFormat:L(@"update.available"),
                                     _updater.latestAvailableVersion ?: @""];
            _updateMenuItem.enabled = YES;
            break;
        case PianoUpdateStateFailed:
            _updateMenuItem.title = L(@"update.failed");
            _updateMenuItem.enabled = YES;
            break;
    }
    [_popoverController updateReleaseState:_updater.state
                             latestVersion:_updater.latestAvailableVersion];
}

#pragma mark - Timers, Power Sources, and Zero-Wakeup Sleep Lifecycle

- (BOOL)isSuspended {
    return _terminating || status_suspended(_systemAsleep, _screenAsleep, _sessionActive);
}

- (void)attachLimitedPowerSource {
    if (_limitedPowerSource) return;
    _limitedPowerSource = IOPSNotificationCreateRunLoopSource(limitedPowerCallback, (__bridge void *)self);
    if (_limitedPowerSource) {
        CFRunLoopAddSource(CFRunLoopGetMain(), _limitedPowerSource, kCFRunLoopCommonModes);
    }
}

- (void)detachLimitedPowerSource {
    if (!_limitedPowerSource) return;
    CFRunLoopRemoveSource(CFRunLoopGetMain(), _limitedPowerSource, kCFRunLoopCommonModes);
    CFRelease(_limitedPowerSource);
    _limitedPowerSource = NULL;
}

- (void)stopAllTimersAndPowerSources {
    [_launchOpenTimer invalidate];
    _launchOpenTimer = nil;
    [_idleTimer invalidate];
    _idleTimer = nil;
    _idleTimerInterval = 0.0;
    [_popoverTimer invalidate];
    _popoverTimer = nil;
    [self detachLimitedPowerSource];
}

- (void)cancelQueuedActions {
    ++_epoch;
    action_cancel(&_chargeGate);
    action_cancel(&_bootGate);
    if (_intent.pending) {
        _intent.pending = false;
        _intent.timedOut = true;
    }
}

- (void)updateActiveSubscriptions {
    if ([self isSuspended]) {
        if (!_suspended) {
            _suspended = YES;
            [self cancelQueuedActions];
            _power = (PianoPowerSample){0};
            _cpu = (PianoCpuSample){0};
            _net = (PianoNetSample){0};
            _mem = (PianoMemSample){0};
            _details = (PianoMenuDetails){0};
            _cpuHistoryCount = _netHistoryCount = 0;
            _lastPowerRead = 0;
        }
        if (self.popover.shown) {
            [self.popover performClose:nil];
        }
        [self stopAllTimersAndPowerSources];
        return;
    }

    if (_suspended) {
        _suspended = NO;
        dispatch_async(_collector, ^{ [self->_metrics resetBaselines]; });
        [self updateStatusBarImage];
        [self requestSample:YES];
    }
    [self attachLimitedPowerSource];

    if (_popoverOpen) {
        [_idleTimer invalidate];
        _idleTimer = nil;
        _idleTimerInterval = 0.0;

        double baseIv = piano_clamp_refresh_interval(_prefs.refreshIntervalSec);
        double openIv = baseIv < 1.0 ? baseIv : 1.0;
        if (!_popoverTimer) {
            _popoverTimer = [NSTimer timerWithTimeInterval:openIv
                                                    target:self
                                                  selector:@selector(tickPopoverOpen:)
                                                  userInfo:nil
                                                   repeats:YES];
            _popoverTimer.tolerance = 0.1 * openIv;
            [[NSRunLoop mainRunLoop] addTimer:_popoverTimer forMode:NSRunLoopCommonModes];
        }
        return;
    }

    [_popoverTimer invalidate];
    _popoverTimer = nil;

    BOOL otherMetrics = _prefs.showCpu || _prefs.showMemory || _prefs.showBarNetwork;
    BOOL needIdleTimer = otherMetrics || _prefs.showPower || _intent.pending;
    BOOL hidden = _power.sourceKnown && !_power.online && !_prefs.showPowerOnBattery;
    double desiredIv = _intent.pending ? 1.0 : (hidden && !otherMetrics) ? 10.0 :
        piano_clamp_refresh_interval(_prefs.refreshIntervalSec);

    if (needIdleTimer) {
        if (_idleTimer && fabs(_idleTimerInterval - desiredIv) > 0.05) {
            [_idleTimer invalidate];
            _idleTimer = nil;
        }
        if (!_idleTimer) {
            _idleTimerInterval = desiredIv;
            _idleTimer = [NSTimer timerWithTimeInterval:desiredIv
                                                 target:self
                                               selector:@selector(tickIdle:)
                                               userInfo:nil
                                                repeats:YES];
            _idleTimer.tolerance = 0.25 * desiredIv;
            [[NSRunLoop mainRunLoop] addTimer:_idleTimer forMode:NSDefaultRunLoopMode];
        }
    } else if (_idleTimer) {
        [_idleTimer invalidate];
        _idleTimer = nil;
        _idleTimerInterval = 0.0;
    }
}

- (void)onScreenSleep:(NSNotification *)n   { (void)n; _screenAsleep = YES; [self updateActiveSubscriptions]; }
- (void)onWillSleep:(NSNotification *)n     { (void)n; _systemAsleep = YES; [self updateActiveSubscriptions]; }
- (void)onScreenWake:(NSNotification *)n    { (void)n; _screenAsleep = NO; [self updateActiveSubscriptions]; }
- (void)onSessionResign:(NSNotification *)n { (void)n; _sessionActive = NO; [self updateActiveSubscriptions]; }
- (void)onSessionBecome:(NSNotification *)n { (void)n; _sessionActive = YES; [self updateActiveSubscriptions]; }

- (void)onDidWake:(NSNotification *)n {
    (void)n;
    _systemAsleep = NO;
    [self refreshSuspensionState];
    [self updateActiveSubscriptions];
}

- (void)applyThermalStateChange {
    _thermalState = [NSProcessInfo processInfo].thermalState;
    if (_popoverOpen) {
        [self refreshPopoverTelemetry];
    }
}

- (void)onThermalChange:(NSNotification *)n {
    (void)n;
    // NSProcessInfoThermalStateDidChangeNotification may arrive on a background queue;
    // serialize ivar updates and AppKit view mutations onto the main queue.
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        [weakSelf applyThermalStateChange];
    });
}

- (void)handleLimitedPowerEvent {
    if (_prefs.showPower || _popoverOpen) [self requestSample:YES];
}

- (void)tickIdle:(NSTimer *)timer {
    (void)timer;
    if (!_popoverOpen) [self requestSample:NO];
}

- (void)tickPopoverOpen:(NSTimer *)timer {
    (void)timer;
    if (_popoverOpen) [self requestSample:YES];
}

// Only one read in flight. A tick or power notification during a slow read
// schedules one more pass. All counters and IOService rights stay on _collector.
- (void)requestSample:(BOOL)force {
    if ([self isSuspended]) return;
    // Check the click deadline on main even if a collector read or write
    // has not returned. A subsequent live sample can never confirm it late.
    if (status_expire(&_intent, NSProcessInfo.processInfo.systemUptime)) {
        force = YES;
        if (_popoverOpen) [self refreshPopoverTelemetry];
        [self updateActiveSubscriptions];
    }
    _forcePower |= force;
    if (_collecting) {
        _collectAgain = YES;
        return;
    }
    _collecting = YES;
    BOOL open = _popoverOpen;
    uint64_t epoch = _epoch, generation = _intent.generation;
    uint64_t mailboxRequest = open ? ++_mailboxGeneration : 0;
    PianoStatusPrefs prefs = _prefs;
    // Hardware includes interface details even when Overview hides the network card.
    if (open) prefs.showPanelNetwork = YES;
    double now = NSProcessInfo.processInfo.systemUptime;
    // Limited-power notifications can miss a raw reconnect under reserve.
    // The slowest selectable awake interval is also the hidden-power fallback.
    BOOL power = _forcePower || _intent.pending || (prefs.showPower &&
        (!_power.sourceKnown || _power.online || prefs.showPowerOnBattery || now - _lastPowerRead >= 10.0));
    _forcePower = NO;
    dispatch_async(_collector, ^{
        PianoMetricsCollector *metrics = self->_metrics;
        PianoCpuSample cpu = open || prefs.showCpu ? [metrics sampleCpu] : (PianoCpuSample){0};
        PianoMemSample mem = open || prefs.showMemory ? [metrics sampleMemory] : (PianoMemSample){0};
        PianoNetSample net = open || prefs.showBarNetwork
            ? [metrics sampleNetwork] : (PianoNetSample){0};
        PianoMenuDetails details = open ? [metrics sampleMenuDetailsForPrimaryInterface:net.primaryInterface
                                                                                 prefs:prefs] : (PianoMenuDetails){0};
        NSDictionary *mailbox = open ? bootMailboxSnapshot() : nil;
        PianoPowerSample sample = power ? [metrics readPowerFull:open] : (PianoPowerSample){0};
        dispatch_async(dispatch_get_main_queue(), ^{
            self->_collecting = NO;
            if (epoch == self->_epoch && ![self isSuspended] && open == self->_popoverOpen) {
                self->_cpu = cpu;
                self->_mem = mem;
                self->_net = net;
                self->_details = details;
                if (power && generation == self->_intent.generation) {
                    self->_lastPowerRead = now;
                    self->_power = sample;
                    if (status_reconcile(&self->_intent, generation, &sample, NSProcessInfo.processInfo.systemUptime)) {
                        NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
                        [defaults setInteger:sample.chargeLimitPct forKey:kPrefChargeLimitPct];
                        [defaults setBool:sample.manualBypass forKey:kPrefManualBypass];
                        self->_popoverController.savedCharge = savedChargeSetting(defaults);
                    }
                }
                [self pushCpuSparklineSample];
                [self pushNetSparklineSample];
                [self updateStatusBarImage];
                if (open) {
                    self->_thermalState = NSProcessInfo.processInfo.thermalState;
                    [self applyMailbox:mailbox epoch:epoch request:mailboxRequest];
                    [self refreshPopoverTelemetry];
                }
                [self updateActiveSubscriptions];
            }
            if (self->_collectAgain) {
                self->_collectAgain = NO;
                [self requestSample:NO];
            }
        });
    });
}

- (void)sizeForScreen:(NSScreen *)screen {
    // Reserve the arrow and margins outside NSPopover.contentSize.
    if (screen) _popoverController.maximumHeight = MAX(1, screen.visibleFrame.size.height - 48);
}

#pragma mark - Popover Opening & NSPopoverDelegate

- (void)presentPopoverRelativeToButton:(NSStatusBarButton *)btn {
    if (!btn || !btn.window || btn.bounds.size.width <= 0.0 || btn.bounds.size.height <= 0.0) {
        NSLog(@"PianoStatus: skipping popover show (btn=%d win=%d bounds=%.1fx%.1f)",
              btn != nil, btn.window != nil,
              (double)btn.bounds.size.width, (double)btn.bounds.size.height);
        return;
    }
    if ([self isSuspended]) return;
    [self sizeForScreen:btn.window.screen];
    // Load the content view and boot-switch state before showRelativeToRect: so loadView and
    // relayoutPopover set preferredContentSize and owningPopover.contentSize outside presentation.
    (void)_popoverController.view;
    [self refreshPopoverBootSwitch];
    NSSize pref = _popoverController.preferredContentSize;
    if (pref.width > 0.0 && pref.height > 0.0 && !NSEqualSizes(self.popover.contentSize, pref)) {
        self.popover.contentSize = pref;
    }
    [NSApp activateIgnoringOtherApps:YES];
    [self.popover showRelativeToRect:btn.bounds ofView:btn preferredEdge:NSRectEdgeMinY];
    [self.popover.contentViewController.view.window makeKeyWindow];
    [self.popover.contentViewController.view.window makeFirstResponder:nil];
}

- (void)stepLaunchOpenPopover:(NSTimer *)timer {
    (void)timer;
    if (_launchOpenStepsLeft == 0) {
        [_launchOpenTimer invalidate];
        _launchOpenTimer = nil;
        return;
    }
    --_launchOpenStepsLeft;

    [self refreshSuspensionState];
    NSStatusBarButton *btn = self.statusItem.button;
    if ([self isSuspended] || !btn || !btn.window || !btn.window.screen ||
        btn.bounds.size.width <= 0.0 || btn.bounds.size.height <= 0.0) {
        if (_launchOpenStepsLeft == 0) {
            [_launchOpenTimer invalidate];
            _launchOpenTimer = nil;
        }
        return;
    }

    [_launchOpenTimer invalidate];
    _launchOpenTimer = nil;
    self.popover.behavior = NSPopoverBehaviorApplicationDefined;
    self.popover.animates = NO;
    (void)_popoverController.view;
    _popoverController.selectedTab = _launchTab;
    _popoverController.customizeMode = _launchOpenCustomize;
    if (!self.popover.shown) {
        [self presentPopoverRelativeToButton:btn];
    }
    self.popover.animates = YES;
}

- (void)togglePopover:(id)sender {
    (void)sender;
    NSStatusBarButton *btn = self.statusItem.button;
    if (!btn) return;

    self.popover.behavior = NSPopoverBehaviorTransient;

    NSEvent *ev = [NSApp currentEvent];
    BOOL isRightClick = ev && (ev.type == NSEventTypeRightMouseDown ||
                               ev.type == NSEventTypeRightMouseUp ||
                               ((ev.type == NSEventTypeLeftMouseDown || ev.type == NSEventTypeLeftMouseUp) &&
                                (ev.modifierFlags & NSEventModifierFlagControl)));
    if (isRightClick) {
        if (self.popover.shown) {
            [self.popover performClose:nil];
        }
        [self popoverRequestShowAdminMenuFromView:btn];
        return;
    }

    if (self.popover.shown) {
        [self.popover performClose:nil];
    } else {
        uint64_t nowTick = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        if (piano_popover_click_debounced(_lastPopoverCloseTick, nowTick, 150000000ULL)) {
            return;
        }
        [self presentPopoverRelativeToButton:btn];
    }
}

- (void)popoverRequestKeyboard:(NSString *)command {
    if (!_popoverOpen || [self isSuspended]) return;
    [NSDistributedNotificationCenter.defaultCenter postNotificationName:OSK_REQUEST object:command
        userInfo:nil deliverImmediately:YES];
}

- (void)keyboardState:(NSNotification *)note {
    NSDictionary *info = note.userInfo;
    if (_popoverOpen && [info[@"shown"] isKindOfClass:NSNumber.class] &&
        [info[@"auto"] isKindOfClass:NSNumber.class] && [info[@"blocked"] isKindOfClass:NSNumber.class]) {
        [_popoverController updateKeyboard:(KeyboardState){true, [info[@"shown"] boolValue],
            [info[@"auto"] boolValue], [info[@"blocked"] boolValue]}];
        unsigned snapshot = ++_keyboardSnapshot;
        dispatch_async(_collector, ^{
            BOOL attached = physicalKeyboard();
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->_popoverOpen && self->_keyboardSnapshot == snapshot)
                    [self->_popoverController updatePhysicalKeyboard:attached];
            });
        });
    }
}

- (void)keyboardProcessChanged:(NSNotification *)note {
    (void)note;
    [self popoverRequestKeyboard:OSK_QUERY];
}

- (void)popoverWillShow:(NSNotification *)notification {
    (void)notification;
    _popoverOpen = YES;
    if (self.popover.behavior == NSPopoverBehaviorTransient) [_popoverController checkFingerprint];
    [_popoverController updateKeyboard:(KeyboardState){0}];
    [NSDistributedNotificationCenter.defaultCenter addObserver:self selector:@selector(keyboardState:)
        name:OSK_STATE object:nil suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    // Assistive Control may still be starting when Universal Access writes the preference.
    for (NSString *name in @[NSWorkspaceDidLaunchApplicationNotification, NSWorkspaceDidTerminateApplicationNotification])
        [NSWorkspace.sharedWorkspace.notificationCenter addObserver:self selector:@selector(keyboardProcessChanged:)
            name:name object:nil];
    [self popoverRequestKeyboard:OSK_QUERY];
    // Avoid presenting a previous attachment or enabled controls while loading.
    _power = (PianoPowerSample){0};
    [self refreshPopoverTelemetry];
    [self requestSample:YES];
    [self refreshUpdateState];
    [self updateActiveSubscriptions];

    if (!_launchOpenTimer && self.popover.behavior == NSPopoverBehaviorTransient) [_updater checkIfDue];
}

- (void)popoverDidClose:(NSNotification *)notification {
    (void)notification;
    _popoverOpen = NO;
    ++_keyboardSnapshot;
    [_popoverController updateKeyboard:(KeyboardState){0}];
    [_popoverController updatePhysicalKeyboard:NO];
    [NSDistributedNotificationCenter.defaultCenter removeObserver:self name:OSK_STATE object:nil];
    for (NSString *name in @[NSWorkspaceDidLaunchApplicationNotification, NSWorkspaceDidTerminateApplicationNotification])
        [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self name:name object:nil];
    _lastPopoverCloseTick = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (_popoverController.isCustomizeMode) {
        _popoverController.customizeMode = NO;
    }
    [self updateActiveSubscriptions];
}

#pragma mark - PianoStatusPopoverDelegate & Admin Actions

- (void)applyUpdatedPrefs:(PianoStatusPrefs)prefs {
    _prefs = prefs;
    _prefs.refreshIntervalSec = piano_clamp_refresh_interval(_prefs.refreshIntervalSec);
    saveStatusPrefs([NSUserDefaults standardUserDefaults], _prefs);

    ++_epoch;
    [self requestSample:YES];
    _lastBarSignature = nil;
    [self updateStatusBarImage];
    [self updateActiveSubscriptions];
}

- (void)popoverDidUpdatePrefs:(PianoStatusPrefs)prefs {
    [self applyUpdatedPrefs:prefs];
}

- (void)popoverDidResetDefaultPrefs {
    PianoStatusPrefs defs = defaultStatusPrefs();
    [_popoverController setPrefs:defs];
    [self applyUpdatedPrefs:defs];
}

- (void)openProject:(id)sender {
    (void)sender;
    [self popoverRequestOpenProjectURL];
}

- (void)popoverRequestOpenProjectURL {
    NSURL *url = [NSURL URLWithString:kProjectURLString];
    if (url) [[NSWorkspace sharedWorkspace] openURL:url];
}

- (void)popoverRequestShowChangelog {
    if (self.popover.shown) {
        [self.popover performClose:nil];
    }
    [self refreshPopoverBootSwitch];
    [_updater showChangelogPanel];
}

static RefreshMode describeMode(CGDisplayModeRef mode) {
    return (RefreshMode){CGDisplayModeGetPixelWidth(mode), CGDisplayModeGetPixelHeight(mode),
        CGDisplayModeGetWidth(mode), CGDisplayModeGetHeight(mode), CGDisplayModeGetRefreshRate(mode),
        CGDisplayModeIsUsableForDesktopGUI(mode), CGDisplayModeGetIOFlags(mode)};
}

- (NSMenu *)ratesForDisplay:(NSNumber *)number {
    CGDirectDisplayID display = number.unsignedIntValue;
    if (!display || !CGDisplayIsActive(display)) return nil;
    CGDisplayModeRef active = CGDisplayCopyDisplayMode(display);
    if (!active) return nil;
    NSArray *modes = CFBridgingRelease(CGDisplayCopyAllDisplayModes(display, NULL));
    RefreshMode *list = calloc(modes.count, sizeof(*list));
    RefreshMode current = describeMode(active);
    for (NSUInteger i = 0; list && i < modes.count; ++i) {
        CGDisplayModeRef mode = (__bridge CGDisplayModeRef)modes[i];
        list[i] = describeMode(mode);
    }
    CGDisplayModeRelease(active);
    RefreshPolicy policy = refreshPolicy(current, list, list ? modes.count : 0);
    free(list);
    if (!policy.available) return nil;

    NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
    menu.autoenablesItems = NO;
    for (size_t i = 0; i < policy.count; ++i) {
        RefreshChoice choice = policy.choices[i];
        NSString *title = [NSString stringWithFormat:@"%d Hz", choice.hz];
        NSMenuItem *item = [menu addItemWithTitle:title action:@selector(changeRefresh:) keyEquivalent:@""];
        item.target = self;
        item.state = choice.selected ? NSControlStateValueOn : NSControlStateValueOff;
        item.enabled = !choice.selected;
        item.representedObject = @[number, modes[choice.index]];
    }
    return menu;
}

- (void)changeRefresh:(NSMenuItem *)sender {
    NSArray *selection = sender.representedObject;
    NSNumber *number = selection.firstObject;
    CGDisplayModeRef requested = (__bridge CGDisplayModeRef)selection.lastObject;
    // Recheck capabilities and geometry after hotplug or a concurrent mode change.
    for (NSMenuItem *item in [self ratesForDisplay:number].itemArray) {
        NSArray *candidate = item.representedObject;
        CGDisplayModeRef mode = (__bridge CGDisplayModeRef)candidate.lastObject;
        if (!item.enabled || ![item.title isEqualToString:sender.title] ||
            CGDisplayModeGetIODisplayModeID(mode) != CGDisplayModeGetIODisplayModeID(requested)) continue;
        CGDisplayConfigRef config = NULL;
        if (CGBeginDisplayConfiguration(&config) != kCGErrorSuccess) break;
        if (CGConfigureDisplayWithDisplayMode(config, number.unsignedIntValue, mode, NULL) != kCGErrorSuccess)
            CGCancelDisplayConfiguration(config);
        else if (CGCompleteDisplayConfiguration(config, kCGConfigureForSession) == kCGErrorSuccess)
            return;
        break;
    }
    NSBeep();
}

- (void)updateRefreshMenu {
    NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
    for (NSScreen *screen in NSScreen.screens) {
        NSMenu *rates = [self ratesForDisplay:screen.deviceDescription[@"NSScreenNumber"]];
        if (!rates) continue;
        NSMenuItem *item = [menu addItemWithTitle:screen.localizedName action:nil keyEquivalent:@""];
        item.submenu = rates;
    }
    _refreshMenuItem.hidden = menu.numberOfItems == 0;
    _refreshMenuItem.submenu = menu;
}

- (void)popoverRequestShowAdminMenuFromView:(NSView *)anchorView {
    [self updateRefreshMenu];
    [self refreshUpdateState];
    BOOL locked = NO;
    BOOL known = rotationLocked(&locked, YES);
    [self displayRotationLock:locked known:known];
    NSPoint pt = NSMakePoint(0.0, anchorView.bounds.size.height + 4.0);
    [self.adminMenu popUpMenuPositioningItem:nil atLocation:pt inView:anchorView];
}

- (void)popoverRequestSwitchOS:(NSString *)target {
    if (self.popover.shown) {
        [self.popover performClose:nil];
    }
    [self confirmAndSwitchTo:target];
}

- (void)popoverRequestSetChargeLimit:(unsigned)limitPct manualBypass:(BOOL)bypass {
    if ([self isSuspended] || !status_resolve(&_power).writable || !status_valid_limit(limitPct)) {
        [self refreshPopoverTelemetry];
        return;
    }
    ActionTicket ticket = action_begin(&_chargeGate, NSProcessInfo.processInfo.systemUptime);
    _intent = status_begin_charge(ticket, limitPct, bypass);
    [self refreshPopoverTelemetry];
    [self updateActiveSubscriptions];
    dispatch_async(_collector, ^{
        kern_return_t kr = KERN_ABORTED;
        if (action_allowed(ticket, NSProcessInfo.processInfo.systemUptime))
            kr = [self->_metrics applyChargeLimit:limitPct manualBypass:bypass ticket:ticket];
        dispatch_async(dispatch_get_main_queue(), ^{
            if ([self isSuspended] || !action_current(ticket)) return;
            status_write_result(&self->_intent, ticket.generation, kr == KERN_SUCCESS ? 0 : kr,
                                NSProcessInfo.processInfo.systemUptime);
            [self refreshPopoverTelemetry];
            [self updateActiveSubscriptions];
            [self requestSample:YES];
        });
    });
}

- (void)showSwitchError:(NSString *)error {
    NSAlert *alert = [[NSAlert alloc] init];
    alert.alertStyle = NSAlertStyleWarning;
    alert.messageText = L(@"switch.errorTitle");
    alert.informativeText = error ?: @"";
    [alert runModal];
}

- (void)finishBootAction:(ActionTicket)ticket error:(NSString *)error {
    dispatch_async(dispatch_get_main_queue(), ^{
        if ([self isSuspended] || !action_current(ticket)) return;
        // kAENoReply only acknowledges queuing. A save prompt may still
        // cancel restart, and even a failed clear may change the mailbox.
        [self refreshPopoverBootSwitch];
        if (error) [self showSwitchError:error];
    });
}

- (void)popoverRequestCancelPendingSwitch {
    NSString *expected = _mailbox[@"pending-next"];
    if (!expected.length || [self isSuspended]) return;
    ++_mailboxGeneration;
    ActionTicket ticket = action_begin(&_bootGate, NSProcessInfo.processInfo.systemUptime);
    dispatch_async(_collector, ^{
        NSString *err = nil;
        if (action_allowed(ticket, NSProcessInfo.processInfo.systemUptime))
            cancelPendingBoot(expected, ticket, &err);
        else err = L(@"switch.expired");
        [self finishBootAction:ticket error:err];
    });
}

- (void)confirmAndSwitchTo:(NSString *)target {
    if ([self isSuspended]) return;
    uint64_t epoch = _epoch;
    NSAlert *alert = [[NSAlert alloc] init];
    alert.alertStyle = NSAlertStyleInformational;
    BOOL update = [target isEqual:@"menu"];
    NSString *version = _updater.latestAvailableVersion;
    if (update && (!version || !_updater.updateBootAvailable)) return;
    alert.messageText = update ? [NSString stringWithFormat:L(@"switch.updateTitle"), version]
                               : [NSString stringWithFormat:L(@"switch.confirmTitle"), localizedTargetName(target)];
    alert.informativeText = update ? [NSString stringWithFormat:@"%@\n\n%@", L(@"switch.updateSteps"), L(@"switch.confirmBody")]
                                   : L(@"switch.confirmBody");
    [alert addButtonWithTitle:L(@"switch.confirmButton")];
    [alert addButtonWithTitle:L(@"switch.cancelButton")];

    [NSApp activateIgnoringOtherApps:YES];
    if ([alert runModal] != NSAlertFirstButtonReturn || epoch != _epoch || [self isSuspended]) return;
    if (update && (![version isEqual:_updater.latestAvailableVersion] || !_updater.updateBootAvailable)) {
        [self showSwitchError:L(@"switch.updateChanged")];
        return;
    }
    ++_mailboxGeneration;
    ActionTicket ticket = action_begin(&_bootGate, NSProcessInfo.processInfo.systemUptime);
    dispatch_async(_collector, ^{
        NSString *err = nil;
        if (action_allowed(ticket, NSProcessInfo.processInfo.systemUptime))
            pianoPerformSwitch(target, YES, &ticket, &err);
        else err = L(@"switch.expired");
        [self finishBootAction:ticket error:err];
    });
}

- (void)openCustomizeFromMenu:(id)sender {
    (void)sender;
    NSStatusBarButton *btn = self.statusItem.button;
    if (!btn) return;
    (void)_popoverController.view;
    _popoverController.customizeMode = YES;
    if (!self.popover.shown) {
        [self presentPopoverRelativeToButton:btn];
    }
}

- (void)handleUpdateAction:(id)sender {
    (void)sender;
    [_updater checkNow];
    [self popoverRequestShowChangelog];
}

- (void)showChangelog:(id)sender {
    (void)sender;
    [self popoverRequestShowChangelog];
}

- (void)showAbout:(id)sender {
    (void)sender;
    if (self.popover.shown) {
        [self.popover performClose:nil];
    }
    NSMutableParagraphStyle *center = [[NSMutableParagraphStyle alloc] init];
    center.alignment = NSTextAlignmentCenter;
    center.lineSpacing = 3.0;
    NSDictionary *base = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.5],
        NSForegroundColorAttributeName: [NSColor labelColor],
        NSParagraphStyleAttributeName: center,
    };

    NSMutableAttributedString *credits = [[NSMutableAttributedString alloc] init];
    [credits appendAttributedString:[[NSAttributedString alloc] initWithString:
        [NSString stringWithFormat:@"%@\n%@\n", L(@"about.author"), L(@"about.license")] attributes:base]];

    [credits appendAttributedString:[[NSAttributedString alloc] initWithString:L(@"about.project") attributes:base]];
    NSMutableDictionary *projLink = [base mutableCopy];
    projLink[NSLinkAttributeName] = [NSURL URLWithString:kProjectURLString];
    [credits appendAttributedString:[[NSAttributedString alloc] initWithString:[NSString stringWithFormat:@"%@\n", kProjectRepo]
                                                                    attributes:projLink]];

    [credits appendAttributedString:[[NSAttributedString alloc] initWithString:L(@"about.notices") attributes:base]];
    NSMutableDictionary *noticeLink = [base mutableCopy];
    noticeLink[NSLinkAttributeName] = [NSURL fileURLWithPath:kIdentityNoticePath];
    [credits appendAttributedString:[[NSAttributedString alloc] initWithString:kIdentityNoticePath
                                                                    attributes:noticeLink]];

    NSMutableDictionary<NSAboutPanelOptionKey, id> *opts = [NSMutableDictionary dictionary];
    opts[NSAboutPanelOptionApplicationName] = kProjectName;
    opts[NSAboutPanelOptionApplicationVersion] = _appVersion;
    opts[NSAboutPanelOptionVersion] = _commitShort ?: @"";
    opts[NSAboutPanelOptionCredits] = credits;

    [NSApp activateIgnoringOtherApps:YES];
    [NSApp orderFrontStandardAboutPanelWithOptions:opts];
}

- (void)displayRotationLock:(BOOL)locked known:(BOOL)known {
    _rotationLockMenuItem.title = known ? L(@"admin.lockRotation") : L(@"admin.rotationUnknown");
    _rotationLockMenuItem.state = !known ? NSControlStateValueMixed :
        locked ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)toggleRotationLock:(id)sender {
    (void)sender;
    BOOL locked = NO;
    BOOL known = rotationLocked(&locked, YES);
    BOOL saved = NO, posted = NO, readBack = NO;
    BOOL wanted = !locked;
    if (known) {
        CFPreferencesSetAppValue(CFSTR("Locked"), wanted ? kCFBooleanTrue : kCFBooleanFalse, ROTATION_DOMAIN);
        saved = CFPreferencesAppSynchronize(ROTATION_DOMAIN);
        posted = saved && notify_post(ROTATION_PREFS_CHANGED) == NOTIFY_STATUS_OK;
        known = rotationLocked(&readBack, NO);
    }
    [self displayRotationLock:readBack known:known];
    if (!known || !posted || readBack != wanted) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = known ? L(@"admin.rotationFailed") : L(@"admin.rotationUnconfirmed");
        [alert runModal];
    }
}

- (void)quitApp:(id)sender {
    (void)sender;
    [NSApp terminate:nil];
}

@end

static void limitedPowerCallback(void *context) {
    PianoStatusApp *app = (__bridge PianoStatusApp *)context;
    [app handleLimitedPowerEvent];
}

static int runCliSwitch(int argc, const char *argv[]) {
    const char *target = NULL;
    BOOL noRestart = NO;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--switch") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '-') {
                fprintf(stderr, "PianoStatus: --switch requires <android|fastboot|menu|none>\n");
                return 2;
            }
            target = argv[++i];
        } else if (strcmp(argv[i], "--no-restart") == 0) {
            noRestart = YES;
        } else {
            fprintf(stderr, "PianoStatus: unexpected argument '%s'\n", argv[i]);
            return 2;
        }
    }
    if (!target) {
        fprintf(stderr, "PianoStatus: missing target for --switch\n");
        return 2;
    }
    NSString *err = nil;
    NSString *nsTarget = [NSString stringWithUTF8String:target];
    BOOL wantRestart = !noRestart && strcasecmp(target, "none") != 0;
    if (!pianoPerformSwitch(nsTarget, wantRestart, NULL, &err)) {
        fprintf(stderr, "PianoStatus: %s\n", err ? err.UTF8String : "switch failed");
        return 1;
    }
    return 0;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--switch") == 0) {
                return runCliSwitch(argc, argv);
            }
        }
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        PianoStatusApp *delegate = [[PianoStatusApp alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
