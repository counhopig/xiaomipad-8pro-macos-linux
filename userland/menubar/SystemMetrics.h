// SPDX-License-Identifier: BSD-2-Clause-Patent
// System metrics reader for PianoStatus: lightweight Mach CPU/VM counters,
// 64-bit NET_RT_IFLIST2 live network throughput + packet/IPv4 telemetry,
// indexed CPU cluster frequency domains, GPU/display/storage/uptime state,
// and AppleSmartBattery power telemetry.
#import <Foundation/Foundation.h>
#import "PowerDisplayModel.h"
#import "StatusPrefs.h"

typedef struct {
    BOOL valid;
    double totalPercent;
    double userPercent;
    double systemPercent;
} PianoCpuSample;

typedef struct {
    BOOL valid;
    uint64_t totalBytes;
    uint64_t usedBytes;
    uint64_t appBytes;
    uint64_t wiredBytes;
    uint64_t compressedBytes;
    uint64_t availableBytes;
    double usedPercent;
} PianoMemSample;

typedef NS_ENUM(NSInteger, PianoNetLinkKind) {
    PianoNetLinkNone = 0,
    PianoNetLinkWiFi,
    PianoNetLinkEthernet,
    PianoNetLinkCellular,
};

typedef struct {
    BOOL valid;
    BOOL activeLink, truncated;
    PianoNetLinkKind primaryKind;
    char primaryInterface[16];
    uint64_t rxBytesPerSec;
    uint64_t txBytesPerSec;
    uint64_t sessionRxBytes;
    uint64_t sessionTxBytes;
    uint64_t totalRxPackets;
    uint64_t totalTxPackets;
    uint64_t totalErrors;
} PianoNetSample;

typedef struct {
    uint32_t currentKhz;
    uint32_t maxKhz;
    uint32_t ceilingKhz;
    double tempC;
    BOOL tempValid;
    BOOL valid;
} PianoClusterInfo;

enum { kPianoMaxClusters = 4 };

typedef struct {
    PianoClusterInfo clusters[kPianoMaxClusters];
    BOOL cpuTempValid;
    double cpuTempC;      // Sm8750Thermal hottest-cpu-deci-c / 10.0
    BOOL speedLimitValid;
    uint32_t cpuSpeedLimitPct;
    BOOL loadValid;
    double load1m;
    double load5m;
    double load15m;
    BOOL swapValid;
    uint64_t swapUsedBytes;
    uint64_t swapTotalBytes;
    BOOL pressureValid;
    int pressureLevel;    // kern.memorystatus_vm_pressure_level: 1 normal, 2 warn, 4 critical

    char primaryIpv4[24];
    char activeIfList[256];

    BOOL gpuValid, gpuCeilingValid, gpuIrqValid;
    uint32_t gpuMaxMhz;
    uint32_t gpuCeilingMhz;
    BOOL gpuIrqActive;
    BOOL turnipMetal;

    BOOL displayValid;
    uint32_t displayWidthPx;
    uint32_t displayHeightPx;
    double displayRefreshHz;
    BOOL backlightValid, backlightOff;
    int backlightPct;

    BOOL storageValid;
    uint64_t storageTotalBytes;
    uint64_t storageUsedBytes;
    uint64_t storageAvailBytes;

    BOOL uptimeValid;
    uint64_t uptimeSeconds;
    uint8_t lastResetUsbStep;   // Sm8750UsbHost sm8750-usbhost-last-step: the previous boot reset during a USB host loan (0: no evidence)
    char kernelRelease[32];
} PianoMenuDetails;

NS_ASSUME_NONNULL_BEGIN

@interface PianoMetricsCollector : NSObject

- (void)resetBaselines;
- (PianoCpuSample)sampleCpu;
- (PianoMemSample)sampleMemory;
- (PianoNetSample)sampleNetwork;
- (PianoMenuDetails)sampleMenuDetailsForPrimaryInterface:(nullable const char *)primaryIf prefs:(PianoStatusPrefs)prefs;
- (PianoPowerSample)readPowerFull:(BOOL)full;
- (kern_return_t)applyChargeLimit:(unsigned)limitPct manualBypass:(BOOL)bypass ticket:(ActionTicket)ticket;

@end

NS_ASSUME_NONNULL_END
