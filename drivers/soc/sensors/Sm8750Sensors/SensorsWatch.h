// SPDX-License-Identifier: BSD-2-Clause-Patent
// Notification-driven watchers for NativeGopDisplay (via Sm8750DisplayFollow.h) and PianoKeyboard
// (gIOFirstPublishNotification + gIOGeneralInterest filtered to piano-keyboard-attached and piano-keyboard-hall).
#ifndef SM8750_SENSORS_WATCH_H
#define SM8750_SENSORS_WATCH_H

#include <IOKit/IOMessage.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IOService.h>
#include <Sm8750DisplayFollow.h>
#include <string.h>

namespace sm8750sensors {

constexpr const char *kKeyboardClass = "PianoKeyboard";
constexpr const char *kKeyboardAttachedKey = "piano-keyboard-attached";
constexpr const char *kKeyboardHallKey = "piano-keyboard-hall";

inline bool isKeyboardConditionMessage(UInt32 type, const void *arg)
{
  if (type != kIOMessageServicePropertyChange) return false;
  const char *name = static_cast<const char *>(arg);
  return name == nullptr || strcmp(name, kKeyboardAttachedKey) == 0 || strcmp(name, kKeyboardHallKey) == 0;
}

class ConditionWatch {
 public:
  using WakeFn = void (*)(void *ctx);
  using FoundFn = void (*)(void *ctx, const char *cls, bool interested);

  bool startDisplay(WakeFn wake, FoundFn found, void *ctx)
  {
    displayWake_ = wake;
    displayFound_ = found;
    displayCtx_ = ctx;
    return display_.start(&ConditionWatch::onDisplayPower, this, &ConditionWatch::onDisplayPublished);
  }

  bool startKeyboard(WakeFn wake, FoundFn found, void *ctx)
  {
    keyboardWake_ = wake;
    keyboardFound_ = found;
    keyboardCtx_ = ctx;
    OSDictionary *matching = IOService::serviceMatching(kKeyboardClass);
    if (!matching) return false;
    keyboardPublish_ = IOService::addMatchingNotification(
        gIOFirstPublishNotification, matching, &ConditionWatch::onKeyboardPublished, this, nullptr);
    matching->release();
    return keyboardPublish_ != nullptr;
  }

  void stop()
  {
    display_.stop();
    if (keyboardPublish_) {
      keyboardPublish_->remove();
      keyboardPublish_ = nullptr;
    }
    IONotifier *interest = __atomic_exchange_n(&keyboardInterest_, nullptr, __ATOMIC_ACQ_REL);
    if (interest) {
      interest->remove();
    }
    IOService *kb = __atomic_exchange_n(&keyboard_, nullptr, __ATOMIC_ACQ_REL);
    OSSafeReleaseNULL(kb);
  }

  int displayState() const { return display_.state(); }
  bool displayInterested() const { return display_.interested(); }
  IOService *keyboard() const { return __atomic_load_n(&keyboard_, __ATOMIC_ACQUIRE); }
  bool keyboardInterested() const { return __atomic_load_n(&keyboardInterest_, __ATOMIC_ACQUIRE) != nullptr; }

 private:
  static void onDisplayPower(void *ctx, int)
  {
    auto *self = static_cast<ConditionWatch *>(ctx);
    if (self->displayWake_) self->displayWake_(self->displayCtx_);
  }

  static void onDisplayPublished(void *ctx, IOService *)
  {
    auto *self = static_cast<ConditionWatch *>(ctx);
    if (self->displayFound_) self->displayFound_(self->displayCtx_, "NativeGopDisplay", self->display_.interested());
    if (self->displayWake_) self->displayWake_(self->displayCtx_);
  }

  static IOReturn onKeyboardChanged(void *target, void *, UInt32 type, IOService *, void *arg, vm_size_t)
  {
    auto *self = static_cast<ConditionWatch *>(target);
    if (isKeyboardConditionMessage(type, arg) && self->keyboardWake_) self->keyboardWake_(self->keyboardCtx_);
    return kIOReturnSuccess;
  }

  static bool onKeyboardPublished(void *target, void *, IOService *service, IONotifier *)
  {
    auto *self = static_cast<ConditionWatch *>(target);
    if (!service) return true;
    IOService *expected = nullptr;
    service->retain();
    if (!__atomic_compare_exchange_n(&self->keyboard_, &expected, service, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
      service->release();
      return true;
    }
    IONotifier *interest = service->registerInterest(gIOGeneralInterest, &ConditionWatch::onKeyboardChanged, self, nullptr);
    __atomic_store_n(&self->keyboardInterest_, interest, __ATOMIC_RELEASE);
    if (self->keyboardFound_) self->keyboardFound_(self->keyboardCtx_, kKeyboardClass, interest != nullptr);
    if (self->keyboardWake_) self->keyboardWake_(self->keyboardCtx_);
    return true;
  }

  sm8750display::Follow display_{};
  IOService *keyboard_ = nullptr;
  IONotifier *keyboardPublish_ = nullptr;
  IONotifier *keyboardInterest_ = nullptr;
  WakeFn displayWake_ = nullptr;
  FoundFn displayFound_ = nullptr;
  void *displayCtx_ = nullptr;
  WakeFn keyboardWake_ = nullptr;
  FoundFn keyboardFound_ = nullptr;
  void *keyboardCtx_ = nullptr;
};

}  // namespace sm8750sensors

#endif
