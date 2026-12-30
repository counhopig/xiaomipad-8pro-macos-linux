// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the daemon's port setup and policy against a registry that starts empty.
#include "check.h"
#include "AutoRotate.h"
#include <stdbool.h>

typedef unsigned io_service_t, io_iterator_t, io_object_t, CGDirectDisplayID;
typedef int kern_return_t, Boolean, CFIndex;
typedef void *IONotificationPortRef, *CFRunLoopSourceRef, *CFRunLoopTimerRef;
typedef const int *CFNumberRef;
enum { KERN_SUCCESS, KERN_FAILURE };
static int registry, power, destroyed, deregistered, closed, added;
static unsigned gRootPower;
static IONotificationPortRef fakeSource;
#define IONotificationPortCreate(main) (&registry)
#define IONotificationPortGetRunLoopSource(port) fakeSource
#define CFRunLoopAddSource(loop, src, mode) do { ++added; CHECK((src) != NULL); } while (0)
#define IORegisterForSystemPower(ctx, port, callback, notifier) (*(port) = &power, *(notifier) = 7, 42)
#define IODeregisterForSystemPower(notifier) do { CHECK(*(notifier) == 7 && !destroyed); ++deregistered; } while (0)
#define IOServiceClose(root) do { CHECK((root) == 42); ++closed; } while (0)
#define IONotificationPortDestroy(port) do { destroyed |= (port) == &registry ? 1 : 2; } while (0)

static ParAgent gAgent;
static int gLevel = 3, gTestEdges, published, touch, audio, writes;
static struct { int ready; } gMp;
static uint64_t tick;
static double nextFire;
#define nowMs() tick
#define IOServiceMatching(cls) (cls)
#define IOServiceGetMatchingService(main, cls) lookup(cls)
#define IOObjectRelease(service) ((void)(service))
#define CFNumberCreate(alloc, type, value) (value)
#define IORegistryEntrySetCFProperty(s, key, n) record(s, *n)
#define CFRelease(n) ((void)(n))
#define readNumber(service, key, out) ((service) == 2 ? (*(out) = audio, 1) : 0)
#define readEdge(service) PS_EDGE_NONE
#define panelDisplay() 1
#define degreesShown(display) 90
#define CGDisplayIsBuiltin(display) 1
#define CGDisplayIsAsleep(display) 0
#define onConsole() 1
#define applyRotation(display, angle, why, size) (abort(), 0)
#define CFPreferencesAppSynchronize(app) ((void)0)
#define CFPreferencesGetAppIntegerValue(key, app, valid) 0
#define CFRunLoopTimerSetNextFireDate(timer, when) (nextFire = (when))
#define CFAbsoluteTimeGetCurrent() 0
static void note(const char *format, ...) { (void)format; }

static unsigned lookup(const char *cls)
{
    if (!published) return 0;
    if (!strcmp(cls, "PianoAudio")) return 2;
    return !strcmp(cls, "PianoTouch") ? published : 0;
}

static int record(unsigned service, int degrees)
{
    ++writes;
    if (service == 2) audio = degrees;
    else touch = degrees;
    return KERN_SUCCESS;
}

#include "daemon_policy.h"

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    if (!strcmp(argv[1], "registry")) {
        startRegistry();
        CHECK(!gPort && destroyed == 1 && !added);
        CHECK(needsPoll(&gDisplay));
        puts("PASS registry port destroyed without a run-loop source");
        return 0;
    }
    if (!strcmp(argv[1], "ports")) {
        startPower();
        CHECK(!gRootPower && !gPowerPort && deregistered == 1 && closed == 1 && destroyed == 2);
        CHECK(!added);
        fakeSource = &registry;
        startRegistry();
        startPower();
        CHECK(gPort && gPowerPort && added == 2 && gRootPower == 42);
        puts("PASS missing run-loop sources and live ports");
        return 0;
    }
    ParConfig cfg;
    par_defaults(&cfg);
    par_init(&gAgent, &cfg);
    CHECK(!gPort && !gTouch.matching && !gAudio.matching);
    // Let pushTouch exhaust its three retries at the same angle.
    for (tick = 1; tick <= 10001; tick += 5000) {
        readInputs();
        runPolicy();
    }
    CHECK(!writes && gAgent.touch == 90);
    published = 1;
    readInputs();
    runPolicy();
    CHECK(touch == 90 && audio == 90 && writes == 2);
    readInputs();
    runPolicy();
    CHECK(writes == 2);
    published = 3;
    readInputs();
    runPolicy();
    CHECK(writes == 3);
    // Even with working input notifications, missing output watches need a timer.
    gTimer = &registry;
    gSensors.matching = gKeyboard.matching = 1;
    runPolicy();
    CHECK(nextFire == 0.25);
    puts("PASS late touch and audio publication, stable services and touch replacement");
}
