// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <string.h>

namespace sm8750bio {
inline bool bootSeparator(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

template<size_t N> inline bool enabled(const char *args, const char (&key)[N]) {
    bool enabled = false;
    while (args && *args) {
        while (bootSeparator(*args)) ++args;
        const char *end = args;
        while (*end && !bootSeparator(*end)) ++end;
        const size_t n = size_t(end - args);
        if (n >= sizeof(key) - 1 && !memcmp(args, key, sizeof(key) - 1) &&
            (n == sizeof(key) - 1 || args[sizeof(key) - 1] == '=')) {
            if (enabled || n != sizeof(key) + 1 || end[-1] != '1') return 0;
            enabled = true;
        }
        args = end;
    }
    return enabled;
}

inline bool native(const char *args) {
    return enabled(args, "piano-fp") && enabled(args, "piano-fp-native");
}

// Synchronous kernel-only messages. No user pointer or caller-supplied session.
// QueryState is strictly read-only and returns kState* flags in Event::authenticator.
enum class Action { Begin, Bind, Remove, Unlock, QueryState };
inline constexpr uint64_t kStateUnlocked = 1ULL << 0;
inline constexpr uint64_t kStateEnrollActive = 1ULL << 1;
struct Event {
    Action action;
    uint32_t uid, fid;
    uint64_t session, authenticator;
};
} // namespace sm8750bio
