// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>

// sm8750-rotated.m reloadPrefs treats an unconfigured lock as off. After
// an explicit write, absence is never confirmation of an unlock.
#define ROTATION_DOMAIN CFSTR("org.piano.sm8750-rotated")
#define ROTATION_PREFS_CHANGED "org.piano.sm8750-rotated.prefs"

static inline BOOL rotationLocked(BOOL *locked, BOOL allowDefault) {
    if (!CFPreferencesAppSynchronize(ROTATION_DOMAIN)) return NO;
    CFTypeRef value = CFPreferencesCopyAppValue(CFSTR("Locked"), ROTATION_DOMAIN);
    if (!value) {
        if (!allowDefault) return NO;
        *locked = NO;
        return YES;
    }
    BOOL valid = CFGetTypeID(value) == CFBooleanGetTypeID();
    if (valid) *locked = CFBooleanGetValue((CFBooleanRef)value);
    CFRelease(value);
    return valid;
}
