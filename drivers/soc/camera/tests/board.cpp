// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wiring and preflight, from sm8750-xiaomi-piano-camera.dtsi (camera_wide and camera_front).
// The S5KJN1 and OV32D40 use the same slave address on separate buses.
#include "ErhaiCameraBoard.h"

static_assert(ERHAI_CAMERA_REAR_ADDRESS == 0x10 && ERHAI_CAMERA_REAR_PHY == 1);
static_assert(ERHAI_CAMERA_REAR_SDA == 115 && ERHAI_CAMERA_REAR_SCL == 116);
static_assert(ERHAI_CAMERA_REAR_LINK_HZ == 700000000 && ERHAI_CAMERA_REAR_MCLK == 1);
static_assert(ERHAI_CAMERA_REAR_RESET_PPID == 0);  // TLMM GPIO6, no PMIC reset
static_assert(ERHAI_CAMERA_FRONT_ADDRESS == 0x10 && ERHAI_CAMERA_FRONT_PHY == 4);
static_assert(ERHAI_CAMERA_FRONT_SDA == 4 && ERHAI_CAMERA_FRONT_SCL == 5);
static_assert(ERHAI_CAMERA_FRONT_LINK_HZ == 842400000 && ERHAI_CAMERA_FRONT_MCLK == 4);
static_assert(ERHAI_CAMERA_FRONT_RESET_GPIO == 7 && ERHAI_CAMERA_LANES == 4);

#include "Sm8750CameraSurvey.h"
#include "CameraSurvey.h"
#include <cassert>
#include <cstdio>

using namespace sm8750camera;

struct Reads {
  uint32_t value;
  unsigned count = 0;
  uint64_t pinBase = 0;
  uint32_t cfg = 0, io = 0;

  bool native = false;

  static uint32_t load(void *ctx, uint64_t address)
  {
    auto &r = *static_cast<Reads *>(ctx);
    // Absolute GCC CBCR, QUP vote and SE1 root addresses, independent of the driver's decoder.
    constexpr uint64_t gcc[] = {0x126004, 0x126034, 0x1a0004, 0x126014, 0x126024, 0x126008, 0x12600c, 0x126010,
                                0x152010, 0x123298, 0x12329c, 0x1232a0, 0x1232b4, 0x11e140, 0x11e150, 0x11e154};
    constexpr unsigned gpio[] = {115, 116, 90, 4, 5, 93, 7, 6, 175, 176};
    constexpr unsigned nativeGpio[] = {115, 116, 90, 6, 175, 4, 5, 93, 7, 176};
    const unsigned n = r.count++;
    assert(n < 36);
    if (n < 16) assert(address == gcc[n]);
    else assert(address == 0x0f100000u + (r.native ? nativeGpio : gpio)[(n - 16) / 2] * 0x1000u + 4 * (n & 1));
    if (address == r.pinBase) return r.cfg;
    if (address == r.pinBase + 4) return r.io;
    return r.value;
  }
};

// Linux sm8750-xiaomi-piano-camera.dtsi and the matching sensor chip-ID registers.
static void boardFacts()
{
  const auto &rear = kSensors[0], &front = kSensors[1];
  assert(!strcmp(rear.part, "S5KJN1") && rear.idReg == 0 && rear.idValue == 0x38e1 && rear.mclkHz == 24000000);
  assert(!strcmp(front.part, "OV32D40") && front.idReg == 0x300a && front.idValue == 0x5632 && front.mclkHz == 19200000);
  for (const auto &pin : kPins) {
    bool wide = pin.gpio == 115 || pin.gpio == 116 || pin.gpio == 90;
    assert(pin.driveMa == (wide ? 4 : 2) && pin.pull == 0);
  }
  assert(kRailCount == 8);
  auto check = [](unsigned i, const char *name, unsigned sid, unsigned ldo, unsigned mv, bool voted) {
    const auto &rail = kRails[i];
    assert(!strcmp(rail.cmdDb, name) && rail.sid == sid && rail.ldo == ldo && rail.mv == mv);
    assert(rail.voted == voted && sharedRail(i) == !voted);
  };
  check(kRailRearVddd,   "ldoi1",  8, 1, 1096, true);
  check(kRailRearVddio,  "ldob6",  1, 6, 1800, true);
  check(kRailRearAfvdd,  "ldob7",  1, 7, 2800, true);
  check(kRailFrontVddio, "ldob10", 1, 10, 1800, true);
  check(kRailFrontDvdd,  "ldog2",  6, 2, 1200, true);
  check(kRailCsiphy1p2,  "ldog3",  6, 3, 1200, false);
  check(kRailL1f,        "ldof1",  5, 1, 880, false);
  check(kRailL3i,        "ldoi3",  8, 3, 880, false);
}

