// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../TouchPad.h"

struct Pointer {
    std::vector<PadReport> sent;
    unsigned cancelled = 0;
    bool fail = false;
};
using IOHIDUserDeviceRef = Pointer *;
static void IOHIDUserDeviceCancel(Pointer *p) { ++p->cancelled; }
#include "../PadDevice.h"

static bool recordPointer(void *context, PadReport report) {
    auto p = static_cast<Pointer *>(context);
    assert(!p->cancelled);
    p->sent.push_back(report);
    return !p->fail;
}

struct Surface {
    Pointer pointer;
    TouchPad pad = {};
    PadRole touch(unsigned id, PadPhase phase, PadRole hit, double x = 0, double y = 0, double time = 0) {
        const PadSample sample = {id, phase, hit, x, y};
        return pad_frame(&pad, &sample, 1, time, 0.5, 12, recordPointer, &pointer);
    }
    void expect(unsigned i, int buttons, int x = 0, int y = 0, int wheel = 0) {
        const auto r = pointer.sent.at(i);
        assert(r.buttons == buttons && r.x == x && r.y == y && r.wheel == wheel);
    }
};

static void testFinalScroll() {
    for (unsigned first : {1u, 2u}) {
        Surface s;
        for (unsigned id : {1u, 2u}) s.touch(id, kPadBegan, kPadMove, id * 30, 60);
        const unsigned last = 3 - first;
        const PadSample frame[] = {{first, kPadEnded, kPadMove, first * 30., 48},
                                   {last, kPadEnded, kPadMove, last * 30., 48}};
        assert(pad_frame(&s.pad, frame, 2, 0, 0.5, 12, recordPointer, &s.pointer) == kPadNone);
        assert(s.pointer.sent.size() == 1);
        s.expect(0, 0, 0, 0, 1);
        assert(!s.pad.owner[kPadMove] && !s.pad.owner[kPadOther]);

        for (unsigned id : {1u, 2u}) s.touch(id, kPadBegan, kPadMove, id * 30, 60);
        const PadSample split[] = {{first, kPadEnded, kPadMove, 22, 24},
                                   {last, kPadMoved, kPadMove, 35, 96}};
        assert(pad_frame(&s.pad, split, 2, 0, 0.5, 12, recordPointer, &s.pointer) == kPadNone);
        assert(s.pointer.sent.size() == 1);
        s.touch(last, kPadMoved, kPadMove, 36, 98);
        s.expect(1, 0, 1, 2);
    }
}

static void testInvalidMotion() {
    Surface s;
    s.touch(1, kPadBegan, kPadMove);
    assert(s.touch(1, kPadMoved, kPadMove, NAN) == kPadError);
    assert(s.touch(1, kPadMoved, kPadMove, 0, INFINITY) == kPadError);
    assert(s.touch(1, kPadMoved, kPadMove, 1e300) == kPadError);
    s.touch(2, kPadBegan, kPadMove);
    const PadSample move = {2, kPadMoved, kPadMove, 0, 24};
    for (double line : {1e-300, 0., -1., double(NAN), double(INFINITY)})
        assert(pad_frame(&s.pad, &move, 1, 0, 0.5, line, recordPointer, &s.pointer) == kPadError);
    assert(s.touch(2, kPadMoved, kPadMove, 0, -1e300) == kPadError);
    assert(s.pointer.sent.empty());
}

static void testReleaseRetry() {
    Surface s;
    s.touch(1, kPadBegan, kPadPrimary);
    s.pointer.fail = true;
    assert(s.touch(1, kPadEnded, kPadNone) == kPadError);
    const auto held = s.pad.buttons;
    s.pointer.fail = false;
    Pointer *device = &s.pointer;
    PianoOskRise rise = {};
    TouchState keys = {};
    unsigned blocked = 0;
    pad_disconnect(kInputCancel, &rise, &blocked, &device, &s.pad, &keys, recordPointer);
    assert(held == 1 && s.pointer.sent.size() == 3);
    s.expect(1, 0);
    s.expect(2, 0);
    assert(!device && s.pointer.cancelled == 1);
}

