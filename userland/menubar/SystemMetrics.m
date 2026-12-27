// SPDX-License-Identifier: BSD-2-Clause-Patent
// System metrics collector for PianoStatus.
// Closed-popover sampling uses Mach host counters, 64-bit NET_RT_IFLIST2 byte
// counters, and lightweight IORegistry power telemetry. Detailed CPU clusters,
// thermal/speed limits, swap, pressure, IPv4 addresses, GPU/display/backlight,
// UFS storage, and uptime are sampled only while the popover is open.
#import "SystemMetrics.h"
#import "PowerTelemetry.h"
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>

enum { kPianoMaxTrackedIfs = 24 };

typedef struct {
    uint16_t index;
    char name[16];
    uint64_t ibytes;
    uint64_t obytes;
} PianoIfCounter;

static BOOL readSysctlU64(const char *name, uint64_t *out) {
    size_t sz = sizeof(*out);
    return sysctlbyname(name, out, &sz, NULL, 0) == 0 && sz == sizeof(*out);
}

static BOOL readSysctlInt(const char *name, int *out) {
    size_t sz = sizeof(*out);
    return sysctlbyname(name, out, &sz, NULL, 0) == 0 && sz == sizeof(*out);
}

static BOOL readSysctlStr(const char *name, char *buf, size_t cap) {
    if (!buf || cap == 0) return NO;
    size_t sz = cap;
    if (sysctlbyname(name, buf, &sz, NULL, 0) != 0) return NO;
    buf[cap - 1] = '\0';
    return buf[0] != '\0';
}

static BOOL regReadInt64(io_service_t svc, CFStringRef key, int64_t *out) {
    CFTypeRef v = IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0);
    if (!v) return NO;
    BOOL ok = NO;
    if (CFGetTypeID(v) == CFNumberGetTypeID()) {
        ok = CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, out) ? YES : NO;
    }
    CFRelease(v);
    return ok;
}

// The collector owns every cached send right on a single serial queue.
// A terminated service may still have a non-null port.
static io_service_t service(io_service_t *slot, const char *name) {
    if (*slot && !IORegistryEntryInPlane(*slot, kIOServicePlane)) {
        IOObjectRelease(*slot);
        *slot = IO_OBJECT_NULL;
    }
    if (!*slot) *slot = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(name));
    return *slot;
}

@implementation PianoMetricsCollector {
    host_t _host;
    vm_size_t _pageSize;
    uint64_t _totalMemBytes;

    NSData *_cpuTicks;
    int64_t _resumeMs;

    uint8_t *_netBuf;
    size_t _netBufCap;
    BOOL _haveNetSample;
    uint64_t _prevNetNs;
    uint64_t _cumulativeRx;
    uint64_t _cumulativeTx;
    unsigned _prevIfCount;
    PianoIfCounter _prevIfs[kPianoMaxTrackedIfs];
    PianoNetSample _lastNetSample;
    char _wifiBsdName[16];

    // Looked up lazily: services may finish matching after LaunchAgent startup.
    io_service_t _battery;
    io_service_t _power;
    io_service_t _thermal;
    io_service_t _dpu;
    io_service_t _backlight;
    io_service_t _accel;
}

- (instancetype)init {
    self = [super init];
    if (!self) return nil;
    _host = mach_host_self();
    return self;
}

- (void)resetBaselines {
    _cpuTicks = nil;
    _haveNetSample = NO;
    _prevIfCount = 0;
    _resumeMs = (int64_t)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000);
    [self releaseServices];
}

- (void)releaseServices {
    io_service_t *slots[] = {&_battery, &_power, &_thermal, &_dpu, &_backlight, &_accel};
    for (size_t i = 0; i < sizeof(slots) / sizeof(*slots); ++i) {
        if (*slots[i]) IOObjectRelease(*slots[i]);
        *slots[i] = IO_OBJECT_NULL;
    }
}

- (void)dealloc {
    [self releaseServices];
    if (_host) mach_port_deallocate(mach_task_self(), _host);
    free(_netBuf);
}

- (void)resolveWifiInterfaceName {
    _wifiBsdName[0] = '\0';
    static const char *const kWifiServices[2] = { "Sm8750WifiEthernet", "Sm8750Wifi80211" };
    for (size_t i = 0; i < 2 && _wifiBsdName[0] == '\0'; ++i) {
        io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(kWifiServices[i]));
        if (!svc) continue;
        CFTypeRef nameRef = IORegistryEntrySearchCFProperty(svc, kIOServicePlane, CFSTR("BSD Name"),
                                                            kCFAllocatorDefault, kIORegistryIterateRecursively);
        IOObjectRelease(svc);
        if (nameRef) {
            if (CFGetTypeID(nameRef) == CFStringGetTypeID()) {
                CFStringGetCString((CFStringRef)nameRef, _wifiBsdName, sizeof(_wifiBsdName), kCFStringEncodingUTF8);
            }
            CFRelease(nameRef);
        }
    }
}

