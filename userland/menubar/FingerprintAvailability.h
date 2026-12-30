// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../fingerprint/PianoFingerprintAbi.h"
#include "../fingerprint/piano_ipc.h"
#include <string.h>
#include <sys/stat.h>

// Match install.sh's root-owned 0755 CLI, excluding all special permission bits.
static inline bool fingerprintHelperSafe(const struct stat *cli) {
    return S_ISREG(cli->st_mode) && cli->st_uid == 0 && (cli->st_mode & 07777) == 0755;
}

typedef enum {
    FingerprintDisabled, FingerprintNoDriver, FingerprintABI, FingerprintNoHelper,
    FingerprintUnreachable, FingerprintDenied, FingerprintError, FingerprintReachable
} FingerprintState;

// Mirror fingerprintBootMode in PianoFingerprintGpio.h, including duplicate rejection.
static inline FingerprintState fingerprintAvailability(const char *args, bool driver,
                                                       uint64_t abi, int (*ping)(void)) {
    if (!args) return driver ? FingerprintError : FingerprintNoDriver;
    bool enabled = false;
    const char key[] = "piano-fp";
    const size_t length = sizeof(key) - 1;
    const char *spaces = " \t\r\n";
    while (*args) {
        args += strspn(args, spaces);
        size_t n = strcspn(args, spaces);
        if (n >= length && !memcmp(args, key, length) && (n == length || args[length] == '=')) {
            if (enabled || n != length + 2 || args[n - 1] != '1') return FingerprintDisabled;
            enabled = true;
        }
        args += n;
    }
    if (!enabled) return FingerprintDisabled;
    if (!driver) return FingerprintNoDriver;
    if (abi != PIANO_FP_ABI_VERSION) return FingerprintABI;
    switch (ping()) {
        case -1: return FingerprintNoHelper;
        case FP_UNAVAILABLE: return FingerprintUnreachable;
        case FP_DENIED: return FingerprintDenied;
        case FP_SUCCESS: return FingerprintReachable;
        default: return FingerprintError;
    }
}

static inline bool fpRenameValid(const char *bytes, size_t length) {
    char name[FP_NAME_BYTES] = {0};
    if (!length || length >= sizeof(name) || memchr(bytes, 0, length)) return false;
    memcpy(name, bytes, length);
    return strspn(name, " ") < length && fp_name_valid(name);
}
static inline bool fpCanToggle(unsigned flags, size_t count) {
    return count && (flags & FP_PAM_INSTALLED);
}
static inline int fpCompletion(uint64_t ticket, uint64_t current, FpReply r, bool summary, size_t count) {
    if (ticket != current) return -1;
    if (r.version != FP_VERSION || r.frame != FP_RESULT) return FP_UNAVAILABLE;
    return summary && r.code == FP_SUCCESS && count != r.value ? FP_FAILED : (int)r.code;
}
