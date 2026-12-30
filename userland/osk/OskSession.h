// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "PadDevice.h"

// CGSession.h specifies a numeric UID and boolean console and login flags. The private lock flag must be explicitly false.
static inline bool desktop_session_allowed(CFDictionaryRef session, CFNumberRef user, bool blocked) {
    if (!session || !user) return false;
    CFTypeRef uid = CFDictionaryGetValue(session, kCGSessionUserIDKey);
    return desktop_allowed(uid && CFGetTypeID(uid) == CFNumberGetTypeID() && CFEqual(uid, user),
                           CFDictionaryGetValue(session, kCGSessionOnConsoleKey) == kCFBooleanTrue,
                           CFDictionaryGetValue(session, kCGSessionLoginDoneKey) == kCFBooleanTrue,
                           CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked")) == kCFBooleanFalse, blocked);
}

static inline bool pad_session_allowed(CFDictionaryRef session, CFNumberRef user, bool blocked, enum PianoOskMode mode) {
    return desktop_session_allowed(session, user, blocked) && (mode == PIANO_OSK_PINNED || mode == PIANO_OSK_AUTO);
}
