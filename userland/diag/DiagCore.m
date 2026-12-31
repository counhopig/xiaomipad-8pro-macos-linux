// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware & Sensor Diagnostics probes and audio/GPU/storage self-tests.
#import "DiagCore.h"
#import "../menubar/PowerTelemetry.h"
#include "CameraState.h"
#include "DeviceState.h"
#include "InputState.h"
#include "Recording.h"
#include "StorageBenchmark.h"
#import <AudioToolbox/AudioToolbox.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreWLAN/CoreWLAN.h>
#import <IOBluetooth/IOBluetooth.h>
#import <IOKit/IOKitLib.h>
#import <Metal/Metal.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <math.h>
#include <net/if.h>
#include <sys/statvfs.h>
#include <sys/sysctl.h>
#include <unistd.h>

@implementation DiagItem
- (instancetype)init {
    self = [super init];
    if (self) {
        _key = @"";
        _title = @"";
        _summary = @"";
        _details = @"";
        _status = DiagStatusUnavailable;
        _metrics = @{};
    }
    return self;
}
@end

#pragma mark - IORegistry Helpers

static io_service_t findService(const char *className) {
    CFMutableDictionaryRef match = IOServiceMatching(className);
    if (!match) return IO_OBJECT_NULL;
    return IOServiceGetMatchingService(kIOMainPortDefault, match);
}

static id serviceProperty(const char *name, CFStringRef key) {
    io_service_t service = findService(name);
    if (!service) return nil;
    id value = CFBridgingRelease(IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0));
    IOObjectRelease(service);
    return value;
}

// Follow just the cover's own service chain. An unrelated USB trackpad must never
// satisfy the check. Return the number of links observed, including partial results.
static unsigned trackpadDepth(io_registry_entry_t parent, unsigned depth) {
    static const char *const path[] = {"PianoKeyboardMT", "IOHIDInterface", "AppleMultitouchTrackpadHIDEventDriver"};
    if (!parent || depth == sizeof(path) / sizeof(path[0])) return depth;
    io_iterator_t iter = IO_OBJECT_NULL;
    if (IORegistryEntryGetChildIterator(parent, kIOServicePlane, &iter) != KERN_SUCCESS) return depth;
    unsigned best = depth;
    io_registry_entry_t child;
    while ((child = IOIteratorNext(iter))) {
        if (IOObjectConformsTo(child, path[depth])) {
            unsigned observed = trackpadDepth(child, depth + 1);
            if (observed > best) best = observed;
        }
        IOObjectRelease(child);
    }
    IOObjectRelease(iter);
    return best;
}

static NSDictionary *copyServiceProps(io_service_t svc) {
    if (svc == IO_OBJECT_NULL) return @{};
    CFMutableDictionaryRef dict = NULL;
    kern_return_t kr = IORegistryEntryCreateCFProperties(svc, &dict, kCFAllocatorDefault, 0);
    if (kr != KERN_SUCCESS || !dict) return @{};
    NSDictionary *result = CFBridgingRelease(dict);
    return [result isKindOfClass:[NSDictionary class]] ? result : @{};
}

// Sm8750Bluetooth starts without registering. Search its unique keys in the
// service plane instead of walking every registry object on the main thread.
static id driverProperty(CFStringRef key) {
    io_registry_entry_t root = IORegistryGetRootEntry(kIOMainPortDefault);
    if (!root) return nil;
    id value = CFBridgingRelease(IORegistryEntrySearchCFProperty(root, kIOServicePlane, key,
        kCFAllocatorDefault, kIORegistryIterateRecursively));
    IOObjectRelease(root);
    return value;
}

static NSString *propStr(NSDictionary *d, NSString *k) {
    id v = d[k];
    if (!v) return nil;
    if ([v isKindOfClass:[NSString class]]) return (NSString *)v;
    if ([v isKindOfClass:[NSNumber class]]) return [(NSNumber *)v stringValue];
    if ([v isKindOfClass:[NSData class]]) {
        NSData *data = (NSData *)v;
        const uint8_t *b = (const uint8_t *)data.bytes;
        NSMutableString *hex = [NSMutableString string];
        for (NSUInteger i = 0; i < MIN(data.length, (NSUInteger)16); ++i) {
            [hex appendFormat:@"%s%02x", i ? ":" : "", b[i]];
        }
        return hex;
    }
    return [v description];
}

static BOOL propInt64(NSDictionary *d, NSString *k, int64_t *outVal) {
    id v = d[k];
    if ([v isKindOfClass:[NSNumber class]]) {
        if (outVal) *outVal = [(NSNumber *)v longLongValue];
        return YES;
    }
    return NO;
}

static BOOL propBool(NSDictionary *d, NSString *k, BOOL *outVal) {
    id v = d[k];
    if ([v isKindOfClass:[NSNumber class]]) {
        if (outVal) *outVal = [(NSNumber *)v boolValue];
        return YES;
    }
    return NO;
}

static void appendKV(NSMutableString *s, NSString *label, NSString * _Nullable val) {
    if (val && val.length > 0) {
        // Keep Unicode labels out of the system's default C-string encoding.
        NSString *key = [label stringByPaddingToLength:MAX(label.length, 22u) withString:@" " startingAtIndex:0];
        [s appendFormat:@"  %@: %@\n", key, val];
    }
}

// This is the last decision published by the power worker. It can outlive
// the USB sample. Never use its requests to fill in measured watts or amps.
static NSNumber *policyNumber(NSDictionary *data, NSString *key, unsigned maximum) {
    id value = [data objectForKey:key];
    if (![value isKindOfClass:NSNumber.class] ||
        CFGetTypeID((__bridge CFTypeRef)value) != CFNumberGetTypeID() ||
        CFNumberIsFloatType((__bridge CFNumberRef)value) ||
        [value unsignedLongLongValue] > maximum) return nil;
    return value;
}

// Preserve the firmware words independently. A missing enable read must
// never hide a reported alarm, and zero status alone cannot establish safety.
static BOOL appendLiquidProtection(NSMutableString *s, NSMutableDictionary *record, NSDictionary *data) {
    NSNumber *enable = policyNumber(data, @"LpdEnableRaw", UINT32_MAX);
    NSNumber *status = policyNumber(data, @"LpdStatusRaw", UINT32_MAX);
    if (enable) [record setObject:enable forKey:@"lpdEnableRaw"];
    if (status) [record setObject:status forKey:@"lpdStatusRaw"];
    if ([data[@"Mode"] isEqual:@"observe"] && enable && status && !enable.unsignedIntValue && !status.unsignedIntValue) {
        NSNumber *control = policyNumber(data, @"LpdControlRaw", UINT32_MAX);
        NSNumber *uart = policyNumber(data, @"LpdUartControlRaw", UINT32_MAX);
        if (control) {
            [record setObject:control forKey:@"lpdControlRaw"];
            appendKV(s, @"液体检测控制原值", [NSString stringWithFormat:@"0x%08X", control.unsignedIntValue]);
        }
        if (uart) {
            [record setObject:uart forKey:@"lpdUartControlRaw"];
            appendKV(s, @"液体检测 UART 控制原值", [NSString stringWithFormat:@"0x%08X", uart.unsignedIntValue]);
        }
    }
    NSString *label = @"接口液体防护";
    if (status.unsignedIntValue)
        appendKV(s, label, [NSString stringWithFormat:@"状态异常（原值 %@）", status]);
    else if (!enable || !status)
        appendKV(s, label, @"防护读数不完整");
    else if (!enable.unsignedIntValue)
        appendKV(s, label, @"检测未启用，无法判断接口是否干燥");
    else if (enable.unsignedIntValue != 1)
        appendKV(s, label, [NSString stringWithFormat:@"启用状态未知（原值 %@）", enable]);
    else {
        appendKV(s, label, @"检测已启用，未报告告警");
        return NO;
    }
    return YES;
}

// ChargePolicy.h, default buck ICL/FCC caps and PIANO_CHG_OFF_* order.
// A stop can still have nonzero limits. Preserve it as one complete plan.
static void appendBuckModel(NSMutableString *s, NSMutableDictionary *record, NSDictionary *data, BOOL active) {
    NSArray *reasons = @[@"", @"电量上限", @"温度过高", @"温度过低", @"睡眠交接", @"控制设置",
                         @"样本过期", @"故障", @"固件限制", @"高温电压限制", @"暂停设置"];
    NSNumber *icl = policyNumber(data, @"ModelIclMa", 1600);
    NSNumber *fcc = policyNumber(data, @"ModelFccMa", 1500);
    NSNumber *charge = policyNumber(data, @"ModelCharge", 1);
    NSNumber *why = policyNumber(data, @"ModelWhyOff", (unsigned)reasons.count - 1);
    NSNumber *unmapped = policyNumber(data, @"ModelUnmapped", 1);
    if (!icl || !fcc || !charge || !why || !unmapped || (active && unmapped.boolValue)) return;
    if (charge.boolValue ? (why.intValue || !icl.intValue || !fcc.intValue) : !why.intValue) return;
    [record setObject:icl forKey:@"modelIclMa"];
    [record setObject:fcc forKey:@"modelFccMa"];
    [record setObject:@(charge.boolValue) forKey:@"modelCharge"];
    [record setObject:why forKey:@"modelWhyOff"];
    [record setObject:@(unmapped.boolValue) forKey:@"modelUnmapped"];
    if (unmapped.boolValue) {
        appendKV(s, @"供电列表", @"未匹配供电档位，仅供模型参考");
        NSNumber *estimate = policyNumber(data, @"Grouped5vMa", 1500);
        if (charge.boolValue && estimate.unsignedIntValue && estimate.unsignedIntValue <= icl.unsignedIntValue) {
            [record setObject:estimate forKey:@"grouped5vMa"];
            appendKV(s, @"5 V 输入估算（未核验）", [NSString stringWithFormat:@"%@ mA", estimate]);
        }
    }
    NSString *advice = charge.boolValue ? @"建议充电" :
        [NSString stringWithFormat:@"建议暂停（%@）", [reasons objectAtIndex:why.unsignedIntValue]];
    appendKV(s, @"模型建议（非实测）", [NSString stringWithFormat:@"%@ · 上限为输入 %@ mA、电池 %@ mA", advice, icl, fcc]);
}

