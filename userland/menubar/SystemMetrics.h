// SPDX-License-Identifier: BSD-2-Clause-Patent
// System metrics reader for ErhaiStatus: lightweight Mach CPU/VM counters,
// 64-bit NET_RT_IFLIST2 live network throughput + packet/IPv4 telemetry,
// sorted CPU cluster frequency domains, GPU/display/storage/uptime state,
// and AppleSmartBattery power telemetry.
#import <Foundation/Foundation.h>
#import "StatusFormat.h"

typedef struct {
    BOOL valid;
    double totalPercent;
    double userPercent;
    double systemPercent;
} ErhaiCpuSample;

typedef struct {
    BOOL valid;
    uint64_t totalBytes;
    uint64_t usedBytes;
    uint64_t appBytes;
    uint64_t wiredBytes;
    uint64_t compressedBytes;
    uint64_t availableBytes;
    double usedPercent;
} ErhaiMemSample;

typedef NS_ENUM(NSInteger, ErhaiNetLinkKind) {
    ErhaiNetLinkNone = 0,
    ErhaiNetLinkWiFi,
    ErhaiNetLinkEthernet,
    ErhaiNetLinkCellular,
};

typedef struct {
    BOOL valid;
    BOOL activeLink;
    ErhaiNetLinkKind primaryKind;
    char primaryInterface[16];
    uint64_t rxBytesPerSec;
    uint64_t txBytesPerSec;
    uint64_t sessionRxBytes;
    uint64_t sessionTxBytes;
    uint64_t totalRxPackets;
    uint64_t totalTxPackets;
    uint64_t totalErrors;
} ErhaiNetSample;

typedef struct {
    unsigned cores;
    uint32_t currentKhz;
    uint32_t maxKhz;
    uint32_t ceilingKhz;
    double tempC;
    BOOL tempValid;
    BOOL valid;
} ErhaiClusterInfo;

enum { kErhaiMaxClusters = 4 };

typedef struct {
    unsigned clusterCount;
    ErhaiClusterInfo clusters[kErhaiMaxClusters];
    BOOL cpuModeValid;
    int cpuMode;          // kern.erhai_cpu.mode: 0 boot, 1 fixed, 2 load governor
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
    char activeIfList[64];

    BOOL gpuValid;
    uint32_t gpuMaxMhz;
    uint32_t gpuCeilingMhz;
    BOOL gpuIrqActive;

    BOOL displayValid;
    uint32_t displayWidthPx;
    uint32_t displayHeightPx;
    uint32_t displayRefreshHz;
    BOOL backlightValid;
    int backlightPct;

    BOOL storageValid;
    uint64_t storageTotalBytes;
    uint64_t storageUsedBytes;
    uint64_t storageAvailBytes;

    BOOL uptimeValid;
    uint64_t uptimeSeconds;
    uint32_t lastResetUsbStep;   // Sm8750UsbHost sm8750-usbhost-last-step: the previous boot reset during a USB host loan (0: none)
    char kernelRelease[32];
} ErhaiMenuDetails;

typedef struct {
    BOOL valid;
    BOOL sourceKnown;
    BOOL online;
    BOOL charging;
    BOOL fullyCharged;
    int percent;
    int voltageMv;
    int amperageMa;
    double temperatureC;
    BOOL temperatureValid;
    unsigned timeToFullMin;
    unsigned timeToEmptyMin;
    StatusPowerTelemetry telemetry;
    char adapterDescription[64];
    uint32_t systemVoltageInMv;
    uint32_t systemCurrentInMa;

    // Fast-charge policy, SC8541 2:1 charge pump, and dual-pack gauge telemetry (ErhaiPower).
    BOOL fastChargeKnown;
    BOOL pumpPresent;
    BOOL pumpSwitching;
    BOOL mippsVerified;
    char hvMode[16];          // "pps", "fixed", "qc", "5v"
    char pumpState[24];       // "idle", "cc", "cv", "opening", etc.
    uint32_t hvMv;
    uint32_t expectedMa;
    uint32_t pumpVbusMv;
    uint32_t pumpIbusMa;
    uint32_t pumpPeakMw;
    double pumpTdieC;
    BOOL pumpTdieValid;
    BOOL dualPackValid;
    int packAVoltMv;
    int packACurrMa;
    int packBVoltMv;
    int packBCurrMa;
} ErhaiPowerSample;

NS_ASSUME_NONNULL_BEGIN

@interface ErhaiMetricsCollector : NSObject

- (instancetype)init;
- (ErhaiCpuSample)sampleCpu;
- (ErhaiMemSample)sampleMemory;
- (ErhaiNetSample)sampleNetwork;
- (ErhaiMenuDetails)sampleMenuDetailsForPrimaryInterface:(nullable const char *)primaryIf;
- (ErhaiPowerSample)readPowerFull:(BOOL)full;

@end

NS_ASSUME_NONNULL_END
