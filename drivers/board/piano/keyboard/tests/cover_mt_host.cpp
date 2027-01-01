// SPDX-License-Identifier: BSD-2-Clause-Patent
// Build: c++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -I.. cover_mt_host.cpp -o /tmp/cover_mt_host && /tmp/cover_mt_host
// The cover trackpad's Apple-multitouch route (piano-keyboard-mt=1, Wn8030Piano.h CoverMt): the dispatch split against
// the byte-identical plain fallback (=0: the wheel and the Control+arrow swipes), the coordinate map with the y flip,
// the per-contact lifecycle (start, touching, lift, gone, empty) with the mid-gesture lift and the remaining-finger
// hold, the physical press bit, the typing guard, palm and resting-thumb exclusion, the detach
// release sequence, and the device's feature answers (the 9400 x 4200 surface) with the frame encoding.
#include "CoverFixture.h"

static const wn8030::MtFinger &finger(const CoverMtFrame &frame, unsigned i)
{
  CHECK(i < frame.n);
  return frame.f[i];
}

// A gesture end or release always lifts, then sends gone and empty with the switch clear.
static void expectEndSequence(const CoverMtOut &o, bool claimed = true)
{
  CHECK(o.claimed == claimed && o.frameCount == 3);
  const CoverMtFrame &lift = o.frames[0];
  CHECK(lift.dtMs == 0 && lift.button == 0 && lift.n >= 1 && !lift.activeTips());
  for (unsigned i = 0; i < lift.n; ++i) {
    CHECK(finger(lift, i).state == wn8030::kMtStateLift);
    CHECK(finger(lift, i).major == 0 && finger(lift, i).pressure == 0);
  }
  const CoverMtFrame &gone = o.frames[1];
  CHECK(gone.dtMs == 10 && gone.button == 0 && gone.n == lift.n);
  for (unsigned i = 0; i < gone.n; ++i) {
    CHECK(finger(gone, i).id == finger(lift, i).id);
    CHECK(!finger(gone, i).major && !finger(gone, i).pressure);
    CHECK(finger(gone, i).state == wn8030::kMtStateGone);
    CHECK(finger(gone, i).type == wn8030::kMtTypeUndefined);
  }
  const CoverMtFrame &empty = o.frames[2];
  CHECK(empty.dtMs == 20 && empty.n == 0 && !empty.button);
  CHECK(!lift.boostsInput() && !gone.boostsInput() && !empty.boostsInput());
}

// piano-keyboard-mt=0: byte-identical legacy - two fingers scroll into one AC Pan count after the axis lock, a
// three-finger swipe sends Control + arrow through the keyboard device, a one-finger tap is the plain click pair.
static void testLegacyFallbackByteIdentical()
{
  CoverFixture legacy;
  CHECK(legacy.i2cRead(packet({coverState(0x23)}), 0));   // attach
  CHECK(legacy.mt.empty());

  const auto down = contacts(0, 2, {{1, 1000, 800}, {2, 1600, 800}});
  const auto m1 = contacts(0, 2, {{1, 1020, 800}, {2, 1620, 800}});
  const auto m2 = contacts(0, 2, {{1, 1040, 800}, {2, 1640, 800}});
  const auto m3 = contacts(0, 2, {{1, 1060, 800}, {2, 1660, 800}});
  CHECK(legacy.i2cRead(packet({down}), 1000));
  CHECK(legacy.pointer.empty());
  CHECK(legacy.i2cRead(packet({m1}), 1150));
  CHECK(legacy.i2cRead(packet({m2}), 1300));   // the axis locks (40 X counts of travel): 8 Pan counts
  CHECK((legacy.pointer == std::vector<PointerReport>{{0, 0, 0, 0, 0, 0, 8}}));
  CHECK(legacy.i2cRead(packet({m3}), 1450));   // the next 20 counts: 4 more
  CHECK((legacy.pointer == std::vector<PointerReport>{{0, 0, 0, 0, 0, 0, 8}, {0, 0, 0, 0, 0, 0, 4}}));
  CHECK(legacy.i2cRead(packet({kLift}), 1900));   // 900 ms: no tap
  CHECK(legacy.pointer.size() == 2 && legacy.mt.empty());

  CoverFixture swipes({.gestures = 1});
  CHECK(swipes.i2cRead(packet({coverState(0x23)}), 0));
  const auto three = contacts(0, 3, {{1, 1000, 800}, {2, 1200, 800}, {3, 1400, 800}});
  const auto threeMoved = contacts(0, 3, {{1, 650, 800}, {2, 850, 800}, {3, 1050, 800}});
  CHECK(swipes.i2cRead(packet({three}), 2000));
  CHECK(swipes.keys.empty());
  CHECK(swipes.i2cRead(packet({threeMoved}), 2200));   // 350 X counts left: the Space to the right
  CHECK(swipes.pointer.empty());
  const std::vector<KeyReport> shortcut{{kIdKeyboard, 0x01, 0, 0, 0, 0, 0, 0, 0},
                                        {kIdKeyboard, 0x01, 0, 0x4f, 0, 0, 0, 0, 0},
                                        {kIdKeyboard, 0x01, 0, 0, 0, 0, 0, 0, 0},
                                        {kIdKeyboard, 0x00, 0, 0, 0, 0, 0, 0, 0}};
  CHECK(swipes.keys == shortcut);   // Left Control + Right Arrow, byte for byte
  CHECK(swipes.i2cRead(packet({kLift}), 2700));
  CHECK(swipes.keys.size() == 4 && swipes.mt.empty());

  CoverFixture taps;
  CHECK(taps.i2cRead(packet({coverState(0x23)}), 0));
  const auto one = contacts(0, 1, {{1, 1600, 800}});
  CHECK(taps.i2cRead(packet({one}), 3000));
  CHECK(taps.i2cRead(packet({kLift}), 3120));   // 120 ms, no travel: a tap
  CHECK((taps.pointer == std::vector<PointerReport>{{1, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0}}));
  CHECK(taps.mt.empty());
}

// piano-keyboard-mt=1 (the default): two counted fingers are the MT device's - the coordinate map with the y flip, the
// start/touching lifecycle, and the plain wheel gone while claimed. The end sequence when the fingers lift.
static void testMtScrollCoordinatesYFlip()
{
  CHECK(mtCoverX(0) == -4065 && mtCoverX(kTouchXMax) == wn8030::kMtMaxX);   // clamped at the far edge
  CHECK(mtCoverX(1600) == 2);
  CHECK(mtCoverY(0) == 2601 && mtCoverY(1067) == 0 && mtCoverY(kTouchYMax) == wn8030::kMtMinY);   // y up: flipped
  CHECK(mtCoverY(800) == 651);

  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(cover.mt.empty());

  // The pad's centre and top edge: finger 1 centred, finger 2 at the pad's top (y 0 -> the MT surface's +2601, up).
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 1067}, {2, 1600, 0}})}), 100));
  CHECK(cover.mt.size() == 1 && cover.mt.back().claimed && cover.mt.back().frameCount == 1);
  const CoverMtFrame &start = cover.mt.back().frames[0];
  CHECK(start.dtMs == 0 && start.button == 0 && start.n == 2);
  CHECK(finger(start, 0).id == 1 && finger(start, 0).type == wn8030::kMtTypeIndex);
  CHECK(finger(start, 0).state == wn8030::kMtStateStart);
  CHECK(finger(start, 0).x == 2 && finger(start, 0).y == 0);
  CHECK(finger(start, 1).id == 2 && finger(start, 1).type == wn8030::kMtTypeMiddle);
  CHECK(finger(start, 1).x == 2 && finger(start, 1).y == 2601);   // the pad's top is the surface's top: y flipped
  CHECK(finger(start, 0).major == wn8030::kMtMajor && finger(start, 0).pressure == wn8030::kMtPressure);

  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 1067}, {2, 1600, 0}})}), 250));
  const CoverMtFrame &touching = cover.mt.back().frames[0];
  CHECK(touching.n == 2 && finger(touching, 0).state == wn8030::kMtStateTouching);
  CHECK(touching.boostsInput());
  CHECK(finger(touching, 1).state == wn8030::kMtStateTouching);

  // Finger 2 down the pad (y 1700 -> -1543; the pad's bottom fifth is the resting thumb's, so not the clamped edge):
  // a scroll the plain wheel must not mirror.
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 1067}, {2, 1600, 1700}})}), 400));
  CHECK(finger(cover.mt.back().frames[0], 1).y == mtCoverY(1700));
  CHECK(cover.pointer.empty() && cover.keys.empty());   // claimed: no wheel report, no Control+arrow

  CHECK(cover.i2cRead(packet({kLift}), 1000));   // 900 ms: no tap, the end sequence
  expectEndSequence(cover.mt.back());
  CHECK(cover.gestures.size() == 1 && cover.gestures.back().scrolls == 0);   // the plugin scrolls, ours did not
  const CoverMtFrame &lift = cover.mt.back().frames[0];
  CHECK(lift.n == 2 && finger(lift, 0).x == 2 && finger(lift, 1).y == mtCoverY(1700));   // the last places
  CHECK(cover.pointer.empty());
}