// The worker owns the demand threshold. Display the pair it compared,
// even when the latest USB reading comes from a different poll.
static void appendDemand(NSMutableString *s, NSMutableDictionary *record, NSDictionary *data, unsigned expected) {
    if (![data[@"Reason"] isEqual:@"demand"]) return;
    NSNumber *minimum = policyNumber(data, @"DemandMinMa", expected);
    if (minimum.unsignedIntValue < 100) return;
    NSNumber *bus = policyNumber(data, @"BusMa", minimum.unsignedIntValue - 1);
    if (!bus) return;
    [record setObject:minimum forKey:@"demandMinMa"];
    [record setObject:bus forKey:@"busMa"];
    appendKV(s, @"上次策略采样", [NSString stringWithFormat:@"输入 %@ mA，升档至少需 %@ mA", bus, minimum]);
}

static BOOL appendChargePolicy(NSMutableString *s, NSMutableDictionary *metrics, NSDictionary *gauges) {
    // A failed PM handover is sticky for this boot, even if the driver
    // subsequently settled or could not publish its latest decision.
    BOOL warn = [gauges[@"McaHandoverUnconfirmed"] isEqual:@YES];
    if (warn) {
        metrics[@"mcaHandoverUnconfirmed"] = @YES;
        appendKV(s, @"MCA 电源交接", @"本次启动期间曾无法确认已恢复至 100 mA");
    }
    NSDictionary *data = gauges[@"PianoChargePolicy"];
    if (![data isKindOfClass:NSDictionary.class]) return warn;
    NSString *mode = data[@"Mode"];
    BOOL active = [mode isEqual:@"active"];
    if (!active && ![mode isEqual:@"observe"]) return warn;
    appendKV(s, @"MCA 5 V 策略（上次判定）", active ? @"主动控制" : @"只读观察");
    NSDictionary *reasons = @{
        @"firmware": @"固件未匹配", @"offline": @"充电服务离线", @"source": @"等待供电档位核验",
        @"readings": @"保护读数不完整", @"expired": @"采样过期或连接变化", @"notifications": @"等待端口通知",
        @"contract": @"供电档位或角色不符合条件", @"liquid": @"液体防护条件未满足",
        @"charger": @"充电状态不符合条件", @"pump": @"未确认电荷泵关闭",
        @"pack": @"电池读数或电压不符合条件", @"alarm": @"电池告警或状态异常",
        @"connector": @"连接器温度异常或缺失", @"temperature": @"电池温度超出范围",
        @"hold": @"电量达到保持阈值", @"limit": @"输入限流与预期不符", @"bus": @"USB 电压或电流异常",
        @"stop": @"控制设置变更或电源暂停", @"health": @"充电服务状态异常", @"assertion": @"无法保持唤醒",
        @"duplicate": @"等待新样本", @"sample": @"等待连续采样", @"settling": @"等待当前档位稳定",
        @"ceiling": @"下一档超过策略上限", @"demand": @"输入电流未达到升档条件", @"step": @"采样符合下一档条件",
        @"model": @"充电模型限制提流", @"exchange": @"控制请求或保护检查未通过"
    };
    NSMutableDictionary *record = [@{@"mode": mode} mutableCopy];
    metrics[@"chargePolicy"] = record;
    NSString *reason = data[@"Reason"];
    BOOL known = [reason isKindOfClass:NSString.class] && [reasons objectForKey:reason];
    if (known) [record setObject:reason forKey:@"reason"];
    appendKV(s, @"采样判断", known ? [reasons objectForKey:reason] : @"判断结果未知");
    BOOL blocked = NO;
    if (data[@"LpdEnableRaw"] || data[@"LpdStatusRaw"] || [reason isEqual:@"liquid"] || data[@"ModelCharge"]) {
        blocked = appendLiquidProtection(s, record, data);
        NSNumber *enable = record[@"lpdEnableRaw"], *status = record[@"lpdStatusRaw"];
        // Stock OS4 disables LPD. Still withhold advice when dryness is unknown.
        warn |= diagLiquidWarning(enable ? enable.longLongValue : -1, status ? status.longLongValue : -1);
    }
    if (known) appendBuckModel(s, record, data, active);
    // Honor the worker's protection failures independently of PM and
    // the optional plan. Keep normal SOC, sleep and operator holds quiet.
    NSArray *failures = @[@"readings", @"liquid", @"charger", @"pump", @"pack", @"alarm", @"connector",
                           @"temperature", @"limit", @"bus", @"health", @"assertion"];
    // PIANO_CHG_OFF_HOT, COLD, STALE, FAULT, FIRMWARE and WARM_FV.
    NSNumber *off = record[@"modelWhyOff"];
    if ((known && [failures containsObject:reason]) || (off && [@[@2,@3,@6,@7,@8,@9] containsObject:off]))
        warn = YES;
    BOOL unmapped = [policyNumber(data, @"ModelUnmapped", 1) boolValue];
    NSNumber *cap = blocked || unmapped ? nil : policyNumber(data, @"CeilingMa", 1500);
    if (known && cap.intValue >= 100) {
        NSNumber *object = policyNumber(data, @"Fixed9Object", 7);
        NSNumber *rating = policyNumber(data, @"Fixed9Ma", 5000);
        // Source position one is always vSafe5V. Fixed PDO current is in 10 mA units.
        if (object.intValue >= 2 && rating.intValue >= 100 && rating.intValue % 10 == 0) {
            [record setObject:object forKey:@"fixed9Object"];
            [record setObject:rating forKey:@"fixed9Ma"];
            appendKV(s, @"固定 9 V 供电能力（未请求）",
                     [NSString stringWithFormat:@"PDO %@ · %@ mA", object, rating]);
        }
        [record setObject:cap forKey:@"ceilingMa"];
        appendKV(s, @"策略上限", [NSString stringWithFormat:@"%@ mA", cap]);
    }
    if (!active) {
        if (cap.intValue >= 500) appendDemand(s, record, data, 100);
        NSNumber *next = policyNumber(data, @"NextMa", 500);
        if ([reason isEqual:@"step"] && next.intValue == 500 && cap.intValue >= 500) {
            [record setObject:next forKey:@"nextMa"];
            appendKV(s, @"建议下一档（不执行）", @"500 mA");
        }
        return warn || !known;
    }

    NSDictionary *states = @{
        @"idle": @"等待条件满足", @"raising": @"提流请求待确认", @"verifying": @"等待读回固件限流",
        @"supervising": @"持续监测", @"checking": @"核对恢复条件", @"restoring": @"请求恢复基线",
        @"confirming": @"等待读回基线", @"unanswered": @"提流请求未确认", @"inhibited": @"已停止提流"
    };
    NSString *state = data[@"State"];
    NSNumber *inhibited = policyNumber(data, @"Inhibited", 1);
    NSNumber *unanswered = policyNumber(data, @"Unanswered", 1);
    NSNumber *supervised = policyNumber(data, @"Supervised", 1);
    if (![state isKindOfClass:NSString.class] || ![states objectForKey:state] ||
        !inhibited || !unanswered || !supervised) {
        appendKV(s, @"控制状态", @"状态信息不完整");
        return YES;
    }
    [record setObject:state forKey:@"state"];
    [record setObject:@(inhibited.boolValue) forKey:@"inhibited"];
    [record setObject:@(unanswered.boolValue) forKey:@"unanswered"];
    [record setObject:@(supervised.boolValue) forKey:@"supervised"];
    appendKV(s, @"控制状态", [states objectForKey:state]);
    if (inhibited.boolValue) {
        NSString *fault = data[@"InhibitedBy"];
        BOOL named = [fault isKindOfClass:NSString.class] && [reasons objectForKey:fault];
        if (named) [record setObject:fault forKey:@"inhibitedBy"];
        appendKV(s, @"本次启动禁止提流", named ? [reasons objectForKey:fault] : @"原因未上报");
    }
    if (unanswered.boolValue)
        appendKV(s, @"未决提流请求", @"固件未确认，可能阻止休眠");
    NSNumber *expected = policyNumber(data, @"ExpectedMa", 1500);
    NSNumber *target = policyNumber(data, @"TargetMa", 1500);
    if (expected && [@[@100, @500, @1000, @1500] containsObject:expected]) {
        [record setObject:expected forKey:@"expectedMa"];
        appendKV(s, @"策略预期限流", [NSString stringWithFormat:@"%@ mA", expected]);
        unsigned next = expected.intValue == 100 ? 500 : expected.unsignedIntValue + 500;
        if (!inhibited.boolValue && !unanswered.boolValue && cap.unsignedIntValue >= next)
            appendDemand(s, record, data, expected.unsignedIntValue);
        BOOL up = [state isEqual:@"raising"] || [state isEqual:@"verifying"];
        BOOL down = [state isEqual:@"restoring"] || [state isEqual:@"confirming"];
        if (supervised.boolValue && ((down && target.intValue == 100) ||
            (up && !inhibited.boolValue && !unanswered.boolValue && [reason isEqual:@"step"] &&
             target.unsignedIntValue == next && cap.unsignedIntValue >= next))) {
            [record setObject:target forKey:@"targetMa"];
            appendKV(s, @"待确认的限流请求", [NSString stringWithFormat:@"%@ mA", target]);
        }
    }
    return warn || inhibited.boolValue || unanswered.boolValue || !known ||
           [state isEqual:@"unanswered"] || [state isEqual:@"inhibited"];
}

static NSString *statusLabel(DiagStatus st) {
    switch (st) {
        case DiagStatusOK: return @"PASS";
        case DiagStatusWarn: return @"WARN";
        case DiagStatusFail: return @"FAIL";
        default: return @"N/A";
    }
}

#pragma mark - Audio tests

static const double sampleRate = 48000.0;

@interface DiagAudioEngine ()
- (void)handleMicBuffer:(AudioQueueBufferRef)buffer queue:(AudioQueueRef)queue;
@end

static void micInputCallback(void *context, AudioQueueRef queue, AudioQueueBufferRef buffer,
                             const AudioTimeStamp *time, UInt32 count,
                             const AudioStreamPacketDescription *packets) {
    (void)time;
    (void)count;
    (void)packets;
    [(__bridge DiagAudioEngine *)context handleMicBuffer:buffer queue:queue];
}

static AVAudioPCMBuffer *stereoBuffer(AVAudioFrameCount frames) {
    AVAudioFormat *format = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:sampleRate channels:2];
    AVAudioPCMBuffer *buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:format frameCapacity:frames];
    buffer.frameLength = frames;
    return buffer;
}

@implementation DiagAudioEngine {
    AVAudioEngine *_output;
    AVAudioPlayerNode *_player;
    AudioQueueRef _micAQ;
    NSTimer *_recordTimer;
    DiagRecording _record;
    NSMutableData *_recordedPCM;
}

- (void)dealloc {
    _onMicLevel = nil;
    _onStatus = nil;
    [self stopMicMonitor];
    [_output stop];
}

