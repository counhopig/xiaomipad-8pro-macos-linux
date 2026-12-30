// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for piano/touch/TouchDisplaySync.h + sm8750display::Follow integration.
#include <Sm8750DisplayFollow.h>
#include "TouchDisplaySync.h"
#include "CoverFollow.h"
#include <assert.h>
#include <cstdio>
#include <cstring>

namespace {

constexpr const char *kUuid1 = "11111111-2222-3333-4444-555555555555";
constexpr const char *kUuid2 = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";

struct Harness {
  IOLock *lock = nullptr;
  IOService *screen = nullptr;
  IOService *eventService = nullptr;
  touchdisplay::DisplayUuidLatch latch{};
  sm8750display::Follow follow{};
  int kicks = 0;

  static void onPower(void *, int) {}
  static void onPublished(void *ctx, IOService *display)
  {
    auto *h = static_cast<Harness *>(ctx);
    if (h->latch.record(display, h->lock, &h->screen)) {
      ++h->kicks;
    }
  }
};

void testLatePublishAndReplacement()
{
  host_iokit::reset();
  Harness h;
  h.lock = IOLockAlloc();
  assert(h.follow.start(&Harness::onPower, &h, &Harness::onPublished));
  assert(!h.latch.hasPending() && h.kicks == 0);

  // Fake DP display is ignored even if it carries a valid IOMFBUUID.
  auto *fakeDp = new IOService("NativeGopDisplay");
  fakeDp->setProp("NativeGopDisplayRole", new OSString("piano-dp-fake"));
  fakeDp->setProp("IOMFBUUID", new OSString(kUuid1));
  assert(!touchdisplay::readDisplayUuid(fakeDp, h.latch.uuid, sizeof(h.latch.uuid)));
  fakeDp->setProp("NativeGopDisplayRole", new OSString("external"));
  assert(!touchdisplay::readDisplayUuid(fakeDp, h.latch.uuid, sizeof(h.latch.uuid)));
  host_iokit::publishService(fakeDp);
  assert(!h.latch.hasPending() && h.kicks == 0);

  // Invalid UUID is rejected cleanly.
  auto *badPanel = new IOService("NativeGopDisplay");
  badPanel->setProp("IOMFBUUID", new OSString("not-a-uuid"));
  char tmp[40]{};
  assert(!touchdisplay::readDisplayUuid(badPanel, tmp, sizeof(tmp)));

  // Real panel publishes late with valid UUID -> latch arms and kicks worker.
  auto *panel1 = new IOService("NativeGopDisplay");
  panel1->setProp(sm8750display::kMessagesKey, new OSBoolean(true));
  panel1->setProp("IOMFBUUID", new OSString(kUuid1));
  host_iokit::publishService(panel1);
  assert(h.latch.hasPending() && h.kicks == 1);

  char got[40]{};
  assert(h.latch.takePending(h.lock, got, sizeof(got)));
  assert(std::strcmp(got, kUuid1) == 0);
  assert(!h.latch.hasPending());

  // Simulate publishing screen + child event service with kUuid1.
  h.screen = new IOService("PianoTouchScreen");
  h.eventService = new IOService("IOHIDEventService");
  assert(touchdisplay::updateScreenDisplayUuid(h.screen, nullptr, got) == -1);
  assert(touchdisplay::updateScreenDisplayUuid(h.screen, h.eventService, got) == 1);

  // Duplicate publish with same UUID while screen exists needs no work.
  assert(!h.latch.record(panel1, h.lock, &h.screen));
  assert(!h.latch.hasPending());

  // Panel replacement with kUuid2 triggers sync and updates both screen & eventService.
  auto *panel2 = new IOService("NativeGopDisplay");
  panel2->setProp(sm8750display::kMessagesKey, new OSBoolean(true));
  panel2->setProp("IOMFBUUID", new OSString(kUuid2));
  assert(h.latch.record(panel2, h.lock, &h.screen));
  assert(h.latch.takePending(h.lock, got, sizeof(got)));
  assert(std::strcmp(got, kUuid2) == 0);
  assert(touchdisplay::updateScreenDisplayUuid(h.screen, h.eventService, got) == 1);
  OSObject *sProp = h.screen->copyProperty("displayUUID");
  OSObject *eProp = h.eventService->copyProperty("displayUUID");
  const OSString *sStr = OSDynamicCast(OSString, sProp);
  const OSString *eStr = OSDynamicCast(OSString, eProp);
  assert(sStr && std::strcmp(sStr->getCStringNoCopy(), kUuid2) == 0);
  assert(eStr && std::strcmp(eStr->getCStringNoCopy(), kUuid2) == 0);
  OSSafeReleaseNULL(sProp);
  OSSafeReleaseNULL(eProp);

  h.follow.stop();
  IOLockFree(h.lock);
  fakeDp->release();
  badPanel->release();
  panel1->release();
  panel2->release();
  h.screen->release();
  h.eventService->release();
  assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

}  // namespace

int main()
{
  testLatePublishAndReplacement();
  host_iokit::reset();
  touchdisplay::CoverFollow cover;
  int kicks = 0;
  assert(cover.start([](void *ctx) { ++*static_cast<int *>(ctx); }, &kicks));
  assert(!cover.closed());
  auto *keyboard = new IOService("PianoKeyboard");
  host_iokit::publishService(keyboard);
  assert(kicks == 1 && !cover.closed());
  keyboard->setProp("piano-keyboard-hall", new OSNumber(0));
  keyboard->messagePropertyChange("piano-keyboard-status");
  assert(kicks == 1);
  keyboard->messagePropertyChange("piano-keyboard-hall");
  assert(kicks == 2 && cover.closed());
  keyboard->setProp("piano-keyboard-hall", new OSNumber(1));
  keyboard->messagePropertyChange("piano-keyboard-hall");
  assert(kicks == 3 && !cover.closed());
  keyboard->setProp("piano-keyboard-hall", new OSNumber(0));
  keyboard->messagePropertyChange("piano-keyboard-hall");
  assert(cover.closed());
  keyboard->terminate();
  assert(!cover.closed() && !cover.closed());
  assert(!keyboard->interestCount() && keyboard->retainCount() == 1);
  auto *next = new IOService("PianoKeyboard");
  next->setProp("piano-keyboard-hall", new OSNumber(0));
  host_iokit::publishService(next);
  assert(cover.closed());
  next->setProp("piano-keyboard-hall", new OSNumber(1));
  next->messagePropertyChange("piano-keyboard-hall");
  assert(!cover.closed());
  // Replacement can arrive before the old provider's termination notification.
  auto *last = new IOService("PianoKeyboard");
  last->setProp("piano-keyboard-hall", new OSNumber(0));
  host_iokit::publishService(last);
  next->terminate();
  assert(cover.closed() && !next->interestCount());
  last->terminate();
  assert(!cover.closed());
  cover.stop();
  next->release();
  last->release();
  assert(!keyboard->interestCount());
  keyboard->release();
  assert(!host_iokit::liveObjects && !host_iokit::liveNotifiers);
  std::printf("PASS piano touch display-sync host\n");
  return 0;
}
