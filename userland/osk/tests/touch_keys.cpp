// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for where the touch keyboard's keys are and what fingers on them send.
#include "../TouchKeys.h"
#include "../OskPolicy.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>
#include <vector>

// HIToolbox can return neither a source nor layout data at login.
using TISInputSourceRef = const int *;
using CFDataRef = const int *;
static const int kTISPropertyUnicodeKeyLayoutData = 1;
static int source, data, retained, released;
static bool haveSource, haveData;
static TISInputSourceRef TISCopyCurrentKeyboardLayoutInputSource() { return haveSource ? &source : nullptr; }
static CFDataRef TISGetInputSourceProperty(TISInputSourceRef ref, int) {
    assert(ref == &source);
    return haveData ? &data : nullptr;
}
static void CFRetain(CFDataRef ref) { assert(ref == &data); ++retained; }
static void CFRelease(const int *ref) { assert(ref == &source); ++released; }
using UniChar = uint16_t;
using UniCharCount = unsigned;
using UInt32 = uint32_t;
using OSStatus = int;
using UCKeyboardLayout = int;
enum { shiftKey = 512, alphaLock = 1024, kUCKeyActionDown = 0, kUCKeyTranslateNoDeadKeysMask = 1 };
static unsigned bytes = 1, output = 1, translations;
static int status;
static int CFDataGetLength(CFDataRef ref) { assert(ref == &data); return bytes; }
static const int *CFDataGetBytePtr(CFDataRef ref) { return ref; }
static int LMGetKbdType() { return 40; }
static int UCKeyTranslate(const int *layout, unsigned, int action, unsigned, int type, int options,
                          UInt32 *dead, unsigned capacity, unsigned *length, UniChar *text) {
    assert(layout == &data && action == kUCKeyActionDown && type == 40);
    assert(options == kUCKeyTranslateNoDeadKeysMask && !*dead && capacity == 4);
    ++translations;
    text[0] = u'é';
    *length = output;
    return status;
}
#include "../TouchLayout.h"
#include "touch_source.h"

static void testLayoutSource() {
    assert(!touch_copy_layout() && !released && !retained);
    haveSource = true;
    assert(!touch_copy_layout() && released == 1 && !retained);
    haveData = true;
    assert(touch_copy_layout() == &data && released == 2 && retained == 1);
}

enum : unsigned { kA = 0x04, kB = 0x05, kShift = 0xe1, kRightShift = 0xe5, kOption = 0xe2, kCommand = 0xe3 };

static unsigned keyOf(unsigned usage) {
    for (unsigned key = 0; key < kTouchKeyCount; ++key)
        if (kTouchKeys[key].usage == usage) return key;
    assert(!"no such key");
    return 0;
}