// A finger that disappears mid-gesture ends the gesture (both tracked lift), and the remaining finger moves nothing
// until every finger is up; a fresh one-finger touch moves the cursor again (no double move anywhere).
static void testMtLifecycleMidGestureLift()
{
  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 800, 800}, {2, 2400, 800}})}), 100));
  CHECK(cover.mt.back().claimed && cover.mt.back().frameCount == 1);

  CHECK(cover.i2cRead(packet({contacts(0, 1, {{1, 850, 800}})}), 300));   // finger 2 gone: the gesture ends
  expectEndSequence(cover.mt.back());
  CHECK(cover.mt.back().frames[0].n == 2);   // the still-counted finger lifts too (TouchMt's mtEnd)
  CHECK(finger(cover.mt.back().frames[0], 0).x == mtCoverX(800) && finger(cover.mt.back().frames[0], 1).x == mtCoverX(2400));

  CHECK(cover.i2cRead(packet({contacts(0, 1, {{1, 900, 800}})}), 500));   // held: claimed, but nothing sent
  CHECK(cover.mt.back().claimed && cover.mt.back().frameCount == 0);
  CHECK(cover.pointer.empty());   // no cursor jump from the leftover finger

  CHECK(cover.i2cRead(packet({kLift}), 1000));
  CHECK(cover.mt.back().claimed && cover.mt.back().frameCount == 0 && cover.pointer.empty());
  CHECK(cover.i2cRead(packet({contacts(0, 1, {{1, 1000, 800}})}), 1100));   // fresh touch: idle again
  CHECK(!cover.mt.back().claimed && cover.mt.back().frameCount == 0);
  const size_t before = cover.pointer.size();
  CHECK(cover.i2cRead(packet({contacts(0, 1, {{1, 1060, 800}})}), 1300));
  CHECK((cover.pointer.size() == before + 1 && cover.pointer.back() == PointerReport{0, 60, 0, 0, 0, 0, 0}));
}

// Only the physical left switch sets the header bit.
static void testMtPressBit()
{
  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(cover.i2cRead(packet({contacts(1, 2, {{1, 1600, 1000}, {2, 1700, 1000}})}), 3000));   // a press with two fingers
  CHECK(cover.mt.back().claimed && cover.mt.back().frameCount == 1);
  CHECK(cover.mt.back().frames[0].button == 1);   // the header's left-press bit
  CHECK(cover.pointer.empty());   // the plain button is suppressed while claimed
  CHECK(cover.i2cRead(packet({contacts(3, 2, {{1, 1600, 1000}, {2, 1700, 1000}})}), 3100));   // + the physical right bit
  CHECK(cover.mt.back().frames[0].button == 1);   // still the left bit only
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 1000}, {2, 1700, 1000}})}), 3200));
  CHECK(cover.mt.back().frames[0].button == 0);
  CHECK(cover.i2cRead(packet({kLift}), 3210));
  expectEndSequence(cover.mt.back());
  CHECK(cover.pointer.empty() && cover.gestures.back().pressed && !cover.gestures.back().tap);
}

// The typing guard (ignored_) claims nothing; the press still works on the plain device. Palms (no confidence) and the
// resting thumb are not counted, so one good finger plus either never claims the multitouch path.
static void testMtTypingPalmResting()
{
  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  const KeyReport letter{kIdKeyboard, 0, 0, 0x04};
  CHECK(cover.i2cRead(packet({letter, kKeysUp}), 100));   // a key: the guard arms for 250 ms
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 800}, {2, 1800, 800}})}), 150));
  CHECK(!cover.mt.back().claimed && cover.mt.back().frameCount == 0);   // the typing touch is not the MT device's
  CHECK(cover.pointer.empty());   // and its motion is ignored as ever
  CHECK(cover.i2cRead(packet({contacts(1, 2, {{1, 1600, 800}, {2, 1800, 800}})}), 250));
  CHECK((cover.pointer.back() == PointerReport{2, 0, 0, 0, 0, 0, 0}));   // the press works (two fingers: right)
  CHECK(!cover.mt.back().claimed);

  CHECK(cover.i2cRead(packet({kLift}), 300));   // the typing touch lifts: ignored stays for its whole life
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 800}, {2, 1800, 800}})}), 600));   // past the guard: claimed
  CHECK(cover.mt.back().claimed);
  CHECK(cover.i2cRead(packet({kLift}), 1200));

  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 500}, {2, 1600, 600, 3}})}), 2000));   // a palm (no confidence)
  CHECK(!cover.mt.back().claimed && cover.mt.back().frameCount == 0);   // one counted finger: not the MT device's
  const size_t before = cover.pointer.size();
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1660, 500}, {2, 1600, 600, 3}})}), 2200));
  CHECK(cover.pointer.size() == before + 1);   // the cursor moves on the plain device

  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 100}, {2, 1600, 1900}})}), 3000));   // a resting thumb at y 1900
  CHECK(!cover.mt.back().claimed && cover.mt.back().frameCount == 0);
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 100}, {3, 1600, 300}})}), 3200));   // two above the thumb: claimed
  CHECK(cover.mt.back().claimed && cover.mt.back().frames[0].n == 2);
}

// A detach or a blank releases the multitouch device with the end sequence, as PianoKeyboard::releaseAll does.
static void testMtReleaseAllEndSequence()
{
  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1200, 800}, {2, 2000, 800}})}), 100));
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1200, 800}, {2, 2000, 800}})}), 200));
  CHECK(cover.i2cRead(packet({coverState(0x20)}), 300));   // the cover detached: the input released
  CHECK(cover.mt.size() >= 2);
  expectEndSequence(cover.mt.back(), false);   // a release claims nothing
  CHECK(cover.mt.back().frames[0].n == 2);
  CHECK(cover.pointer.back() == kPointerUp && cover.keys.back() == kKeysUp);
  CHECK(!cover.mt.back().claimed);

  CHECK(cover.i2cRead(packet({coverState(0x23)}), 400));   // back on
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1200, 800}, {2, 2000, 800}})}), 500));
  CHECK(cover.mt.back().claimed);
  cover.sleep(true, 600);   // a blank releases too
  expectEndSequence(cover.mt.back(), false);
  cover.sleep(false, 700);
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1200, 800}, {2, 2000, 800}})}), 800));
  CHECK(cover.mt.back().claimed);   // tracking again after the wake
}

// Codex P1 (the stuck plain button): a press the plain device holds when the multitouch route claims is released on
// the plain device once - the frames carry the press from there - so no later button-up is suppressed into a hold the
// plain mouse never lets go of.
static void testMtClaimReleasesPlainButton()
{
  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(cover.i2cRead(packet({contacts(1, 1, {{1, 1600, 1000}})}), 100));   // a press with one finger: the plain left button
  CHECK((cover.pointer == std::vector<PointerReport>{{1, 0, 0, 0, 0, 0, 0}}));
  CHECK(!cover.mt.back().claimed && cover.mt.back().frameCount == 0);

  CHECK(cover.i2cRead(packet({contacts(1, 2, {{1, 1600, 1000}, {2, 1700, 1000}})}), 200));   // a second finger: the route claims
  CHECK(cover.mt.back().claimed && cover.mt.back().frames[0].button == 1);   // the frames carry the press
  CHECK((cover.pointer == std::vector<PointerReport>{{1, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0}}));   // the handover release

  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 1000}, {2, 1700, 1000}})}), 300));   // the press ends while claimed
  CHECK(cover.mt.back().claimed && cover.mt.back().frames[0].button == 0);
  CHECK(cover.pointer.size() == 2);   // nothing plain: the plain mouse already let go

  CHECK(cover.i2cRead(packet({kLift}), 400));   // both fingers up: no stranded hold, no stray press
  CHECK(cover.pointer.size() == 2 && cover.pointer.back() == kPointerUp);
  CHECK(cover.mt.back().frameCount == 3);   // the end sequence (the press disqualified the tap)

  // The plain device stays healthy: a fresh one-finger touch moves the cursor again.
  CHECK(cover.i2cRead(packet({contacts(0, 1, {{1, 1600, 1000}})}), 600));
  const size_t before = cover.pointer.size();
  CHECK(cover.i2cRead(packet({contacts(0, 1, {{1, 1660, 1000}})}), 700));
  CHECK((cover.pointer.size() == before + 1 && cover.pointer.back() == PointerReport{0, 60, 0, 0, 0, 0, 0}));
}

