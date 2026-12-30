// SPDX-License-Identifier: BSD-2-Clause-Patent
// Serial IOHID agent. Only --bridge (the app default) writes the root-only snapshot.
#import <CoreBluetooth/CoreBluetooth.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreFoundation/CFRunLoop.h>
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/IOKitLib.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <signal.h>
#include <time.h>
#include <cerrno>
#include <unistd.h>
#include <sys/sysctl.h>
#include "Session.h"

@interface Bootstrap : NSObject<CBCentralManagerDelegate>
- (void)startIfNeeded;
@end

using namespace piano::bridge;
static uint64_t nowNs() { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }
static unsigned totals[3];
static bool forwardToDriver;
static Relay relay;
static dispatch_source_t heartbeat;
static void consume(Event e);
static Session events(consume);
struct Reader {
  IOHIDDeviceRef device;
  uint64_t service, epoch;
  uint8_t buffer[maxReport];
};
static Reader *reader;
static bool draining, stopping;
static Bootstrap *bootstrap;
static Reconnect retry;
static int statusCode;
static CBCentralManager *central;
static CBPeripheral *pen;
static CBPeripheral *retryTarget;
static NSUUID *selected;
static IONotificationPortRef port;
static io_iterator_t added, removed;
static void reconcile(uint64_t retired = 0);
static bool registryRetryPending;
static CFRunLoopTimerRef displayTimer;
static bool watchingDisplay;
static void displayChanged(CGDirectDisplayID, CGDisplayChangeSummaryFlags, void *);

static void finish()
{
  if (draining) return;
  fprintf(stderr, "pressure=%u squeeze=%u neutral=%u unknown-r2=%llu\n",
          totals[0], totals[1], totals[2], (unsigned long long)events.unknownButtons());
  CFRunLoopStop(CFRunLoopGetMain());
  exit(statusCode);
}

static void detach()
{
  if (!reader) return;
  if (heartbeat) {
    dispatch_source_cancel(heartbeat);
    heartbeat = nil;
  }
  events.end(nowNs());
  Reader *old = reader;
  reader = nullptr;
  draining = true;
  IOHIDDeviceCancel(old->device);
}

static void stop(int result)
{
  if (stopping) return;
  stopping = true;
  retry.reset();
  statusCode = result;
  if (central.state == CBManagerStatePoweredOn) {
    [central stopScan];
    if (pen) [central cancelPeripheralConnection:pen];
  }
  if (watchingDisplay) CGDisplayRemoveReconfigurationCallback(displayChanged, nullptr);
  if (displayTimer) {
    CFRunLoopTimerInvalidate(displayTimer);
    CFRelease(displayTimer);
  }
  detach();
  if (port) IONotificationPortDestroy(port);
  if (added) IOObjectRelease(added);
  if (removed) IOObjectRelease(removed);
  finish();
}

static constexpr char endpoint[] = "machdep.piano_stylus_ble";

static bool writeSnapshot(char (&buf)[16], int n)
{
  if (n <= 0 || size_t(n) >= sizeof buf) return false;
  int rc;
  do {
    rc = sysctlbyname(endpoint, nullptr, nullptr, buf, size_t(n));
  } while (rc && errno == EINTR);
  if (!rc) return true;
  fprintf(stderr, "Stylus endpoint unavailable (%d). Releasing HID.\n", errno);
  return false;
}

static bool publish(Snapshot s)
{
  char buf[16];
  return writeSnapshot(buf, s.encode(buf));
}

static bool syncDisplay()
{
  const auto size = CGDisplayBounds(CGMainDisplayID()).size;
  if (!(size.width >= 2 && size.width <= 32767 && size.height >= 2 && size.height <= 32767))
    return true;  // a transient headless session leaves the kernel fallback intact
  static unsigned lastWidth, lastHeight;
  const unsigned w = unsigned(size.width), h = unsigned(size.height);
  if (w == lastWidth && h == lastHeight) return true;
  char buf[16];
  if (!writeSnapshot(buf, encodeDisplay(buf, w, h))) return false;
  lastWidth = w;
  lastHeight = h;
  return true;
}

static void displayChanged(CGDirectDisplayID, CGDisplayChangeSummaryFlags flags, void *)
{
  if (flags & kCGDisplayBeginConfigurationFlag) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!stopping && !syncDisplay()) stop(4);
  });
}