- (PianoNetLinkKind)classifyInterfaceName:(const char *)name {
    if (!name || name[0] == '\0') return PianoNetLinkNone;
    if (!strcmp(name, _wifiBsdName)) return PianoNetLinkWiFi;
    if (strncmp(name, "pdp_ip", 6) == 0) return PianoNetLinkCellular;
    return PianoNetLinkEthernet;
}

- (PianoCpuSample)sampleCpu {
    PianoCpuSample out = {0};
    natural_t cpuCount = 0;
    processor_info_array_t cpuInfo = NULL;
    mach_msg_type_number_t numCpuInfo = 0;
    kern_return_t kr = host_processor_info(_host, PROCESSOR_CPU_LOAD_INFO, &cpuCount, &cpuInfo, &numCpuInfo);
    if (kr != KERN_SUCCESS || !cpuInfo || !cpuCount || cpuCount > numCpuInfo / CPU_STATE_MAX) {
        if (cpuInfo) vm_deallocate(mach_task_self(), (vm_address_t)cpuInfo, (vm_size_t)numCpuInfo * sizeof(integer_t));
        _cpuTicks = nil;
        return out;
    }
    size_t count = (size_t)cpuCount * CPU_STATE_MAX;
    size_t bytes = count * sizeof(integer_t);
    uint64_t delta[CPU_STATE_MAX] = {0};
    BOOL comparable = _cpuTicks.length == bytes;
    const integer_t *prev = _cpuTicks.bytes;
    for (size_t i = 0; comparable && i < count; ++i)
        comparable = status_tick_delta((uint32_t)prev[i], (uint32_t)cpuInfo[i], &delta[i % CPU_STATE_MAX]);
    _cpuTicks = [NSData dataWithBytes:cpuInfo length:bytes];
    vm_deallocate(mach_task_self(), (vm_address_t)cpuInfo, (vm_size_t)numCpuInfo * sizeof(integer_t));

    uint64_t user = delta[CPU_STATE_USER] + delta[CPU_STATE_NICE], sys = delta[CPU_STATE_SYSTEM];
    uint64_t total = user + sys + delta[CPU_STATE_IDLE];
    if (comparable && total) {
        out.userPercent = 100.0 * user / total;
        out.systemPercent = 100.0 * sys / total;
        out.totalPercent = 100.0 * (user + sys) / total;
        out.valid = YES;
    }
    return out;
}

- (PianoMemSample)sampleMemory {
    PianoMemSample out = {0};
    if (!_pageSize && host_page_size(_host, &_pageSize) != KERN_SUCCESS) _pageSize = 0;
    if (!_totalMemBytes && !readSysctlU64("hw.memsize", &_totalMemBytes)) _totalMemBytes = 0;
    if (!_pageSize || !_totalMemBytes) return out;
    out.totalBytes = _totalMemBytes;
    vm_statistics64_data_t vm = {0};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    kern_return_t kr = host_statistics64(_host, HOST_VM_INFO64, (host_info64_t)&vm, &count);
    if (kr != KERN_SUCCESS || count < HOST_VM_INFO64_COUNT) return out;

    uint64_t appPages = vm.internal_page_count > vm.purgeable_count
        ? (vm.internal_page_count - vm.purgeable_count) : 0;
    uint64_t wiredPages = vm.wire_count;
    uint64_t compPages = vm.compressor_page_count;

    out.appBytes = appPages * (uint64_t)_pageSize;
    out.wiredBytes = wiredPages * (uint64_t)_pageSize;
    out.compressedBytes = compPages * (uint64_t)_pageSize;
    out.usedBytes = (appPages + wiredPages + compPages) * (uint64_t)_pageSize;
    out.availableBytes = out.totalBytes > out.usedBytes ? (out.totalBytes - out.usedBytes) : 0;
    if (out.totalBytes > 0) {
        double pct = 100.0 * (double)out.usedBytes / (double)out.totalBytes;
        out.usedPercent = piano_clamp_percent(pct);
    }
    out.valid = YES;
    return out;
}

- (PianoNetSample)invalidateNetwork {
    _haveNetSample = NO;
    _prevIfCount = 0;
    return (PianoNetSample){0};
}