// A staggered lift ends MT before the last finger lifts. The last lift must stay silent.
static void testMtStaggeredTwoFingerTap()
{
  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(cover.i2cRead(packet({contacts(0, 2, {{1, 1600, 1000}, {2, 1700, 1000}})}), 1000));   // two fingers
  CHECK(cover.mt.back().claimed && cover.mt.back().frameCount == 1);

  CHECK(cover.i2cRead(packet({contacts(0, 1, {{2, 1700, 1000}})}), 1080));   // finger 1 lifts first: the gesture's MT end
  expectEndSequence(cover.mt.back());
  CHECK(cover.mt.back().frames[0].n == 2);
  CHECK(cover.pointer.empty() && cover.gestures.empty());
  CHECK(cover.i2cRead(packet({kLift}), 1090));
  CHECK(cover.mt.back().claimed && !cover.mt.back().frameCount);
  CHECK(cover.gestures.size() == 1 && cover.gestures.back().most == 2);
  CHECK(cover.pointer.empty() && !cover.gestures.back().tap);
}

// Codex P1 (the dropped start): replacing one of three tracked fingers ({1,2,3} -> {1,2,4}) needs four records in the
// transition frame (3's lift + 1, 2 touching + 4's start); the frame carries all of them, so 4 is never touching
// without its start.
static void testMtReplacementCarriesLiftAndStart()
{
  CoverFixture cover({.mt = true});
  CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(cover.i2cRead(packet({contacts(0, 3, {{1, 1000, 800}, {2, 1600, 800}, {3, 2200, 800}})}), 100));
  CHECK(cover.mt.back().claimed && cover.mt.back().frameCount == 1);
  const CoverMtFrame &start = cover.mt.back().frames[0];
  CHECK(start.n == 3);
  for (unsigned i = 0; i < 3; ++i) CHECK(finger(start, i).id == i + 1 && finger(start, i).state == wn8030::kMtStateStart);

  CHECK(cover.i2cRead(packet({contacts(0, 3, {{1, 1000, 800}, {2, 1600, 800}, {4, 2200, 800}})}), 200));   // 3 out, 4 in, one frame
  CHECK(cover.mt.back().claimed && cover.mt.back().frameCount == 1);
  const CoverMtFrame &swap = cover.mt.back().frames[0];
  CHECK(swap.n == 4);   // the lift and the start both fit the frame
  CHECK(finger(swap, 0).id == 3 && finger(swap, 0).state == wn8030::kMtStateLift);
  CHECK(finger(swap, 1).id == 1 && finger(swap, 1).state == wn8030::kMtStateTouching);
  CHECK(finger(swap, 2).id == 2 && finger(swap, 2).state == wn8030::kMtStateTouching);
  CHECK(finger(swap, 3).id == 4 && finger(swap, 3).state == wn8030::kMtStateStart);
  CHECK(finger(swap, 3).x == mtCoverX(2200) && finger(swap, 3).type == wn8030::kMtTypeLittle);

  CHECK(cover.i2cRead(packet({contacts(0, 3, {{1, 1000, 800}, {2, 1600, 800}, {4, 2200, 800}})}), 300));
  const CoverMtFrame &on = cover.mt.back().frames[0];   // the frame after: 4 touching, its start seen before this
  CHECK(on.n == 3);
  CHECK(finger(on, 2).id == 4 && finger(on, 2).state == wn8030::kMtStateTouching);

  CHECK(cover.i2cRead(packet({kLift}), 1000));
  expectEndSequence(cover.mt.back());   // the three tracked fingers lift together at the end
}

// The device's answers (the cover's 9400 x 4200 surface) and the frame encoding, as MtHid.h gives them.
static void testMtFeatureAnswersAndFrameEncoding()
{
  const wn8030::MtSurface surface = kMtCoverSurface;
  CHECK(surface.width == 9400 && surface.height == 4200);
  CHECK(wn8030::mtFeatureBytes(0xd9) == 17 && wn8030::mtFeatureBytes(0xd3) == 13 && wn8030::mtFeatureBytes(0xd0) == 16);
  CHECK(wn8030::mtFeatureBytes(0xdb) == 74 && wn8030::mtFeatureBytes(0x01) == 5 && wn8030::mtFeatureBytes(0x7f) == 5);
  CHECK(wn8030::mtFeatureBytes(0x44) == 0);   // not a feature this device answers

  uint8_t buf[128] = {};
  CHECK(wn8030::mtFeature(0xd9, 0, surface, buf, sizeof buf) == 17);
  CHECK(buf[0] == 0xd9);
  CHECK(buf[1] == 0xb8 && buf[2] == 0x24 && buf[3] == 0 && buf[4] == 0);   // 9400 = 0x24b8, u32 LE
  CHECK(buf[5] == 0x68 && buf[6] == 0x10 && buf[7] == 0 && buf[8] == 0);   // 4200
  CHECK(wn8030::mtFeature(0x01, 0xd9, surface, buf, sizeof buf) == 5);
  CHECK(buf[0] == 0x01 && buf[1] == 0xd9 && buf[2] == 0x00 && buf[3] == 0x10 && buf[4] == 0x00);
  CHECK(wn8030::mtFeature(0xdb, 0, surface, buf, sizeof buf) == 74);
  CHECK(buf[50] == 0xd9 && buf[51] == 0xb8 && buf[52] == 0x24);   // the surface inside the bundle
  CHECK(wn8030::kMtDescriptor.length > 60 && wn8030::kMtDescriptor.length <= sizeof wn8030::kMtDescriptor.bytes);
  CHECK(wn8030::kMtDescriptor.bytes[0] == 0x05 && wn8030::kMtDescriptor.bytes[2] == 0x09);   // GD / Mouse

  const wn8030::MtFinger two[3] = {{1, mtCoverX(800), mtCoverY(800), wn8030::kMtTypeIndex, wn8030::kMtStateTouching,
                                        wn8030::kMtMajor, wn8030::kMtMinor, wn8030::kMtSize, wn8030::kMtPressure},
                                       {2, mtCoverX(2400), mtCoverY(800), wn8030::kMtTypeMiddle, wn8030::kMtStateTouching,
                                        wn8030::kMtMajor, wn8030::kMtMinor, wn8030::kMtSize, wn8030::kMtPressure},
                                       {3, 0, 0, wn8030::kMtTypeRing, wn8030::kMtStateTouching, 20, 20, 10, 5}};
  uint8_t frame[wn8030::kMtMaxReport] = {};
  CHECK(wn8030::mtFrame(two, 2, 1, 100, frame) == 12 + 9 * 2);
  CHECK(frame[0] == wn8030::kMtReportId && frame[1] == 1);   // the header's left bit
  CHECK(frame[7] == 0x03 && frame[8] == 0x31);                   // a finger or the button active, the multitouch ID
  CHECK(frame[9] == 0x21 && frame[10] == 0x03 && frame[11] == 0);   // (100 ms << 3) | switch, LE24
  wn8030::MtFinger back{};
  wn8030::mtUnpack(frame + 12, back);
  CHECK(back.id == 1 && back.type == wn8030::kMtTypeIndex && back.state == wn8030::kMtStateTouching);
  CHECK(back.x == mtCoverX(800) && back.y == mtCoverY(800) && back.pressure == wn8030::kMtPressure);
  wn8030::mtUnpack(frame + 12 + 9, back);
  CHECK(back.id == 2 && back.x == mtCoverX(2400) && back.y == mtCoverY(800));
  CHECK(wn8030::mtFrame(two, 2, 2, 100, frame) == 30 && frame[1] == 0);   // the right bit has no header slot
  CHECK(wn8030::mtFrame(two, 3, 0, 0, frame) == 39);   // three slots, the report stays inside the descriptor
  CHECK(wn8030::kMtMaxReport >= 39);
  const uint64_t wrap = 1u << 21;
  uint64_t last = wrap - 2;
  for (unsigned i = 0; i < 3; ++i) {
    last = wn8030::mtNextMs(last, wrap - 1);
    CHECK(last == wrap - 1 + i);
    const uint8_t press = i == 0;
    CHECK(wn8030::mtFrame(two, 2, press, uint32_t(last), frame) == 30);
    const unsigned header = frame[9] | frame[10] << 8 | frame[11] << 16;
    CHECK((header & 7) == press && frame[1] == press);
    CHECK((header >> 3) == (last & (wrap - 1)));
  }
}

