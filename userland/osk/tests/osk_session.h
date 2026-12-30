// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../PadDevice.h"
#include <cassert>
#include <map>
#include <string>

// Supply only the CF value and dictionary operations used by the production reader.
namespace session_test {
struct Value {
    enum Type { Number, Boolean, String } type;
    double number;
};
using CFTypeRef = const Value *;
using CFNumberRef = CFTypeRef;
using Dictionary = std::map<std::string, CFTypeRef>;
using CFDictionaryRef = const Dictionary *;
constexpr Value yes{Value::Boolean, 1}, no{Value::Boolean, 0};
constexpr CFTypeRef kCFBooleanTrue = &yes, kCFBooleanFalse = &no;
constexpr const char *CFSTR(const char *s) { return s; }
// CoreGraphics/CGSession.h
constexpr auto kCGSessionUserIDKey = "kCGSSessionUserIDKey";
constexpr auto kCGSessionOnConsoleKey = "kCGSSessionOnConsoleKey";
constexpr auto kCGSessionLoginDoneKey = "kCGSSessionLoginDoneKey";
inline CFTypeRef CFDictionaryGetValue(CFDictionaryRef dict, const char *key) {
    const auto entry = dict->find(key);
    return entry == dict->end() ? nullptr : entry->second;
}
inline Value::Type CFGetTypeID(CFTypeRef value) { return value->type; }
inline Value::Type CFNumberGetTypeID() { return Value::Number; }
inline bool CFEqual(CFTypeRef a, CFTypeRef b) { return a->type == b->type && a->number == b->number; }

#include "../OskSession.h"
}  // namespace session_test

static void testSessionFields() {
    using namespace session_test;
    // Distinct objects for the same UID. The invalid UID samples would match after truncation or narrowing.
    const Value user{Value::Number, 1}, uid = user, fraction{Value::Number, 1.5}, wide{Value::Number, UINT32_MAX + 2.0};
    const Value zero{Value::Number, 0}, text{Value::String, 1};
    const char *lock = "CGSSessionScreenIsLocked";
    const Dictionary valid{{kCGSessionUserIDKey, &uid}, {kCGSessionOnConsoleKey, kCFBooleanTrue},
                           {kCGSessionLoginDoneKey, kCFBooleanTrue}, {lock, kCFBooleanFalse}};
    for (auto mode : {PIANO_OSK_AUTO, PIANO_OSK_PINNED}) {
        const auto allowed = [&](const Dictionary &session) { return pad_session_allowed(&session, &user, false, mode); };
        assert(allowed(valid));
        assert(!pad_session_allowed(nullptr, &user, false, mode));
        assert(!pad_session_allowed(&valid, nullptr, false, mode));
        assert(!pad_session_allowed(&valid, &user, true, mode));
        assert(!allowed({}));
        Dictionary missingLock = valid;
        missingLock.erase(lock);
        assert(!allowed(missingLock));
        for (auto key : {kCGSessionUserIDKey, kCGSessionOnConsoleKey, kCGSessionLoginDoneKey}) {
            Dictionary missing = valid;
            missing.erase(key);
            assert(!allowed(missing));
        }
        const auto reject = [&](const char *key, CFTypeRef value) {
            Dictionary changed = valid;
            changed[key] = value;
            assert(!allowed(changed));
        };
        for (auto bad : {&zero, &wide, &fraction, &text, kCFBooleanTrue}) reject(kCGSessionUserIDKey, bad);
        for (auto key : {kCGSessionOnConsoleKey, kCGSessionLoginDoneKey})
            for (auto bad : {kCFBooleanFalse, &uid, &text}) reject(key, bad);
        for (auto bad : {kCFBooleanTrue, &zero, &text}) reject(lock, bad);
    }
    assert(desktop_session_allowed(&valid, &user, false));
    assert(!desktop_session_allowed(&valid, &user, true));
    assert(!pad_session_allowed(&valid, &user, false, PIANO_OSK_MANUAL));
    assert(!pad_session_allowed(&valid, &user, false, PIANO_OSK_ALWAYS));
}
