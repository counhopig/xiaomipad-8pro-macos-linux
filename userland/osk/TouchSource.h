// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// Only a palette can coexist with the user's chosen keyboard or IME.
static inline OSStatus touch_select_palette(TISInputSourceRef source) {
    if (!source) return paramErr;
    CFTypeRef category = TISGetInputSourceProperty(source, kTISPropertyInputSourceCategory);
    if (!category || !CFEqual(category, kTISCategoryPaletteInputSource)) return paramErr;
    if (TISGetInputSourceProperty(source, kTISPropertyInputSourceIsSelected) == kCFBooleanTrue) return noErr;
    if (TISGetInputSourceProperty(source, kTISPropertyInputSourceIsEnabled) != kCFBooleanTrue) {
        OSStatus error = TISEnableInputSourceWithOptions(source, 2);
        if (error) return error;
    }
    return TISSelectInputSource(source);
}

// The layout used to translate keycaps can be shared by several input methods.
static inline CFStringRef touch_copy_source_name(bool desktop) {
    if (!desktop) return NULL;
    TISInputSourceRef source = TISCopyCurrentKeyboardInputSource();
    if (!source) return NULL;
    CFStringRef name = (CFStringRef)TISGetInputSourceProperty(source, kTISPropertyLocalizedName);
    if (name && CFGetTypeID(name) == CFStringGetTypeID()) CFRetain(name);
    else name = NULL;
    CFRelease(source);
    return name;
}

// Limit the split Space cap to eight composed characters plus an ellipsis.
// Reject paths and multiline names even if the separator would be clipped.
static inline CFIndex touch_source_prefix(CFStringRef name) {
    CFIndex length = CFStringGetLength(name), end = 0;
    for (CFIndex i = 0; i < length; ++i) {
        UniChar c = CFStringGetCharacterAtIndex(name, i);
        if (c < ' ' || c == '/' || c == '\\' || c == 0x2028 || c == 0x2029) return 0;
    }
    for (unsigned n = 0; n < 8 && end < length; ++n)
        end += CFStringGetRangeOfComposedCharactersAtIndex(name, end).length;
    return end;
}
