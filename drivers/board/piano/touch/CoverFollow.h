// SPDX-License-Identifier: BSD-2-Clause-Patent
// Follow PianoKeyboard's debounced GPIO80. No keyboard or no hall reading leaves touch enabled.
#ifndef PIANO_TOUCH_COVER_FOLLOW_H
#define PIANO_TOUCH_COVER_FOLLOW_H
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <libkern/c++/OSNumber.h>
#include <string.h>

namespace touchdisplay {
class CoverFollow {
  static constexpr const char *key = "piano-keyboard-hall";
  IONotifier *publish = nullptr, *interest = nullptr;
  // Publication transfers one reference. Only the frame worker changes the active interest.
  IOService *pending = nullptr, *keyboard = nullptr;
  void (*kick)(void *) = nullptr;
  void *context = nullptr;
  bool dirty = false, shut = false;

  void refresh()
  {
    __atomic_store_n(&dirty, true, __ATOMIC_RELEASE);
    kick(context);
  }

  static IOReturn changed(void *target, void *, UInt32 type, IOService *, void *arg, vm_size_t)
  {
    auto &self = *static_cast<CoverFollow *>(target);
    if (type == kIOMessageServiceIsTerminated) {
      self.refresh();
      return kIOReturnSuccess;
    }
    if (type != kIOMessageServicePropertyChange) return kIOReturnUnsupported;
    if (arg && !strcmp(static_cast<const char *>(arg), key)) self.refresh();
    return kIOReturnSuccess;
  }

  static bool published(void *target, void *, IOService *service, IONotifier *)
  {
    auto &self = *static_cast<CoverFollow *>(target);
    service->retain();
    IOService *old = __atomic_exchange_n(&self.pending, service, __ATOMIC_ACQ_REL);
    OSSafeReleaseNULL(old);
    self.refresh();
    return true;
  }

  void detach()
  {
    if (interest) interest->remove();
    interest = nullptr;
    OSSafeReleaseNULL(keyboard);
    shut = false;
  }

 public:
  bool start(void (*callback)(void *), void *owner)
  {
    kick = callback;
    context = owner;
    OSDictionary *match = IOService::serviceMatching("PianoKeyboard");
    if (!match) return false;
    publish = IOService::addMatchingNotification(gIOPublishNotification, match, published, this, nullptr);
    match->release();
    return publish != nullptr;
  }

  // Read on the frame worker. A delayed notification cannot overwrite a more recent hall level.
  bool closed()
  {
    const bool changedLevel = __atomic_exchange_n(&dirty, false, __ATOMIC_ACQ_REL);
    if (changedLevel) {
      IOService *next = __atomic_exchange_n(&pending, nullptr, __ATOMIC_ACQ_REL);
      if (next && !next->isInactive() && next != keyboard) {
        detach();
        keyboard = next;
        interest = keyboard->registerInterest(gIOGeneralInterest, changed, this, nullptr);
      } else {
        OSSafeReleaseNULL(next);
      }
    }
    // Also covers termination before interest registration or a failed registration.
    if (keyboard && keyboard->isInactive()) detach();
    if (!keyboard || (!changedLevel && interest)) return shut;
    OSObject *value = keyboard->copyProperty(key);
    OSNumber *level = OSDynamicCast(OSNumber, value);
    shut = level && !level->unsigned32BitValue();
    OSSafeReleaseNULL(value);
    return shut;
  }

  void stop()
  {
    if (publish) publish->remove();
    publish = nullptr;
    IOService *next = __atomic_exchange_n(&pending, nullptr, __ATOMIC_ACQ_REL);
    OSSafeReleaseNULL(next);
    detach();
  }
};
}
#endif
