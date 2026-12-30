// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "PadDevice.h"

// CGSession.h specifies a numeric UID and boolean console and login flags. The private lock flag must be explicitly false.
static inline bool pad_session_allowed(CFDictionaryRef session, CFNumberRef user, bool blocked, enum PianoOskMode mode) {
    if (!session || !user) return false;
    CFTypeRef uid = CFDictionaryGetValue(session, kCGSessionUserIDKey);
    return pad_allowed(uid && CFGetTypeID(uid) == CFNumberGetTypeID() && CFEqual(uid, user),
                       CFDictionaryGetValue(session, kCGSessionOnConsoleKey) == kCFBooleanTrue,
                       CFDictionaryGetValue(session, kCGSessionLoginDoneKey) == kCFBooleanTrue,
                       CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked")) == kCFBooleanFalse,
                       blocked, mode);
}