- (PianoNetSample)sampleNetwork {
    uint64_t nowNs = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (_haveNetSample && nowNs >= _prevNetNs && (nowNs - _prevNetNs) < 50000000ULL) {
        return _lastNetSample;
    }

    PianoNetSample out = {0};
    [self resolveWifiInterfaceName];

    int mib[6] = { CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0 };
    size_t len = 0;
    BOOL sysctlOk = NO;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        size_t needed = 0;
        if (sysctl(mib, 6, NULL, &needed, NULL, 0) != 0 || needed == 0) {
            return [self invalidateNetwork];
        }
        size_t targetCap = needed + (needed >> 2) + 2048;
        if (attempt > 0 && _netBufCap * 2 > targetCap) {
            targetCap = _netBufCap * 2;
        }
        if (targetCap > _netBufCap) {
            uint8_t *nb = (uint8_t *)realloc(_netBuf, targetCap);
            if (!nb) return [self invalidateNetwork];
            _netBuf = nb;
            _netBufCap = targetCap;
        }
        len = _netBufCap;
        if (sysctl(mib, 6, _netBuf, &len, NULL, 0) == 0 && len > 0) {
            sysctlOk = YES;
            break;
        }
        if (errno != ENOMEM) {
            return [self invalidateNetwork];
        }
    }
    if (!sysctlOk) {
        return [self invalidateNetwork];
    }

    PianoIfCounter curIfs[kPianoMaxTrackedIfs];
    unsigned curIfCount = 0;
    uint64_t tickDeltaRx = 0;
    uint64_t tickDeltaTx = 0;
    uint64_t totalRxPkts = 0;
    uint64_t totalTxPkts = 0;
    uint64_t totalErrs = 0;

    uint64_t bestTraffic = 0;
    PianoNetLinkKind bestKind = PianoNetLinkNone;
    char bestName[16] = {0};

    size_t off = 0;
    const size_t minDlOffset = sizeof(struct if_msghdr2) + offsetof(struct sockaddr_dl, sdl_data);
    PianoRtMsgView view;
    while (piano_rtmsg_next(_netBuf, len, &off, &view)) {
        if (view.type == RTM_IFINFO2 && view.msglen >= minDlOffset) {
            struct if_msghdr2 ifm2;
            memcpy(&ifm2, view.payload, sizeof(ifm2));
            const int reqFlags = IFF_UP | IFF_RUNNING;
            if ((ifm2.ifm_flags & reqFlags) == reqFlags && !(ifm2.ifm_flags & IFF_LOOPBACK)) {
                char ifname[16] = {0};
                if (piano_extract_rt_ifname(view.payload, view.msglen,
                                            sizeof(struct if_msghdr2),
                                            offsetof(struct sockaddr_dl, sdl_family),
                                            offsetof(struct sockaddr_dl, sdl_nlen),
                                            offsetof(struct sockaddr_dl, sdl_data),
                                            AF_LINK, ifname, sizeof(ifname)) &&
                    piano_is_counted_net_interface(ifname)) {
                    if (curIfCount == kPianoMaxTrackedIfs) {
                        out.truncated = YES;
                        continue;
                    }
                    uint64_t ib = ifm2.ifm_data.ifi_ibytes;
                    uint64_t ob = ifm2.ifm_data.ifi_obytes;
                    totalRxPkts += ifm2.ifm_data.ifi_ipackets;
                    totalTxPkts += ifm2.ifm_data.ifi_opackets;
                    totalErrs += ifm2.ifm_data.ifi_ierrors + ifm2.ifm_data.ifi_oerrors;
                    uint64_t ifDelta = 0;

                    if (_haveNetSample) {
                        for (unsigned p = 0; p < _prevIfCount; ++p) {
                            if (_prevIfs[p].index == ifm2.ifm_index &&
                                strcmp(_prevIfs[p].name, ifname) == 0) {
                                uint64_t dRx = ib >= _prevIfs[p].ibytes ? (ib - _prevIfs[p].ibytes) : 0;
                                uint64_t dTx = ob >= _prevIfs[p].obytes ? (ob - _prevIfs[p].obytes) : 0;
                                tickDeltaRx += dRx;
                                tickDeltaTx += dTx;
                                ifDelta = dRx + dTx;
                                break;
                            }
                        }
                    }

                    PianoIfCounter *slot = &curIfs[curIfCount++];
                    slot->index = ifm2.ifm_index;
                    memcpy(slot->name, ifname, sizeof(slot->name));
                    slot->ibytes = ib;
                    slot->obytes = ob;

                    // Most traffic during this interval. No route or medium inference for idle stubs.
                    if (ifDelta > bestTraffic) {
                        bestTraffic = ifDelta;
                        bestKind = [self classifyInterfaceName:ifname];
                        memcpy(bestName, ifname, sizeof(bestName));
                    }
                }
            }
        }
    }

    if (off != len) return [self invalidateNetwork];
    uint64_t prevCumRx = _cumulativeRx;
    uint64_t prevCumTx = _cumulativeTx;
    _cumulativeRx += tickDeltaRx;
    _cumulativeTx += tickDeltaTx;

    double dtSec = (_haveNetSample && nowNs > _prevNetNs) ? (double)(nowNs - _prevNetNs) / 1e9 : 0.0;
    out.valid = _haveNetSample && dtSec > 0.05 && dtSec <= 15.0;
    out.activeLink = out.valid && bestTraffic > 0;
    out.primaryKind = out.activeLink ? bestKind : PianoNetLinkNone;
    memcpy(out.primaryInterface, bestName, sizeof(out.primaryInterface));
    if (out.valid) {
        out.rxBytesPerSec = piano_compute_net_rate(prevCumRx, _cumulativeRx, dtSec);
        out.txBytesPerSec = piano_compute_net_rate(prevCumTx, _cumulativeTx, dtSec);
    } else {
        out.rxBytesPerSec = 0;
        out.txBytesPerSec = 0;
    }
    out.sessionRxBytes = _cumulativeRx;
    out.sessionTxBytes = _cumulativeTx;
    out.totalRxPackets = totalRxPkts;
    out.totalTxPackets = totalTxPkts;
    out.totalErrors = totalErrs;

    _prevIfCount = curIfCount;
    if (curIfCount > 0) {
        memcpy(_prevIfs, curIfs, (size_t)curIfCount * sizeof(PianoIfCounter));
    }
    _prevNetNs = nowNs;
    _haveNetSample = YES;
    _lastNetSample = out;
    return out;
}