static void testLegends() {
    // Physical positions, in row order. No typed text or preview is needed.
    const char plain[] = "`1234567890-=qwertyuiop[]\\asdfghjkl;'zxcvbnm,./";
    const char shifted[] = "~!@#$%^&*()_+QWERTYUIOP{}|ASDFGHJKL:\"ZXCVBNM<>?";
    for (unsigned mods : {0u, unsigned(shiftKey), unsigned(alphaLock), unsigned(shiftKey | alphaLock)}) {
        size_t i = 0;
        for (const auto &key : kTouchKeys) {
            if (key.name) continue;
            bool reference = false;
            UniChar text[4] = {};
            assert(touch_legend(nullptr, key, mods, text, &reference) == 2);
            const bool upper = bool(mods & shiftKey) != (bool(mods & alphaLock) && key.usage <= 0x1d);
            const char *chars = plain;
            if (upper) chars = shifted;
            const char expected = chars[i++];
            assert(reference && text[0] == expected && text[1] == '*');
        }
        assert(i == sizeof(plain) - 1);
    }
    const TouchKey a = kTouchKeys[keyOf(kA)];
    auto fallback = [&] {
        bool reference = false;
        UniChar text[4] = {};
        assert(touch_legend(touch_copy_layout(), a, 0, text, &reference) == 2);
        assert(reference && text[0] == 'a' && text[1] == '*');
    };
    haveSource = false;
    fallback();
    haveSource = true;
    haveData = false;
    fallback();
    haveData = true;
    bytes = 0;
    fallback();
    assert(!translations);
    bytes = 1;
    status = -1;
    fallback(); // ignore partial output
    status = 0;
    output = 0;
    fallback();
    output = 5;
    fallback();
    output = 1;
    UniChar text[4] = {};
    bool reference = false;
    assert(touch_legend(touch_copy_layout(), a, 0, text, &reference) == 1);
    assert(!reference && text[0] == u'é');

    TouchState state = {};
    assert(!touch_held(&state));
    // A fast password tap produces both HID edges immediately. Its only
    // feedback is the existing cap fill, independent of the legend.
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        if (kTouchKeys[key].name) continue;
        assert(touch_down(&state, key).count == 1);
        assert(touch_cap_on(&state, key, false, false));
        assert(touch_up(&state, key, true).count == 1);
        assert(!touch_held(&state));
        assert(touch_cap_on(&state, key, true, false));
        assert(!touch_cap_on(&state, key, false, false));
    }
    touch_down(&state, keyOf(kA));
    touch_down(&state, keyOf(kShift));
    assert(touch_held(&state));
    touch_up(&state, keyOf(kA), false);
    assert(touch_held(&state));
    touch_up(&state, keyOf(kShift), false);
    assert(!touch_held(&state));
}

static void testLayout() {
    unsigned quarters[kTouchRows] = {}, row = 0;
    std::set<unsigned> usages;
    for (const TouchKey &key : kTouchKeys) {
        assert(key.row == row || key.row == row + 1);  // touch_rect takes a row's keys to be neighbours in the table
        row = key.row;
        quarters[row] += key.quarters;
        assert(usages.insert(key.usage).second);
        assert((key.name == nullptr) == (key.mac != kTouchNoCode));
    }
    for (unsigned sum : quarters) assert(sum == kTouchRowQuarters);

    const float screens[][2] = {{1696, 1200}, {1200, 1696}, {3392, 2400}, {2400, 3392}, {1132, 800}, {800, 1132}};
    for (const auto &screen : screens) {
        const float w = screen[0], h = touch_height(w, screen[1]);
        assert(h > 0 && h <= screen[1] * 0.4f);
        // In portrait there is room for square keys.
        if (w < screen[1]) assert(std::fabs(h / kTouchRows - w * 4 / kTouchRowQuarters) < 0.01f);
        double area = 0;
        for (unsigned a = 0; a < kTouchKeyCount; ++a) {
            const TouchRect r = touch_rect(a, kTouchWhole, w, h);
            assert(r.x >= 0 && r.y >= 0 && r.x + r.w <= w + 0.01f && r.y + r.h <= h + 0.01f);
            area += double(r.w) * r.h;
            assert(touch_hit(r.x + r.w / 2, r.y + r.h / 2, kTouchWhole, w, h) == a);
            for (unsigned b = 0; b < a; ++b) {
                const TouchRect o = touch_rect(b, kTouchWhole, w, h);
                assert(r.x + 0.01f >= o.x + o.w || o.x + 0.01f >= r.x + r.w || r.y + 0.01f >= o.y + o.h || o.y + 0.01f >= r.y + r.h);
            }
        }
        // As much as the keyboard and no overlap: no gap either.
        assert(std::fabs(area / (double(w) * h) - 1) < 1e-4);
        assert(touch_hit(-1, h / 2, kTouchWhole, w, h) == kTouchKeyCount && touch_hit(w / 2, h, kTouchWhole, w, h) == kTouchKeyCount);
    }
}

