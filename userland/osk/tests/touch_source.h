// SPDX-License-Identifier: BSD-2-Clause-Patent
// Model the keyboard and the OSK palette as distinct TIS objects.
#include <string>
namespace source_tests {
using CFTypeRef = const void *;
using CFStringRef = const std::u16string *;
using CFIndex = size_t;
enum { kTISPropertyInputSourceCategory, kTISPropertyInputSourceIsSelected,
       kTISPropertyInputSourceIsEnabled, kTISPropertyLocalizedName, paramErr = -50, noErr = 0 };
static int palette, keyboard, yes;
static const auto kTISCategoryPaletteInputSource = &palette;
static const auto kCFBooleanTrue = &yes;
static CFTypeRef category;
static bool selected, enabled, available;
static int enables, selects, enableError, selectError, copies, releases, names;
static CFStringRef localized;
static TISInputSourceRef TISCopyCurrentKeyboardInputSource() {
    ++copies;
    return available ? &keyboard : nullptr;
}
static CFTypeRef TISGetInputSourceProperty(TISInputSourceRef ref, int property) {
    if (property == kTISPropertyLocalizedName) {
        assert(ref == &keyboard);
        return localized;
    }
    assert(ref == &palette);
    if (property == kTISPropertyInputSourceCategory) return category;
    return (property == kTISPropertyInputSourceIsSelected ? selected : enabled) ? &yes : nullptr;
}
static int TISEnableInputSourceWithOptions(TISInputSourceRef ref, unsigned options) {
    assert(ref == &palette && options == 2);
    ++enables;
    return enableError;
}
static int TISSelectInputSource(TISInputSourceRef ref) {
    assert(ref == &palette);
    ++selects;
    return selectError;
}
static bool CFEqual(CFTypeRef a, CFTypeRef b) { return a == b; }
static int CFGetTypeID(CFTypeRef ref) { return ref == localized; }
static int CFStringGetTypeID() { return 1; }
static void CFRetain(CFStringRef name) { assert(name == localized); ++names; }
static void CFRelease(TISInputSourceRef ref) { assert(ref == &keyboard); ++releases; }
static size_t CFStringGetLength(CFStringRef name) { return name->size(); }
static UniChar CFStringGetCharacterAtIndex(CFStringRef name, size_t i) { return name->at(i); }
struct Range { size_t length; };
static Range CFStringGetRangeOfComposedCharactersAtIndex(CFStringRef name, size_t i) {
    return {name->at(i) == u'e' && i + 1 < name->size() && name->at(i + 1) == 0x301 ? 2u : 1u};
}
#include "../TouchSource.h"

static void testSources() {
    assert(touch_select_palette(nullptr) == paramErr);
    assert(touch_select_palette(&palette) == paramErr);
    category = &keyboard;
    assert(touch_select_palette(&palette) == paramErr);
    category = &palette;
    selected = true;
    assert(!touch_select_palette(&palette));
    assert(!enables && !selects);
    selected = false;
    enableError = -1;
    assert(touch_select_palette(&palette) == -1 && enables == 1 && !selects);
    enableError = 0;
    selectError = -2;
    assert(touch_select_palette(&palette) == -2 && enables == 2 && selects == 1);
    enabled = true;
    selectError = 0;
    assert(!touch_select_palette(&palette) && enables == 2 && selects == 2);

    assert(!touch_copy_source_name(false) && !copies);
    assert(!touch_copy_source_name(true) && copies == 1 && !releases);
    available = true;
    assert(!touch_copy_source_name(true) && releases == 1);
    const std::u16string abc = u"ABC", pinyin = u"拼音", longName = u"1234567e\u0301xyz";
    for (auto name : {&abc, &pinyin, &longName}) {
        localized = name;
        auto current = touch_copy_source_name(true);
        assert(current == name);
        assert(touch_source_prefix(current) == (name == &longName ? 9 : name->size()));
    }
    assert(names == 3 && releases == 4);
    for (std::u16string name : {u"", u"/Users/example", u"long name/path", u"a\nb", u"a\\b"})
        assert(!touch_source_prefix(&name));
    available = false;
    assert(!touch_copy_source_name(true));
}
}
