// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Adreno830Board.h"
#include <libkern/c++/OSDictionary.h>

IOReturn retainVendorFirmware(OSDictionary *files);
void releaseVendorFirmware();
const char *vendorFirmwareBoardName();
bool vendorFirmwareIsPiano();
extern Adreno830Firmware gpuFirmware[4];
