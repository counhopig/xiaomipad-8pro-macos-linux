// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro, 751a0a12a6169c1af1d1d9f3e2b7ae2a8bd004cb
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge from sm8750power to drivers/common/include/Sm8750SpmiObserverCore.h.
#ifndef SM8750_POWER_SPMI_OBSERVER_H
#define SM8750_POWER_SPMI_OBSERVER_H
#include "Sm8750SpmiObserverCore.h"

namespace sm8750power {
using sm8750spmi_observer::Apid;
using sm8750spmi_observer::Arbiter;
using sm8750spmi_observer::Io;
using sm8750spmi_observer::ReadResult;
using sm8750spmi_observer::Window;
using sm8750spmi_observer::fromShared;
using sm8750spmi_observer::kObsvCmd;
using sm8750spmi_observer::kObsvData0;
using sm8750spmi_observer::kObsvData1;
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
using sm8750spmi_observer::spmiMap;
using sm8750spmi_observer::spmiOwner;
using sm8750spmi_observer::spmiPpid;
using sm8750spmi_observer::spmiRead;
using sm8750spmi_observer::spmiReadOnce;
using sm8750spmi_observer::spmiReadStable;
}  // namespace sm8750power
#endif