static void consume(Event e)
{
  ++totals[unsigned(e.kind)];
  if (!forwardToDriver) return;
  if (!publish(relay.accept(e))) {
    // Detach itself emits neutral. Never recurse through the cancellation path.
    if (e.kind == Kind::neutral) statusCode = 4;
    else stop(4);
  }
}

static void report(void *ctx, IOReturn result, void *, IOHIDReportType type, uint32_t rid,
                   uint8_t *bytes, CFIndex length)
{
  if (!reader || ctx != reader) return;
  if (result != kIOReturnSuccess) {
    if (result == kIOReturnNoDevice || result == kIOReturnOffline) detach();
    else stop(3);
    return;
  }
  if (type != kIOHIDReportTypeInput || (rid != 2 && rid != 5)) return;
  if (length <= 0 || size_t(length) > maxReport ||
      !events.report(reader->epoch, nowNs(), rid, bytes, size_t(length))) {
    fprintf(stderr, "Unexpected stylus report format. Closing.\n");
    stop(2);
  }
}

static CFMutableDictionaryRef match()
{
  auto query = IOServiceMatching(kIOHIDDeviceKey);
  NSDictionary *ids = @{@kIOHIDVendorIDKey: @(kVendor)};
  if (query) CFDictionarySetValue(query, CFSTR(kIOPropertyMatchKey), (__bridge CFDictionaryRef)ids);
  return query;
}

static PenModel identify(IOHIDDeviceRef d)
{
  auto number = [d](CFStringRef property) {
    auto v = IOHIDDeviceGetProperty(d, property);
    int n = -1;
    if (v && CFGetTypeID(v) == CFNumberGetTypeID() &&
        CFNumberGetValue(static_cast<CFNumberRef>(v), kCFNumberIntType, &n)) return n;
    return -1;
  };
  return candidateModel(number(CFSTR(kIOHIDVendorIDKey)), number(CFSTR(kIOHIDProductIDKey)),
                        number(CFSTR(kIOHIDMaxInputReportSizeKey)), number(CFSTR(kIOHIDPrimaryUsagePageKey)),
                        number(CFSTR(kIOHIDPrimaryUsageKey)));
}

static bool radioDown()
{
  return central.state == CBManagerStatePoweredOff || central.state == CBManagerStateResetting;
}

// Only delay a failed snapshot. A real arrival can still seize immediately.
static void retryRegistry()
{
  if (registryRetryPending || stopping || radioDown()) return;
  registryRetryPending = true;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 75 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
    registryRetryPending = false;
    if (!stopping && !radioDown()) reconcile();
  });
}

