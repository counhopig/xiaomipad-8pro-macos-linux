// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// The driver checks privileges, power and fault status, then processes the request asynchronously.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include "args.h"

static void property(io_service_t s, CFStringRef key, char *out, size_t size)
{
  CFTypeRef v = IORegistryEntryCreateCFProperty(s, key, kCFAllocatorDefault, 0);
  out[0] = 0;
  if (!v) return;
  if (CFGetTypeID(v) == CFStringGetTypeID()) {
    if (!CFStringGetCString((CFStringRef)v, out, (CFIndex)size, kCFStringEncodingUTF8)) out[0] = 0;
  } else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
    long long n;
    if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &n)) snprintf(out, size, "%lld", n);
  }
  CFRelease(v);
}

static void show(io_service_t s)
{
  char level[16], state[160], survey[240];
  property(s, CFSTR("sm8750-torch"), level, sizeof level);
  property(s, CFSTR("sm8750-torch-state"), state, sizeof state);
  property(s, CFSTR("sm8750-torch-survey"), survey, sizeof survey);
  printf("level %s: %s\n", level[0] ? level : "?", state[0] ? state : "(no state yet)");
  if (survey[0]) printf("survey: %s\n", survey);
}

static kern_return_t request(io_service_t s, const struct arguments *a)
{
  if (a->command == FLASH) {
    const void *keys[] = {CFSTR("sm8750-torch-flash-ma"), CFSTR("sm8750-torch-flash-ms")};
    const void *values[] = {
        CFNumberCreate(kCFAllocatorDefault, kCFNumberLongLongType, &a->ma),
        CFNumberCreate(kCFAllocatorDefault, kCFNumberLongLongType, &a->ms),
    };
    if (!values[0] || !values[1]) {
      if (values[0]) CFRelease(values[0]);
      if (values[1]) CFRelease(values[1]);
      return kIOReturnNoMemory;
    }
    CFDictionaryRef d = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 2,
                                           &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFRelease(values[0]);
    CFRelease(values[1]);
    if (!d) return kIOReturnNoMemory;
    const kern_return_t r = IORegistryEntrySetCFProperties(s, d);
    CFRelease(d);
    return r;
  }
  const void *keys[] = {CFSTR("sm8750-torch-set"), CFSTR("sm8750-torch-seconds")};
  const void *values[] = {CFNumberCreate(kCFAllocatorDefault, kCFNumberLongLongType, &a->ma), NULL};
  if (!values[0]) return kIOReturnNoMemory;
  if (a->command == ON) {
    values[1] = CFNumberCreate(kCFAllocatorDefault, kCFNumberLongLongType, &a->seconds);
    if (!values[1]) {
      CFRelease(values[0]);
      return kIOReturnNoMemory;
    }
  }
  CFDictionaryRef d = CFDictionaryCreate(kCFAllocatorDefault, keys, values, values[1] ? 2 : 1,
                                        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  CFRelease(values[0]);
  if (values[1]) CFRelease(values[1]);
  if (!d) return kIOReturnNoMemory;
  const kern_return_t r = IORegistryEntrySetCFProperties(s, d);
  CFRelease(d);
  return r;
}

int main(int argc, char **argv)
{
  struct arguments args;
  if (!parse_arguments(argc, argv, &args)) {
    fprintf(stderr, "usage: piano-torch [status | on MA SECONDS | flash MA MS | off]\n"
                    "  on:    MA 10..100 (step 10), SECONDS 1..300\n"
                    "  flash: MA 25..400 (step 25), MS 10..300 (step 10, hardware safety timer)\n");
    return 2;
  }
  io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("Sm8750Torch"));
  if (!s) {
    fprintf(stderr, "piano-torch: no Sm8750Torch service (disabled by default)\n");
    return 2;
  }
  if (args.command == STATUS) {
    show(s);
    IOObjectRelease(s);
    return 0;
  }
  const kern_return_t r = request(s, &args);
  IOObjectRelease(s);
  if (r != KERN_SUCCESS) {
    fprintf(stderr, "piano-torch: request failed (%#x)%s\n", (unsigned)r,
            r == kIOReturnNotPrivileged ? " (root or console user required)"
            : r == kIOReturnUnsupported ? " (control disabled)"
            : r == kIOReturnNotReady ? " (control unavailable)" : "");
    return 1;
  }
  puts("Request queued. Check the controller with piano-torch status.");
  return 0;
}
