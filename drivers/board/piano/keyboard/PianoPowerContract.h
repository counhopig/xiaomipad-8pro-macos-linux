// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge from pianopower/pianodark to drivers/common/include/Sm8750PowerContract.h.
#ifndef PIANO_POWER_CONTRACT_H
#define PIANO_POWER_CONTRACT_H
#include <Sm8750PowerContract.h>

namespace pianodark {
enum Slot : uint32_t { kSlotKeyboard = 13 };
constexpr uint32_t kKeyboardDetachedMs = 500;
inline uint32_t backoffMs(uint32_t userMs, bool dark, uint32_t darkMs)
{
  return dark && userMs < darkMs ? darkMs : userMs;
}
}  // namespace pianodark

namespace pianopower {
using sm8750power::join;
using sm8750power::kAckNow;
using sm8750power::kKeyboardWakeGpio;
using sm8750power::kOff;
using sm8750power::kOn;
using sm8750power::kStateCount;
using sm8750power::powerStates;

// Base NativeGopDisplay does not publish PianoDarkIdleBlock; keep dark-idle polling inactive.
class DarkPoller {
public:
  using Callback = void (*)(void *context);
  void start(uint32_t, Callback, void *) {}
  bool active() const { return false; }
  void stop() {}
};
}  // namespace pianopower
#endif