// A missing MT device used to silence both paths just because the boot argument was on.
static void testMissingReceiver()
{
  Pointer p({.mt = true});
  uint8_t out[2][kPointerBytes];
  unsigned wheels = 0;
  for (unsigned i = 0; i < 4; ++i) {
    const auto r = contacts(0, 2, {{1, 1000, uint16_t(800 + 50 * i)}, {2, 1600, uint16_t(800 + 50 * i)}});
    if (p.touch(r.data(), 1000 + i * 150, out)) {
      CHECK(int8_t(out[0][5]) < 0);
      ++wheels;
    }
  }
  CHECK(wheels == 2 && p.mtFrames() == 0);
}

static void testFeatureNegotiation()
{
  wn8030::MtFeatures host;
  const wn8030::MtSurface size = kMtCoverSurface;
  std::vector<uint8_t> response;
  auto read = [&](uint8_t id, unsigned room = 74, bool full = true) {
    response.clear();
    return host.get(id, size, room, [&](const uint8_t *bytes, unsigned n) {
      response.assign(bytes, bytes + n);
      return full;
    });
  };
  auto set = [&](uint8_t id, uint8_t value) {
    const uint8_t request[] = {id, value};
    return host.set(id, request, sizeof request);
  };

  CHECK(read(0) && response == std::vector<uint8_t>({0, 1}));
  CHECK(read(2) && response == std::vector<uint8_t>({2, 1}));
  CHECK(!read(1) && !read(0x44));
  CHECK(!set(1, 0) && !set(1, 1) && !set(1, 0x44) && !set(2, 2));
  const uint8_t bad[] = {0, 1, 1};
  CHECK(!host.set(2, bad, 2) && !host.set(0, bad, 1) && !host.set(0, bad, 3));
  CHECK(set(1, 0xd9) && read(1, 5) && response == std::vector<uint8_t>({1, 0xd9, 0, 16, 0}));
  CHECK(!read(0xdb, 73) && response.empty());
  CHECK(!read(0xd9, 17, false) && host.session() == 0);
  CHECK(read(0xd9, 17) && host.session());
  const auto first = host.session();
  CHECK(set(2, 1) && host.session() == first);
  CHECK(set(0, 0) && !host.session());
  CHECK(read(2) && response[1] == 0);
  CHECK(read(0xdb) && !host.session());
  CHECK(set(2, 1) && host.session() && host.session() != first);

  for (auto id : {0, 2, 0xd9, 0xdb}) {
    wn8030::MtFeatures fresh;
    const uint8_t enable[] = {uint8_t(id), 1};
    if (id < 3) CHECK(fresh.set(id, enable, sizeof enable));
    else CHECK(fresh.get(id, size, 74, [](const uint8_t *, unsigned) { return true; }));
    CHECK(fresh.session());
  }
}

static void testSessionHandover()
{
  Pointer p({.gestures = true, .mt = true});
  uint8_t out[2][kPointerBytes];
  CoverMtOut o;
  uint64_t time = 0;
  auto touch = [&](const TouchReport &r, uint32_t session) {
    o = {};
    return p.touch(r.data(), time += 25, out, &o, session);
  };
  const auto one = contacts(0, 1, {{1, 1000, 800}});
  const auto two = contacts(0, 2, {{1, 1000, 800}, {2, 1600, 800}});
  const auto pan = contacts(0, 2, {{1, 1200, 800}, {2, 1800, 800}});
  CHECK(!touch(two, 0) && !o.claimed);
  CHECK(touch(pan, 1) == 1 && out[0][6] && !o.frameCount);  // host appeared mid-scroll
  CHECK(!touch(kLift, 1));
  CHECK(!touch(one, 1));
  CHECK(!touch(two, 1) && o.claimed && o.frameCount == 1);

  for (uint32_t next : {0u, 3u}) {
    CHECK(!touch(one, next));   // disabled or disabled and re-enabled between reports
    expectEndSequence(o);
    CHECK(!touch(contacts(0, 4, {{4, 500, 700}, {5, 800, 700}, {6, 1100, 700}}), 3));
    CHECK(!o.frameCount && o.claimed);
    CHECK(!touch(kLift, 3));    // continuation, not all-up
    CHECK(!touch(contacts(0, 3, {{4, 900, 700}, {5, 1200, 700}, {6, 1500, 700}}), 3));
    CHECK(!o.frameCount && o.claimed && p.takeSwipe() == Swipe::none);
    CHECK(!touch(kLift, 3) && !o.frameCount);
    CHECK(!touch(two, 1) && o.claimed && o.frameCount == 1);
  }
  CHECK(!touch(kLift, 0));
  expectEndSequence(o);  // a cancelled two-finger tap cannot click
  CHECK(!p.taps());
  CHECK(!touch(two, 0) && !o.claimed);
  CHECK(touch(pan, 0) == 1 && out[0][6]);
}

// Read the HID short items as the host sees them. Feature reports share the mouse collection.
static void testCoverDescriptor()
{
  CHECK(wn8030::kMtVendorId == 0x05ac && wn8030::kMtProductId == 613);   // pinned USB TopCase profile
  unsigned id = 0, width = 0, count = 0, depth = 0, collections = 0, feature[256] = {}, input[256] = {};
  unsigned page = 0, usage = 0;
  for (unsigned at = 0; at < wn8030::kMtDescriptor.length;) {
    const uint8_t item = wn8030::kMtDescriptor.bytes[at++];
    const unsigned bytes = (item & 3) == 3 ? 4 : item & 3;
    CHECK(at + bytes <= wn8030::kMtDescriptor.length);
    unsigned value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= unsigned(wn8030::kMtDescriptor.bytes[at++]) << (8 * i);
    switch (item & 0xfc) {
    case 0x04: page = value; break;
    case 0x08: usage = value; break;
    case 0xa0: if (!depth++) ++collections; break;
    case 0xc0: CHECK(depth); --depth; break;
    case 0x84: CHECK(value && value < 256); id = value; break;
    case 0x74: width = value; break;
    case 0x94: count = value; break;
    case 0x80:
      if (id == 2 && !input[id]) CHECK(page == 9 && usage == 1 && count == 1 && width == 1);
      input[id] += width * count;
      break;
    case 0xb0:
      CHECK(collections == 1 && depth == 1 && id && page == 0xff00 && usage == id && width == 8);
      feature[id] += width * count;
      break;
    }
  }
  CHECK(!depth && collections == 3 && input[2] == 7 * 8 && input[0x3f] == 16 * 8 && input[0x44] == 1387 * 8);
  CHECK(!feature[0] && feature[1] == 32 && feature[2] == 8 && feature[0xdb] == 73 * 8);
  for (unsigned i = 1; i < 256; ++i) {
    const unsigned n = wn8030::mtFeatureBytes(uint8_t(i));
    CHECK(feature[i] == (n ? 8 * (n - 1) : 0));
  }
}

static void testCoverGeometry()
{
  const wn8030::MtSurface size = kMtCoverSurface;
  uint8_t direct[17], compound[74];
  CHECK(wn8030::mtFeature(0xd9, 0, size, direct, sizeof direct) == sizeof direct);
  CHECK(wn8030::mtFeature(0xdb, 0, size, compound, sizeof compound) == sizeof compound);
  CHECK(std::equal(direct, direct + sizeof direct, compound + 50));
  for (unsigned x : {0u, unsigned(kTouchXMax)}) for (unsigned y : {0u, unsigned(kTouchYMax)}) {
    wn8030::MtFinger corner{};
    corner.x = mtCoverX(x);
    corner.y = mtCoverY(y);
    uint8_t report[wn8030::kMtMaxReport];
    CHECK(wn8030::mtFrame(&corner, 1, 0, 0, report) == 21);
    wn8030::MtFinger decoded{};
    wn8030::mtUnpack(report + 12, decoded);
    CHECK(int16_t(le16(direct + (x ? 13 : 9))) == 2 * decoded.x);
    CHECK(int16_t(le16(direct + (y ? 11 : 15))) == 5000 + 2 * decoded.y);
  }
}

