// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _XOPEN_SOURCE 700
#include "FingerprintAvailability.h"
#include <assert.h>

static int calls, result;
static int ping(void) { ++calls; return result; }

static void management(void) {
    FpReply summary = {.version = FP_VERSION, .frame = FP_RESULT, .value = 2};
    assert(fpCompletion(11, 11, summary, true, 2) == FP_SUCCESS);
    assert(fpCompletion(11, 12, summary, true, 2) == -1);
    assert(fpCompletion(11, 11, summary, true, 1) == FP_FAILED);
    assert(fpCompletion(11, 11, summary, false, 0) == FP_SUCCESS);
    summary.code = FP_BUSY;
    assert(fpCompletion(11, 11, summary, true, 0) == FP_BUSY);
    assert(fpCompletion(11, 12, summary, false, 0) == -1);
    summary.code = FP_DENIED;
    assert(fpCompletion(11, 11, summary, false, 0) == FP_DENIED);
    summary.code = FP_UNAVAILABLE;
    assert(fpCompletion(11, 11, summary, true, 0) == FP_UNAVAILABLE);
    assert(fpCompletion(11, 11, (FpReply){0}, false, 0) == FP_UNAVAILABLE);
    summary.code = FP_SUCCESS;
    summary.frame = FP_PROGRESS;
    assert(fpCompletion(11, 11, summary, false, 0) == FP_UNAVAILABLE);
    summary.frame = FP_RESULT;
    summary.version++;
    assert(fpCompletion(11, 11, summary, true, 2) == FP_UNAVAILABLE);
    for (unsigned flags = 0; flags < 16; ++flags) {
        assert(!fpCanToggle(flags, 0));
        assert(fpCanToggle(flags, 1) == !!(flags & FP_PAM_INSTALLED));
    }
}

int main(void) {
    management();
    const char exact[] = "指指指指指指指" "指指指指指指指" "指指指指指指指";
    char over[67];
    strcpy(over, exact);
    strcat(over, "指");
    assert(strlen(exact) == 63 && strlen(over) == 66);
    assert(!fpRenameValid("", 0));
    assert(!fpRenameValid("   ", 3));
    assert(!fpRenameValid(" \t ", 3));
    assert(!fpRenameValid("a\0b", 3));
    assert(!fpRenameValid("a\u202eb", 5));
    assert(!fpRenameValid("\xff", 1));
    assert(fpRenameValid(exact, strlen(exact)));
    assert(!fpRenameValid(over, strlen(over)));
    over[63] = 'a';
    assert(!fpRenameValid(over, 64));
    struct stat cli = {.st_mode = S_IFREG | 0755};
    assert(fingerprintHelperSafe(&cli));
    const unsigned unsafe[] = {S_ISUID, S_ISGID, S_IWGRP, S_IWOTH};
    for (size_t i = 0; i < sizeof(unsafe) / sizeof(*unsafe); ++i) {
        cli.st_mode = S_IFREG | 0755 | unsafe[i];
        assert(!fingerprintHelperSafe(&cli));
    }
    cli.st_mode = S_IFLNK | 0755;
    assert(!fingerprintHelperSafe(&cli));
    cli.st_mode = S_IFREG | 0755;
    cli.st_uid = 501;
    assert(!fingerprintHelperSafe(&cli));

    const char *on = "quiet\tpiano-fp=1\r\nother";
    assert(fingerprintAvailability("", false, 0, ping) == FingerprintDisabled);
    assert(fingerprintAvailability("piano-fp=0", true, 2, ping) == FingerprintDisabled);
    assert(fingerprintAvailability("piano-fp=1 piano-fp=1", true, 2, ping) == FingerprintDisabled);
    assert(fingerprintAvailability("piano-fp=1 piano-fp", true, 2, ping) == FingerprintDisabled);
    assert(fingerprintAvailability("xpiano-fp=1 piano-fp=10", true, 2, ping) == FingerprintDisabled);
    assert(fingerprintAvailability(NULL, false, 0, ping) == FingerprintNoDriver);
    assert(fingerprintAvailability(on, false, 0, ping) == FingerprintNoDriver);
    assert(fingerprintAvailability(on, true, 0, ping) == FingerprintABI);
    assert(fingerprintAvailability(on, true, 3, ping) == FingerprintABI);
    assert(!calls);
    result = -1;
    assert(fingerprintAvailability(on, true, 2, ping) == FingerprintNoHelper);
    result = FP_DENIED;
    assert(fingerprintAvailability(on, true, 2, ping) == FingerprintDenied);
    result = FP_UNAVAILABLE; // Installed CLI, no launchd socket (fp_exchange).
    assert(fingerprintAvailability(on, true, 2, ping) == FingerprintUnreachable);
    result = FP_INVALID;
    assert(fingerprintAvailability(on, true, 2, ping) == FingerprintError);
    result = FP_SUCCESS;
    assert(fingerprintAvailability(on, true, 2, ping) == FingerprintReachable);
    assert(calls == 5);
}
