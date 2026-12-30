// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// A login session can have no layout source yet. Keep the data alive
// independently of the source while translating the key legends.
static inline CFDataRef touch_copy_layout(void) {
    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    if (!source) return NULL;
    CFDataRef data = (CFDataRef)TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData);
    if (data) CFRetain(data);
    CFRelease(source);
    return data;
}
