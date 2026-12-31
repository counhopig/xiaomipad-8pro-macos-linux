// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-MITNC-1.1
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "CameraState.h"
#include "DeviceState.h"

// Only SDK symbols are used by the reducer. No system permission or radio access.
typedef enum { CBManagerAuthorizationNotDetermined, CBManagerAuthorizationRestricted,
               CBManagerAuthorizationDenied, CBManagerAuthorizationAllowedAlways } CBManagerAuthorization;
typedef enum { CBManagerStateUnknown, CBManagerStateResetting, CBManagerStateUnsupported,
               CBManagerStateUnauthorized, CBManagerStatePoweredOff, CBManagerStatePoweredOn } CBManagerState;
typedef enum { DiagStatusOK, DiagStatusWarn, DiagStatusFail, DiagStatusUnavailable } DiagStatus;
#include "BluetoothState.h"
#include "InputState.h"
#include "Options.h"
#include "Recording.h"

static void inputStates(void) {
    assert(diagInputStage(0xfffffffbU) == -5);
    assert(diagInputStage(-6) == -6);
    assert(diagTouchState(2, 0, 0) == DiagInputPending);
    assert(diagTouchState(1, 7, 20) == DiagInputPending);
    assert(diagTouchState(2, 6, 1) == DiagInputPending);
    assert(diagTouchState(2, 7, 0) == DiagInputPending);
    assert(diagTouchState(2, 7, 1) == DiagInputReady);
    assert(diagTouchState(2, -5, 0) == DiagInputFailed);
    assert(diagCoverState(2, 0, 0, -1, NULL) == DiagInputPending);
    assert(diagCoverState(1, 6, 2, 1, "ok") == DiagInputPending);
    assert(diagCoverState(2, 5, 2, 1, "ok") == DiagInputPending);
    assert(diagCoverState(2, diagInputStage(0xfffffffbU), 0, 0, NULL) == DiagInputFailed);
    assert(diagCoverState(2, 6, 0, 0, "detached") == DiagInputPending);
    assert(diagCoverState(2, 6, 1, 0, "detached") == DiagInputPending);
    assert(diagCoverState(2, 6, 1, 1, "ok") == DiagInputPending);
    assert(diagCoverState(2, 6, 2, -1, "detached") == DiagInputPending);
    assert(diagCoverState(2, 6, 2, 1, NULL) == DiagInputPending);
    assert(diagCoverState(2, 6, 2, 0, "ok") == DiagInputPending);
    assert(diagCoverState(2, 6, 2, 1, "detached") == DiagInputPending);
    assert(diagCoverState(2, 6, 2, 0, "failed") == DiagInputFailed);
    assert(diagCoverState(2, 6, 2, 0, "detached") == DiagInputDetached);
    assert(diagCoverState(2, 6, 2, 1, "ok") == DiagInputReady);
    assert(!diagCheckTrackpad(DiagInputDetached, 1, 0, 0, 3));
    assert(!diagCheckTrackpad(DiagInputPending, 1, 0, -1, -1));
    assert(!diagCheckTrackpad(DiagInputReady, 0, 0, 0, -1));
    assert(!diagCheckTrackpad(DiagInputReady, -1, 0, -1, -1));
    assert(diagCheckTrackpad(DiagInputReady, 1, 0, 1, 0));
    assert(diagCheckTrackpad(DiagInputReady, 1, 1, 0, 0));
    assert(diagCheckTrackpad(DiagInputReady, 1, 1, 1, 2));
    assert(!diagCheckTrackpad(DiagInputReady, 1, 1, -1, -1));
    assert(!diagCheckTrackpad(DiagInputReady, 1, 1, 1, 0));
    assert(diagButtonState(0) == DiagInputPending);
    assert(diagButtonState(6) == DiagInputReady);
    assert(diagButtonState(diagInputStage(0xfffffffdu)) == DiagInputFailed);
}