// The halves have every key of the whole between them and only the space bar twice, each as large as every other.
static void testHalves() {
    const float cell = 1200.f / kTouchRowQuarters, h = touch_height(1200, 1200);
    assert(h == 375);
    unsigned both = 0;
    for (unsigned key = 0; key < kTouchKeyCount; ++key) {
        const TouchRect whole = touch_rect(key, kTouchWhole, 1200, h);
        float width = 0;
        unsigned parts = 0;
        for (const TouchPart part : {kTouchLeftHalf, kTouchRightHalf}) {
            const float w = cell * kTouchPartQuarters[part];
            const TouchRect r = touch_rect(key, part, w, h);
            if (!r.w) continue;
            ++parts;
            width += r.w;
            assert(r.x > -0.01f && r.x + r.w < w + 0.01f && r.y == whole.y && r.h == whole.h);
            assert(touch_hit(r.x + r.w / 2, r.y + r.h / 2, part, w, h) == key);
        }
        assert(std::fabs(width - whole.w) < 0.01f);
        both += parts == 2;
        assert(parts == 1 || (parts == 2 && kTouchKeys[key].usage == kTouchSpace));
    }
    assert(both == 1);
    // Left and right edges are straight, the inner ones follow the keys: past them is nothing.
    const float left = cell * kTouchPartQuarters[kTouchLeftHalf], right = cell * kTouchPartQuarters[kTouchRightHalf];
    const unsigned leftOf[] = {0x23, 0x17, 0x0a, 0x05, kTouchSpace}, rightOf[] = {0x24, 0x1c, 0x0b, 0x11, kTouchSpace};
    for (unsigned row = 0; row < kTouchRows; ++row) {
        const float y = h * (row + 0.5f) / kTouchRows;
        assert(kTouchKeys[touch_hit(0, y, kTouchLeftHalf, left, h)].row == row);
        assert(kTouchKeys[touch_hit(right - 1, y, kTouchRightHalf, right, h)].row == row);
        assert(touch_hit(cell * kTouchCut[row] - 1, y, kTouchLeftHalf, left, h) == keyOf(leftOf[row]));
        assert(touch_hit(cell * (kTouchCut[row] - kTouchPartStart[kTouchRightHalf]) + 1, y, kTouchRightHalf, right, h) == keyOf(rightOf[row]));
    }
    assert(touch_hit(left - 1, h * 0.3f, kTouchLeftHalf, left, h) == kTouchKeyCount);
}

// The input bits the descriptor declares, and a usage in them at the place the report has it.
static void testDescriptor() {
    unsigned size = 0, count = 0, input = 0, output = 0;
    for (unsigned i = 0; i < sizeof(kTouchDescriptor);) {
        const uint8_t item = kTouchDescriptor[i], length = item & 3;
        const uint8_t value = length ? kTouchDescriptor[i + 1] : 0;
        if ((item & 0xfc) == 0x74) size = value;
        if ((item & 0xfc) == 0x94) count = value;
        if ((item & 0xfc) == 0x80) input += size * count;
        if ((item & 0xfc) == 0x90) output += size * count;
        i += 1 + length;
    }
    assert(input == 8 * sizeof(TouchReport) && sizeof(TouchReport) == 13 && output == 8);
    for (const TouchKey &key : kTouchKeys)
        assert(key.usage < 8 * sizeof(TouchReport::keys) || (key.usage >= kTouchModifiers && key.usage < kTouchModifiers + 8) ||
               key.usage >= kTouchGlobe);
}

// Fingers on the keys, and the reports they sent.
struct Hands {
    TouchState state = {};
    std::vector<TouchReport> sent;

