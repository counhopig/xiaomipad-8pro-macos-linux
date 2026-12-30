// SPDX-License-Identifier: BSD-2-Clause-Patent
#define _XOPEN_SOURCE 700
#include "FingerprintAvailability.h"
#include <assert.h>

static int calls, result;
static int ping(void) { ++calls; return result; }

int main(void) {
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