static void options(void) {
    DiagOptions parsed;
    assert(diagParseOptions(1, (const char *[]){"hardware-diag"}, &parsed));
    assert(!parsed.json && !parsed.bench && !parsed.help);
    assert(diagParseOptions(2, (const char *[]){"hardware-diag", "--json"}, &parsed));
    assert(parsed.json && !parsed.bench && !parsed.help);
    assert(diagParseOptions(2, (const char *[]){"hardware-diag", "--bench"}, &parsed));
    assert(!parsed.json && parsed.bench && !parsed.help);
    assert(diagParseOptions(3, (const char *[]){"hardware-diag", "--json", "--bench"}, &parsed));
    assert(parsed.json && parsed.bench && !parsed.help);
    assert(diagParseOptions(3, (const char *[]){"hardware-diag", "--bench", "--json"}, &parsed));
    assert(parsed.json && parsed.bench && !parsed.help);
    assert(diagParseOptions(3, (const char *[]){"hardware-diag", "--bench", "-h"}, &parsed) && parsed.help);
    assert(diagParseOptions(3, (const char *[]){"hardware-diag", "--help", "--bench"}, &parsed) && parsed.help);
    assert(!diagParseOptions(3, (const char *[]){"hardware-diag", "--bad", "--bench"}, &parsed));
    assert(!diagParseOptions(3, (const char *[]){"hardware-diag", "--bench", "--bad"}, &parsed));
    assert(!diagParseOptions(3, (const char *[]){"hardware-diag", "--bad", "--help"}, &parsed));
    assert(!diagParseOptions(3, (const char *[]){"hardware-diag", "--help", "--bad"}, &parsed));
}

static void recording(void) {
    DiagRecording record = {0};
    assert(!diagBeginRecording(&record, 0, false));
    assert(diagBeginRecording(&record, 48000 * 3, false));
    assert(!diagBeginRecording(&record, 1, true));  // duplicate click
    assert(diagRecordBytes(&record, 3) == 2);
    assert(diagRecordBytes(&record, 48000 * 3 * 2) == 48000 * 3 * 2 - 2);
    assert(diagRecordBytes(&record, 2) == 0);      // timer dispatched late
    assert(diagEndRecording(&record));             // close a one-shot input
    assert(diagRecordBytes(&record, 32) == 0);     // callbacks after cancel
    assert(!diagEndRecording(&record));
    assert(diagBeginRecording(&record, 20, false));
    assert(diagEndRecording(&record));             // no samples
    assert(diagBeginRecording(&record, 20, true));
    assert(diagRecordBytes(&record, 6) == 6);
    assert(record.captured == 3);
    assert(!diagEndRecording(&record));            // leave explicit monitoring on
    assert(diagBeginRecording(&record, 20, false));
    assert(!record.captured);
    assert(diagEndRecording(&record));
}

enum failure { NONE, CACHE, WRITE, SYNC, SEEK, READ, CLOSE };
static _Thread_local enum failure inject;
static _Thread_local int opened = -1;
#ifndef F_NOCACHE
#define F_NOCACHE 1
#endif

// Linux has no F_NOCACHE. Exercise the production call and error path, not
// Darwin's caching policy. Real file descriptors and read/write on both OSes.
static int checkCache(int fd, int op, int value) {
    struct stat st;
    assert(fstat(fd, &st) == 0 && st.st_nlink == 0);
    assert(op == F_NOCACHE && value == 1 && opened == -1);
    opened = fd;
    return inject == CACHE ? -1 : 0;
}

static int checkClose(int fd) {
    assert(opened == fd && close(fd) == 0);
    opened = -1;
    return inject == CLOSE ? -1 : 0;
}

#define fcntl checkCache
#define close checkClose
#define write(fd, data, count) (inject == WRITE ? 0 : write(fd, data, count))
#define fsync(fd) (inject == SYNC ? -1 : fsync(fd))
#define lseek(fd, pos, mode) (inject == SEEK ? -1 : lseek(fd, pos, mode))
#define read(fd, data, count) (inject == READ ? 0 : read(fd, data, count))
#include "StorageBenchmark.h"