    void take(TouchReports out) {
        assert(out.count <= 3);
        for (unsigned i = 0; i < out.count; ++i) {
            // A modifier and a key never change together: which came first would be the system's guess.
            const TouchReport before = sent.empty() ? TouchReport{} : sent.back(), &after = out.report[i];
            const bool keys = memcmp(before.keys, after.keys, sizeof(after.keys)) || before.fn != after.fn;
            assert(keys != (before.modifiers != after.modifiers));
            sent.push_back(after);
        }
        assert(sent.empty() || !memcmp(&sent.back(), &state.now, sizeof(state.now)));
    }
    void down(unsigned usage) { take(touch_down(&state, keyOf(usage))); }
    void up(unsigned usage, bool tapped = true) { take(touch_up(&state, keyOf(usage), tapped)); }
    void tap(unsigned usage) { down(usage), up(usage); }
    bool has(unsigned usage) const {
        const TouchReport &r = state.now;
        return usage >= kTouchModifiers ? r.modifiers >> (usage - kTouchModifiers) & 1 : r.keys[usage / 8] >> usage % 8 & 1;
    }
    bool idle() const { return !state.now.modifiers && !state.now.fn && !memcmp(state.now.keys, TouchReport{}.keys, 11); }
};

static void testKeys() {
    Hands h;
    // The second key goes down before the first lifts, as in fast typing.
    h.down(kA), h.down(kB);
    assert(h.has(kA) && h.has(kB));
    h.up(kA);
    assert(!h.has(kA) && h.has(kB));
    h.up(kB);
    assert(h.idle() && h.sent.size() == 4);

    // A second finger on a key that is down types it again, and the key is up when both have lifted.
    h.sent.clear();
    h.down(kA), h.down(kA);
    assert(h.sent.size() == 3 && h.has(kA));
    h.up(kA);
    assert(h.has(kA));
    h.up(kA);
    assert(h.idle());

    h.down(kTouchGlobe);
    assert(h.state.now.fn == 1);
    h.up(kTouchGlobe);
    assert(h.idle());
}

static void testTappedModifiers() {
    Hands h;
    // For one key, up to its lift.
    h.tap(kShift);
    assert(h.has(kShift));
    h.down(kA);
    assert(h.has(kShift));
    h.up(kA);
    assert(h.idle());

    // The next key goes down first: without the shift.
    h.tap(kShift), h.down(kA), h.down(kB);
    assert(!h.has(kShift) && h.has(kA) && h.has(kB));
    h.up(kA), h.up(kB);
    assert(h.idle());

    // Two of them for the same key.
    h.tap(kCommand), h.tap(kShift);
    assert(h.has(kCommand) && h.has(kShift));
    h.tap(kA);
    assert(h.idle());

    // Tapped again: not for the next key, and an application that counts presses sees two.
    h.sent.clear();
    h.tap(kShift), h.tap(kShift);
    assert(h.idle() && h.sent.size() == 4);
    for (unsigned i = 0; i < 4; ++i) assert(h.sent[i].modifiers == (i % 2 ? 0 : 2));
    // A tapped one that is then held belongs to the finger.
    h.tap(kShift), h.down(kShift), h.tap(kA), h.tap(kB);
    assert(h.has(kShift));
    h.up(kShift);
    assert(h.idle());

    // The Globe key and caps lock are not the next key.
    h.tap(kShift), h.tap(kTouchGlobe), h.tap(kTouchCapsLock);
    assert(h.has(kShift));
    h.tap(kA);
    assert(h.idle());
}

static void testHeldModifiers() {
    Hands h;
    h.down(kShift), h.tap(kA), h.tap(kB);
    assert(h.has(kShift));
    h.up(kShift);  // short, but a key went down with it
    assert(h.idle());

    h.down(kShift), h.up(kShift, false);
    assert(h.idle());

    // Each shift is its own.
    h.down(kShift), h.down(kRightShift), h.up(kShift, false);
    assert(!h.has(kShift) && h.has(kRightShift));
    h.up(kRightShift, false);
    assert(h.idle());

    // One held, one tapped: the tapped one goes with the key, the held one stays.
    h.down(kOption), h.tap(kShift), h.tap(kA);
    assert(h.has(kOption) && !h.has(kShift));
    h.up(kOption);
    assert(h.idle());
}

