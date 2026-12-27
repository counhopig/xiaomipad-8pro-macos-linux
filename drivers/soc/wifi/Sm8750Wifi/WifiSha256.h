// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../../../common/include/FirmwareSha256.h"

namespace sm8750wifi {
using fwsha::Sha256;
using fwsha::sha256Update;
using fwsha::sha256Final;
using fwsha::sha256Same;
}