- (void)emitStatus:(NSString *)message {
    if (_onStatus) _onStatus(message);
}

- (void)playBuffer:(AVAudioPCMBuffer *)buffer label:(NSString *)label {
    if (!buffer) {
        [self emitStatus:@"音频缓冲区分配失败"];
        return;
    }
    _output = [AVAudioEngine new];
    _player = [AVAudioPlayerNode new];
    [_output attachNode:_player];
    [_output connect:_player to:_output.mainMixerNode format:buffer.format];
    NSError *error = nil;
    if (![_output startAndReturnError:&error]) {
        _player = nil;
        _output = nil;
        [self emitStatus:[NSString stringWithFormat:@"音频输出失败，%@", error.localizedDescription]];
        return;
    }
    __weak typeof(self) weakSelf = self;
    __weak AVAudioPlayerNode *scheduled = _player;
    [_player scheduleBuffer:buffer completionCallbackType:AVAudioPlayerNodeCompletionDataPlayedBack
          completionHandler:^(AVAudioPlayerNodeCompletionCallbackType type) {
        // AVAudioPlayerNode forbids stopping the player inside its completion handler.
        dispatch_async(dispatch_get_main_queue(), ^{
            typeof(self) engine = weakSelf;
            if (!engine || !scheduled || engine->_player != scheduled) return;
            [engine->_output stop];
            engine->_player = nil;
            engine->_output = nil;
            [engine emitStatus:[label stringByAppendingString:
                type == AVAudioPlayerNodeCompletionDataPlayedBack ? @"播放完成" : @"播放中断"]];
        });
    }];
    [_player play];
    [self emitStatus:[@"正在播放" stringByAppendingString:label]];
}

- (void)playToneChannel:(NSInteger)channel freq:(double)freq duration:(double)seconds {
    if (_player || _record.limit) {
        [self emitStatus:@"请等待当前音频测试完成"];
        return;
    }
    AVAudioPCMBuffer *buffer = stereoBuffer((AVAudioFrameCount)(sampleRate * seconds));
    double phase = 0;
    for (AVAudioFrameCount i = 0; i < buffer.frameLength; ++i) {
        double t = (double)i / buffer.frameLength;
        double f = channel == 2 ? 220.0 + 1380.0 * t : freq;
        double envelope = fmin(1.0, fmin(t / 0.04, (1.0 - t) / 0.06));
        float sample = (float)(sin(phase) * 0.28 * envelope);
        phase += 2.0 * M_PI * f / sampleRate;
        buffer.floatChannelData[0][i] = channel == 1 ? 0 : sample;
        buffer.floatChannelData[1][i] = channel == 0 ? 0 : sample;
    }
    [self playBuffer:buffer label:channel == 0 ? @"左声道" : channel == 1 ? @"右声道" : @"双声道扫频"];
}

- (BOOL)isMicRunning {
    return _micAQ != NULL;
}

- (void)startMicMonitor {
    if (_micAQ) return;
    AudioStreamBasicDescription fmt = {
        .mSampleRate = sampleRate, .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
        .mBitsPerChannel = 16, .mChannelsPerFrame = 1, .mBytesPerFrame = 2,
        .mFramesPerPacket = 1, .mBytesPerPacket = 2
    };
    OSStatus os = AudioQueueNewInput(&fmt, micInputCallback, (__bridge void *)self,
                                     CFRunLoopGetMain(), kCFRunLoopCommonModes, 0, &_micAQ);
    if (os != noErr || !_micAQ) {
        _micAQ = NULL;
        [self emitStatus:[NSString stringWithFormat:@"麦克风打开失败，请检查权限 (OSStatus %d)", (int)os]];
        return;
    }
    for (int i = 0; i < 3 && os == noErr; ++i) {
        AudioQueueBufferRef buffer = NULL;
        os = AudioQueueAllocateBuffer(_micAQ, 4800 * sizeof(int16_t), &buffer);
        if (os == noErr) os = AudioQueueEnqueueBuffer(_micAQ, buffer, 0, NULL);
    }
    if (os == noErr) os = AudioQueueStart(_micAQ, NULL);
    if (os != noErr) {
        [self stopMicMonitor];
        [self emitStatus:[NSString stringWithFormat:@"麦克风启动失败 (OSStatus %d)", (int)os]];
        return;
    }
    [self emitStatus:@"麦克风实时电平监测中 (48 kHz 单声道)"];
}

- (void)stopMicMonitor {
    [_recordTimer invalidate];
    _recordTimer = nil;
    diagEndRecording(&_record);
    _recordedPCM = nil;
    if (!_micAQ) return;
    AudioQueueRef queue = _micAQ;
    _micAQ = NULL;  // Stop can return pending buffers to the callback.
    AudioQueueStop(queue, true);
    OSStatus os = AudioQueueDispose(queue, true);
    if (_onMicLevel) _onMicLevel(-96, -96, NO);
    [self emitStatus:os == noErr ? @"麦克风监测已停止" : @"麦克风关闭失败，请退出应用"];
}

- (void)handleMicBuffer:(AudioQueueBufferRef)buffer queue:(AudioQueueRef)queue {
    if (queue != _micAQ) return;
    const int16_t *samples = buffer->mAudioData;
    size_t n = buffer->mAudioDataByteSize / sizeof(int16_t);
    size_t bytes = diagRecordBytes(&_record, buffer->mAudioDataByteSize);
    if (bytes) [_recordedPCM appendBytes:samples length:bytes];
    if (_onMicLevel && n) {
        double sumSq = 0, peak = 0;
        for (size_t i = 0; i < n; ++i) {
            double value = samples[i] / 32768.0;
            peak = fmax(peak, fabs(value));
            sumSq += value * value;
        }
        double rms = sqrt(sumSq / n);
        _onMicLevel(rms ? 20 * log10(rms) : -96, peak ? 20 * log10(peak) : -96, _record.limit != 0);
    }
    if (queue == _micAQ && AudioQueueEnqueueBuffer(queue, buffer, 0, NULL) != noErr) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (queue != self->_micAQ) return;
            [self stopMicMonitor];
            [self emitStatus:@"麦克风输入缓冲区出错，测试已停止"];
        });
    }
}

- (void)finishRecording {
    NSData *data = _recordedPCM;
    _recordedPCM = nil;
    _recordTimer = nil;
    BOOL partial = _record.captured < _record.limit;
    if (diagEndRecording(&_record)) [self stopMicMonitor];
    else if (_onMicLevel) _onMicLevel(-96, -96, NO);
    if (!data.length) {
        [self emitStatus:@"未收到麦克风样本，跳过回放"];
        return;
    }
    AVAudioPCMBuffer *buffer = stereoBuffer((AVAudioFrameCount)(data.length / sizeof(int16_t)));
    const int16_t *samples = data.bytes;
    for (AVAudioFrameCount i = 0; i < buffer.frameLength; ++i) {
        buffer.floatChannelData[0][i] = buffer.floatChannelData[1][i] = samples[i] / 32768.0f;
    }
    [self playBuffer:buffer label:partial ? @"录音（部分样本）" : @"录音"];
}

- (void)recordAndPlaybackSeconds:(double)seconds {
    if (_player || !diagBeginRecording(&_record, (size_t)(sampleRate * seconds), self.isMicRunning)) {
        [self emitStatus:@"请等待当前音频测试完成"];
        return;
    }
    [self startMicMonitor];
    if (!_micAQ) {
        diagEndRecording(&_record);
        return;
    }
    _recordedPCM = [NSMutableData dataWithCapacity:_record.limit * sizeof(int16_t)];
    // A silent or stalled input must still close when the requested duration ends.
    __weak typeof(self) weakSelf = self;
    _recordTimer = [NSTimer timerWithTimeInterval:seconds repeats:NO block:^(NSTimer *timer) {
        typeof(self) engine = weakSelf;
        if (engine && timer == engine->_recordTimer) [engine finishRecording];
    }];
    [[NSRunLoop mainRunLoop] addTimer:_recordTimer forMode:NSRunLoopCommonModes];
    [self emitStatus:[NSString stringWithFormat:@"正在录音 %.0f 秒，请对着平板说话", seconds]];
}

@end

#pragma mark - DiagCore Implementation

@implementation DiagCore

+ (NSString *)deviceDisplayName {
    return @"Xiaomi Pad 8 Pro";
}

+ (DiagItem *)probeSensors {
    DiagItem *item = [DiagItem new];
    item.key = @"sensors";
    item.title = @"传感器 (光线 / 加速度计方向 / 霍尔)";
    NSMutableString *det = [NSMutableString string];
    NSMutableDictionary *m = [NSMutableDictionary dictionary];

    io_service_t sns = findService("Sm8750Sensors");
    NSDictionary *sp = copyServiceProps(sns);
    if (sns != IO_OBJECT_NULL) IOObjectRelease(sns);

    int64_t lux = -1, seq = 0, level = 0, validSamples = 0;
    BOOL lightValid = NO;
    propInt64(sp, @"sm8750-sensors", &level);
    BOOL hasLux = propInt64(sp, @"sm8750-sensors-lux", &lux);
    propBool(sp, @"sm8750-sensors-light-valid", &lightValid);
    lightValid = lightValid && hasLux && lux >= 0;
    propInt64(sp, @"sm8750-sensors-seq", &seq);
    propInt64(sp, @"sm8750-sensors-light-valid-samples", &validSamples);
    NSString *edge = propStr(sp, @"sm8750-sensors-edge") ?: @"unknown";
    NSString *dsp = propStr(sp, @"sm8750-sensors-dsp");
    NSString *guard = propStr(sp, @"sm8750-sensors-guard");
    NSString *pack = propStr(sp, @"sm8750-sensors-pack");
    NSString *streams = propStr(sp, @"sm8750-sensors-streams");

    [det appendString:@"[Sm8750Sensors (SSC / ALS / Accel)]\n"];
    if (sp.count > 0) {
        appendKV(det, @"Level", [NSString stringWithFormat:@"%lld", level]);
        appendKV(det, @"Ambient Light (Lux)", hasLux ? [NSString stringWithFormat:@"%lld lux (%@)", lux, lightValid ? @"有效" : @"未就绪"] : @"未上报");
        appendKV(det, @"Light Valid Samples", [NSString stringWithFormat:@"%lld", validSamples]);
        appendKV(det, @"Orientation Edge", edge);
        appendKV(det, @"Event Seq", [NSString stringWithFormat:@"%lld", seq]);
        appendKV(det, @"DSP State", dsp);
        appendKV(det, @"Guard State", guard);
        appendKV(det, @"Sensor Pack", pack);
        appendKV(det, @"Streams", streams);
        if (lightValid) m[@"lux"] = @(lux);
        m[@"lightValid"] = @(lightValid);
        m[@"edge"] = edge;
        m[@"seq"] = @(seq);
    } else {
        [det appendString:@"  Sm8750Sensors IOKit 服务未发现\n"];
    }

    // Hall sensors from Keyboard + PenCharger
    io_service_t kbd = findService("PianoKeyboard");
    NSDictionary *kp = copyServiceProps(kbd);
    if (kbd != IO_OBJECT_NULL) IOObjectRelease(kbd);

    io_service_t pen = findService("PianoPenCharger");
    NSDictionary *pp = copyServiceProps(pen);
    if (pen != IO_OBJECT_NULL) IOObjectRelease(pen);

    [det appendString:@"\n[Hall & Magnetic Sensors]\n"];
    if (kp.count > 0) {
        appendKV(det, @"Cover Driver", @"PianoKeyboard");
        appendKV(det, @"Lid Hall GPIO", propStr(kp, @"piano-keyboard-hall"));
        appendKV(det, @"Keyboard Attached", propStr(kp, @"piano-keyboard-attached"));
    }
    if (pp.count > 0) {
        appendKV(det, @"Pen Charger", @"SC96231（启动时只读探测）");
        NSDictionary *probe = pp[@"PenChargerProbe"];
        if ([probe isKindOfClass:NSDictionary.class]) {
            for (NSString *k in @[@"HallMask", @"KeyboardMask", @"Docked", @"Misplaced", @"PenSOC"])
                appendKV(det, k, propStr(probe, k));
        }
    } else {
        appendKV(det, @"Pen Charger", @"未发现或只读模式");
    }

    if (lightValid) {
        item.status = DiagStatusOK;
        item.summary = [NSString stringWithFormat:@"光照 %lld lux · 方向 %@ · 样本 #%lld", lux, edge, seq];
    } else if (sp.count > 0) {
        item.status = DiagStatusWarn;
        item.summary = [NSString stringWithFormat:@"暂未收到有效光照值 · 方向 %@", edge];
    } else {
        item.status = DiagStatusUnavailable;
        item.summary = @"Sm8750Sensors 未加载";
    }
    item.details = det;
    item.metrics = m;
    return item;
}