static void testRelease() {
    Hands h;
    h.down(kShift), h.down(kA);
    const TouchReport none = {};
    TouchReports out = touch_release(&h.state);
    assert(out.count == 1 && !memcmp(&out.report[0], &none, sizeof(none)) && h.idle());
    // Nothing more to say, also when the fingers that were on the keys lift.
    assert(touch_release(&h.state).count == 0);
    assert(touch_up(&h.state, keyOf(kA), true).count == 0 && touch_up(&h.state, keyOf(kShift), true).count == 0 && h.idle());
}

#include "touch_pad.h"
#include "osk_session.h"

static void testFirstKey() {
    for (int ms : {0, 100, 260, 310}) {
        PianoOskRise k{};
        Hands h;
        piano_osk_set_mode(&k, PIANO_OSK_AUTO);
        piano_osk_pressed(&k, false);
        piano_osk_focused(&k, true);
        h.down(kShift);
        h.down(kB);
        k.looks = 2;
        const auto token = piano_osk_depart(&k);
        assert(touch_release(&h.state).count == 1);
        assert(h.idle());
        h.sent.clear();
        auto tap = [&] { if (piano_osk_accepts_input(&k, k.up, false)) h.tap(kA); };
        assert(piano_osk_accepts_input(&k, k.up, true));
        tap(); // Unverified client. Never queue this character.
        assert(h.sent.empty());
        if (ms >= kOskTransferMs) assert(piano_osk_expire(&k, token));
        piano_osk_depart(&k);
        piano_osk_focused(&k, true);
        tap();
        h.up(kShift);
        h.up(kB);
        assert(!piano_osk_expire(&k, token));
        assert(h.sent.size() == 2 && h.sent.front().keys[0] == (1u << kA));
        assert(!h.sent.front().modifiers && h.idle());
    }
}

static void testSplitStarts() {
    for (bool simultaneous : {false, true}) {
        for (bool rightFirst : {true, false}) {
            Hands h;
            const unsigned starts[] = {kA, kRightShift};
            int seen[2] = {-1, -1};
            for (unsigned callback = 0; callback < 2; ++callback) {
                const unsigned view = rightFirst ? 1 - callback : callback;
                const int event = simultaneous ? 0 : (int)callback;
                if (seen[view] == event) continue;
                seen[0] = seen[1] = event;
                for (auto pass : kTouchStartPasses) {
                    if (!simultaneous && pass.view != view) continue;
                    const unsigned usage = starts[pass.view];
                    if (touch_first(keyOf(usage)) == pass.modifier) h.down(usage);
                }
                if (!simultaneous && !callback && !rightFirst) assert(h.has(kA) && !h.sent.front().modifiers);
            }
            assert(h.sent.size() == 2 && h.has(kA) && h.has(kRightShift));
            const auto mask = touch_modifier(keyOf(kRightShift));
            const auto mods = h.sent[h.sent.front().keys[0] ? 0 : 1].modifiers;
            h.up(kA);
            h.up(kRightShift);
            fprintf(stderr, "split same=%d rightFirst=%d modifiers=%d latch=%d\n", simultaneous, rightFirst, mods, h.state.latched);
            const bool chord = simultaneous || rightFirst;
            assert(mods == (chord ? mask : 0));
            assert(h.state.latched == (chord ? 0 : mask));
            h.tap(kB);
            assert(h.idle());
        }
    }
}