static void testPad() {
    testFinalScroll();
    testInvalidMotion();
    testReleaseRetry();
    static_assert(sizeof(PadReport) == 4);
    assert(!piano_osk_types_letters(kPadDescriptor, sizeof(kPadDescriptor)));
    unsigned bits = 0, count = 0, size = 0;
    for (unsigned i = 0; i < sizeof(kPadDescriptor); i += 1 + (kPadDescriptor[i] & 3)) {
        if (kPadDescriptor[i] == 0x75) size = kPadDescriptor[i + 1];
        if (kPadDescriptor[i] == 0x95) count = kPadDescriptor[i + 1];
        if (kPadDescriptor[i] == 0x81) bits += count * size;
    }
    assert(bits == 32);
    for (auto role : {kPadMove, kPadPrimary, kPadSecondary, kPadReturn, kPadHide}) {
        const TouchRect r = pad_rect(role, 1600, 400);
        assert(pad_hit(r.x + r.w / 2, r.y + r.h / 2, 1600, 400) == role);
    }
    assert(pad_hit(-1, 0, 1600, 400) == kPadNone);
    TouchState keys = {};
    assert(!touch_down(&keys, keyOf(kTouchPad)).count);
    assert(!touch_up(&keys, keyOf(kTouchPad), true).count);

    Surface s;
    s.touch(1, kPadBegan, kPadMove);
    s.touch(1, kPadMoved, kPadMove, 0.7);
    assert(s.pointer.sent.empty());
    s.touch(1, kPadMoved, kPadMove, 1.1, -260);
    s.touch(1, kPadEnded, kPadMove, 1.1, -260);
    s.expect(0, 0, 1, -127);
    s.expect(1, 0, 0, -127);
    s.expect(2, 0, 0, -6);
    s.touch(2, kPadBegan, kPadMove);
    s.touch(2, kPadEnded, kPadMove, 0, 0, 0.1);
    s.expect(3, 1);
    s.expect(4, 0);
    s.touch(3, kPadBegan, kPadMove);
    s.touch(3, kPadEnded, kPadMove, 0, 0, 0.5);
    assert(s.pointer.sent.size() == 5);

    for (auto button : {kPadPrimary, kPadSecondary}) {
        Surface drag;
        const int mask = button == kPadPrimary ? 1 : 2;
        drag.touch(1, kPadBegan, button);
        drag.touch(1, kPadBegan, button);
        drag.touch(2, kPadBegan, kPadMove);
        drag.touch(2, kPadMoved, kPadMove, -11, 7);
        drag.touch(1, kPadEnded, kPadNone);
        drag.touch(2, kPadEnded, kPadMove, -11, 7);
        drag.expect(0, mask);
        drag.expect(1, mask, -11, 7);
        drag.expect(2, 0);
        assert(drag.pointer.sent.size() == 3);
    }
    for (unsigned first : {1u, 2u}) {
        Surface scroll;
        for (int id : {1, 2}) scroll.touch(id, kPadBegan, kPadMove, id * 30, 60);
        for (int id : {1, 2}) scroll.touch(id, kPadMoved, kPadMove, id * 30, 48);
        scroll.expect(0, 0, 0, 0, 1);
        for (int id : {1, 2}) scroll.touch(id, kPadMoved, kPadMove, id * 30, 60);
        scroll.expect(1, 0, 0, 0, -1);
        scroll.touch(first, kPadEnded, kPadMove, first * 30, 60);
        const unsigned last = 3 - first;
        scroll.touch(last, kPadEnded, kPadMove, last * 30, 60);
        assert(scroll.pointer.sent.size() == 2);
    }
    Surface jitter;
    jitter.touch(1, kPadBegan, kPadMove);
    jitter.touch(1, kPadMoved, kPadMove, 3, -4, 0.05);
    assert(jitter.pointer.sent.empty());
    jitter.touch(1, kPadEnded, kPadMove, -2, 3, 0.12);
    assert(jitter.pointer.sent.size() == 2);
    jitter.expect(0, 1);
    jitter.expect(1, 0);

    Surface move;
    move.touch(1, kPadBegan, kPadMove);
    move.touch(1, kPadMoved, kPadMove, 4.8);
    move.touch(1, kPadMoved, kPadMove, 5.6);
    move.touch(1, kPadMoved, kPadMove, 6.1);
    move.touch(1, kPadEnded, kPadMove, 6.1);
    assert(move.pointer.sent.size() == 2);
    move.expect(0, 0, 5);
    move.expect(1, 0, 1);
    Surface button;
    button.touch(1, kPadBegan, kPadMove);
    button.touch(1, kPadMoved, kPadMove, 4, 0);
    button.touch(2, kPadBegan, kPadPrimary);
    button.touch(1, kPadMoved, kPadMove, 5, 0);
    button.expect(0, 1);
    button.expect(1, 1, 1);
    Surface failed;
    failed.touch(1, kPadBegan, kPadPrimary);
    failed.touch(2, kPadBegan, kPadMove);
    failed.pointer.fail = true;
    assert(failed.touch(2, kPadMoved, kPadMove, 3, -2) == kPadError);
    assert(failed.pad.buttons == 1);
    failed.expect(1, 1, 3, -2);

    for (auto control : {kPadReturn, kPadHide}) {
        s.touch(1, kPadBegan, control);
        assert(s.touch(1, kPadEnded, kPadNone) == kPadNone);
        s.touch(1, kPadBegan, control);
        assert(s.touch(1, kPadEnded, control) == control);
    }
}

