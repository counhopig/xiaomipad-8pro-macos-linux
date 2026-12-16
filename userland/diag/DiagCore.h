// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware & Sensor Diagnostics core probes for Xiaomi Pad 8 Pro (piano).
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, DiagStatus) {
    DiagStatusOK = 0,
    DiagStatusWarn = 1,
    DiagStatusFail = 2,
    DiagStatusUnavailable = 3,
};

@interface DiagItem : NSObject
@property (nonatomic, copy) NSString *key;
@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy) NSString *summary;
@property (nonatomic, copy) NSString *details;
@property (nonatomic, assign) DiagStatus status;
@property (nonatomic, copy) NSDictionary<NSString *, id> *metrics;
@end

@interface DiagAudioEngine : NSObject
@property (nonatomic, copy, nullable) void (^onMicLevel)(float rmsDb, float peakDb, BOOL recording);
@property (nonatomic, copy, nullable) void (^onStatus)(NSString *message);
- (void)playToneChannel:(NSInteger)channel freq:(double)freq duration:(double)seconds; // 0=left, 1=right, 2=stereo sweep
@property (nonatomic, readonly) BOOL isMicRunning;
- (void)startMicMonitor;
- (void)stopMicMonitor;
- (void)recordAndPlaybackSeconds:(double)seconds;
@end

@interface DiagCore : NSObject
+ (NSString *)deviceDisplayName;
+ (NSArray<DiagItem *> *)collectAllSnapshots;
+ (DiagItem *)probeSensors;
+ (DiagItem *)probeTouch;
+ (DiagItem *)probeKeyboardAndButtons;
+ (DiagItem *)probeDisplayAndBacklight;
+ (DiagItem *)probeGpuAndVideo;
+ (DiagItem *)probeAudio;
+ (DiagItem *)probeWifi;
+ (DiagItem *)probeBluetooth;
+ (DiagItem *)probePowerAndThermal;
+ (DiagItem *)probeCamera;
+ (DiagItem *)probeTorch;
+ (DiagItem *)probeStorageAndUsb;

+ (NSString *)runMetalSelfTest;
+ (NSString *)runStorageBenchmark;
+ (NSString *)scanWifiNetworks;
+ (NSString *)formatTextReport:(NSArray<DiagItem *> *)items;
+ (NSDictionary<NSString *, id> *)formatJsonReport:(NSArray<DiagItem *> *)items;
+ (nullable NSString *)exportReportToDesktop:(NSArray<DiagItem *> *)items error:(NSError **)errorOut;
@end

NS_ASSUME_NONNULL_END