static void preflight()
{
  // Exercise the generated-board simulator separately from the imported survey.
  auto model = [](const Loader &loader, Survey &s) {
    survey(loader, {}, SurveyOptions{false, false, false, false, false, false}, s);
  };
  constexpr unsigned gpio[] = {6, 7, 175, 176};
  for (unsigned i = 0; i < 4; ++i) {
    const Sensor which = (i & 1) ? Sensor::front : Sensor::rear;
    const Sensor other = (i & 1) ? Sensor::rear : Sensor::front;
    Reads reads{0, 0, 0xf100000u + gpio[i] * 0x1000u, 1u << 9, 2};
    Survey s;
    model({&reads, Reads::load}, s);
    assert(!s.mclk.read && reads.count == 36);
    const Pin *pin = highControlPin(s, which);
    assert(pin && pin->gpio == gpio[i] && pin->role == (i < 2 ? PinRole::reset : PinRole::supplyEnable));
    assert(!highControlPin(s, other));
    s.cc.read = s.mclk.read = true;
    s.mclk.branch[1] = s.mclk.branch[4] = 0x80000000u;
    for (auto &rail : s.rails) {
      rail.read = true;
      rail.address = 4;
    }
    assert(sensorRefusal(s, which, {}));
    assert(!sensorRefusal(s, other, {}));

    // Neither an input, an alternate function, nor an output latched low indicates GPIO output high.
    const PinState inactive[] = {{0, 2}, {0x204, 2}, {0x200, 1}};
    for (auto state : inactive) {
      Reads negative{0, 0, reads.pinBase, state.cfg, state.io};
      model({&negative, Reads::load}, s);
      assert(!highControlPin(s, which) && !highControlPin(s, other));
    }
  }
  // No PMIC address for either GPIO-switched AVDD or for any shared PHY rail.
  Survey s{};
  s.cc.read = s.mclk.read = true;
  s.mclk.branch[1] = s.mclk.branch[4] = 0x80000000u;
  for (unsigned i = 0; i < 5; ++i) {
    s.rails[i].read = true;
    s.rails[i].address = 4;
  }
  assert(!sensorRefusal(s, Sensor::front, {}) && !sensorRefusal(s, Sensor::rear, {}));
  for (unsigned i = 0; i < 5; ++i) {
    s.rails[i].read = false;
    assert(bool(sensorRefusal(s, Sensor::rear, {})) == (i < 3));
    assert(bool(sensorRefusal(s, Sensor::front, {})) == (i >= 3));
    s.rails[i].read = true;
  }
}

static void controls()
{
  static constexpr unsigned pins[] = {6, 175, 7, 176};
  const char *const names[] = {"rear-reset", "rear-avdd-en", "front-reset", "front-avdd-en"};
  for (unsigned mask = 0; mask < 16; ++mask) {
    struct Source {
      unsigned mask;
      static uint32_t read(void *ctx, uint64_t pa) {
        for (unsigned i = 0; i < 4; ++i) {
          const uint64_t base = 0xf100000u + pins[i] * 4096u;
          if (pa == base) return 0x200;
          if (pa == base + 4) return (static_cast<Source *>(ctx)->mask & (1u << i)) ? 2 : 1;
        }
        return 0;
      }
    } source{mask};
    pianocamera::Survey s;
    pianoSurvey({&source, Source::read}, s);
    unsigned seen = 0;
    auto check = [&](const pianocamera::Pin &pin, bool high) {
      assert(seen < 4 && pin.gpio == pins[seen] && !strcmp(pin.name, names[seen]));
      assert(high == bool(mask & (1u << seen)));
      ++seen;
      return true;
    };
    assert(!controlOutputs(s, 1, check) && !seen);
    assert(controlOutputs(s, 0, check) && seen == 4);
  }
}