- (void)sampleIPv4AddressesInto:(PianoMenuDetails *)out primaryInterface:(const char *)primaryIf {
    struct ifaddrs *ifap = NULL;
    if (getifaddrs(&ifap) != 0 || !ifap) return;

    size_t listUsed = 0;
    BOOL primaryRoutable = NO;
    for (struct ifaddrs *ifa = ifap; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_name || !ifa->ifa_addr) continue;
        if (ifa->ifa_addr->sa_family != AF_INET) continue;
        if ((ifa->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
        if (ifa->ifa_flags & IFF_LOOPBACK) continue;
        if (!piano_is_counted_net_interface(ifa->ifa_name)) continue;

        char ipBuf[INET_ADDRSTRLEN] = {0};
        const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
        if (!inet_ntop(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf))) continue;
        BOOL routable = (strncmp(ipBuf, "169.254.", 8) != 0);

        BOOL isPrimaryIf = (primaryIf && primaryIf[0] != '\0' && strcmp(ifa->ifa_name, primaryIf) == 0);
        if (isPrimaryIf) {
            if (out->primaryIpv4[0] == '\0' || (!primaryRoutable && routable)) {
                snprintf(out->primaryIpv4, sizeof(out->primaryIpv4), "%s", ipBuf);
                primaryRoutable = routable;
            }
        }

        if (listUsed < sizeof(out->activeIfList) - 4) {
            int wrote = snprintf(out->activeIfList + listUsed,
                                 sizeof(out->activeIfList) - listUsed,
                                 "%s%s:%s", listUsed ? " · " : "", ifa->ifa_name, ipBuf);
            if (wrote > 0) {
                size_t adv = (size_t)wrote;
                listUsed += (adv < sizeof(out->activeIfList) - listUsed) ? adv : (sizeof(out->activeIfList) - 1 - listUsed);
            }
        }
    }
    freeifaddrs(ifap);
}

