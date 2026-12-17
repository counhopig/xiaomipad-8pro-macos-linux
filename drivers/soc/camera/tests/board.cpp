// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wiring only, from sm8750-xiaomi-piano-camera.dtsi (camera_wide and camera_front).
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
    return r.value;
  }
};

int main()
{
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