static void testCoverPinch()
{
  Pointer pointer({.mt = true});
  Pointer plain({.mt = true});
  uint8_t out[2][kPointerBytes];
  CoverMtOut o;
  int last = 0;
  unsigned i = 0;
  for (int spread : {120, 180, 240, 300, 210, 120}) {
    const auto r = contacts(0, 2, {{3, uint16_t(1600 - spread), 800}, {8, uint16_t(1600 + spread), 800}});
    CHECK(!plain.touch(r.data(), 100 + 16 * i, out, &o, 0));
    CHECK(!pointer.touch(r.data(), 100 + 16 * i, out, &o, 1));
    CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == 2);
    const auto &a = finger(o.frames[0], 0);
    const auto &b = finger(o.frames[0], 1);
    CHECK(a.id == 1 && b.id == 2 && a.y == b.y);
    CHECK(a.state == (i ? wn8030::kMtStateTouching : wn8030::kMtStateStart) && a.state == b.state);
    CHECK(i < 4 ? b.x - a.x > last : b.x - a.x < last);
    last = b.x - a.x;
    ++i;
  }
  // The centroid never moved. Each finger travelled 360 counts within the tap window.
  CHECK(!pointer.touch(kLift.data(), 195, out, &o, 1));
  expectEndSequence(o);
  CHECK(!plain.touch(kLift.data(), 195, out, &o, 0));
  Gesture g;
  CHECK(pointer.takeGesture(&g) && g.travel == 360 && !g.tap);
  CHECK(plain.takeGesture(&g) && g.travel == 360 && !g.tap);
}

// Issue #42. Short flicks below lock and stationary touches must never set the physical switch.
static void testMtShortTouches()
{
  for (unsigned fingers : {1u, 2u, 3u}) {
    Pointer p({.tap = true, .mt = true});
    CoverMtOut o;
    uint8_t out[2][kPointerBytes];
    const Finger a{3, 1200, 800}, b{8, 1700, 800}, c{5, 2100, 800};
    const auto r = fingers == 1 ? contacts(0, 1, {a}) :
                   fingers == 2 ? contacts(0, 2, {a, b}) : contacts(0, 3, {a, b, c});
    CHECK(!p.touch(r.data(), 100, out, &o, 1));
    if (fingers > 1) {
      CHECK(o.claimed && o.frameCount == 1 && !o.frames[0].button);
      CHECK(o.frames[0].activeTips() == fingers);
    }
    const unsigned n = p.touch(kLift.data(), 175, out, &o, 1);
    Gesture g;
    CHECK(p.takeGesture(&g) && g.most == fingers);
    if (fingers == 1) {
      CHECK(!o.frameCount && !n && g.tap == 1 && !p.taps());
      CHECK(p.tapDeadlineMs() == 255 && !p.flushTap(254, 1, out));
      CHECK(p.flushTap(255, 1, out) == 2 && out[0][0] == 1 && !out[1][0]);
      CHECK(!p.flushTap(256, 1, out) && p.taps() == 1);
    } else {
      CHECK(!n && !g.tap && !p.taps());
      expectEndSequence(o);
      CHECK(o.frames[0].n == fingers);
    }
  }
}

// #295: a short single contact ends before the pair is counted. Exercise both finishTouch paths.
static void testPreScrollLift()
{
  wn8030::MtFeatures host;
  const uint8_t enable[] = {2, 1};
  CHECK(host.set(2, enable, sizeof enable) && host.session());
  const Finger a{3, 1200, 800}, b{8, 1700, 800}, up{3, 1200, 800, 4};
  for (unsigned gap : {47u, 53u, 55u, 61u, 66u, 68u}) for (bool replace : {false, true}) {
    Pointer p({.mt = true});
    CoverMtOut o;
    uint8_t out[2][kPointerBytes];
    auto send = [&](TouchReport r, unsigned ms) {
      return p.touch(r.data(), ms, out, &o, host.session());
    };
    CHECK(!send(contacts(0, 1, {a}), 100));
    CHECK(!send(replace ? contacts(0, 2, {up, b}) : kLift, 130));
    if (!replace) CHECK(!send(contacts(0, 1, {b}), 145));
    CHECK(!send(contacts(0, 2, {a, b}), 130 + gap));
    CHECK(o.claimed && o.frameCount == 1 && !o.frames[0].button);
    CHECK(!send(contacts(0, 2, {{3, 1200, 950}, {8, 1700, 950}}), 205));
    CHECK(o.claimed && !o.frames[0].button);
    CHECK(!send(kLift, 230));
    expectEndSequence(o);
    CHECK(!p.flushTap(300, host.session(), out) && !p.taps());
  }
}

static void testPendingTapMotion()
{
  Pointer p({.mt = true});
  CoverMtOut o;
  uint8_t out[2][kPointerBytes];
  auto send = [&](TouchReport r, unsigned ms) { return p.touch(r.data(), ms, out, &o, 1); };
  CHECK(!send(contacts(0, 1, {{3, 1200, 800}}), 100));
  CHECK(!send(kLift, 130) && p.tapDeadlineMs() == 210);
  CHECK(!send(contacts(0, 1, {{8, 1200, 800}}), 150));
  CHECK(send(contacts(0, 1, {{8, 1500, 800}}), 165) == 1);
  CHECK(!out[0][0] && le16(out[0] + 1) == 300);
  CHECK(!p.flushTap(210, 1, out) && !p.taps());
}

static void testPendingTapSplit()
{
  for (unsigned press : {1u, 0u}) {
    Pointer p({.mt = true});
    CoverMtOut o;
    uint8_t out[2][kPointerBytes];
    auto send = [&](TouchReport r, unsigned ms) { return p.touch(r.data(), ms, out, &o, 1); };
    CHECK(!send(contacts(0, 1, {{3, 1200, 800}}), 100));
    CHECK(!send(kLift, 130) && p.tapDeadlineMs() == 210);
    CHECK(!send(contacts(press, 4, {{1, 900, 800}, {2, 1200, 800}, {3, 1500, 800}}), 209));
    CHECK(!p.flushTap(210, 1, out) && !p.taps());
    CHECK(!send(contacts(0, 0, {{4, 1800, 800}}), 212));
    CHECK(o.claimed && o.frameCount == 1 && o.frames[0].button == press && !p.taps());
  }
}

static void testPendingTap()
{
  Pointer p({.mt = true});
  CoverMtOut o;
  uint8_t out[2][kPointerBytes];
  const auto one = contacts(0, 1, {{3, 1200, 800}});
  auto send = [&](TouchReport r, unsigned ms) { return p.touch(r.data(), ms, out, &o, 1); };
  CHECK(!send(one, 100));
  CHECK(!send(contacts(0, 3, {{3, 1200, 800, 4}, {8, 1700, 800}, {9, 2100, 800}}), 130));
  CHECK(o.claimed && !p.tapDeadlineMs() && !p.taps());
  CHECK(!send(kLift, 150));
  CHECK(!send(one, 200) && !send(kLift, 230));
  CHECK(!send(one, 250) && send(kLift, 280) == 2 && out[0][0] == 1 && !out[1][0]);
  CHECK(p.flushTap(360, 1, out) == 2 && p.taps() == 2);
  CHECK(!send(one, 400) && !send(kLift, 430));
  CHECK(send(contacts(1, 1, {{3, 1200, 800}}), 450) == 1 && out[0][0] == 1);
  CHECK(!p.flushTap(510, 1, out));
  CHECK(send(kLift, 520) == 1 && !out[0][0]);
  CHECK(!send(one, 600) && !send(kLift, 630));
  CHECK(!p.flushTap(710, 3, out) && !p.tapDeadlineMs());
  CHECK(!send(one, 800) && !send(kLift, 830));
  p.reset();
  CHECK(!p.flushTap(910, 1, out) && p.taps() == 2);
  Pointer disabled({.tap = false, .mt = true});
  CHECK(!disabled.touch(one.data(), 100, out, &o, 1));
  CHECK(!disabled.touch(kLift.data(), 130, out, &o, 1) && !disabled.tapDeadlineMs());
}

static void testQuickScroll()
{
  // Compare disabled, unnegotiated and negotiated MT at and just below the axis lock.
  struct Motion { int dx, dy; bool scroll; };
  struct Route { bool mt; uint32_t session; };
  enum Path { together, staggered, oneFirst };
  for (const auto [mt, session] : {Route{false, 1}, {true, 0}, {true, 1}}) for (Path path : {together, staggered, oneFirst}) {
    const bool claimed = mt && session, stagger = path != together;
    Pointer pointer({.tap = true, .mt = mt});
    for (const auto [dx, dy, scroll] : {Motion{0, 150, true}, {40, 0, true}, {0, 60, true},
                                        {39, 0, false}, {0, 59, false}, {0, 0, false}}) {
      uint8_t out[2][kPointerBytes];
      CoverMtOut o;
      unsigned wheels = 0;
      const uint64_t start = 100 + 300 * pointer.gestures();
      if (path == oneFirst) {
        const auto one = contacts(0, 1, {{3, 1200, 800}});
        CHECK(!pointer.touch(one.data(), start - 5, out, &o, session) && !o.frameCount);
      }
      for (int i = 0; i <= 3; ++i) {
        const uint16_t x = 1200 + dx * i / 3, y = 800 + dy * i / 3;
        const auto r = contacts(0, 2, {{3, x, y}, {8, uint16_t(x + 500), y}});
        if (pointer.touch(r.data(), start + 16 * i, out, &o, session)) {
          CHECK(!out[0][0] && out[0][dx ? 6 : 5]);
          ++wheels;
        }
        if (claimed) CHECK(o.claimed && o.frameCount == 1 && !o.frames[0].button);
      }
      CHECK(bool(wheels) == (scroll && !claimed));
      if (stagger) {
        const auto one = contacts(0, 1, {{3, uint16_t(1200 + dx), uint16_t(800 + dy)}});
        CHECK(!pointer.touch(one.data(), start + 64, out, &o, session));
        if (claimed) expectEndSequence(o);
      }
      const unsigned n = pointer.touch(kLift.data(), start + 75, out, &o, session);
      if (claimed) {
        CHECK(!n && !pointer.taps());
        if (stagger) CHECK(o.claimed && !o.frameCount);
        else expectEndSequence(o);
      } else {
        CHECK(!o.frameCount);
        CHECK(scroll ? !n : n == 2 && out[0][0] == 2 && !out[1][0]);
      }
      Gesture g;
      CHECK(pointer.takeGesture(&g) && g.tap == (claimed || scroll ? 0 : 2));
    }
  }
}