- (PianoMenuDetails)sampleMenuDetailsForPrimaryInterface:(const char *)primaryIf prefs:(PianoStatusPrefs)prefs {
    PianoMenuDetails out = {0};
    io_service_t thermal = prefs.showPanelCompute || prefs.showPanelPower
        ? service(&_thermal, "Sm8750Thermal") : IO_OBJECT_NULL;
    if (thermal) {
        for (unsigned d = 0; d < 2; ++d) {
            char curKey[32], maxKey[32], ceilKey[32], hotKey[32];
            snprintf(curKey, sizeof(curKey), "cpu%u-current-khz", d);
            snprintf(maxKey, sizeof(maxKey), "cpu%u-max-khz", d);
            snprintf(ceilKey, sizeof(ceilKey), "cpu%u-ceiling-khz", d);
            snprintf(hotKey, sizeof(hotKey), "cpu%u-temp-deci-c", d);
            CFStringRef cfCur = CFStringCreateWithCString(kCFAllocatorDefault, curKey, kCFStringEncodingUTF8);
            CFStringRef cfMax = CFStringCreateWithCString(kCFAllocatorDefault, maxKey, kCFStringEncodingUTF8);
            CFStringRef cfCeil = CFStringCreateWithCString(kCFAllocatorDefault, ceilKey, kCFStringEncodingUTF8);
            CFStringRef cfHot = CFStringCreateWithCString(kCFAllocatorDefault, hotKey, kCFStringEncodingUTF8);
            int64_t cur = 0, mx = 0, cl = 0, hot = 0;
            BOOL hasCur = cfCur && regReadInt64(thermal, cfCur, &cur);
            BOOL hasMax = cfMax && regReadInt64(thermal, cfMax, &mx);
            BOOL hasCeil = cfCeil && regReadInt64(thermal, cfCeil, &cl);
            BOOL hasHot = cfHot && regReadInt64(thermal, cfHot, &hot);
            if (cfCur) CFRelease(cfCur);
            if (cfMax) CFRelease(cfMax);
            if (cfCeil) CFRelease(cfCeil);
            if (cfHot) CFRelease(cfHot);
            if (hasCur || hasMax || hasHot || hasCeil) {
                PianoClusterInfo *c = &out.clusters[d];
                c->currentKhz = hasCur && cur > 0 && cur <= UINT32_MAX ? (uint32_t)cur : 0;
                c->maxKhz = hasMax && mx > 0 && mx <= UINT32_MAX ? (uint32_t)mx : 0;
                c->ceilingKhz = hasCeil && cl > 0 && cl <= UINT32_MAX ? (uint32_t)cl : 0;
                if (hasHot) {
                    int64_t deciC = status_signed32(hot);
                    if (deciC > -200 && deciC < 1500) {
                        c->tempValid = YES;
                        c->tempC = (double)deciC / 10.0;
                    }
                }
                c->valid = c->currentKhz > 0;
            }
        }

        int64_t rawDeciC = 0;
        if (regReadInt64(thermal, CFSTR("hottest-cpu-deci-c"), &rawDeciC)) {
            int64_t deciC = status_signed32(rawDeciC);
            if (deciC > -200 && deciC < 1500) {
                out.cpuTempValid = YES;
                out.cpuTempC = (double)deciC / 10.0;
            }
        }

        int64_t limitPct = 0;
        if (regReadInt64(thermal, CFSTR("cpu-speed-limit"), &limitPct) && limitPct >= 0 && limitPct <= 100) {
            out.speedLimitValid = YES;
            out.cpuSpeedLimitPct = (uint32_t)limitPct;
        }
    }

    // Governor.h domain 0 is Perf, domain 1 is Prime. Preserve holes.
    if (prefs.showPanelCompute) {
        double loads[3] = {0};
        if (getloadavg(loads, 3) >= 3) {
            out.loadValid = YES;
            out.load1m = loads[0];
            out.load5m = loads[1];
            out.load15m = loads[2];
        }

        struct xsw_usage xsw = {0};
        size_t xswSize = sizeof(xsw);
        if (sysctlbyname("vm.swapusage", &xsw, &xswSize, NULL, 0) == 0 && xswSize >= sizeof(xsw)) {
            out.swapValid = YES;
            out.swapUsedBytes = xsw.xsu_used;
            out.swapTotalBytes = xsw.xsu_total;
        }

        int pressure = 0;
        if (readSysctlInt("kern.memorystatus_vm_pressure_level", &pressure) &&
            (pressure == 1 || pressure == 2 || pressure == 4)) {
            out.pressureValid = YES;
            out.pressureLevel = pressure;
        }

    }
    if (prefs.showPanelNetwork && prefs.expandAllDetails)
        [self sampleIPv4AddressesInto:&out primaryInterface:primaryIf];

    if (!prefs.expandAllDetails) return out;
    int gpuAvail = 0, gpuUser = 0, gpuIrq = 0;
    if (readSysctlInt("machdep.sm8750_gpu_max_available_mhz", &gpuAvail) && gpuAvail > 0) {
        out.gpuValid = YES;
        out.gpuMaxMhz = (uint32_t)gpuAvail;
    }
    if (readSysctlInt("machdep.sm8750_gpu_max_mhz", &gpuUser) && gpuUser >= 0) {
        out.gpuCeilingValid = YES;
        out.gpuCeilingMhz = (uint32_t)gpuUser;
    }
    if (readSysctlInt("machdep.sm8750_gpu_irq_active", &gpuIrq)) {
        out.gpuIrqValid = YES;
        out.gpuIrqActive = gpuIrq != 0;
    }

    // Report the plug-in published by the accelerator. A bundle on disk does not imply the service started.
    if (service(&_accel, "AGXAccelerator")) {
        CFTypeRef plugin = IORegistryEntryCreateCFProperty(_accel, CFSTR("MetalPluginName"), kCFAllocatorDefault, 0);
        out.turnipMetal = plugin && CFEqual(plugin, CFSTR("TurnipMetal"));
        if (plugin) CFRelease(plugin);
    }

    CGDirectDisplayID display = CGMainDisplayID();
    CGDisplayModeRef dmode = CGDisplayCopyDisplayMode(display);
    if (dmode) {
        size_t pw = CGDisplayModeGetPixelWidth(dmode);
        size_t ph = CGDisplayModeGetPixelHeight(dmode);
        double hz = CGDisplayModeGetRefreshRate(dmode);
        if (pw > 0 && ph > 0 && pw <= UINT32_MAX && ph <= UINT32_MAX) {
            out.displayValid = YES;
            out.displayWidthPx = (uint32_t)pw;
            out.displayHeightPx = (uint32_t)ph;
            out.displayRefreshHz = isfinite(hz) && hz > 1.0 ? hz : 0;
        }
        CGDisplayModeRelease(dmode);
    }
    BOOL panel = out.displayValid && CGDisplayIsBuiltin(display);
    if (panel && !out.displayRefreshHz && service(&_dpu, "Sm8750Dpu")) {
        int64_t milliHz = 0;
        if (regReadInt64(_dpu, CFSTR("sm8750-dpu-refresh-mhz"), &milliHz))
            out.displayRefreshHz = status_refresh_hz(milliHz);
    }

    if (panel && service(&_backlight, "PianoBacklight")) {
        CFTypeRef dpRef = IORegistryEntryCreateCFProperty(_backlight, CFSTR("IODisplayParameters"),
                                                          kCFAllocatorDefault, 0);
        if (dpRef && CFGetTypeID(dpRef) == CFDictionaryGetTypeID()) {
            CFTypeRef bRef = CFDictionaryGetValue((CFDictionaryRef)dpRef, CFSTR("brightness"));
            if (bRef && CFGetTypeID(bRef) == CFDictionaryGetTypeID()) {
                CFDictionaryRef bDict = (CFDictionaryRef)bRef;
                int64_t val = 0, bmin = 0, bmax = 0;
                if (cfReadInt64(bDict, CFSTR("value"), &val) &&
                    cfReadInt64(bDict, CFSTR("min"), &bmin) &&
                    cfReadInt64(bDict, CFSTR("max"), &bmax)) {
                    int pct = status_brightness(val, bmin, bmax);
                    out.backlightValid = pct >= 0;
                    out.backlightPct = pct;
                    out.backlightOff = val == 0 && bmin > 0;
                }
            }
        }
        if (dpRef) CFRelease(dpRef);
    }

    struct statfs fs;
    if (statfs("/System/Volumes/Data", &fs) == 0 || statfs("/", &fs) == 0) {
        uint64_t bsize = (uint64_t)fs.f_bsize;
        uint64_t total = (uint64_t)fs.f_blocks * bsize;
        uint64_t avail = (uint64_t)fs.f_bavail * bsize;
        if (total > 0) {
            out.storageValid = YES;
            out.storageTotalBytes = total;
            out.storageAvailBytes = avail;
            out.storageUsedBytes = total > avail ? (total - avail) : 0;
        }
    }

    struct timeval bt = {0};
    size_t btSize = sizeof(bt);
    if (sysctlbyname("kern.boottime", &bt, &btSize, NULL, 0) == 0 && bt.tv_sec > 0) {
        time_t nowSec = time(NULL);
        if (nowSec > bt.tv_sec) {
            out.uptimeValid = YES;
            out.uptimeSeconds = (uint64_t)(nowSec - bt.tv_sec);
        }
    }
    (void)readSysctlStr("kern.osrelease", out.kernelRelease, sizeof(out.kernelRelease));

    io_service_t usbHost = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("Sm8750UsbHost"));
    if (usbHost) {
        int64_t step = 0;
        if (regReadInt64(usbHost, CFSTR("sm8750-usbhost-last-step"), &step)) {
            out.lastResetUsbStep = status_usb_step(step);
        }
        IOObjectRelease(usbHost);
    }

    return out;
}