+ (DiagItem *)probeTouch {
    DiagItem *item = [DiagItem new];
    item.key = @"touch";
    item.title = @"触控与手势";
    io_service_t svc = findService("PianoTouch");
    NSDictionary *p = copyServiceProps(svc);
    if (svc != IO_OBJECT_NULL) IOObjectRelease(svc);

    NSMutableString *det = [NSMutableString string];
    if (p.count > 0) {
        int64_t lvl = 0, stg = 0, frames = 0;
        propInt64(p, @"piano-touch", &lvl);
        propInt64(p, @"piano-touch-stage", &stg);
        propInt64(p, @"piano-touch-frames", &frames);
        int32_t stage = diagInputStage(stg);
        appendKV(det, @"Driver Class", @"PianoTouch");
        appendKV(det, @"Level", @(lvl).stringValue);
        appendKV(det, @"Stage", @(stage).stringValue);
        appendKV(det, @"Good Frames", @(frames).stringValue);
        DiagInputState state = diagTouchState(lvl, stage, frames);
        if (state == DiagInputReady) {
            item.status = DiagStatusOK;
            item.summary = [NSString stringWithFormat:@"已收到 %lld 个校验通过的帧 · 请在画布测试触控", frames];
        } else if (state == DiagInputFailed) {
            item.status = DiagStatusFail;
            item.summary = [NSString stringWithFormat:@"触控初始化失败 · 阶段 %d", stage];
        } else {
            item.status = DiagStatusWarn;
            item.summary = lvl >= 2 && stage == 7 ? @"请轻触屏幕，等待首个有效帧" : @"触控驱动已注册，尚未确认输入就绪";
        }
        item.metrics = @{@"driver": @"PianoTouch", @"level": @(lvl), @"stage": @(stage), @"frames": @(frames)};
    } else {
        [det appendString:@"  未发现 PianoTouch IOKit 服务\n"];
        item.status = DiagStatusUnavailable;
        item.summary = @"未检测到触控驱动";
    }
    item.details = det;
    return item;
}

+ (DiagItem *)probeKeyboardAndButtons {
    DiagItem *item = [DiagItem new];
    item.key = @"keyboard";
    item.title = @"键盘盖、触控板与按键";
    NSMutableString *det = [NSMutableString string];

    io_service_t kbd = findService("PianoKeyboard");
    NSDictionary *kp = copyServiceProps(kbd);
    const unsigned depth = trackpadDepth(kbd, 0);
    if (kbd != IO_OBJECT_NULL) IOObjectRelease(kbd);

    io_service_t btn = findService("PianoButtons");
    NSDictionary *bp = copyServiceProps(btn);
    if (btn != IO_OBJECT_NULL) IOObjectRelease(btn);

    [det appendString:@"[Keyboard Cover]\n"];
    DiagInputState cover = DiagInputPending, buttons = DiagInputPending;
    NSString *coverText = @"未检测到键盘盖驱动", *buttonText = @"未检测到实体按键驱动";
    if (kp.count > 0) {
        int64_t attached = -1, level = 0, raw = 0;
        propInt64(kp, @"piano-keyboard-attached", &attached);
        propInt64(kp, @"piano-keyboard", &level);
        propInt64(kp, @"piano-keyboard-stage", &raw);
        int32_t stage = diagInputStage(raw);
        NSString *link = propStr(kp, @"piano-keyboard-link");
        unsigned devices = 0;
        io_iterator_t iter = IO_OBJECT_NULL;
        if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("PianoKeyboardHID"), &iter) == KERN_SUCCESS) {
            io_service_t service;
            while ((service = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
                ++devices;
                IOObjectRelease(service);
            }
            IOObjectRelease(iter);
        }
        cover = diagCoverState(level, stage, devices, attached, link.UTF8String);
        switch (cover) {
            case DiagInputReady: coverText = @"键盘盖已连接"; break;
            case DiagInputDetached: coverText = @"键盘盖尚未连接"; break;
            case DiagInputPending: coverText = @"键盘盖输入尚未确认"; break;
            case DiagInputFailed:
                coverText = stage < 0 ? [NSString stringWithFormat:@"键盘盖初始化失败（%d）", stage] : @"键盘盖通信失败";
                break;
        }
        appendKV(det, @"Driver", @"PianoKeyboard");
        appendKV(det, @"Link State", link ?: @"unknown");
        appendKV(det, @"HID devices", @(devices).stringValue);
        appendKV(det, @"Hall Sensor", propStr(kp, @"piano-keyboard-hall"));
        appendKV(det, @"Stage", @(stage).stringValue);
        appendKV(det, @"State Changes", propStr(kp, @"piano-keyboard-changes"));
    }
    appendKV(det, @"Status", coverText);

    int64_t requested = -1, sample = -1, attempts = -1, errors = -1;
    propInt64(kp, @"piano-keyboard-mt", &requested);
    if (cover == DiagInputReady) propInt64(kp, @"piano-keyboard-mt-sample", &sample);
    propInt64(kp, @"piano-keyboard-mt-attempts", &attempts);
    propInt64(kp, @"piano-keyboard-mt-errors", &errors);
    [det appendString:@"\n[键盘盖触控板]\n"];
    appendKV(det, @"MT requested", requested < 0 ? @"未知" : requested ? @"开启" : @"关闭，使用普通指针和滚轮");
    appendKV(det, @"PianoKeyboardMT", depth >= 1 ? @"已发布" : @"未观察到");
    appendKV(det, @"Trackpad driver", depth == 3 ? @"AppleMultitouchTrackpadHIDEventDriver" : @"未观察到匹配");
    appendKV(det, @"Last touch", sample < 0 ? @"暂无协商采样" : sample ? @"已观察到主机协商" : @"未观察到主机协商");
    appendKV(det, @"MT attempts / errors", attempts >= 0 && errors >= 0 ?
             [NSString stringWithFormat:@"%lld / %lld（开机累计，手势结束时更新）", attempts, errors] : @"暂无完整帧统计");
    [det appendString:@"  协商和上报次数只反映驱动状态。请在「触控与手势」画布验证滚动和缩放。\n"];
    NSMutableDictionary *mt = [@{@"mtEndpointSeen": @(depth >= 1), @"trackpadDriverSeen": @(depth == 3)} mutableCopy];
    if (requested >= 0) mt[@"mtRequested"] = @(requested);
    if (sample >= 0) mt[@"mtHostAtLastTouch"] = @(sample);
    if (attempts >= 0) mt[@"mtFrameAttempts"] = @(attempts);
    if (errors >= 0) mt[@"mtFrameErrors"] = @(errors);
    item.metrics = mt;

    [det appendString:@"\n[Physical Buttons]\n"];
    if (bp.count > 0) {
        int64_t raw = 0;
        propInt64(bp, @"piano-buttons-stage", &raw);
        int32_t stage = diagInputStage(raw);
        buttons = diagButtonState(stage);
        buttonText = buttons == DiagInputReady ? @"实体按键驱动就绪" :
                     buttons == DiagInputFailed ? @"实体按键初始化失败" : @"实体按键输入尚未确认";
        appendKV(det, @"Level", propStr(bp, @"piano-buttons"));
        appendKV(det, @"Stage", @(stage).stringValue);
    }
    appendKV(det, @"Status", buttonText);

    if (buttons == DiagInputFailed || cover == DiagInputFailed) item.status = DiagStatusFail;
    else if (diagCheckTrackpad(cover, requested, depth == 3, sample, errors)) {
        item.status = DiagStatusWarn;
        coverText = @"键盘盖已连接 · 请查看触控板详情";
    }
    else if (buttons == DiagInputReady && (cover == DiagInputReady || cover == DiagInputDetached)) item.status = DiagStatusOK;
    else item.status = kp.count || bp.count ? DiagStatusWarn : DiagStatusUnavailable;
    item.summary = [NSString stringWithFormat:@"%@ · %@", buttonText, coverText];
    item.details = det;
    return item;
}

