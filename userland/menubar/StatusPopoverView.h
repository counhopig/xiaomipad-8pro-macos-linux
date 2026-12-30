// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tabbed Control Center and inline customization.
#import <AppKit/AppKit.h>
#import "StatusActions.h"
#import "StatusFormat.h"
#import "StatusPrefs.h"
#import "SystemMetrics.h"
#import "UpdateChecker.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, PianoPopoverTab) {
    PianoPopoverTabOverview = 0,
    PianoPopoverTabPower = 1,
    PianoPopoverTabHardware = 2
};

@class PianoStatusPopoverController;

@protocol PianoStatusPopoverDelegate <NSObject>
- (void)popoverDidUpdatePrefs:(PianoStatusPrefs)prefs;
- (void)popoverDidResetDefaultPrefs;
- (void)popoverRequestKeyboard:(NSString *)command;
- (void)popoverRequestOpenProjectURL;
- (void)popoverRequestShowChangelog;
- (void)popoverRequestShowAdminMenuFromView:(NSView *)anchorView;
- (void)popoverRequestSwitchOS:(NSString *)target;
- (void)popoverRequestCancelPendingSwitch;
- (void)popoverRequestSetChargeLimit:(unsigned)limitPct manualBypass:(BOOL)bypass;
@end

@interface PianoStatusPopoverController : NSViewController

@property (nonatomic, weak, nullable) id<PianoStatusPopoverDelegate> delegate;
@property (nonatomic, weak, nullable) NSPopover *owningPopover;
@property (nonatomic, assign, getter=isCustomizeMode) BOOL customizeMode;
@property (nonatomic, assign) PianoPopoverTab selectedTab;
@property (nonatomic, assign) CGFloat maximumHeight;
@property (nonatomic, assign) ChargeIntent chargeIntent;
@property (nonatomic, assign) ChargeSetting savedCharge;

- (instancetype)initWithAppVersion:(NSString *)appVersion
                        macOSLabel:(NSString *)macOSLabel
                       commitShort:(nullable NSString *)commitShort
                             prefs:(PianoStatusPrefs)prefs;

- (void)checkFingerprint;
- (void)updatePhysicalKeyboard:(BOOL)attached;
- (void)updateKeyboard:(KeyboardState)state;
- (void)setPrefs:(PianoStatusPrefs)prefs;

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
         thermalState:(NSProcessInfoThermalState)thermalState;

- (void)updateBootMailbox:(nullable NSDictionary *)snapshot;

- (void)updateReleaseState:(PianoUpdateState)state
             latestVersion:(nullable NSString *)latestVersion;

@end

NS_ASSUME_NONNULL_END
