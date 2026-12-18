// SPDX-License-Identifier: GPL-2.0-or-later
// One ID transaction for the Piano host model. The caller must exclusively
// reserve both sensors, their buses and the camera vote slot until return.
#pragma once
#include "PianoCameraBoard.h"
#include "Sm8750MmVotes.h"
#include "piano/PianoCamera/CameraPower.h"

namespace sm8750camera {
namespace ref = pianocamera;

static_assert(ref::kSensors[0].address == PIANO_CAMERA_REAR_ADDRESS && ref::kSensors[0].idReg == PIANO_CAMERA_REAR_ID_REG &&
              ref::kSensors[0].idValue == PIANO_CAMERA_REAR_ID_VALUE && ref::kSensors[0].mclkHz == PIANO_CAMERA_REAR_MCLK_HZ);
static_assert(ref::kSensors[1].address == PIANO_CAMERA_FRONT_ADDRESS && ref::kSensors[1].idReg == PIANO_CAMERA_FRONT_ID_REG &&
              ref::kSensors[1].idValue == PIANO_CAMERA_FRONT_ID_VALUE && ref::kSensors[1].mclkHz == PIANO_CAMERA_FRONT_MCLK_HZ);

inline int cameraDomains(Sm8750MmVotes &v, bool on)
{
  if (v.client != SM8750_MM_CAMERA || v.tag != Sm8750MmTagCamera || v.lost) return Sm8750MmArgument;
  if (v.floor[SM8750_MM_MMCX] < ref::kCamMmcxFloor) v.floor[SM8750_MM_MMCX] = ref::kCamMmcxFloor;
  const int rc = sm8750_mm_votes_rails(&v, on ? ref::kCamMxcNeed : 0, on ? ref::kCamMmcxNeed : 0);
  return v.lost ? Sm8750MmSend : rc;
}

template <class O>
class Sm8750CameraIdentify {
  ref::Session<O> session_;

  static bool idle(const O &o)
  {
    const auto &v = o.mm;
    if (!o.ownsCamera() || o.loadFailures() || !sm8750_mm_valid(&v) || v.tag != Sm8750MmTagCamera ||
        v.client != SM8750_MM_CAMERA || v.lost || v.error == Sm8750MmSend) return false;
    for (unsigned i = 0; i < SM8750_MM_RESOURCES; ++i)
      if (sm8750_mm_need(&v,i,SM8750_MM_CAMERA)) return false;
    return true;
  }

  static bool available(ref::Sensor w, const ref::Survey &s)
  {
    // gcc-sm8750.c gcc_qupv3_wrap2_s1_clk votes through bit 5.
    if (w == ref::Sensor::front && ((s.gcc.qupVote & ref::kVoteS1) || ref::gccClockOn(s.gcc.qup[4]))) return false;
    for (unsigned i = 0; i < ref::kPinCount; ++i) {
      const ref::PinState &p = s.pins[i];
      const bool selected = (i < ref::kPinFrontSda) == (w == ref::Sensor::rear);
      // A saved high output could pulse when restored before restoring OE.
      if (ref::kPins[i].role == ref::PinRole::reset || ref::kPins[i].role == ref::PinRole::supplyEnable) {
        if (ref::pinFunction(p.cfg) || (p.io & ref::kTlmmOut)) return false;
      } else if (selected && ((p.cfg & ref::kTlmmOe) ||
                 (ref::pinFunction(p.cfg) && (ref::kPins[i].role != ref::PinRole::mclk || ref::pinFunction(p.cfg) != ref::kPins[i].function)))) return false;
      if (selected && (p.cfg & ref::kTlmmEgpioPresent) && !(p.cfg & ref::kTlmmEgpioEnable)) return false;
    }
    if (s.pmicFailures) return false;
    for (unsigned i = 0; i < ref::kRailCount; ++i) {
      const ref::RailState &r = s.rails[i];
      if (!r.found || !r.read || r.cmdDbRc || !r.address || (r.address & 3) || r.address > UINT32_MAX-ref::kVrmMode) return false;
      if (ref::kRails[i].voted && (r.enabled() || r.ready())) return false;
      for (unsigned j = 0; j < i; ++j) {
        const ref::RailState &a = s.rails[j];
        if (a.apid == r.apid || a.ppid == r.ppid ||
            (r.address <= a.address+ref::kVrmMode && a.address <= r.address+ref::kVrmMode)) return false;
      }
    }
    return true;
  }