// IORegistry owns the session. A paired pen may never advertise to our app.
static void reconcile(uint64_t retired)
{
  if (stopping || draining) return;
  io_iterator_t it = 0;
  auto query = match();
  if (!query || IOServiceGetMatchingServices(kIOMainPortDefault, query, &it)) return stop(2);
  // IOKit may return success with a null iterator for an empty inventory.
  if (!it) {
    if (reader) detach();
    else [bootstrap startIfNeeded];
    return;
  }
  IOHIDDeviceRef d = nullptr;
  PenModel model = PenModel::unknown;
  uint64_t key = 0;
  while (auto service = IOIteratorNext(it)) {
    auto candidate = IOHIDDeviceCreate(kCFAllocatorDefault, service);
    const auto found = candidate ? identify(candidate) : PenModel::unknown;
    if (found != PenModel::unknown) {
      model = found;
      if (d || IORegistryEntryGetRegistryEntryID(service, &key)) {
        CFRelease(candidate);
        if (d) CFRelease(d);
        IOObjectRelease(service);
        IOObjectRelease(it);
        fprintf(stderr, "Ambiguous pen HID inventory. No selection.\n");
        return stop(2);
      }
      d = candidate;
    } else if (candidate) CFRelease(candidate);
    IOObjectRelease(service);
  }
  const bool stable = IOIteratorIsValid(it);
  IOObjectRelease(it);
  // A cancelled HID can remain published briefly. Avoid reopening it
  // in a tight cancel / open loop while a replacement is registering.
  if (!stable || (retired && d && key == retired)) {
    if (d) CFRelease(d);
    return retryRegistry();
  }
  if (reader) {
    const bool stillPresent = d && key == reader->service;
    if (d) CFRelease(d);
    if (!stillPresent) detach();
    return;
  }
  if (!d) return [bootstrap startIfNeeded];
  retry.reset();
  retryTarget = nil;
  if (central.isScanning) [central stopScan];
  const auto rc = IOHIDDeviceOpen(d, kIOHIDOptionsTypeSeizeDevice);
  if (rc) {
    fprintf(stderr, "Pen open failed 0x%08x. Check Input Monitoring and ownership.\n", unsigned(rc));
    CFRelease(d);
    return stop(3);
  }
  Reader *r = reader = new Reader{d, key, events.begin(model), {}};
  IOHIDDeviceSetDispatchQueue(d, dispatch_get_main_queue());
  IOHIDDeviceRegisterInputReportCallback(d, r->buffer, sizeof r->buffer, report, r);
  IOHIDDeviceSetCancelHandler(d, ^{
    IOHIDDeviceClose(d, kIOHIDOptionsTypeNone);
    CFRelease(d);
    const auto retiredKey = r->service;
    delete r;
    draining = false;
    if (stopping) finish();
    else reconcile(retiredKey);
  });
  IOHIDDeviceActivate(d);
  if (forwardToDriver) {
    if (!syncDisplay()) return stop(4);
    const auto epoch = r->epoch;
    heartbeat = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    if (!heartbeat) return stop(4);
    dispatch_source_set_timer(heartbeat, dispatch_time(DISPATCH_TIME_NOW, Relay::heartbeatNs),
                              Relay::heartbeatNs, NSEC_PER_MSEC);
    dispatch_source_set_event_handler(heartbeat, ^{
      if (reader && reader->epoch == epoch && !stopping && !publish(relay.snapshot(nowNs()))) stop(4);
    });
    dispatch_activate(heartbeat);
  }
}

static bool drain(io_iterator_t it)
{
  bool any = false;
  while (auto object = IOIteratorNext(it)) {
    any = true;
    IOObjectRelease(object);
  }
  return any;
}

static void changed(void *, io_iterator_t it)
{
  if (!stopping && drain(it) && (it == added || reader)) reconcile();
}

@implementation Bootstrap
- (BOOL)matches:(CBPeripheral *)p name:(NSString *)name
{
  return ([name isEqualToString:@"Xiaomi Focus Pen Pro"] || [name isEqualToString:@"Xiaomi Focus Pen"]) &&
         (!selected || [selected isEqual:p.identifier]);
}
- (void)connect:(CBPeripheral *)p
{
  if (stopping || draining || reader || pen || retry.waiting || central.state != CBManagerStatePoweredOn) return;
  selected = p.identifier;
  pen = p;
  [central stopScan];
  [central connectPeripheral:p options:nil];
}
- (void)startIfNeeded
{
  if (stopping || draining || reader || pen || retry.waiting) return;
  if (!central) {
    central = [[CBCentralManager alloc] initWithDelegate:self queue:dispatch_get_main_queue()];
    return;
  }
  if (central.state != CBManagerStatePoweredOn || central.isScanning) return;
  if (retryTarget) {
    // This candidate was already selected. A new advertisement is not required.
    [self connect:retryTarget];
    retryTarget = nil;
    return;
  }
  NSArray *services = @[[CBUUID UUIDWithString:@"FEF5"]];
  CBPeripheral *target = nil;
  for (CBPeripheral *p in [central retrieveConnectedPeripheralsWithServices:services]) {
    if (![self matches:p name:p.name]) continue;
    if (target) {
      fprintf(stderr, "Multiple matching pens. Waiting for an unambiguous HID device.\n");
      return;
    }
    target = p;
  }
  if (target) [self connect:target];
  else [central scanForPeripheralsWithServices:services options:nil];
}
- (void)centralManagerDidUpdateState:(CBCentralManager *)c
{
  if (stopping) return;
  if (c.state != CBManagerStatePoweredOn) {
    if (c.isScanning) [c stopScan];
    retry.reset();
    retryTarget = nil;
    pen = nil;
    if (reader && radioDown()) detach();
    if (c.state == CBManagerStateUnauthorized || c.state == CBManagerStateUnsupported)
      fprintf(stderr, "Bluetooth discovery unavailable. Still monitoring HID.\n");
    return;
  }
  if (!reader) reconcile();
}
- (void)centralManager:(CBCentralManager *)c didDiscoverPeripheral:(CBPeripheral *)p
     advertisementData:(NSDictionary *)ad RSSI:(NSNumber *)rssi
{
  if ([ad[CBAdvertisementDataIsConnectable] boolValue] &&
      [self matches:p name:ad[CBAdvertisementDataLocalNameKey] ?: p.name]) [self connect:p];
}
- (void)centralManager:(CBCentralManager *)c didConnectPeripheral:(CBPeripheral *)p
{
  if (stopping || reader || p != pen) return;
  reconcile();
}
- (void)lost:(CBPeripheral *)p
{
  if (stopping || p != pen) return;
  pen = nil;
  if (reader || draining || central.state != CBManagerStatePoweredOn) return;
  const unsigned delay = retry.schedule();
  if (!delay) return;
  retryTarget = p;
  const uint64_t token = retry.generation;
  fprintf(stderr, "Bluetooth connection lost. Retry in %u s.\n", delay);
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (retry.ready(token)) reconcile();
  });
}
- (void)centralManager:(CBCentralManager *)c didDisconnectPeripheral:(CBPeripheral *)p error:(NSError *)e
{
  if (!stopping && p == pen && reader) consume({reader->epoch, 0, nowNs(), Kind::neutral, 0});
  [self lost:p];
}
- (void)centralManager:(CBCentralManager *)c didFailToConnectPeripheral:(CBPeripheral *)p error:(NSError *)e
{
  [self lost:p];
}
@end