// Compare the generated-board model with the same-board source by GPIO, independent of array order.
static void reference()
{
  namespace ref = pianocamera;
  static_assert(ref::kPinCount == kPinCount && ref::kRailCount == kRailCount);
  for (unsigned i = 0; i < 2; ++i) {
    const auto &a = kSensors[i];
    const auto &b = ref::kSensors[i];
    assert(!strcmp(a.part, b.part) && a.address == b.address && a.idReg == b.idReg && a.idValue == b.idValue);
    assert(a.mclk == b.mclk && a.mclkHz == b.mclkHz && a.csiphy == b.csiphy && a.lanes == b.lanes && a.linkHz == b.linkHz);
  }
  for (unsigned i = 0; i < kRailCount; ++i) {
    const auto &a = kRails[i];
    const auto &b = ref::kRails[i];
    assert(!strcmp(a.cmdDb, b.cmdDb) && a.sid == b.sid && a.ldo == b.ldo && a.mv == b.mv && a.voted == b.voted);
  }
  for (const auto &pin : ref::kPins) {
    unsigned matches = 0;
    for (const auto &local : kPins) if (pin.gpio == local.gpio) {
      assert(pin.function == local.function && pin.driveMa == local.driveMa && !local.pull);
      ++matches;
    }
    assert(matches == 1);
  }
  for (unsigned cfg = 0; cfg < (1u << 13); ++cfg)
    for (unsigned io = 0; io < 4; ++io)
      assert(pinDrivenHigh(cfg, io) == ref::pinDrivenHigh(cfg, io));

  // GPIO6/175 and GPIO7/176 control two independent cameras. No shared PHY vote should block either sensor.
  constexpr unsigned gpio[] = {6, 175, 7, 176};
  unsigned allowed = 0;
  for (unsigned mask = 0; mask < 16; ++mask) {
    for (unsigned supplies = 0; supplies < 256; ++supplies) {
      Survey local{};
      ref::Survey xiaomi{};
      auto fill = [&](auto &s, const auto &pins) {
        s.cc.read = s.mclk.read = true;
        s.mclk.branch[1] = s.mclk.branch[4] = 0x80000000u;
        for (unsigned i = 0; i < kPinCount; ++i)
          for (unsigned j = 0; j < 4; ++j)
            if (pins[i].gpio == gpio[j] && (mask & (1u << j))) s.pins[i] = {0x200, 2};
        for (unsigned i = 0; i < kRailCount; ++i) if (supplies & (1u << i)) {
          s.rails[i].read = true;
          s.rails[i].address = 4;
        }
      };
      fill(local, kPins);
      fill(xiaomi, ref::kPins);
      for (unsigned i = 0; i < 2; ++i) {
        const unsigned required = i ? 0x18 : 7;
        const bool permit = !(mask & (i ? 12 : 3)) && (supplies & required) == required;
        assert(permit == !sensorRefusal(local, Sensor(i), {}));
        assert(permit == !ref::sensorRefusal(xiaomi, ref::Sensor(i), {}));
        allowed += permit;
      }
    }
  }
  assert(allowed == 384);
}

int main()
{
  reference();
  controls();
  boardFacts();
  preflight();
  const char *off[] = {nullptr, "", "sm8750-camera", "sm8750-camera=", "sm8750-camera=0", "sm8750-camera=2",
                       "sm8750-camera=4294967297", "sm8750-camera=1x", "sm8750-camera=01", "xsm8750-camera=1",
                       "sm8750-camera=1 sm8750-camera=1", "sm8750-camera=1 sm8750-camera=2",
                       "sm8750-camera=0 sm8750-camera=1", "sm8750-camera sm8750-camera=1"};
  for (auto args : off) assert(!pianoSurveyEnabled(args));
  assert(pianoSurveyEnabled("sm8750-camera=1"));
  assert(pianoSurveyEnabled("xsm8750-camera=2 sm8750-camera=1\tsm8750-torch=1 "));
  const uint32_t values[] = {0, 1, UINT32_MAX};
  for (auto value : values) {
    Reads reads{value};
    reads.native = true;
    pianocamera::Survey s;
    pianoSurvey({&reads, Reads::load}, s);
    assert(s.loads == 36 && reads.count == s.loads && !s.pmicReads && !s.pmicFailures);
    assert(!s.cc.read && !s.mclk.read);
    for (auto pin : s.pins) assert(pin.cfg == value && pin.io == value);
  }
  puts("piano camera: opt-in and read set OK");
}