static void *benchmark(void *arg) {
    char *pattern = arg;
    double w = 0, r = 0;
    const char *error = diagBenchmark(pattern, &w, &r);
    assert(opened == -1 && access(pattern, F_OK) < 0);
    assert((error != NULL) == (inject != NONE));
    if (!error) assert(w > 0 && r > 0);
    return NULL;
}

static void cameraStates(void) {
    DiagCameras c = {0};
    diagCountCamera(&c, false, 1, false);
    diagCountCamera(&c, false, 2, false);
    assert(c.piano == 3 && c.external == 2 && !c.otherExternal);
    diagCountCamera(&c, false, 0, false);
    assert(c.external == 3 && c.otherExternal == 1);
    diagCountCamera(&c, true, 0, false);
    assert(c.builtIn == 1 && c.otherBuiltIn == 1);
    c = (DiagCameras){0};
    diagCountCamera(&c, false, 0, true);
    assert(!c.piano && c.external == 1 && !c.otherExternal);
    assert(diagCamera(c.piano, c.otherBuiltIn, c.otherExternal, NULL, -1) == CameraUnseen);
    assert(diagCamera(0, false, false, NULL, -1) == CameraUnseen);
    assert(diagCamera(0, false, false, "complete", 36) == CameraPinsOnly);
    assert(diagCamera(0, false, false, "complete", -1) == CameraUnseen);
    assert(diagCamera(0, false, false, "unknown", 36) == CameraUnseen);
    assert(diagCamera(0, false, true, "complete", 36) == CameraExternalOnly);
    assert(diagCamera(0, true, false, NULL, -1) == CameraBuiltIn);
    assert(diagCamera(0, true, true, "complete", 36) == CameraBuiltIn);
    assert(diagCamera(0, true, true, "failed", 35) == CameraReadError);
    assert(diagCamera(0, false, false, "failed", 0) == CameraReadError);

    assert(diagCamera(1, false, true, NULL, -1) == CameraPartial);
    assert(diagCamera(2, true, false, "complete", 36) == CameraPartial);
    assert(diagCamera(3, false, true, "complete", 36) == CameraPair);
    assert(diagCamera(3, false, false, "failed", 35) == CameraReadError);

    const char *ok = "4ch rev 01 off; APID 1 owner EE 0; ch0/ch1 itarget 0/0 ires 00 clamp 0; status 00 00 00; writable";
    assert(diagTorch(0, NULL, NULL) == TorchUnknown);
    assert(diagTorch(9, ok, "off") == TorchUnknown);
    assert(diagTorch(1, NULL, NULL) == TorchNoResult);
    assert(diagTorch(1, ok, NULL) == TorchReadOnly);
    assert(diagTorch(1, ok, "off") == TorchReadOnly);
    assert(diagTorch(2, ok, NULL) == TorchNoResult);
    assert(diagTorch(2, NULL, "off") == TorchNoResult);
    assert(diagTorch(2, ok, "off") == TorchReady);
    assert(diagTorch(2, ok, "off (the flash pulse completed)") == TorchReady);
    assert(diagTorch(2, ok, "on 10 mA (2 x 5 mA, itarget 0), off in 1 s") == TorchReady);
    assert(diagTorch(2, ok, "flash 25 mA (2 x 12.5 mA, itarget 0, hw-timer 100 ms), off in 90 ms") == TorchReady);
    assert(diagTorch(2, ok, "flash error") == TorchFault);
    assert(diagTorch(2, ok, "off (a write or its read-back failed)") == TorchFault);
    assert(diagTorch(2, ok, "off unconfirmed (timeout)") == TorchFault);
    assert(diagTorch(2, ok, "unavailable: no write channel") == TorchFault);
    assert(diagTorch(2, "4ch rev 01 off; status 00 00 00; not writable", "off") == TorchFault);
    assert(diagTorch(2, "4ch rev 01 off; status 00 10 00; writable", "off") == TorchFault);
    assert(diagTorch(2, "no flash module", "off") == TorchFault);
    assert(diagTorch(2, "unknown", "off") == TorchNoResult);
}

