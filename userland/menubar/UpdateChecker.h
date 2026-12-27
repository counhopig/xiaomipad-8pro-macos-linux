// SPDX-License-Identifier: BSD-2-Clause-Patent
// Privacy-preserving bilingual project changelog checker and changelog panel for PianoStatus.
#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, PianoUpdateState) {
    PianoUpdateStateIdle = 0,
    PianoUpdateStateChecking,
    PianoUpdateStateUpToDate,
    PianoUpdateStateAvailable,
    PianoUpdateStateFailed,
};

@interface PianoUpdateController : NSObject

// Transport state and the last verified project version are independent.
@property (nonatomic, readonly) PianoUpdateState state;
@property (nonatomic, readonly, copy, nullable) NSString *latestAvailableVersion;
@property (nonatomic, copy, nullable) void (^onStateChange)(void);

- (instancetype)initWithCurrentVersion:(NSString *)currentVersion;
- (void)checkIfDue;
- (void)checkNow;
- (void)showChangelogPanel;

@end

NS_ASSUME_NONNULL_END