static NSDictionary *properties(io_service_t entry) {
    CFMutableDictionaryRef values = NULL;
    if (!entry || IORegistryEntryCreateCFProperties(entry, &values, kCFAllocatorDefault, 0) != KERN_SUCCESS)
        return nil;
    return CFBridgingRelease(values);
}

static NSDictionary *dictionary(id obj) {
    return [obj isKindOfClass:NSDictionary.class] ? obj : nil;
}

static BOOL number(NSDictionary *dict, NSString *key, int64_t *v) {
    return cfReadInt64((__bridge CFDictionaryRef)dict, (__bridge CFStringRef)key, v);
}

static unsigned unsignedField(NSDictionary *dict, NSString *key) {
    int64_t v;
    return number(dict, key, &v) && v >= 0 && v <= UINT32_MAX ? (unsigned)v : 0;
}

static bool flag(id obj, bool *value) {
    return cfReadBool((__bridge CFTypeRef)obj, value);
}

static void copyField(id obj, char *dst, size_t size) {
    if (![obj isKindOfClass:NSString.class] ||
        ![obj getCString:dst maxLength:size encoding:NSUTF8StringEncoding]) dst[0] = 0;
}

static GaugePack readPack(NSDictionary *pack) {
    bool ok;
    int64_t error, mv, ma;
    if (!flag(pack[@"Ok"], &ok) || !number(pack, @"LastError", &error) ||
        !number(pack, @"VoltageMV", &mv) || !number(pack, @"CurrentMA", &ma)) return (GaugePack){0};
    GaugePack result = status_pack(ok, error, mv, ma);
    int64_t soc;
    if (result.valid && number(pack, @"SOC", &soc) && soc >= 0 && soc <= 100) {
        result.socValid = true;
        result.soc = (unsigned)soc;
    }
    return result;
}

