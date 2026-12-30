// SPDX-License-Identifier: BSD-2-Clause-Patent
// The three physical keys, read from the PMICs (the board's PON and PM8550 GPIO registers: boards/piano/board.toml [input]).
// INT_RT_STS (0x10) holds the live level. The peripherals' interrupts say when to look (Sm8750PmicIrq.h); while a key is down or
// settling the level is sampled and debounced here.
#ifndef PIANO_BUTTONS_BUTTONS_H
#define PIANO_BUTTONS_BUTTONS_H
#include <stdint.h>
#include "HidReports.h"
#include "PowerKey.h"
#include "Sm8750Irq.h"
#include <PianoInputBoard.h>

namespace pianobuttons {

constexpr uint16_t kPonPpid = PIANO_INPUT_PON_PPID, kGpioPpid = PIANO_INPUT_GPIO_PPID;
constexpr uint8_t kRegType = 0x04, kRegSubtype = 0x05, kRegRtStatus = 0x10, kRegGpioMode = 0x40, kRegGpioEnable = 0x46;
// The interrupts of the keys: the bits of the PON and the GPIO peripheral.
constexpr uint8_t kPonKeys = PIANO_INPUT_PON_POWER_BIT | PIANO_INPUT_PON_VOL_UP_BIT | PIANO_INPUT_PON_VOL_DOWN_BIT,
                  kGpioKeys = PIANO_INPUT_GPIO_VOL_UP_BIT | PIANO_INPUT_GPIO_VOL_DOWN_BIT;
constexpr uint32_t kPollMs = 10, kDebounceMs = 32;
// Without a working interrupt: a press is seen when it lasts at least this plus the debounce (~82 ms with one 10 ms sample; a
// deliberate press is 100 ms or more).
constexpr uint32_t kIdlePollMs = 40;

// The keys held in one sample, as the bits of the buttons report.
inline uint8_t decodeKeys(uint8_t pon, uint8_t gpio)
{
  const uint8_t power = (PIANO_INPUT_PON_POWER_BIT != 0 && (pon & PIANO_INPUT_PON_POWER_BIT) != 0) ? kKeyPower : 0;
  const uint8_t volUp = ((PIANO_INPUT_PON_VOL_UP_BIT != 0 && (pon & PIANO_INPUT_PON_VOL_UP_BIT) != 0) ||
                         (PIANO_INPUT_GPIO_VOL_UP_BIT != 0 && (gpio & PIANO_INPUT_GPIO_VOL_UP_BIT) == 0))
                            ? kKeyVolumeUp
                            : 0;
  const uint8_t volDown = ((PIANO_INPUT_PON_VOL_DOWN_BIT != 0 && (pon & PIANO_INPUT_PON_VOL_DOWN_BIT) != 0) ||
                           (PIANO_INPUT_GPIO_VOL_DOWN_BIT != 0 && (gpio & PIANO_INPUT_GPIO_VOL_DOWN_BIT) == 0))
                              ? kKeyVolumeDown
                              : 0;
  return uint8_t(power | volUp | volDown);
}

// A key changes state after its new state has been read for kDebounceMs. A sample that could not be read counts as all keys up,
// so a bus fault longer than the debounce releases everything instead of leaving a key stuck down. A key down in the first
// stable state (held at start, or a level that reads as held when it is not) is reported only after it has been up once.
struct Debounce {
  uint8_t candidate = 0, stable = 0, armed = 0;
  bool primed = false;
  uint64_t since[3]{};   // one per physical key, in report bit order

  // Returns the keys to report as down after the sample taken at `ms` (milliseconds, any origin).
  uint8_t update(bool valid, uint8_t keys, uint64_t ms)
  {
    keys = valid ? uint8_t(keys & kKeysAll) : 0;
    uint8_t bit = 1;
    for (uint64_t &start : since) {
      if (!primed || ((keys ^ candidate) & bit) || ms < start) {
        start = ms;
      } else if (ms - start >= kDebounceMs) {
        stable = uint8_t((stable & ~bit) | (keys & bit));
        if (!(keys & bit)) armed |= bit;
      }
      bit <<= 1;
    }
    candidate = keys;
    primed = true;
    return uint8_t(stable & armed);
  }
  // A key reads down, is held down, or a change is being debounced: sample every kPollMs.
  bool busy() const { return candidate || stable || armed != kKeysAll; }
};

// Adapted from yzddmr6/onepluspad-2pro-macos 99d2b9a1c38a434be5ad628b9edae93be050b299.
// Piano's RESIN key is volume down (boards/piano/board.toml [input]), unlike Erhai.
constexpr uint8_t kScreenshotKeys = kKeyPower | kKeyVolumeDown;
constexpr uint32_t kComboMs = 150;  // Android KeyCombinationManager COMBINE_KEY_DELAY_MILLIS

struct ComboStep {
  uint8_t keys;
  bool consumePower, screenshot;
};

class KeyCombo {
 public:
  // PowerKey keeps its original press time. Only a leading volume-down needs
  // buffering: flush a tap on release or a hold when the pairing window closes.
  ComboStep update(uint8_t down, bool enabled, bool valid, uint64_t ms)
  {
    ComboStep out{down, false, false};
    const bool pair = down == kScreenshotKeys;
    switch (state_) {
    case State::idle:
      if (!down) break;
      since_ = ms;
      if (!enabled || (down & kKeyVolumeUp)) state_ = State::pass;
      else state_ = pair ? State::pair : down == kKeyPower ? State::power : State::volume;
      break;
    case State::volume:
    case State::power:
      if (enabled && pair && ms - since_ <= kComboMs) {
        if (state_ == State::volume) since_ = ms;
        state_ = State::pair;
      } else if (!enabled || ms - since_ >= kComboMs || down != (state_ == State::power ? kKeyPower : kKeyVolumeDown)) {
        if (valid && state_ == State::volume && !(down & kKeyVolumeDown)) pendingVolume_ = true;
        state_ = State::pass;
      }
      break;
    case State::pair:
      if (!enabled || (down & kKeyVolumeUp)) state_ = State::pass;
      else if (ms - since_ >= kLongPressMs) state_ = State::longPower;
      else if (!pair) {
        state_ = State::consumed;
        // Debounce releases keys on a prolonged read fault. Do not turn
        // that synthetic release into either a screenshot or a sleep request.
        out.consumePower = true;
        out.screenshot = valid;
      }
      break;
    case State::longPower:
    case State::consumed:
    case State::pass:
      break;
    }
    if (state_ == State::volume || state_ == State::pair || state_ == State::longPower) out.keys &= ~kKeyVolumeDown;
    if (state_ == State::consumed) out.keys &= ~kScreenshotKeys;
    if (!down) state_ = State::idle;
    return out;
  }

  // A short tap has no held key to retry on the next sample. Keep the
  // press until HID accepts it, then let normal report handling release it.
  template <class Send>
  bool flushVolume(uint8_t report, Send send)
  {
    if (pendingVolume_) pendingVolume_ = !send(uint8_t(report | kKeyVolumeDown));
    return !pendingVolume_;
  }

 private:
  bool pendingVolume_ = false;
  enum class State : uint8_t { idle, volume, power, pair, longPower, consumed, pass };
  State state_ = State::idle;
  uint64_t since_ = 0;
};

// After a sample: how long to wait for the next one, unless an interrupt ends it. again: a report is still to be delivered.
constexpr uint32_t nextSampleMs(bool busy, bool again, bool interrupt)
{
  return busy || again ? kPollMs : interrupt ? sm8750irq::kLongestWaitMs : kIdlePollMs;
}

}  // namespace pianobuttons
#endif