+ (DiagItem *)probeDisplayAndBacklight {
    DiagItem *item = [DiagItem new];
    item.key = @"display";
    item.title = @"显示、DPU 与双背光 (NT36532 + 2×KTZ8866)";
    NSMutableString *det = [NSMutableString string];

    CGDirectDisplayID mainDisp = CGMainDisplayID();
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(mainDisp);
    size_t pw = mode ? CGDisplayModeGetPixelWidth(mode) : CGDisplayPixelsWide(mainDisp);
    size_t ph = mode ? CGDisplayModeGetPixelHeight(mode) : CGDisplayPixelsHigh(mainDisp);
    size_t lw = mode ? CGDisplayModeGetWidth(mode) : pw;
    size_t lh = mode ? CGDisplayModeGetHeight(mode) : ph;
    double hz = mode ? CGDisplayModeGetRefreshRate(mode) : 0.0;
    if (mode) CGDisplayModeRelease(mode);

    [det appendString:@"[CoreGraphics Display]\n"];
    appendKV(det, @"Physical Pixels", [NSString stringWithFormat:@"%zu x %zu", pw, ph]);
    appendKV(det, @"Logical Points", [NSString stringWithFormat:@"%zu x %zu", lw, lh]);
    appendKV(det, @"Refresh Rate", hz > 0.1 ? [NSString stringWithFormat:@"%.1f Hz", hz] : @"Panel Native");

    io_service_t dpu = findService("Sm8750Dpu");
    NSDictionary *dp = copyServiceProps(dpu);
    if (dpu != IO_OBJECT_NULL) IOObjectRelease(dpu);

    io_service_t bl = findService("PianoBacklight");
    NSDictionary *blp = copyServiceProps(bl);
    if (bl != IO_OBJECT_NULL) IOObjectRelease(bl);

    [det appendString:@"\n[Sm8750Dpu]\n"];
    if (dp.count > 0) {
        for (NSString *k in [[dp allKeys] sortedArrayUsingSelector:@selector(compare:)]) {
            if ([k hasPrefix:@"sm8750-dpu"] || [k containsString:@"panel"] || [k containsString:@"refresh"] || [k containsString:@"mode"]) {
                appendKV(det, k, propStr(dp, k));
            }
        }
    } else {
        [det appendString:@"  Sm8750Dpu 未运行 (可能使用 GOP 帧缓冲)\n"];
    }

    int64_t c0 = -1, c1 = -1, errs = 0;
    [det appendString:@"\n[Dual KTZ8866]\n"];
    if (blp.count > 0) {
        propInt64(blp, @"piano-primary-code", &c0);
        propInt64(blp, @"piano-secondary-code", &c1);
        propInt64(blp, @"piano-backlight-errors", &errs);
        appendKV(det, @"Primary Code", [NSString stringWithFormat:@"%lld (sinks %@)", c0, propStr(blp, @"piano-primary-sinks") ?: @"-"]);
        appendKV(det, @"Secondary Code", [NSString stringWithFormat:@"%lld (sinks %@)", c1, propStr(blp, @"piano-secondary-sinks") ?: @"-"]);
        appendKV(det, @"I2C Errors", [NSString stringWithFormat:@"%lld", errs]);
    } else {
        [det appendString:@"  背光驱动未发现\n"];
    }

    item.status = (pw > 0 && c0 >= 0 && c1 >= 0 && errs == 0) ? DiagStatusOK : DiagStatusWarn;
    item.summary = [NSString stringWithFormat:@"%zux%zu (逻辑 %zux%zu) · 背光 %@", pw, ph, lw, lh,
                    c0 >= 0 && c1 >= 0 ? [NSString stringWithFormat:@"%lld/%lld", c0, c1] : @"未上报"];
    item.details = det;
    item.metrics = @{@"width": @(pw), @"height": @(ph), @"bl0": @(c0), @"bl1": @(c1)};
    return item;
}

+ (DiagItem *)probeGpuAndVideo {
    DiagItem *item = [DiagItem new];
    item.key = @"gpu";
    item.title = @"GPU 与视频硬解 (Adreno 830 / Iris VPU)";
    NSMutableString *det = [NSMutableString string];

    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    [det appendString:@"[Metal Device]\n"];
    if (dev) {
        appendKV(det, @"Name", dev.name);
        appendKV(det, @"Unified Memory", dev.hasUnifiedMemory ? @"Yes" : @"No");
        appendKV(det, @"Max Working Set", [NSString stringWithFormat:@"%.0f MiB", (double)dev.recommendedMaxWorkingSetSize / (1024.0 * 1024.0)]);
        appendKV(det, @"Max Buffer Length", [NSString stringWithFormat:@"%.0f MiB", (double)dev.maxBufferLength / (1024.0 * 1024.0)]);
    } else {
        [det appendString:@"  MTLCreateSystemDefaultDevice() 返回 nil\n"];
    }

    io_service_t accelerator = findService("AGXAccelerator");
    NSDictionary *accel = copyServiceProps(accelerator);
    if (accelerator != IO_OBJECT_NULL) IOObjectRelease(accelerator);
    if ([accel[@"MetalPluginName"] isKindOfClass:NSString.class])
        appendKV(det, @"Metal Plugin", accel[@"MetalPluginName"]);
    if ([accel[@"MetalPluginClassName"] isKindOfClass:NSString.class])
        appendKV(det, @"Metal Plugin Class", accel[@"MetalPluginClassName"]);

    io_service_t gpu = findService("Sm8750Gpu");
    NSDictionary *gp = copyServiceProps(gpu);
    if (gpu != IO_OBJECT_NULL) IOObjectRelease(gpu);

    io_service_t vid = findService("Sm8750Video");
    NSDictionary *vp = copyServiceProps(vid);
    if (vid != IO_OBJECT_NULL) IOObjectRelease(vid);

    io_service_t vt = findService("AppleVideoToolboxParavirtualizationDriver");
    NSDictionary *vtp = copyServiceProps(vt);
    if (vt != IO_OBJECT_NULL) IOObjectRelease(vt);
    BOOL vpuReady = (vp.count > 0 || vtp.count > 0);

    [det appendString:@"\n[Kernel Drivers]\n"];
    appendKV(det, @"Sm8750Gpu", gp.count > 0 ? @"已加载" : @"未发现");
    appendKV(det, @"Sm8750Video (VPU)", vpuReady ? (vtp.count > 0 ? @"已加载 (VideoToolbox)" : @"已加载") : @"未发现");

    item.status = (dev != nil && gp.count > 0) ? DiagStatusOK : (dev != nil ? DiagStatusWarn : DiagStatusFail);
    item.summary = dev ? [NSString stringWithFormat:@"%@ · VPU %@", dev.name, vpuReady ? @"就绪" : @"离线"] : @"Metal 设备不可用";
    item.details = det;
    return item;
}

+ (NSString *)runMetalSelfTest {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) return @"FAIL: 未找到 Metal 设备";
    id<MTLCommandQueue> q = [dev newCommandQueue];
    if (!q) return @"FAIL: 无法创建 MTLCommandQueue";

    const NSUInteger count = 1024 * 1024; // 4 MiB uint32
    const NSUInteger bytes = count * sizeof(uint32_t);
    id<MTLBuffer> src = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> dst = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if (!src || !dst) return @"FAIL: 4 MiB 共享缓冲区分配失败";

    uint32_t *p = (uint32_t *)src.contents;
    for (NSUInteger i = 0; i < count; ++i) p[i] = (uint32_t)(i * 2654435761u ^ 0x5A5A1234u);
    memset(dst.contents, 0, bytes);

    CFAbsoluteTime t0 = CFAbsoluteTimeGetCurrent();
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromBuffer:src sourceOffset:0 toBuffer:dst destinationOffset:0 size:bytes];
    [blit endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    double ms = (CFAbsoluteTimeGetCurrent() - t0) * 1000.0;

    if (cb.status != MTLCommandBufferStatusCompleted) {
        return [NSString stringWithFormat:@"FAIL: CommandBuffer 状态 %ld (%@)", (long)cb.status, cb.error.localizedDescription ?: @"-"];
    }
    const uint32_t *out = (const uint32_t *)dst.contents;
    NSUInteger mismatches = 0;
    for (NSUInteger i = 0; i < count; ++i) {
        if (out[i] != p[i]) { mismatches++; if (mismatches >= 5) break; }
    }
    if (mismatches > 0) {
        return [NSString stringWithFormat:@"FAIL: 4 MiB GPU Blit 校验发现 %lu 处不一致", (unsigned long)mismatches];
    }
    return [NSString stringWithFormat:@"PASS: %@ — 4 MiB GPU Blit 往返校验 100%% 正确，耗时 %.2f ms (%.0f MB/s)",
            dev.name, ms, ms > 0.001 ? (4.0 / (ms / 1000.0)) : 0.0];
}

+ (DiagItem *)probeAudio {
    DiagItem *item = [DiagItem new];
    item.key = @"audio";
    item.title = @"音频：四扬声器与双麦 (ADSP + 4×FS19xx + DMIC)";
    NSMutableString *det = [NSMutableString string];

    AudioObjectPropertyAddress addr = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 dataSize = 0;
    OSStatus os = AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, NULL, &dataSize);
    int outCount = 0, inCount = 0;

    [det appendString:@"[CoreAudio Devices]\n"];
    if (os == noErr && dataSize > 0) {
        UInt32 nDev = dataSize / sizeof(AudioDeviceID);
        AudioDeviceID *devs = (AudioDeviceID *)calloc(nDev, sizeof(AudioDeviceID));
        if (devs && AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &dataSize, devs) == noErr) {
            for (UInt32 i = 0; i < nDev; ++i) {
                AudioObjectPropertyAddress outAddr = { kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeOutput, kAudioObjectPropertyElementMain };
                UInt32 outSz = 0;
                int outCh = 0;
                if (AudioObjectGetPropertyDataSize(devs[i], &outAddr, 0, NULL, &outSz) == noErr && outSz > 0) {
                    AudioBufferList *bl = (AudioBufferList *)malloc(outSz);
                    if (bl && AudioObjectGetPropertyData(devs[i], &outAddr, 0, NULL, &outSz, bl) == noErr) {
                        for (UInt32 b = 0; b < bl->mNumberBuffers; ++b) outCh += (int)bl->mBuffers[b].mNumberChannels;
                    }
                    free(bl);
                }

                AudioObjectPropertyAddress inAddr = { kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeInput, kAudioObjectPropertyElementMain };
                UInt32 inSz = 0;
                int inCh = 0;
                if (AudioObjectGetPropertyDataSize(devs[i], &inAddr, 0, NULL, &inSz) == noErr && inSz > 0) {
                    AudioBufferList *bl = (AudioBufferList *)malloc(inSz);
                    if (bl && AudioObjectGetPropertyData(devs[i], &inAddr, 0, NULL, &inSz, bl) == noErr) {
                        for (UInt32 b = 0; b < bl->mNumberBuffers; ++b) inCh += (int)bl->mBuffers[b].mNumberChannels;
                    }
                    free(bl);
                }

                if (outCh > 0) outCount++;
                if (inCh > 0) inCount++;
                [det appendFormat:@"  #%u (输出 %d ch / 输入 %d ch)\n", (unsigned)i + 1, outCh, inCh];
            }
        }
        free(devs);
    }

    io_service_t adsp = findService("PianoAdsp");
    io_service_t aud = findService("PianoAudio");
    NSDictionary *ap = copyServiceProps(aud);
    if (adsp != IO_OBJECT_NULL) IOObjectRelease(adsp);
    if (aud != IO_OBJECT_NULL) IOObjectRelease(aud);
    [det appendString:@"\n[Kernel Audio]\n"];
    appendKV(det, @"ADSP", adsp != IO_OBJECT_NULL ? @"在线" : @"未发现");
    appendKV(det, @"Audio", ap.count > 0 ? @"在线" : @"未发现");
    appendKV(det, @"Capture Phase", propStr(ap, @"CaptureHardwarePhase"));

    item.status = (outCount > 0 && inCount > 0) ? DiagStatusOK : (outCount > 0 ? DiagStatusWarn : DiagStatusFail);
    item.summary = [NSString stringWithFormat:@"输出设备 %d · 输入设备 %d", outCount, inCount];
    item.details = det;
    return item;
}

