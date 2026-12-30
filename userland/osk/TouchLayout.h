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

// USB Keyboard/Keypad usages 04..38. A starred legend describes a physical
// ANSI position only. It makes no assertion about the active input source.
static inline char touch_reference(uint8_t usage, bool shift, bool caps) {
    static const char plain[] = "abcdefghijklmnopqrstuvwxyz1234567890     -=[]\\ ;'`,./";
    static const char upper[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()     _+{}| :\"~<>?";
    return (shift != (caps && usage <= 0x1d) ? upper : plain)[usage - 4];
}

// Only called for layout-dependent keys. Keep the error path independent
// of any partial output returned by HIToolbox.
static inline UniCharCount touch_legend(CFDataRef layout, TouchKey key, UInt32 modifiers, UniChar text[4], bool *reference) {
    UInt32 dead = 0;
    UniCharCount length = 0;
    if (layout && CFDataGetLength(layout)) {
        const OSStatus status = UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(layout), key.mac, kUCKeyActionDown,
            modifiers >> 8, LMGetKbdType(), kUCKeyTranslateNoDeadKeysMask, &dead, 4, &length, text);
        if (!status && length && length <= 4 && text[0] > ' ') return length;
    }
    *reference = true;
    text[0] = touch_reference(key.usage, modifiers & shiftKey, modifiers & alphaLock);
    text[1] = '*';
    return 2;
}
