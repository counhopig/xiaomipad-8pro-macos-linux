// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compatibility bridge to drivers/common/smmu/Sm8750SmmuStream.h.
#pragma once
#include "../../../common/smmu/Sm8750SmmuStream.h"

namespace sm8750sensors {
using sm8750smmu::SmmuPlan;
using sm8750smmu::applySmmuStream;
using sm8750smmu::planSmmuStream;
}  // namespace sm8750sensors