static void deviceStates(void) {
    // No USB accessory is required on a booted tablet.
    assert(diagUfs(false, 1, false));
    assert(diagUfs(true, -1, false));
    assert(!diagUfs(true, 0, false));
    assert(!diagUfs(false, -1, false));
    assert(!diagUfs(false, 1, true));
    assert(diagH4(1, true, true));
    assert(diagH4(1, false, false));
    assert(diagH4(-1, true, true));
    assert(!diagH4(0, true, true));
    assert(!diagH4(-1, true, false));
    assert(!diagH4(-1, false, true));
    assert(!diagH4(-1, false, false));
    CBManagerAuthorization allowed = CBManagerAuthorizationAllowedAlways;
    assert(diagBle(CBManagerAuthorizationNotDetermined, CBManagerStateUnknown) == BleWaiting);
    assert(diagBle(CBManagerAuthorizationDenied, CBManagerStatePoweredOn) == BleDenied);
    assert(diagBle(CBManagerAuthorizationRestricted, CBManagerStateUnauthorized) == BleRestricted);
    assert(diagBle(allowed, CBManagerStatePoweredOff) == BleOff);
    assert(diagBle(allowed, CBManagerStatePoweredOn) == BleOn);
    assert(diagBle(allowed, CBManagerStateUnknown) == BleStarting);
    assert(diagBle(allowed, CBManagerStateUnauthorized) == BleDenied);
    assert(diagBle(allowed, CBManagerStateUnsupported) == BleUnsupported);
    assert(diagBle(allowed, CBManagerStateResetting) == BleResetting);
    DiagStatus ready = diagH4(1, true, true) ? DiagStatusOK : DiagStatusUnavailable;
    for (int auth = CBManagerAuthorizationNotDetermined; auth <= CBManagerAuthorizationAllowedAlways; ++auth) {
        for (int state = CBManagerStateUnknown; state <= CBManagerStatePoweredOn; ++state) {
            DiagBleState ble = diagBle(auth, state);
            assert(diagBluetoothStatus(ready, ble) == DiagStatusOK);
            assert(diagBluetoothStatus(DiagStatusWarn, ble) == DiagStatusWarn);
            assert(diagBluetoothStatus(DiagStatusUnavailable, ble) ==
                   (ble == BleOn ? DiagStatusOK : DiagStatusUnavailable));
        }
    }
    assert(!diagPowerWarning(false, false, 100, 0));
    assert(!diagPowerWarning(false, false, 100, 1));
    assert(diagPowerWarning(false, false, 100, 2));
    assert(diagPowerWarning(false, false, 100, 3));
    assert(!diagLiquidWarning(0, 0));
    assert(!diagLiquidWarning(1, 0));
    assert(diagLiquidWarning(0, 1));
    assert(diagLiquidWarning(1, UINT32_MAX));
    assert(diagLiquidWarning(-1, 0));
    assert(diagLiquidWarning(0, -1));
    assert(diagLiquidWarning(2, 0));
    assert(!diagPowerWarning(false, false, 100, -1));
    assert(!diagPowerWarning(false, false, -1, -1));
    assert(diagPowerWarning(true, false, 100, -1));
    assert(diagPowerWarning(false, true, 100, -1));
    assert(diagPowerWarning(false, false, 80, -1));
}

int main(void) {
    cameraStates();
    deviceStates();
    inputStates();
    options();
    recording();
    char bad[] = "no-directory/bench-XXXXXX";
    double w, r;
    assert(diagBenchmark(bad, &w, &r));
    for (inject = CACHE; inject <= CLOSE; ++inject) {
        char pattern[] = "bench-XXXXXX";
        benchmark(pattern);
    }
    char a[] = "bench-XXXXXX", b[] = "bench-XXXXXX";
    pthread_t first, second;
    assert(pthread_create(&first, NULL, benchmark, a) == 0);
    assert(pthread_create(&second, NULL, benchmark, b) == 0);
    assert(pthread_join(first, NULL) == 0 && pthread_join(second, NULL) == 0);
    assert(strcmp(a, b) != 0);
    puts("PASS: storage, Bluetooth, power, camera and torch evidence, input readiness, CLI options, recording ownership, frame limits, partial/cancelled input, I/O failures and concurrent benchmarks");
}