static void testSimultaneous() {
    testSplitStarts();
    for (unsigned shift : {kShift, kRightShift}) {
        for (bool reversed : {false, true}) {
            Hands h;
            const unsigned starts[] = {reversed ? kA : shift, reversed ? shift : kA};
            h.down(kB);
            h.up(kB); // End in the same frame frees the old contact first.
            for (int first = 1; first >= 0; --first)
                for (unsigned usage : starts)
                    if (touch_first(keyOf(usage)) == first) h.down(usage);
            assert(h.sent.size() == 4 && !h.sent[2].keys[0]);
            assert(h.sent[3].modifiers == touch_modifier(keyOf(shift)) && h.has(kA));
            h.up(shift);
            h.up(kA);
            assert(!h.state.latched && h.idle());
            h.tap(kB);
            assert(!h.sent[h.sent.size() - 2].modifiers);
        }
    }
    Hands h;
    h.down(kA);
    h.down(kShift); // Later event cannot modify the earlier A.
    assert(!h.sent.front().modifiers && h.has(kA));
    h.up(kA);
    h.tap(kB);
    assert(h.has(kShift));
    h.up(kShift);
    assert(h.idle());
    h.tap(kCommand);
    h.down(kShift);
    TouchReports out{};
    touch_unlatch(&h.state, &out);
    h.take(out);
    assert(!h.has(kCommand) && h.has(kShift));
    h.up(kShift, false);
    assert(h.idle());
}

static void testLocalControls() {
    const unsigned space = keyOf(kTouchSpace), pad = keyOf(kTouchPad);
    const TouchRect bar = touch_rect(space, kTouchWhole, 640, 200);
    const TouchRect button = touch_rect(pad, kTouchWhole, 640, 200);
    assert(bar.w >= 200 && button.x + button.w + 40 <= bar.x);
    assert(touch_hit(225, 180, kTouchWhole, 640, 200) == space); // Old Pad.
    for (unsigned usage : {kTouchHide, kTouchPad, kTouchFloat, kTouchSplit}) {
        const unsigned key = keyOf(usage);
        Hands h;
        h.down(kShift);
        h.down(usage);
        assert(h.state.fingers[key] && h.sent.size() == 1);
        assert(!touch_cancel_control(key, key, true));
        for (unsigned hit : {space, unsigned(kTouchKeyCount)})
            assert(touch_cancel_control(key, hit, true));
        assert(touch_cancel_control(key, key, false) == (usage == kTouchPad));
        h.up(usage, false);
        assert(!h.state.fingers[key] && h.has(kShift) && h.sent.size() == 1);
        h.up(kShift, false);
        assert(h.idle());
    }
    for (PadRole role : {kPadReturn, kPadHide}) {
        const TouchRect r = pad_rect(role, 640, 200);
        const auto hit = pad_hit(r.x + r.w / 2, r.y + r.h / 2, 640, 200);
        assert(pad_exit(hit, hit) == role);
        assert(pad_exit(hit, kPadNone) == kPadNone);
        assert(pad_exit(kPadPrimary, hit) == kPadNone);
    }
}

static void testReportedLayout() {
    const PianoOskRect frames[] = {{0, 0, 300, 200}, {0, 0, 300, 750}, {0, 0, 900, 200}, {0, 0, 900, 750}};
    for (auto screen : frames) {
        auto card = piano_osk_float({}, screen);
        const float w = card.width, h = card.height;
        auto part = piano_osk_compact(w, h, screen.width, screen.height) ? kTouchFloating : kTouchWhole;
        for (unsigned key = 0; key < kTouchKeyCount; ++key) {
            auto r = touch_rect(key, part, w, h);
            float x = r.x + r.w / 2, y = r.y + r.h / 2;
            assert(!touch_grip(kTouchFloating, x, y, w, h));
            assert(touch_hit(x, y, kTouchFloating, w, h) == key);
            if (w == 300 && h == 200 && kTouchKeys[key].usage == kTouchSpace)
                assert(x == 140.625f && y == 153);
        }
        assert(!piano_osk_compact(screen.width, touch_height(screen.width, screen.height), screen.width, screen.height));
    }
}