static BOOL hasIPv4(NSString *ifName) {
    struct ifaddrs *addrs = NULL;
    if (getifaddrs(&addrs) != 0) return NO;
    BOOL assigned = NO;
    for (struct ifaddrs *p = addrs; p; p = p->ifa_next) {
        if (p->ifa_addr && p->ifa_name && p->ifa_addr->sa_family == AF_INET &&
            strcmp(p->ifa_name, ifName.UTF8String) == 0) {
            assigned = YES;
            break;
        }
    }
    freeifaddrs(addrs);
    return assigned;
}

+ (DiagItem *)probeWifi {
    DiagItem *item = [DiagItem new];
    item.key = @"wifi";
    item.title = @"Wi-Fi (WCN7860 PCIe0)";
    NSMutableString *det = [NSMutableString string];

    CWInterface *iface = [[CWWiFiClient sharedWiFiClient] interface];
    if (iface) {
        BOOL pwr = iface.powerOn;
        NSString *ifName = iface.interfaceName ?: @"en0";
        BOOL assigned = hasIPv4(ifName);
        appendKV(det, @"Interface", ifName);
        appendKV(det, @"Power", pwr ? @"ON" : @"OFF");
        appendKV(det, @"RSSI / Noise", [NSString stringWithFormat:@"%ld dBm / %ld dBm", (long)iface.rssiValue, (long)iface.noiseMeasurement]);
        appendKV(det, @"Link Rate", [NSString stringWithFormat:@"%.0f Mbps", iface.transmitRate]);
        appendKV(det, @"Channel", iface.wlanChannel ? [NSString stringWithFormat:@"ch %ld", (long)iface.wlanChannel.channelNumber] : @"-");
        appendKV(det, @"IPv4", assigned ? @"已分配" : @"未分配");

        if (pwr && (assigned || iface.rssiValue != 0)) {
            item.status = DiagStatusOK;
            item.summary = [NSString stringWithFormat:@"%@ 已连 (%ld dBm · %.0f Mbps)", ifName, (long)iface.rssiValue, iface.transmitRate];
        } else if (pwr) {
            item.status = DiagStatusWarn;
            item.summary = [NSString stringWithFormat:@"%@ 已开启（未连接网络）", ifName];
        } else {
            item.status = DiagStatusWarn;
            item.summary = [NSString stringWithFormat:@"%@ 电源关闭", ifName];
        }
    } else {
        [det appendString:@"  CoreWLAN 未找到 Wi-Fi 接口\n"];
        item.status = DiagStatusFail;
        item.summary = @"未检测到 Wi-Fi 接口";
    }
    item.details = det;
    return item;
}

+ (NSString *)scanWifiNetworks {
    CWInterface *iface = [[CWWiFiClient sharedWiFiClient] interface];
    if (!iface) return @"未找到 Wi-Fi 接口";
    NSError *err = nil;
    NSSet<CWNetwork *> *nets = [iface scanForNetworksWithName:nil error:&err];
    if (err) return [NSString stringWithFormat:@"扫描失败: %@", err.localizedDescription];
    NSArray<CWNetwork *> *sorted = [[nets allObjects] sortedArrayUsingComparator:^NSComparisonResult(CWNetwork *a, CWNetwork *b) {
        if (a.rssiValue == b.rssiValue) return NSOrderedSame;
        return a.rssiValue > b.rssiValue ? NSOrderedAscending : NSOrderedDescending;
    }];
    NSMutableString *out = [NSMutableString stringWithFormat:@"共扫描到 %lu 个 Wi-Fi 热点:\n", (unsigned long)sorted.count];
    NSUInteger shown = 0;
    for (CWNetwork *n in sorted) {
        NSString *ssid = n.ssid.length > 0 ? n.ssid : @"<隐藏/隐私>";
        NSInteger ch = n.wlanChannel ? n.wlanChannel.channelNumber : 0;
        [out appendFormat:@"  %3ld dBm  ch %-3ld  %@\n", (long)n.rssiValue, (long)ch, ssid];
        if (++shown >= 20) break;
    }
    return out;
}

+ (DiagItem *)probeBluetooth {
    DiagItem *item = [DiagItem new];
    item.key = @"bluetooth";
    item.title = @"蓝牙 (WCN7860 UART14 H4)";
    NSMutableString *det = [NSMutableString string];

    // Sm8750Bluetooth::publishRadio registers a plain IOService named "bluetooth".
    io_service_t radio = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("bluetooth"));
    NSDictionary *props = copyServiceProps(radio);
    if (radio) IOObjectRelease(radio);
    BOOL published = [props[@"transport-speed"] isKindOfClass:NSData.class] &&
                     [props[@"local-mac-address"] isKindOfClass:NSData.class] &&
                     [props[@"local-mac-address"] length] == 6;
    appendKV(det, @"H4 radio", published ? @"已注册" : @"未读取到传输属性");
    IOBluetoothHostController *ctrl = [IOBluetoothHostController defaultController];
    BOOL on = ctrl && ctrl.powerState == kBluetoothHCIPowerStateON;
    id host = driverProperty(CFSTR("sm8750-bt-host-ready"));
    bool ready = false;
    BOOL known = cfReadBool((__bridge CFTypeRef)host, &ready);
    id raw = driverProperty(CFSTR("sm8750-bt-state"));
    NSString *state = [raw isKindOfClass:NSString.class] ? raw : nil;
    io_service_t hci = findService("IOBluetoothHCIController");
    BOOL stack = serviceProperty("IOResources", CFSTR("Sm8750BluetoothStack")) != nil;
    BOOL failed = [state hasPrefix:@"FAILED"];
    BOOL h4 = !failed && diagH4(known ? (int)ready : -1, stack, hci != IO_OBJECT_NULL);
    appendKV(det, @"HCI", hci ? @"已注册" : @"未发现");
    if (hci) IOObjectRelease(hci);
    appendKV(det, @"H4 主机", h4 ? @"就绪" : known ? @"未就绪" : @"未知");
    appendKV(det, @"Sm8750Bluetooth", state);
    appendKV(det, @"IOBluetooth", on ? @"ON" : @"未确认开启");
    if (failed) {
        item.status = DiagStatusWarn;
        item.summary = @"H4 控制器初始化失败";
    } else if (on || h4) {
        item.status = DiagStatusOK;
        item.summary = on ? @"蓝牙已开启" : @"H4 控制器就绪 · 开关状态未确认";
    } else item.summary = published ? @"H4 服务已注册 · 控制器状态未确认" : @"无法确认蓝牙控制器状态";
    appendKV(det, @"检测依据", @"服务注册和系统电源状态，连接能力需另行验证");
    item.details = det;
    return item;
}

+ (DiagItem *)probePowerAndThermal {
    io_service_t bat = findService("AppleSmartBattery");
    NSDictionary *bp = copyServiceProps(bat);
    if (bat != IO_OBJECT_NULL) IOObjectRelease(bat);

    io_service_t power = findService("PianoPower");
    NSDictionary *gauges = copyServiceProps(power);
    if (power != IO_OBJECT_NULL) IOObjectRelease(power);

    io_service_t th = findService("Sm8750Thermal");
    NSDictionary *tp = copyServiceProps(th);
    if (th != IO_OBJECT_NULL) IOObjectRelease(th);

    io_service_t pump = findService("PianoPump");
    NSDictionary *pp = copyServiceProps(pump);
    if (pump != IO_OBJECT_NULL) IOObjectRelease(pump);

    return [self powerReportWithBattery:bp gauges:gauges thermal:tp pump:pp];
}