  static bool sameResources(const ref::Survey &first, const ref::Survey &s)
  {
    for (unsigned i = 0; i < ref::kPinCount; ++i) {
      const ref::PinState &a = first.pins[i], &b = s.pins[i];
      if (a.cfg != b.cfg || ((a.io ^ b.io) & ref::kTlmmOut)) return false;
    }
    for (unsigned i = 0; i < ref::kRailCount; ++i) {
      const ref::RailState &a = first.rails[i], &b = s.rails[i];
      if (a.apid != b.apid || a.ppid != b.ppid || a.address != b.address || a.owner != b.owner) return false;
    }
    return true;
  }

  // Only after MXC and the controller clocks. CCI init resets both masters.
  static bool clocked(O &o, ref::Sensor w, const ref::Survey &first, const ref::Survey &s)
  {
    if (!o.ownsCamera() || o.loadFailures() || !available(w,s) || !sameResources(first,s)) return false;
    const uint32_t gates[] = {s.gcc.cameraAhb,s.gcc.cameraXo,s.gcc.mclkAhb};
    for (uint32_t gate : gates)
      if (!ref::branchEnabled(gate) || !ref::gccClockOn(gate)) return false;
    const uint32_t titan = s.cc.gdscAt(ref::kGdscTitanTop);
    if (!s.cc.read || !s.mclk.read || ref::gdscOn(titan) || ref::gdscRequestedOn(titan) ||
        (s.cc.gdsc[0].cfg & (ref::kGdscCfgDownDone | ref::kGdscCfgUpDone)) != ref::kGdscCfgDownDone) return false;
    for (uint32_t branch : s.cc.branch)
      if (ref::branchEnabled(branch) || ref::branchRunning(branch)) return false;
    for (const auto &rcg : s.cc.rcg)
      if (!rcg.rootOff || (rcg.cmd & (ref::kRcgRootEn | ref::kRcgUpdate))) return false;
    for (unsigned i = 0; i < ref::kMclkCount; ++i)
      if (ref::branchEnabled(s.mclk.branch[i]) || ref::branchRunning(s.mclk.branch[i]) || !s.mclk.rcg[i].rootOff ||
          (s.mclk.rcg[i].cmd & (ref::kRcgRootEn | ref::kRcgUpdate))) return false;
    // Permit reset or configured standby, never a partial PLL startup.
    const uint32_t standby = ref::kPllResetN | ref::kPllBypassNl;
    const uint32_t mode = s.mclk.pllMode & (standby | ref::kPllOutctrl | ref::kPllLockDet);
    return !s.mclk.pllOpmode && !(s.mclk.pllUser & ref::kPllOutputs) && (!mode || mode == standby);
  }

 public:
  explicit Sm8750CameraIdentify(O &ops) : session_(ops,{}) {}
  Sm8750CameraIdentify(const Sm8750CameraIdentify &) = delete;
  Sm8750CameraIdentify &operator=(const Sm8750CameraIdentify &) = delete;
  const ref::SensorResult &result() const { return session_.result(); }

  bool identify(ref::Sensor w, const ref::Loader &loader, const ref::Pmic &pmic, ref::Survey &s)
  {
    auto &r = session_.r_;
    if (r.attempted) return false;
    r.attempted = true;
    r.which = w;
    auto &o = session_.ops;
    if ((w != ref::Sensor::rear && w != ref::Sensor::front) || !loader.rd || !idle(o))
      return session_.fail(ref::kStepRefusals,ref::Failure::refused);
    const ref::SurveyOptions base{false,false,false,false,true,false};
    ref::survey(loader,pmic,base,s);
    if (!idle(o) || !available(w,s)) return session_.fail(ref::kStepRefusals,ref::Failure::refused);
    const ref::GccState gcc = s.gcc;
    session_.opt.mclk24 = w == ref::Sensor::rear;
    session_.reserved_ = [](const O &a) { return a.ownsCamera() && !a.loadFailures() && !a.mm.lost; };
    session_.start(w,loader,pmic,{true,true,false,false,true,false},s,clocked);
    session_.powerDown(true);
    ref::survey(loader,pmic,base,s);
    const auto &after = s.gcc;
    if (!idle(o) || !available(w,s) || !sameResources(session_.found_,s) ||
        (((after.cameraAhb ^ gcc.cameraAhb) | (after.cameraXo ^ gcc.cameraXo) | (after.mclkAhb ^ gcc.mclkAhb)) & ref::kCbcrEnable))
      r.cleanOff = false;
    return r.idOk && r.cleanOff && !r.refusedStores;
  }
};

}  // namespace sm8750camera
