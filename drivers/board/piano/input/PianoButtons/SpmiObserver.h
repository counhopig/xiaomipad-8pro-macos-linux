// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge from pianobuttons to drivers/common/include/Sm8750SpmiObserverCore.h.
#ifndef PIANO_BUTTONS_SPMI_OBSERVER_H
#define PIANO_BUTTONS_SPMI_OBSERVER_H
#include "Sm8750SpmiObserverCore.h"

namespace pianobuttons {
using sm8750spmi_observer::Apid;
using sm8750spmi_observer::Arbiter;
using sm8750spmi_observer::Io;
using sm8750spmi_observer::ReadResult;
using sm8750spmi_observer::Window;
using sm8750spmi_observer::kObsvCmd;
using sm8750spmi_observer::kObsvStatus;
using sm8750spmi_observer::kObsvStride;
using sm8750spmi_observer::kOpExtReadL;
using sm8750spmi_observer::kSpmiApidMap;
using sm8750spmi_observer::kSpmiCnfg;
using sm8750spmi_observer::kSpmiCnfgBytes;
using sm8750spmi_observer::kSpmiCore;
using sm8750spmi_observer::kSpmiCoreBytes;
using sm8750spmi_observer::kSpmiMaxApids;
using sm8750spmi_observer::kSpmiObsv;
using sm8750spmi_observer::kSpmiObsvBytes;
using sm8750spmi_observer::kStatusDone;
using sm8750spmi_observer::kStatusErrors;
using sm8750spmi_observer::resultName;
using sm8750spmi_observer::spmiArbiter;
using sm8750spmi_observer::spmiFindApid;
using sm8750spmi_observer::spmiRead;
using sm8750spmi_observer::spmiRead8;

constexpr uint32_t kObsvData = sm8750spmi_observer::kObsvData0;
}  // namespace pianobuttons
#endif
