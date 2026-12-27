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
    assert(diagCamera(false, false, NULL, -1) == CameraUnseen);
    assert(diagCamera(false, false, "complete", 36) == CameraPinsOnly);
    assert(diagCamera(false, false, "complete", -1) == CameraUnseen);
    assert(diagCamera(false, false, "unknown", 36) == CameraUnseen);
    assert(diagCamera(false, true, "complete", 36) == CameraExternalOnly);
    assert(diagCamera(true, false, NULL, -1) == CameraBuiltIn);
    assert(diagCamera(true, true, "complete", 36) == CameraBuiltIn);
    assert(diagCamera(true, true, "failed", 35) == CameraReadError);
    assert(diagCamera(false, false, "failed", 0) == CameraReadError);

    assert(diagTorch(0, false, false) == TorchUnknown);
    assert(diagTorch(9, true, true) == TorchUnknown);
    assert(diagTorch(1, false, false) == TorchNoResult);
    assert(diagTorch(1, true, false) == TorchReadOnly);
    assert(diagTorch(1, true, true) == TorchReadOnly);
    assert(diagTorch(2, true, false) == TorchNoResult);
    assert(diagTorch(2, true, true) == TorchStateOnly);
}

int main(void) {
    cameraStates();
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
    puts("PASS: camera and torch evidence, input readiness, CLI options, recording ownership, frame limits, partial/cancelled input, I/O failures and concurrent benchmarks");
}
