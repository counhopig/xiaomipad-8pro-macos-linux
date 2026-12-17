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
#include <cassert>
#include <cstdio>

using namespace sm8750camera;

struct Reads {
  uint32_t value;
  unsigned count = 0;
  uint64_t pinBase = 0;
  uint32_t cfg = 0, io = 0;

  static uint32_t load(void *ctx, uint64_t address)
  {
    auto &r = *static_cast<Reads *>(ctx);
    // Absolute GCC CBCR, QUP vote and SE1 root addresses, independent of the driver's decoder.
    constexpr uint64_t gcc[] = {0x126004, 0x126034, 0x1a0004, 0x126014, 0x126024, 0x126008, 0x12600c, 0x126010,
                                0x152010, 0x123298, 0x12329c, 0x1232a0, 0x1232b4, 0x11e140, 0x11e150, 0x11e154};
    constexpr unsigned gpio[] = {115, 116, 90, 4, 5, 93, 7, 6, 175, 176};
    const unsigned n = r.count++;
    assert(n < 36);
    if (n < 16) assert(address == gcc[n]);
    else assert(address == 0x0f100000u + gpio[(n - 16) / 2] * 0x1000u + 4 * (n & 1));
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
  // Read the GPIO through the shipping survey before adding synthetic clock and supply observations.
  constexpr unsigned gpio[] = {6, 7, 175, 176};
  for (unsigned i = 0; i < 4; ++i) {
    const Sensor which = (i & 1) ? Sensor::front : Sensor::rear;
    const Sensor other = (i & 1) ? Sensor::rear : Sensor::front;
    Reads reads{0, 0, 0xf100000u + gpio[i] * 0x1000u, 1u << 9, 2};
    Survey s;
    pianoSurvey({&reads, Reads::load}, s);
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
      pianoSurvey({&negative, Reads::load}, s);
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

int main()
{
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
    Survey s;
    pianoSurvey({&reads, Reads::load}, s);
    assert(s.loads == 36 && reads.count == s.loads && !s.pmicReads && !s.pmicFailures);
    assert(!s.cc.read && !s.mclk.read);
    for (auto pin : s.pins) assert(pin.cfg == value && pin.io == value);
  }
  puts("piano camera: opt-in and read set OK");
}