static void readPolicy(NSDictionary *pol, PianoPowerSample *p) {
    copyField(pol[@"Mode"], p->mode, sizeof(p->mode));
    copyField(pol[@"State"], p->state, sizeof(p->state));
    copyField(pol[@"HvMode"], p->hvMode, sizeof(p->hvMode));
    copyField(pol[@"BypassReason"], p->bypassReason, sizeof(p->bypassReason));
    p->hvMv = unsignedField(pol, @"HvMv");
    p->expectedMa = unsignedField(pol, @"ExpectedMa");
    int64_t limit;
    if (number(pol, @"ChargeLimitPct", &limit) && limit >= 0 && limit <= 100 &&
        status_valid_limit((unsigned)limit) && flag(pol[@"ManualBypass"], &p->manualBypass)) {
        p->chargeLimitPct = (unsigned)limit;
        p->controlsKnown = true;
    }
    bool complete = flag(pol[@"Supervised"], &p->supervised);
    complete &= flag(pol[@"HvOwned"], &p->hvOwned);
    complete &= flag(pol[@"Inhibited"], &p->inhibited);
    complete &= flag(pol[@"Unanswered"], &p->unanswered);
    complete &= flag(pol[@"HvFailed"], &p->hvFailed);
    complete &= flag(pol[@"PpsFailed"], &p->ppsFailed);
    complete &= flag(pol[@"BypassFailed"], &p->bypassFailed);
    complete &= flag(pol[@"BypassActive"], &p->bypassActive);
    p->policyKnown = complete;
}

static void readPump(NSDictionary *cp, PianoPowerSample *p) {
    if (!cp) return;
    copyField(cp[@"State"], p->pumpState, sizeof(p->pumpState));
    copyField(cp[@"ExitReason"], p->exitReason, sizeof(p->exitReason));
    p->faults = unsignedField(cp, @"Faults");
    bool complete = flag(cp[@"Enabled"], &p->pumpEnabled);
    complete &= flag(cp[@"Present"], &p->pumpPresent);
    complete &= flag(cp[@"Lost"], &p->pumpLost);
    complete &= flag(cp[@"Switching"], &p->pumpSwitching);
    complete &= flag(cp[@"HwFaultLatched"], &p->hwFaultLatched);
    p->pumpKnown = complete;
    flag(cp[@"MiPpsVerified"], &p->mippsVerified);
    bool adc;
    int64_t mv, ma, temp;
    if (!flag(cp[@"AdcValid"], &adc) || !adc) return;
    if (number(cp, @"AdcVbusMv", &mv) && mv > 0 && mv <= UINT32_MAX &&
        number(cp, @"AdcIbusMa", &ma) && ma >= 0 && ma <= UINT32_MAX) {
        p->adcValid = true;
        p->pumpVbusMv = (uint32_t)mv;
        p->pumpIbusMa = (uint32_t)ma;
    }
    if (number(cp, @"AdcTdieDeciC", &temp) && temp > 0 && temp < 1500) {
        p->pumpTdieValid = true;
        p->pumpTdieC = temp / 10.0;
    }
}

static void readRoot(NSDictionary *root, PianoPowerSample *p, BOOL full) {
    int64_t cur, max, v;
    p->effectiveKnown = flag(root[@kIOPMPSExternalConnectedKey], &p->external);
    flag(root[@kIOPMPSAtWarnLevelKey], &p->warn);
    flag(root[@kIOPMPSAtCriticalLevelKey], &p->critical);
    if (!full) return;
    if (number(dictionary(root[@"ChargerData"]), @"NotChargingReason", &v))
        p->limitHeld = (v & (1LL << 24)) != 0;
    if (number(root, @kIOPMPSCurrentCapacityKey, &cur) && number(root, @kIOPMPSMaxCapacityKey, &max) &&
        max > 0 && max <= INT32_MAX && cur >= 0 && cur <= max) {
        p->percent = (int)((cur * 100 + max / 2) / max);
        p->percentValid = true;
    }
    if (number(root, @kIOPMPSVoltageKey, &v) && v >= 2500 && v <= 5000) {
        p->voltageMv = (int)v;
        p->voltageValid = true;
    }
    if (number(root, @"InstantAmperage", &v) || number(root, @kIOPMPSAmperageKey, &v)) {
        v = status_signed32(v);
        if (v >= -32000 && v <= 32000) {
            p->amperageMa = (int)v;
            p->amperageValid = true;
        }
    }
    if (number(root, @"Temperature", &v)) {
        p->temperatureC = status_signed32(v) / 100.0;
        p->thermalValid = p->temperatureC > -40.0 && p->temperatureC < 120.0;
    }
    if (number(root, @"AvgTimeToFull", &v) && v > 0 && v < 65535) {
        p->timeToFullMin = (unsigned)v;
        p->timesValid = true;
    }
    if (number(root, @"AvgTimeToEmpty", &v) && v > 0 && v < 65535) {
        p->timeToEmptyMin = (unsigned)v;
        p->timesValid = true;
    }
}