static void testInputBoundaries() {
    for (auto event : {kInputSwitch, kInputReturn, kInputHide, kInputCancel, kInputOccluded, kInputAttached,
                       kInputMode, kInputLock, kInputResign, kInputSleep}) {
        for (unsigned buttons = 0; buttons < 4; ++buttons) {
            for (bool fail : {false, true}) {
                Surface s;
                TouchState keys = {};
                touch_down(&keys, keyOf(kShift));
                touch_up(&keys, keyOf(kShift), true);
                touch_down(&keys, keyOf(kCommand));
                touch_down(&keys, keyOf(kA));
                if (buttons & 1) s.touch(1, kPadBegan, kPadPrimary);
                if (buttons & 2) s.touch(2, kPadBegan, kPadSecondary);
                s.touch(3, kPadBegan, kPadMove);
                assert(s.pad.buttons == buttons);
                auto before = s.pointer.sent.size();
                s.pointer.fail = fail;
                Pointer *device = &s.pointer;
                PianoOskRise rise = {};
                rise.up = event != kInputReturn;
                unsigned blocked = 0;
                auto reset = [&](InputBoundary e) {
                    return pad_disconnect(e, &rise, &blocked, &device, &s.pad, &keys, recordPointer);
                };
                const auto released = reset(event);
                const TouchReport zero = {};
                assert(released.count == 1 && !memcmp(&released.report[0], &zero, sizeof(zero)));
                assert(!keys.latched && !keys.taken && !keys.now.modifiers);
                for (auto n : keys.fingers) assert(!n);
                assert(!device && !s.pad.buttons && !s.pad.tap);
                for (auto owner : s.pad.owner) assert(!owner);
                assert(rise.up == (event != kInputHide));
                assert(!!blocked == (event == kInputLock || event == kInputResign || event == kInputSleep));
                assert(!reset(kInputCancel).count && s.pointer.cancelled == 1);
                s.touch(3, kPadEnded, kPadMove);
                assert(s.pointer.sent.size() == before + !!buttons);
                if (buttons) s.expect(before, 0);
                reset(kInputSleep);
                reset(kInputLock);
                reset(kInputResign);
                reset(kInputWake);
                reset(kInputActivate);
                assert(!desktop_allowed(true, true, true, true, blocked));
                reset(kInputUnlock);
                assert(!blocked);
            }
        }
    }
    for (unsigned flags = 0; flags < 32; ++flags)
        assert(desktop_allowed(flags & 1, flags & 2, flags & 4, flags & 8, flags & 16) == (flags == 15));
}