static void testDragOwnership() {
    TouchDrag drag = {};
    const uint64_t owner = kTouchKeyCount + 1, other = owner + 1;
    TouchState keys = {};
    const auto startLetter = [&]() {
        const unsigned key = touch_contact_hit(&drag, 95, 110, kTouchFloating, 480, 260);
        if (key == kTouchKeyCount) return false;
        assert(key == keyOf(kA));
        touch_down(&keys, key);
        return touch_held(&keys);
    };

    touch_drag_frame(&drag);
    assert(!touch_drag_claim(&drag, owner, true)); // Existing chord wins.
    assert(touch_grip(kTouchFloating, 240, 245, 480, 260));
    assert(touch_drag_claim(&drag, owner, false));
    assert(!startLetter()); // Simultaneous grip and letter starts.
    assert(!touch_drag_claim(&drag, other, false));
    touch_drag_frame(&drag);
    assert(touch_drag_track(&drag, owner, false));
    assert(!touch_drag_track(&drag, other, true));
    assert(!startLetter()); // Moving through the rows with another contact.
    touch_drag_frame(&drag);
    assert(touch_drag_track(&drag, owner, true));
    assert(!startLetter()); // Release and letter start in the same event.
    assert(!touch_drag_claim(&drag, other, false));
    touch_drag_frame(&drag);
    assert(startLetter());
    touch_release(&keys);

    assert(touch_drag_claim(&drag, other, false));
    touch_drag_frame(&drag);
    touch_drag_cancel(&drag);
    assert(!touch_drag_track(&drag, other, true));
    assert(startLetter()); // Cancellation clears both owner and frame reservation.
}

static void testCompact() {
    const auto hit = [](float x, float y) { return touch_hit(x, y, kTouchFloating, 480, 260); };
    for (unsigned i = 0; i < kTouchKeyCount; ++i) {
        auto r = touch_rect(i, kTouchFloating, 480, 260);
        assert(r.w >= 30 && r.h == 46 && r.y + r.h <= 230);
        assert(hit(r.x + r.w / 2, r.y + r.h / 2) == i);
    }
    for (int x = 0; x < 480; ++x) {
        assert(hit(x, 229) < kTouchKeyCount);
        assert(!touch_grip(kTouchFloating, x, 229, 480, 260));
        for (int y = 230; y < 260; ++y) {
            assert(hit(x, y) == kTouchKeyCount);
            assert(touch_grip(kTouchFloating, x, y, 480, 260));
            assert(!touch_grip(kTouchWhole, x, y, 480, 260));
        }
    }
    assert(hit(460, 160) == keyOf(kTouchFloat));
    assert(hit(20, 160) == keyOf(kTouchSplit));
    assert(!touch_is_symbol(keyOf(kTouchFloat)) && !touch_is_symbol(keyOf(kTouchSplit)));
    Hands h;
    h.down(kTouchKeys[hit(55, 160)].usage);
    h.down(kTouchKeys[hit(95, 110)].usage);
    assert(h.has(kShift) && h.has(kA) && h.sent.size() == 2 && h.sent.back().modifiers);
    h.up(kA);
    h.up(kShift);
    assert(h.idle());
}

int main() {
    testReportedLayout();
    testDragOwnership();
    testCompact();
    source_tests::testSources();
    testFirstKey();
    testSimultaneous();
    testLocalControls();
    const TouchReports shot = touch_screenshot();
    assert(shot.count == 4);
    for (unsigned i = 0; i < shot.count; ++i) {
        const TouchReport &r = shot.report[i];
        assert(!r.fn && r.modifiers == (i == 3 ? 0 : 0x0a));
        for (unsigned j = 0; j < sizeof r.keys; ++j) assert(r.keys[j] == (i == 1 && j == 4 ? 1 : 0));
    }
    testSessionFields();
    testPad();
    testInputBoundaries();
    testLayoutSource();
    testLegends();
    testLayout();
    testHalves();
    testDescriptor();
    testKeys();
    testTappedModifiers();
    testHeldModifiers();
    testRelease();
    std::puts("touch keys PASS");
    return 0;
}