static PianoPowerSample powerSnapshot(NSDictionary *parent, NSDictionary *root, NSDictionary *latest,
                                       BOOL full, int64_t now, int64_t resumeMs) {
    PianoPowerSample empty = status_read_power(NULL);
    bool valid;
    if (!root || (root[@"TelemetryValid"] && (!flag(root[@"TelemetryValid"], &valid) || !valid))) return empty;
    PianoPowerSample p = status_read_power((__bridge CFTypeRef)root[@"PowerTelemetryData"]);
    if (!p.valid) return empty;
    // Effective power and both alarms are needed even with the popover closed.
    readRoot(root, &p, full);
    if (!parent && !latest) return resumeMs ? empty : p;
    if (!flag(parent[@"TelemetryValid"], &valid) || !valid) return empty;
    int64_t stamp;
    if (!number(parent, @"LastValidSampleUptimeMS", &stamp) || !status_fresh(stamp, now) || stamp < resumeMs)
        return empty;
    for (NSString *key in @[@"ChannelGeneration", @"ChargerGeneration", @"TelemetryValid",
                            @"LastValidSampleUptimeMS", @"LastRefreshUptimeMS"]) {
        if ((latest[key] || parent[key]) && ![latest[key] isEqual:parent[key]]) return empty;
    }

    bool known = false, sink = false;
    int64_t connectorAt = 0;
    BOOL reported = number(latest, @"UCSIStatusUptimeMS", &connectorAt) &&
        flag(latest[@"ConnectorStatusKnown"], &known) && known && flag(latest[@"USBSink"], &sink);
    ConnectorState connector = status_connector(&p, stamp, now, connectorAt, reported, sink);
    if (connector == ConnectorConflict) return p;
    for (NSString *key in @[@"UCSIStatusUptimeMS", @"ConnectorStatusKnown", @"USBSink"]) {
        if ((latest[key] || parent[key]) && ![latest[key] isEqual:parent[key]]) return empty;
    }

    // PianoPower::pollDirectGauges publishes BQ diagnostics first and the
    // completion stamp last. Equal stamps alone cannot associate the packs.
    for (NSString *key in @[@"GaugePackA", @"GaugePackB", @"PianoChargePolicy", @"PianoChargePump"]) {
        if ((latest[key] || parent[key]) && ![latest[key] isEqual:parent[key]]) return p;
    }
    p.pack[0] = readPack(dictionary(parent[@"GaugePackA"]));
    p.pack[1] = readPack(dictionary(parent[@"GaugePackB"]));
    if ((p.pack[0].valid || p.pack[1].valid) && !status_packs_match(&p)) {
        p.pack[0] = p.pack[1] = (GaugePack){0};
        return p;
    }
    p.dualPackValid = p.pack[0].valid && p.pack[1].valid;
    NSDictionary *pol = dictionary(parent[@"PianoChargePolicy"]);
    readPolicy(pol, &p);
    if (connector == ConnectorSink) {
        p.typeRaw = unsignedField(pol, @"TypeRaw");
        readPump(dictionary(parent[@"PianoChargePump"]), &p);
    } else {
        p.policyKnown = false;
    }
    return p;
}

- (PianoPowerSample)readPowerFull:(BOOL)full {
    io_service_t battery = service(&_battery, "AppleSmartBattery");
    io_service_t power = service(&_power, "PianoPower");
    if (!battery) return status_read_power(NULL);
    NSDictionary *parent = properties(power);
    NSDictionary *root = properties(battery);
    NSDictionary *latest = properties(power);
    if (power && (!parent || !latest)) return status_read_power(NULL);
    int64_t now = (int64_t)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000);
    return powerSnapshot(parent, root, latest, full, now, _resumeMs);
}

- (kern_return_t)applyChargeLimit:(unsigned)limitPct manualBypass:(BOOL)bypass ticket:(ActionTicket)ticket {
    if (!status_valid_limit(limitPct)) return KERN_INVALID_ARGUMENT;
    PianoPowerSample live = [self readPowerFull:NO];
    if (!status_resolve(&live).writable) return KERN_INVALID_CAPABILITY;
    NSDictionary *props = @{@"piano-charge-limit": @(limitPct), @"piano-charge-bypass": @(bypass ? 1 : 0)};
    if (!action_allowed(ticket, NSProcessInfo.processInfo.systemUptime)) return KERN_ABORTED;
    return IORegistryEntrySetCFProperties(_power, (__bridge CFDictionaryRef)props);
}

@end