static dispatch_source_t interrupts[3];
int main(int argc, const char **argv)
{
  @autoreleasepool {
    if (argc == 2 && !strcmp(argv[1], "--self-test")) {
      const uint8_t high[15] = {5, 0xff, 0x3f}, down[] = {2, 0x6e};
      const auto epoch = events.begin();
      events.report(epoch, 1, 5, high, 15);
      events.report(epoch, 2, 2, down, 2);
      events.end(3);
      return !(totals[0] == 1 && totals[1] == 1 && totals[2] == 1);
    }
    forwardToDriver = argc == 1 || (argc == 2 && !strcmp(argv[1], "--bridge"));
    if (!forwardToDriver && (argc != 2 || strcmp(argv[1], "--observe"))) return 64;
    if (forwardToDriver) {
      int name[CTL_MAXNAME];
      size_t count = CTL_MAXNAME;
      if (geteuid() || sysctlnametomib(endpoint, name, &count)) {
        fprintf(stderr, "Root and the enabled PianoTouch stylus service are required.\n");
        return 4;
      }
    }
    const int signals[] = {SIGINT, SIGTERM, SIGHUP};
    for (unsigned i = 0; i < 3; ++i) {
      signal(signals[i], SIG_IGN);
      auto s = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, signals[i], 0, dispatch_get_main_queue());
      if (!s) return 2;
      interrupts[i] = s;
      dispatch_source_set_event_handler(s, ^{ stop(0); });
      dispatch_activate(s);
    }
    port = IONotificationPortCreate(kIOMainPortDefault);
    if (!port) return 2;
    IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
    if (IOServiceAddMatchingNotification(port, kIOFirstMatchNotification, match(), changed, nullptr, &added) ||
        IOServiceAddMatchingNotification(port, kIOTerminatedNotification, match(), changed, nullptr, &removed))
      stop(2);
    if (forwardToDriver) {
      watchingDisplay = CGDisplayRegisterReconfigurationCallback(displayChanged, nullptr) == kCGErrorSuccess;
      if (!watchingDisplay) fprintf(stderr, "Display notifications unavailable. Polling once per second.\n");
      // SPI remains usable even without a BLE reader or a display callback.
      displayTimer = CFRunLoopTimerCreateWithHandler(nullptr, CFAbsoluteTimeGetCurrent() + 1, 1, 0, 0,
          ^(CFRunLoopTimerRef) { if (!stopping && !syncDisplay()) stop(4); });
      if (!displayTimer || !syncDisplay()) stop(4);
      CFRunLoopAddTimer(CFRunLoopGetMain(), displayTimer, kCFRunLoopDefaultMode);
    }
    bootstrap = [Bootstrap new];
    drain(added);
    drain(removed);
    reconcile();
  }
  CFRunLoopRun();
  return statusCode;
}
