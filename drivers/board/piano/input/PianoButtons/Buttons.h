// SPDX-License-Identifier: BSD-2-Clause-Patent
// The three physical keys, read from the PMICs (the board's PON and PM8550 GPIO registers: boards/piano/board.toml [input]).
// INT_RT_STS (0x10) holds the live level. The peripherals' interrupts say when to look (Sm8750PmicIrq.h); while a key is down or
// settling the level is sampled and debounced here.
#ifndef PIANO_BUTTONS_BUTTONS_H
#define PIANO_BUTTONS_BUTTONS_H
#include <stdint.h>
#include "HidReports.h"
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

// After a sample: how long to wait for the next one, unless an interrupt ends it. again: a report is still to be delivered.
constexpr uint32_t nextSampleMs(bool busy, bool again, bool interrupt)
{
  return busy || again ? kPollMs : interrupt ? sm8750irq::kLongestWaitMs : kIdlePollMs;
}

}  // namespace pianobuttons
#endif