+ (DiagItem *)powerReportWithBattery:(NSDictionary *)bp gauges:(NSDictionary *)gauges
                             thermal:(NSDictionary *)tp pump:(NSDictionary *)pp {
    DiagItem *item = [DiagItem new];
    item.key = @"power";
    item.title = @"电源、双电池与温控 (2×BQ27Z561 / SC8541 / Thermal)";
    NSMutableString *det = [NSMutableString string];

    CFTypeRef telemetry = (__bridge CFTypeRef)bp[@"PowerTelemetryData"];
    PianoPowerSample power = status_read_power(telemetry);
    StatusPowerTelemetry t = power.telemetry;
    StatusPowerDisplay display = status_power_display(power.online, t);
    NSMutableDictionary *metrics = [NSMutableDictionary dictionary];
    NSString *input = !power.sourceKnown ? @"电源待确认" : power.online ? @"未测" : @"未连接";
    if (power.sourceKnown) metrics[@"external"] = @(power.online);
    if (display.source == StatusPowerInput) {
        input = [NSString stringWithFormat:@"%.2f W", display.watts];
        metrics[@"inputMw"] = @(t.inputMw);
        if (power.systemVoltageInMv && power.systemCurrentInMa) {
            input = [input stringByAppendingFormat:@" (%.3f V × %.3f A)",
                     power.systemVoltageInMv / 1000.0, power.systemCurrentInMa / 1000.0];
            metrics[@"inputMv"] = @(power.systemVoltageInMv);
            metrics[@"inputMa"] = @(power.systemCurrentInMa);
        }
    }
    [det appendString:@"[Battery (AppleSmartBattery)]\n"];
    appendKV(det, @"USB 输入", input);
    if (display.source == StatusPowerInput) {
        // Keep the legacy JSON key. On OS4 this is an aggregate across voters.
        CFDictionaryRef sample = (CFDictionaryRef)telemetry;
        int64_t limit, raw, mode, rdo;
        if (cfReadInt64(sample, CFSTR("InputLimitRequestMa"), &limit) && limit >= 0 && limit <= INT32_MAX) {
            appendKV(det, @"固件输入限流（ICL）", [NSString stringWithFormat:@"%lld mA", limit]);
            metrics[@"inputLimitRequestMa"] = @(limit);
        }
        if (cfReadInt64(sample, CFSTR("AICLStatusRaw"), &raw) && raw >= 0 && raw <= UINT32_MAX) {
            appendKV(det, @"自动限流状态（AICL 原始值）", [NSString stringWithFormat:@"0x%08X", (uint32_t)raw]);
            metrics[@"aiclStatusRaw"] = @(raw);
        }
        if (cfReadInt64(sample, CFSTR("USBPowerOperationMode"), &mode) && mode >= 0 && mode <= 7) {
            appendKV(det, @"USB 供电模式", mode == 3 ? @"PD (3)" : [NSString stringWithFormat:@"%lld", mode]);
            metrics[@"usbPowerOperationMode"] = @(mode);
            if (mode == 3 && cfReadInt64(sample, CFSTR("ActiveRDO"), &rdo) && rdo > 0 && rdo <= UINT32_MAX) {
                appendKV(det, @"PD 请求对象（RDO）", [NSString stringWithFormat:@"0x%08X", (uint32_t)rdo]);
                metrics[@"activeRdo"] = @(rdo);
            }
        }
    }
    if (t.contractKnown) {
        appendKV(det, @"协商档位", [NSString stringWithFormat:@"%.2f V / %.3f A",
                 t.contractMv / 1000.0, t.contractMa / 1000.0]);
        metrics[@"contractMv"] = @(t.contractMv);
        metrics[@"contractMa"] = @(t.contractMa);
    }
    if (display.showLoad) {
        appendKV(det, @"整机估算（含损耗）", [NSString stringWithFormat:@"%.2f W", t.loadMw / 1000.0]);
        metrics[@"estimatedLoadMw"] = @(t.loadMw);
    }

    int64_t cap = -1, volt = 0, curr = 0, temp = 0, cycles = 0;
    NSString *net = @"未测";
    if (t.batteryKnown) {
        net = [NSString stringWithFormat:@"%+.2f W", t.batteryMw / 1000.0];
        metrics[@"batteryNetMw"] = @(t.batteryMw);
        appendKV(det, @"电池净功率", [net stringByAppendingString:@"（正值充入，负值放出）"]);
        NSString *state = !power.sourceKnown ? @"电源待确认" : !power.online ? @"电池供电" :
                          power.fullyCharged ? @"已充满" : power.charging ? @"充电中" : @"已接电源";
        appendKV(det, @"供电状态", state);
        if (propInt64(bp, @"CurrentCapacity", &cap))
            appendKV(det, @"State of Charge", [NSString stringWithFormat:@"%lld%%", cap]);
        if (propInt64(bp, @"Voltage", &volt) && propInt64(bp, @"InstantAmperage", &curr))
            appendKV(det, @"电池电压 / 电流", [NSString stringWithFormat:@"%.3f V / %d mA", volt / 1000.0, (int32_t)curr]);
        if (propInt64(bp, @"Temperature", &temp))
            appendKV(det, @"Battery Temp", [NSString stringWithFormat:@"%.1f °C", (int32_t)temp / 100.0]);
        if (propInt64(bp, @"CycleCount", &cycles))
            appendKV(det, @"Cycle Count", [NSString stringWithFormat:@"%lld", cycles]);
    } else {
        appendKV(det, @"电池净功率", bp.count ? @"当前采样无效" : @"AppleSmartBattery 未发现");
    }
    BOOL policyWarning = appendChargePolicy(det, metrics, gauges);
    item.metrics = metrics;

    BOOL packsOK = YES;
    for (NSString *key in @[@"GaugePackA", @"GaugePackB"]) {
        NSDictionary *pack = gauges[key];
        BOOL valid = NO;
        if (![pack isKindOfClass:NSDictionary.class] || !propBool(pack, @"Ok", &valid) || !valid) {
            appendKV(det, key, @"暂未读取到有效数据");
            packsOK = NO;
            continue;
        }
        appendKV(det, key, [NSString stringWithFormat:@"%@%% · %@ mV · %@ mA · %.1f °C",
                 pack[@"SOC"], pack[@"VoltageMV"], pack[@"CurrentMA"], [pack[@"TempDeciC"] doubleValue] / 10.0]);
    }

    int64_t cpuDeci = 0, gpuDeci = 0, xoMc = 0, cpuBoardMc = 0, capPct = -1, stage = -1;
    BOOL hasCpu = propInt64(tp, @"hottest-cpu-deci-c", &cpuDeci);
    [det appendString:@"\n[Thermal (Sm8750Thermal)]\n"];
    if (tp.count > 0) {
        BOOL hasGpu = propInt64(tp, @"gpu-temp-deci-c", &gpuDeci);
        BOOL hasXo = propInt64(tp, @"xo-mC", &xoMc);
        // The skin-msm zone reads pm8550_cpu_therm on this board (sm8750-xiaomi-piano.dts).
        BOOL hasCpuBoard = propInt64(tp, @"skin-mC", &cpuBoardMc);
        for (NSString *key in @[@"usb-connector-mC", @"battery-connector-mC"]) {
            int64_t value;
            if (propInt64(tp, key, &value))
                appendKV(det, key, [NSString stringWithFormat:@"%.1f °C", (int32_t)value / 1000.0]);
        }
        if (hasCpu) appendKV(det, @"CPU Hottest", [NSString stringWithFormat:@"%.1f °C", (double)cpuDeci / 10.0]);
        if (hasGpu) appendKV(det, @"GPU Temp", [NSString stringWithFormat:@"%.1f °C", (double)gpuDeci / 10.0]);
        if (hasXo) appendKV(det, @"XO Temp", [NSString stringWithFormat:@"%.1f °C", (double)xoMc / 1000.0]);
        if (hasCpuBoard) appendKV(det, @"CPU Board NTC", [NSString stringWithFormat:@"%.1f °C", (double)cpuBoardMc / 1000.0]);
        if (propInt64(tp, @"thermal-state", &stage))
            appendKV(det, @"系统热压力", [@(stage) stringValue]);
        if (propInt64(tp, @"cpu-speed-limit", &capPct)) appendKV(det, @"CPU Speed Limit", [NSString stringWithFormat:@"%lld%%", capPct]);
        appendKV(det, @"CPU0 / CPU1 Freq", [NSString stringWithFormat:@"%@ / %@ kHz",
                 propStr(tp, @"cpu0-target-khz") ?: @"-", propStr(tp, @"cpu1-target-khz") ?: @"-"]);
    } else {
        [det appendString:@"  Sm8750Thermal 未发现\n"];
    }

    [det appendString:@"\n[Charge Pump (SC8541)]\n"];
    NSDictionary *probe = pp[@"PumpProbe"];
    NSString *pumpState = @"无启动探测结果";
    if ([probe isKindOfClass:NSDictionary.class] && [probe[@"chip"] isEqual:@"sc8541"] &&
        [probe[@"mode"] isEqual:@"read-only-probe"]) {
        NSDictionary *primary = probe[@"primary"];
        BOOL ack, present, enabled, bypass;
        int64_t last;
        if ([primary isKindOfClass:NSDictionary.class] && propBool(primary, @"i2c-ack", &ack) &&
            propBool(primary, @"present", &present)) {
            // Earlier kernels published zero-initialized bits even after a failed read.
            if (!ack) pumpState = @"未读到芯片 ID";
            else if (!present) pumpState = @"芯片 ID 不匹配";
            else if (propInt64(primary, @"last", &last) && last == 0 &&
                     propBool(primary, @"switching", &enabled) && propBool(primary, @"bypass", &bypass))
                pumpState = [NSString stringWithFormat:@"启动时 CHG_EN=%d · EN_BYPASS=%d（非实时）", enabled, bypass];
            else pumpState = @"已识别，寄存器读取不完整";
        }
    }
    appendKV(det, @"SC8541 启动探测", pumpState);

    BOOL inputOK = power.sourceKnown && (!power.online || display.source == StatusPowerInput);
    BOOL low = [bp[@"AtWarnLevel"] isEqual:@YES], critical = [bp[@"AtCriticalLevel"] isEqual:@YES];
    BOOL alarm = diagPowerWarning(low, critical, capPct, stage);
    if (low || critical) appendKV(det, @"电池电量告警", critical ? @"极低" : @"低");
    item.status = (!alarm && packsOK && cap >= 0 && hasCpu && inputOK && !policyWarning) ? DiagStatusOK : DiagStatusWarn;
    NSString *battery = cap >= 0 ? [NSString stringWithFormat:@"电量 %lld%% · 净功率 %@", cap, net] : @"电量未上报";
    NSString *cpu = hasCpu ? [NSString stringWithFormat:@"CPU %.1f°C", cpuDeci / 10.0] : @"CPU 温度未上报";
    item.summary = stage >= 2 ? (stage == 2 ? @"系统热压力严重 (Serious)" : @"系统热压力危急 (Critical)")
                              : [NSString stringWithFormat:@"%@ · %@", battery, cpu];
    item.details = det;
    return item;
}