static void testTapTravel()
{
  // Swap report slots on every sample. 225 Y = 150 X counts, 228 Y = 152 X counts.
  for (uint32_t session : {0u, 1u}) for (bool pair : {false, true}) for (int step : {25, 38}) {
    Pointer pointer({.mt = true});
    uint8_t out[2][kPointerBytes];
    CoverMtOut o;
    for (int i = 0; i <= (step == 25 ? 9 : 6); ++i) {
      const Finger a{3, 1200, uint16_t(800 - step * i)}, b{8, 1700, uint16_t(800 + step * i)};
      const auto r = !pair ? contacts(0, 1, {a}) :
                     i % 2 ? contacts(0, 2, {b, a}) : contacts(0, 2, {a, b});
      const unsigned n = pointer.touch(r.data(), 100 + 10 * i, out, &o, session);
      CHECK(pair ? !n : n == unsigned(i > 0));
    }
    unsigned n = pointer.touch(kLift.data(), 210, out, &o, session);
    if (session && !pair) {
      CHECK(!n);
      n = pointer.flushTap(290, session, out);
    }
    const bool tap = step == 25;
    Gesture g;
    CHECK(pointer.takeGesture(&g) && g.travel == (tap ? 150u : 152u));
    CHECK(g.tap == (tap && !(pair && session) ? (pair ? 2 : 1) : 0));
    if (pair && session) {
      CHECK(!n);
      expectEndSequence(o);
    } else {
      CHECK(!o.frameCount && (tap ? n == 2 && out[0][0] == g.tap && !out[1][0] : !n));
    }
  }
  // The longer path leaves first. Its 160 counts still rule out a tap when the last finger lifts.
  for (uint32_t session : {0u, 1u}) {
    Pointer pointer({.mt = true});
    uint8_t out[2][kPointerBytes];
    CoverMtOut o;
    const auto start = contacts(0, 2, {{3, 1200, 800}, {8, 1700, 800}});
    const auto apart = contacts(0, 2, {{8, 1860, 800}, {3, 1060, 800}});
    const auto one = contacts(0, 1, {{3, 1060, 800}});
    CHECK(!pointer.touch(start.data(), 100, out, &o, session));
    CHECK(!pointer.touch(apart.data(), 120, out, &o, session));
    CHECK(!pointer.touch(one.data(), 150, out, &o, session));
    if (session) expectEndSequence(o);
    CHECK(!pointer.touch(kLift.data(), 165, out, &o, session) && !o.frameCount);
    Gesture g;
    CHECK(pointer.takeGesture(&g) && g.travel == 160 && !g.tap);
  }
}

static void testTapHandoff()
{
  // One finger moves, a second joins, then the first lifts and the second moves.
  // The pointer rebases twice but the tap budget covers the whole touch.
  for (uint32_t session : {0u, 1u}) {
    Pointer p({.mt = true});
    for (uint16_t dx : {100, 75, 0}) {
      uint8_t out[2][kPointerBytes];
      CoverMtOut o;
      const uint64_t t = 100 + 300 * p.gestures();
      const uint16_t x = 1200 + dx;
      auto send = [&](const TouchReport &r, unsigned dt) { return p.touch(r.data(), t + dt, out, &o, session); };
      CHECK(!send(contacts(0, 1, {{3, 1200, 800}}), 0));
      CHECK(send(contacts(0, 1, {{3, x, 800}}), 16) == unsigned(dx != 0));
      CHECK(!send(contacts(0, 2, {{3, x, 800}, {8, 1700, 800}}), 32));
      CHECK(!send(contacts(0, 1, {{8, 1700, 800}}), 48));
      if (session) expectEndSequence(o);
      CHECK(send(contacts(0, 1, {{8, uint16_t(1700 + dx), 800}}), 64) == unsigned(dx && !session));
      const unsigned n = send(kLift, 75);
      Gesture g;
      CHECK(p.takeGesture(&g) && g.travel == 2u * dx && !o.frameCount);
      if (session || dx == 100) CHECK(!g.tap && !n);
      else CHECK(g.tap == 2 && n == 2 && out[0][0] == 2 && !out[1][0]);
    }
  }
}

static void testScrollAfterClick()
{
  // A physical click ends at 95 ms. The plain pointer settles until 145 ms,
  // but a negotiated trackpad receives all four subsequent two-finger reports.
  for (bool stagger : {false, true}) {
    Pointer p({.mt = true});
    uint8_t out[2][kPointerBytes];
    CoverMtOut o;
    auto send = [&](const TouchReport &r, unsigned t) { return p.touch(r.data(), t, out, &o, 1); };
    const auto pressed = contacts(1, 1, {{3, 1200, 800}});
    CHECK(send(pressed, 30) == 1 && out[0][0] == 1);
    CHECK(send(kLift, 95) == 1 && !out[0][0]);
    for (unsigned i = 0; i < 4; ++i) {
      const uint16_t y = 800 + 50 * i;
      CHECK(!send(contacts(0, 2, {{3, 1200, y}, {8, 1700, y}}), 100 + 16 * i));
      CHECK(o.claimed && o.frameCount == 1 && !o.frames[0].button);
    }
    if (stagger) {
      CHECK(!send(contacts(0, 1, {{3, 1200, 950}}), 161));
      expectEndSequence(o);
    }
    CHECK(!send(kLift, 175) && !p.taps());
    if (stagger) CHECK(!o.frameCount);
    else expectEndSequence(o);
    CHECK(!send(contacts(0, 2, {{3, 1200, 800}, {8, 1700, 800}}), 300));
    CHECK(!send(kLift, 360) && !p.taps());
    expectEndSequence(o);

    CHECK(send(pressed, 400) == 1 && out[0][0] == 1);
    CHECK(send(kLift, 465) == 1 && !out[0][0]);
    CHECK(!send(contacts(0, 1, {{3, 1200, 800}}), 470));
    CHECK(!send(contacts(0, 1, {{3, 1300, 800}}), 500));
    CHECK(send(contacts(0, 1, {{3, 1310, 800}}), 515) == 1 && out[0][1] == 10);
  }
}

// A moving finger in the thumb strip must not turn a vertical two-finger stroke into cursor motion.
static void testMtScrollAtEdge()
{
  for (int wheel : {1, 5, 200}) {
    for (int dy : {-20, 20}) {
      CoverFixture c({.scrollCounts = wheel, .mt = true});
      CHECK(c.i2cRead(packet({coverState(0x23)}), 0));
      for (unsigned i = 0; i < 4; ++i) {
        const Finger a{1, 1100, uint16_t(1440 + int(i) * dy)}, b{2, 1500, uint16_t(1960 + int(i) * dy)};
        CHECK(c.i2cRead(packet({i & 1 ? contacts(0, 2, {b, a}) : contacts(0, 2, {a, b})}), 100 + i * 8));
        CHECK(c.pointer.empty());
        const auto &o = c.mt.back();
        if (!i) { CHECK(!o.claimed); continue; }
        CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == 2);
        const auto &f = finger(o.frames[0], i & 1);
        CHECK(f.y == mtCoverY(a.y));
        CHECK(f.state == (i == 1 ? wn8030::kMtStateStart : wn8030::kMtStateTouching));
      }
      if (dy < 0) {
        CHECK(c.i2cRead(packet({contacts(0, 1, {{1, 1100, 1380}})}), 132));
        expectEndSequence(c.mt.back());
      }
      CHECK(c.i2cRead(packet({kLift}), 140));
      if (dy > 0) expectEndSequence(c.mt.back());
      CHECK(c.pointer.empty() && !c.gestures.empty() && !c.gestures.back().tap);
    }
  }
  CoverFixture crossing({.mt = true});
  CHECK(crossing.i2cRead(packet({coverState(0x23)}), 0));
  for (int d : {0, 1, 2, 2, 1, 0}) {
    const Finger a{1, 1000, uint16_t(1440 + d)}, b{2, 1600, uint16_t(kRestY - 1 + d)};
    CHECK(crossing.i2cRead(packet({contacts(0, 2, {a, b})}), 100 + crossing.mt.size() * 8));
    const auto &o = crossing.mt.back();
    CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == 2);
    CHECK(finger(o.frames[0], 1).y == mtCoverY(b.y));
  }
  CHECK(crossing.i2cRead(packet({kLift}), 600));
  expectEndSequence(crossing.mt.back());
  CHECK(crossing.pointer.empty());

  CoverFixture wheel;
  CHECK(wheel.i2cRead(packet({coverState(0x23)}), 0));
  for (unsigned i = 0; i <= 4; ++i) {
    const Finger a{1, 1100, uint16_t(1440 - i * 20)}, b{2, 1400, uint16_t(1960 - i * 20)};
    CHECK(wheel.i2cRead(packet({contacts(0, 2, {a, b})}), 100 + i * 8));
  }
  CHECK(wheel.i2cRead(packet({kLift}), 140));
  CHECK((wheel.pointer == std::vector<PointerReport>{{0, 0, 0, 0, 0, 8, 0}}));
}

static void testMtStationaryThumb()
{
  CoverFixture c({.mt = true});
  CHECK(c.i2cRead(packet({coverState(0x23)}), 0));
  const auto split = contacts(0, 2, {{1, 1000, 1440}, {2, 1200, 1960}});
  CHECK(c.i2cRead(packet({split}), 100));
  CHECK(c.i2cRead(packet({contacts(0, 2, {{1, 1000, 1380}, {2, 1200, 1960}})}), 110));
  CHECK(!c.mt.back().claimed && c.pointer.size() == 1);
  CHECK(c.i2cRead(packet({contacts(0, 2, {{1, 1000, 1380}, {2, 1200, 1900}})}), 120));
  CHECK(!c.mt.back().claimed);
  CHECK(c.i2cRead(packet({contacts(0, 2, {{1, 1000, 1390}, {2, 1200, 1880}})}), 130));
  CHECK(!c.mt.back().claimed);
  CHECK(c.i2cRead(packet({contacts(0, 2, {{1, 1000, 1370}, {3, 1200, 1860}})}), 140));
  CHECK(!c.mt.back().claimed);
  CHECK(c.i2cRead(packet({contacts(0, 2, {{1, 1000, 1350}, {3, 1200, 1840, 3}})}), 150));
  CHECK(!c.mt.back().claimed);
  CHECK(c.i2cRead(packet({contacts(0, 2, {{1, 1000, 1330}, {3, 1200, 1820}})}), 160));
  CHECK(!c.mt.back().claimed);
  CHECK(c.i2cRead(packet({contacts(1, 2, {{1, 1000, 1310}, {3, 1200, 1800}})}), 170));
  CHECK(!c.mt.back().claimed && c.pointer.back()[0] == 1);

  // Reused IDs after detach or a third finger must not inherit the earlier pair's decision.
  CoverFixture reset({.mt = true});
  CHECK(reset.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(reset.i2cRead(packet({split}), 100));
  const auto move = contacts(0, 2, {{1, 1000, 1420}, {2, 1200, 1940}});
  CHECK(reset.i2cRead(packet({move}), 110) && reset.mt.back().claimed);
  CHECK(reset.i2cRead(packet({coverState(0x20)}), 120));
  CHECK(reset.i2cRead(packet({coverState(0x23)}), 200));
  CHECK(reset.i2cRead(packet({split}), 210) && !reset.mt.back().claimed);
  CHECK(reset.i2cRead(packet({move}), 220) && reset.mt.back().claimed);
  CHECK(reset.i2cRead(packet({contacts(0, 3, {{1, 1000, 1420}, {2, 1200, 1940}, {3, 1500, 1430}})}), 230));
  CHECK(reset.i2cRead(packet({move}), 240));
  expectEndSequence(reset.mt.back());

  for (bool mt : {false, true}) {
    CoverFixture click({.mt = mt});
    CHECK(click.i2cRead(packet({coverState(0x23)}), 0));
    CHECK(click.i2cRead(packet({contacts(0, 2, {{1, 1000, 1710}, {2, 1200, 1900}})}), 100));
    CHECK(click.i2cRead(packet({contacts(0, 2, {{1, 1000, 1700}, {2, 1200, 1900}})}), 110));
    if (mt) expectEndSequence(click.mt.back());
    CHECK(click.i2cRead(packet({contacts(1, 2, {{1, 1000, 1700}, {2, 1200, 1900}})}), 120));
    if (mt) CHECK(click.pointer.empty() && !click.mt.back().frameCount);
    else CHECK(click.pointer.size() == 1 && click.pointer.back()[0] == 1);
  }
}

static void testMtSwipeAtEdge()
{
  for (int dx : {-60, 0, 60}) {
    for (int dy : {-40, 0, 40}) {
      if ((dx == 0) == (dy == 0)) continue;
      CoverFixture c({.mt = true});
      CHECK(c.i2cRead(packet({coverState(0x23)}), 0));
      for (int i = 0; i < 3; ++i) {
        const Finger a{1, uint16_t(800 + i * dx), uint16_t(900 + i * dy)};
        const Finger b{2, uint16_t(1300 + i * dx), uint16_t(960 + i * dy)};
        const Finger low{3, uint16_t(1800 + i * dx), uint16_t(1850 + i * dy)};
        CHECK(c.i2cRead(packet({i & 1 ? contacts(0, 3, {low, b, a}) : contacts(0, 3, {a, b, low})}), 100 + i * 8));
        const auto &o = c.mt.back();
        CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == (i ? 3u : 2u));
      }
      CHECK(c.i2cRead(packet({kLift}), 140));
      expectEndSequence(c.mt.back());
      CHECK(c.keys.empty() && c.pointer.empty());
    }
  }
}

static void testMtFourthContact()
{
  CoverFixture c({.mt = true});
  CHECK(c.i2cRead(packet({coverState(0x23)}), 0));
  const auto head = contacts(0, 4, {{1, 500, 800}, {2, 1000, 800}, {3, 1500, 800}});
  const auto tail = contacts(0, 0, {{4, 2000, 800}});
  CHECK(c.i2cRead(packet({head, tail}), 100));
  CHECK(c.mt.size() == 2 && !c.mt[0].frameCount);
  const auto &o = c.mt.back();
  CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == 4);
  CHECK(o.frames[0].activeTips() == 4 && finger(o.frames[0], 3).x == mtCoverX(2000));
  CHECK(c.i2cRead(packet({kLift}), 110));
  expectEndSequence(c.mt.back());
  CHECK(c.keys.empty() && c.pointer.empty() && !c.gestures.back().tap);
}

static void testMtGroupTransitions()
{
  for (bool press : {false, true}) {
    CoverFixture cover({.mt = true});
    CHECK(cover.i2cRead(packet({coverState(0x23)}), 0));
    const auto three = contacts(0, 3, {{2, 800, 900}, {3, 1100, 970}, {4, 1300, 1850}});
    CHECK(cover.i2cRead(packet({three}), 100));
    CHECK(cover.i2cRead(packet({contacts(press, 3, {{2, 850, 900}, {3, 1150, 970}, {4, uint16_t(press ? 1350 : 1300), 1850}})}), 110));
    CHECK(cover.mt.back().frames[0].n == 2);  // a stationary thumb or press cannot start a swipe
  }

  CoverFixture c({.mt = true});
  CHECK(c.i2cRead(packet({coverState(0x23)}), 0));
  CHECK(c.i2cRead(packet({contacts(0, 2, {{1, 1000, kRestY - 1}, {2, 1600, kRestY - 1}})}), 100));
  const auto joined = contacts(0, 3, {{3, 700, 900}, {2, 1600, kRestY}, {1, 1000, kRestY}});
  CHECK(c.i2cRead(packet({joined, joined}), 110));
  for (unsigned i : {1u, 2u}) {
    CHECK(c.mt[i].claimed && c.mt[i].frameCount == 1 && c.mt[i].frames[0].n == 3);
    CHECK(finger(c.mt[i].frames[0], 1).state == wn8030::kMtStateTouching);
  }
  CHECK(c.i2cRead(packet({kLift}), 350));
  expectEndSequence(c.mt.back());
  CHECK(c.pointer.empty() && c.keys.empty());
}