+ (DiagItem *)probeCamera {
    DiagItem *item = [DiagItem new];
    item.key = @"camera";
    item.title = @"摄像头枚举 (Camera)";
    AVCaptureDeviceDiscoverySession *sess = [AVCaptureDeviceDiscoverySession
        discoverySessionWithDeviceTypes:@[AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternal]
                              mediaType:AVMediaTypeVideo
                               position:AVCaptureDevicePositionUnspecified];
    DiagCameras counts = {0};
    for (AVCaptureDevice *device in sess.devices) {
        BOOL builtIn = [device.deviceType isEqualToString:AVCaptureDeviceTypeBuiltInWideAngleCamera];
        if (builtIn || [device.deviceType isEqualToString:AVCaptureDeviceTypeExternal])
            diagCountCamera(&counts, builtIn, pianoCameraMask(device.uniqueID), [device.uniqueID isEqual:PIANO_PATTERN_ID]);
    }
    unsigned piano = counts.piano, builtIn = counts.otherBuiltIn, external = counts.otherExternal;
    io_service_t camera = findService("Sm8750Camera");
    NSDictionary *props = copyServiceProps(camera);
    if (camera) IOObjectRelease(camera);
    NSString *survey = propStr(props, @"sm8750-camera-survey");
    int64_t loads = -1;
    propInt64(props, @"sm8750-camera-loads", &loads);
    NSMutableDictionary *metrics = diagCameraMetrics(counts);
    if (survey.length) metrics[@"controllerSurvey"] = survey;
    if (loads >= 0) metrics[@"controllerLoads"] = @(loads);
    item.metrics = metrics;

    switch (diagCamera(piano, builtIn > 0, external > 0, survey.UTF8String, loads)) {
        case CameraReadError:
            item.status = DiagStatusWarn;
            item.summary = @"相机寄存器读取不完整";
            break;
        case CameraPair:
        case CameraPartial:
            item.status = piano == 3 ? DiagStatusOK : DiagStatusWarn;
            item.summary = piano == 3 ? @"已枚举前后摄像头 · 未测试取景" : @"仅枚举到一个平板摄像头 · 未测试取景";
            break;
        case CameraBuiltIn:
            item.status = DiagStatusOK;
            item.summary = @"已枚举内置视频设备 · 未测试取景";
            break;
        case CameraExternalOnly:
            item.summary = @"仅发现其他 External 设备 · 来源未确认";
            break;
        case CameraPinsOnly:
            item.summary = @"已读取相机时钟和引脚 · 未检测到视频设备";
            break;
        case CameraUnseen:
            item.summary = @"未检测到视频设备 · 无完整的控制器读数";
            break;
    }
    item.details = [NSString stringWithFormat:
        @"PianoCameraExtension    前置 %@    后置 %@\n"
        @"其他 AVFoundation 设备    内置 %lu    External %lu\n"
        @"控制器检查    %@    寄存器读取次数    %@\n"
        @"本项只枚举视频设备并查看启动检查记录，不拍照。读到引脚状态无法确认传感器型号或画面。",
        piano & 1 ? @"已枚举" : @"未发现", piano & 2 ? @"已枚举" : @"未发现",
        (unsigned long)builtIn, (unsigned long)external, survey ?: @"无记录", loads >= 0 ? [@(loads) stringValue] : @"未知"];
    return item;
}

+ (DiagItem *)probeTorch {
    DiagItem *item = [DiagItem new];
    item.key = @"torch";
    item.title = @"闪光灯 (Torch)";
    io_service_t torch = findService("Sm8750Torch");
    NSDictionary *props = copyServiceProps(torch);
    if (torch) IOObjectRelease(torch);
    int64_t level = 0;
    propInt64(props, @"sm8750-torch", &level);
    NSString *survey = propStr(props, @"sm8750-torch-survey");
    NSString *state = [props[@"sm8750-torch-state"] isKindOfClass:[NSString class]] ? props[@"sm8750-torch-state"] : nil;
    item.metrics = @{@"driverLevel": @(level), @"surveyReported": @(survey.length > 0),
                     @"stateReported": @(state.length > 0), @"lightTested": @NO};
    switch (diagTorch(level, survey.UTF8String, state.UTF8String)) {
        case TorchReadOnly: item.summary = @"已收到只读检查报告 · 未点灯"; break;
        case TorchReady:
            item.status = DiagStatusOK;
            item.summary = @"控制器就绪 · 发光需手动闪光测试";
            break;
        case TorchFault:
            item.status = DiagStatusWarn;
            item.summary = @"闪光灯控制异常或不可写";
            break;
        case TorchNoResult: item.summary = @"驱动已注册 · 暂无完整报告"; break;
        case TorchUnknown: item.summary = @"无可用的闪光灯检查记录"; break;
    }
    item.details = [NSString stringWithFormat:
        @"控制器报告    %@\n驱动状态    %@\n本项只读取记录，未发出点灯指令。报告本身不能证明灯珠能发光。",
        survey ?: @"无记录", state ?: @"未知"];
    return item;
}

+ (DiagItem *)probeStorageAndUsb {
    DiagItem *item = [DiagItem new];
    item.key = @"storage";
    item.title = @"存储与 USB (UFS 4.0 / DWC3 / USB Host)";
    NSMutableString *det = [NSMutableString string];

    struct statvfs vfs = {0};
    double totalGb = 0.0, freeGb = 0.0;
    BOOL volume = statvfs("/", &vfs) == 0;
    if (volume) {
        totalGb = (double)vfs.f_blocks * (double)vfs.f_frsize / 1e9;
        freeGb = (double)vfs.f_bavail * (double)vfs.f_frsize / 1e9;
    }

    io_service_t ufs = findService("NativeUfs");
    id root = serviceProperty("IOResources", CFSTR("NativeUfsRoot"));
    BOOL failed = serviceProperty("NativeRamBlock", CFSTR("DataStoreUnavailable")) != nil;
    BOOL online = diagUfs(ufs != IO_OBJECT_NULL, root ? (int)[root isEqual:@YES] : -1, failed);
    io_service_t dwc3 = findService("Sm8750Dwc3");
    io_service_t usbh = findService("Sm8750UsbHost");
    if (ufs != IO_OBJECT_NULL) IOObjectRelease(ufs);
    if (dwc3 != IO_OBJECT_NULL) IOObjectRelease(dwc3);
    if (usbh != IO_OBJECT_NULL) IOObjectRelease(usbh);

    appendKV(det, @"NativeUfs (UFS 4.0)", online ? @"在线" : @"未确认可用");
    appendKV(det, @"Root Volume", volume ? [NSString stringWithFormat:@"可用 %.1f GB / 总计 %.1f GB", freeGb, totalGb] : @"容量未知");
    appendKV(det, @"Sm8750Dwc3 (Gadget)", dwc3 != IO_OBJECT_NULL ? @"在线" : @"未发现");
    appendKV(det, @"Sm8750UsbHost", usbh != IO_OBJECT_NULL ? @"在线" : @"未发现");

    // Enumerate connected IOUSBHostDevice entries
    io_iterator_t iter = IO_OBJECT_NULL;
    NSMutableArray<NSString *> *usbDevs = [NSMutableArray array];
    BOOL enumerated = IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOUSBHostDevice"), &iter) == KERN_SUCCESS;
    if (enumerated) {
        io_service_t dev;
        while ((dev = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
            NSDictionary *p = copyServiceProps(dev);
            NSString *prod = propStr(p, @"USB Product Name") ?: propStr(p, @"kUSBProductString");
            int64_t vid = 0, pid = 0;
            propInt64(p, @"idVendor", &vid);
            propInt64(p, @"idProduct", &pid);
            if (vid != 0 || prod.length > 0) {
                [usbDevs addObject:[NSString stringWithFormat:@"%04llx:%04llx", vid, pid]];
            }
            IOObjectRelease(dev);
        }
        IOObjectRelease(iter);
    }
    [det appendFormat:@"\n[USB Host Devices (%lu)]\n", (unsigned long)usbDevs.count];
    for (NSString *u in usbDevs) [det appendFormat:@"  %@\n", u];

    item.status = online && volume ? DiagStatusOK : DiagStatusWarn;
    NSString *usb = !enumerated ? @"无法枚举 USB 外设" : usbDevs.count
        ? [NSString stringWithFormat:@"USB 外设 %lu 个", (unsigned long)usbDevs.count] : @"未连接 USB 外设";
    NSString *disk = volume ? [NSString stringWithFormat:@"根卷可用 %.1f GB", freeGb] : @"根卷容量未知";
    item.summary = [NSString stringWithFormat:@"%@ · %@", online ? disk : @"UFS 未确认可用", usb];
    item.details = det;
    return item;
}

+ (NSString *)runStorageBenchmark {
    NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:@"piano-diag-XXXXXX"];
    char *pattern = path.fileSystemRepresentation ? strdup(path.fileSystemRepresentation) : NULL;
    if (!pattern) return @"FAIL: 无法获取临时文件路径";
    double writeSec = 0, readSec = 0;
    const char *error = diagBenchmark(pattern, &writeSec, &readSec);
    free(pattern);
    if (error) return [NSString stringWithFormat:@"FAIL: %s", error];
    return [NSString stringWithFormat:@"PASS: %d MiB 无缓存顺序读写 — 写入 %.1f MiB/s (%.2fs) · 读取 %.1f MiB/s (%.2fs)",
            diagBlocks, diagBlocks / writeSec, writeSec, diagBlocks / readSec, readSec];
}

+ (NSArray<DiagItem *> *)collectAllSnapshots {
    return @[
        [self probeSensors],
        [self probeTouch],
        [self probeKeyboardAndButtons],
        [self probeDisplayAndBacklight],
        [self probeGpuAndVideo],
        [self probeAudio],
        [self probeWifi],
        [self probeBluetooth],
        [self probePowerAndThermal],
        [self probeCamera],
        [self probeTorch],
        [self probeStorageAndUsb],
    ];
}

+ (NSString *)formatTextReport:(NSArray<DiagItem *> *)items {
    NSMutableString *s = [NSMutableString string];
    [s appendFormat:@"# %@ — Hardware & Sensor Diagnostics Report\n", [self deviceDisplayName]];
    [s appendFormat:@"Generated: %@\n\n", [NSDate date]];
    for (DiagItem *it in items) {
        [s appendFormat:@"== [%@] %@ ==\n%@\n%@\n", statusLabel(it.status), it.title, it.summary, it.details];
    }
    return s;
}

+ (NSDictionary<NSString *, id> *)formatJsonReport:(NSArray<DiagItem *> *)items {
    NSMutableArray *arr = [NSMutableArray array];
    for (DiagItem *it in items) {
        [arr addObject:@{
            @"key": it.key,
            @"title": it.title,
            @"status": statusLabel(it.status),
            @"summary": it.summary,
            @"details": it.details,
            @"metrics": it.metrics ?: @{},
        }];
    }
    return @{
        @"device": [self deviceDisplayName],
        @"timestamp": [[NSDate date] description],
        @"items": arr,
    };
}

+ (nullable NSString *)exportReportToDesktop:(NSArray<DiagItem *> *)items error:(NSError **)errorOut {
    NSDateFormatter *df = [NSDateFormatter new];
    df.dateFormat = @"yyyyMMdd-HHmmss";
    NSString *stamp = [df stringFromDate:[NSDate date]];
    NSString *desktop = [NSHomeDirectory() stringByAppendingPathComponent:@"Desktop"];
    NSString *path = [desktop stringByAppendingPathComponent:
                      [NSString stringWithFormat:@"hardware-diag-%@.txt", stamp]];
    NSString *txt = [self formatTextReport:items];
    if (![txt writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:errorOut]) {
        return nil;
    }
    return path;
}

@end