// Feed the driver directly. The I2C fixture intentionally rejects reports declaring over five records.
static void testMtHybridPackets()
{
  Pointer p({.gestures = true, .mt = true});
  uint8_t out[2][kPointerBytes];
  CoverMtOut o;
  uint64_t time = 1000;
  auto touch = [&](const TouchReport &r, uint32_t session = 1) {
    CHECK(!p.touch(r.data(), ++time, out, &o, session));
    CHECK(p.takeSwipe() == Swipe::none);
  };
  auto head = contacts(0, 4, {{1, 500, 800}, {2, 1000, 800}, {3, 1500, 800}});
  const auto tail = contacts(0, 0, {{4, 2000, 800}});
  const auto two = contacts(0, 2, {{1, 500, 800}, {2, 1000, 800}});
  touch(head);
  touch(kLift);   // missing tail followed by all-up
  CHECK(!o.frameCount);
  touch(two);
  touch(head);
  CHECK(!o.frameCount);
  touch(kLift);
  expectEndSequence(o);
  const auto lifts = contacts(0, 4, {{1, 500, 800, 4}, {2, 1000, 800, 4}, {3, 1500, 800, 4}});
  const auto lastLift = contacts(0, 0, {{4, 2000, 800, 4}});
  for (uint32_t next : {0u, 3u}) {
    // Even an empty last slot during handover must not rearm tips still down in the primary.
    for (bool blank : {false, true}) {
      for (unsigned prior : {0u, 2u, 4u}) {
        p.reset();
        if (prior == 2) touch(two);
        if (prior == 4) { touch(head); touch(tail); }
        touch(head, prior == 4 ? next : 1);   // switch before the primary or before its continuation
        touch(blank ? kLift : tail, next);
        if (prior) expectEndSequence(o);
        else CHECK(!o.frameCount);
        touch(two, 3);
        CHECK(o.claimed && !o.frameCount);
        touch(contacts(0, 1, {{1, 510, 800}}), 3);
        CHECK(o.claimed && !o.frameCount);
        touch(kLift, 3);
        CHECK(!o.frameCount && !p.taps());
        touch(two, 3);
        CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == 2);
        touch(kLift, 0);
        expectEndSequence(o);
      }
    }
    // Either a single or a split primary can replace a missing tail at handover.
    for (bool split : {false, true}) {
      p.reset();
      touch(head);
      if (split) touch(head, next);
      touch(split ? tail : two, next);
      CHECK(o.claimed && !o.frameCount);
      touch(kLift, next);
      CHECK(!o.frameCount && !p.taps());
      touch(two, 3);
      CHECK(o.claimed && o.frameCount == 1);
      touch(kLift, 0);
    }
    // A receiver change before the primary must not turn the fourth tip into a fresh click.
    p.reset();
    touch(head);
    touch(tail);
    touch(lifts, next);
    CHECK(o.claimed && !o.frameCount);
    touch(tail, next);
    expectEndSequence(o);
    touch(lifts, next);  // still held, even while draining an already cancelled gesture
    touch(tail, next);
    CHECK(o.claimed && !o.frameCount);
    touch(contacts(0, 1, {{4, 2000, 800}}), next);
    CHECK(o.claimed && !o.frameCount);
    touch(kLift, next);
    CHECK(!o.frameCount && !p.taps());
    touch(two, 3);
    CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == 2);
    touch(kLift, 0);
    p.reset();
    touch(head);
    touch(tail);
    touch(lifts);
    touch(lastLift, next);
    expectEndSequence(o);
    touch(two, 3);   // four explicit lifts are an all-up report
    CHECK(o.claimed && o.frameCount == 1 && o.frames[0].n == 2);
    touch(kLift, 0);
    p.reset();
    const auto button = contacts(1, 1, {{1, 500, 800}});
    CHECK(p.touch(button.data(), ++time, out, &o, 1) == 1 && out[0][0] == 1);
    touch(lifts);
    CHECK(p.touch(lastLift.data(), ++time, out, &o, next) == 1 && !out[0][0]);
    touch(kLift, 3);
    CHECK(!o.frameCount && !p.taps());
  }
  touch(head);
  touch(two);   // a new primary supersedes an incomplete one
  CHECK(o.frames[0].n == 2);
  touch(head);
  touch(contacts(0, 0, {{1, 500, 800}}));  // no second start for a repeated ID
  CHECK(o.frameCount == 1 && o.frames[0].n == 3);
  touch(head);
  p.reset();
  touch(tail);
  CHECK(!o.frameCount && !p.taps());

  for (unsigned count : {6u, 7u, 8u}) {
    p.reset();
    head.back() = count;
    touch(head);
    CHECK(!o.frameCount);
    const Finger lift{9, 0, 0, 6}, palm{10, 800, 800, 3}, fourth{4, 1800, 1000};
    touch(contacts(0, 0, {lift, palm, count == 6 ? fourth : lift}));
    if (count > 6) {
      CHECK(!o.frameCount);
      touch(count == 7 ? contacts(0, 0, {fourth}) : contacts(0, 0, {palm, fourth}));
    }
    CHECK(o.frameCount == 1 && o.frames[0].n == 4 && finger(o.frames[0], 3).x == mtCoverX(1800));
    touch(kLift);
    expectEndSequence(o);
  }
  // The optional receiver can disappear in the middle of a three-packet report.
  p.reset();
  head.back() = 7;
  touch(head);
  const auto middle = contacts(0, 0, {{4, 2000, 800}, {5, 2100, 800}, {6, 2200, 800, 3}});
  CHECK(!p.touch(middle.data(), ++time, out));
  touch(contacts(0, 0, {{7, 2400, 800, 4}}));
  CHECK(!o.frameCount && o.claimed);
  touch(kLift);
  CHECK(!o.frameCount && !p.taps());
  for (unsigned count : {9u, 255u}) {
    head.back() = count;
    touch(head);
    CHECK(!o.frameCount);
    touch(kLift);
    CHECK(!o.frameCount);
  }
  head.back() = 5;
  const auto fiveTail = contacts(0, 0, {{4, 1700, 800}, {5, 2000, 800}});
  touch(head);
  touch(fiveTail);
  CHECK(o.frameCount == 1 && o.frames[0].n == 5);
  touch(contacts(1, 5, {{6, 500, 800}, {7, 1000, 800}, {8, 1500, 800}}));
  touch(contacts(0, 0, {{9, 1700, 800}, {10, 2000, 800}}));
  const auto &fr = o.frames[0];
  CHECK(o.frameCount == 1 && fr.n == 10 && fr.button == 1 && fr.activeTips() == 5);
  uint8_t wire[wn8030::kMtMaxReport];
  CHECK(wn8030::mtFrame(fr.f, fr.n, fr.button, time, wire) == sizeof(wire));
  for (unsigned i = 0; i < fr.n; ++i) {
    CHECK(finger(fr, i).state == (i < 5 ? wn8030::kMtStateLift : wn8030::kMtStateStart));
    for (unsigned j = 0; j < i; ++j) CHECK(finger(fr, j).id != finger(fr, i).id);
  }
  touch(kLift);
  expectEndSequence(o);
  p.keyTyped(time);
  touch(head);
  touch(fiveTail);
  CHECK(!o.frameCount);
  touch(kLift);
  CHECK(!p.taps());
}

int main()
{
  testMtHybridPackets();
  testMtGroupTransitions();
  testMtSwipeAtEdge();
  testMtFourthContact();
  testMtScrollAtEdge();
  testMtStationaryThumb();
  testCoverDescriptor();
  testCoverGeometry();
  testCoverPinch();
  testPendingTapMotion();
  testPendingTapSplit();
  testPendingTap();
  testPreScrollLift();
  testMtShortTouches();
  testQuickScroll();
  testTapTravel();
  testTapHandoff();
  testScrollAfterClick();
  testFeatureNegotiation();
  testSessionHandover();
  testMissingReceiver();
  testLegacyFallbackByteIdentical();
  testMtScrollCoordinatesYFlip();
  testMtLifecycleMidGestureLift();
  testMtPressBit();
  testMtTypingPalmResting();
  testMtReleaseAllEndSequence();
  testMtClaimReleasesPlainButton();
  testMtStaggeredTwoFingerTap();
  testMtReplacementCarriesLiftAndStart();
  testMtFeatureAnswersAndFrameEncoding();
  std::puts("cover_mt_host: negotiation, descriptor, corners, pinch, clock wrap, mode transitions, fallback byte-identity, split, coordinate map, lifecycle, physical press, typing guard, "
            "release, claim button handover, staggered tap, replacement start and feature answers passed");
}
