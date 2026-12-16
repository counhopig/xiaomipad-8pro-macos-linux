// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "VendorFirmware.h"
#include "VendorFirmwarePolicy.h"
#include "NativeAdrenoSha256.h"
#include <libkern/c++/OSData.h>
#include <string.h>

Adreno830Firmware gpuFirmware[4];
static OSDictionary *owner;
static VendorFirmwareBoard activeBoard = kVendorFirmwareNone;

IOReturn retainVendorFirmware(OSDictionary *files)
{
    Adreno830Firmware images[4] = {};
    static_assert(sizeof(images) == sizeof(gpuFirmware));
    if (!files || files->getCount() != 4) return kIOReturnBadArgument;
    VendorFirmwareBoard matched = kVendorFirmwareNone;
    const IOReturn r = matchVendorFirmwareProfiles(
        [files](const char *name, const uint8_t **bytes, size_t *length) {
            auto *data = OSDynamicCast(OSData, files->getObject(name));
            if (!data) return false;
            *bytes = static_cast<const uint8_t *>(data->getBytesNoCopy());
            *length = data->getLength();
            return *bytes != nullptr;
        },
        [](const uint8_t *bytes, size_t length, uint8_t digest[32]) {
            NativeAdrenoSha256::hash(bytes, length, digest);
        },
        images, &matched);
    if (r != kIOReturnSuccess) return r;

    OSDictionary *expected = nullptr;
    files->retain();
    if (!__atomic_compare_exchange_n(&owner, &expected, files, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        files->release();
        return kIOReturnExclusiveAccess;
    }
    memcpy(gpuFirmware, images, sizeof(images));
    __atomic_store_n(&activeBoard, matched, __ATOMIC_RELEASE);
    return kIOReturnSuccess;
}

// Called only when creation of the worker failed, before a GPU access.
void releaseVendorFirmware()
{
    __atomic_store_n(&activeBoard, kVendorFirmwareNone, __ATOMIC_RELEASE);
    memset(gpuFirmware, 0, sizeof(gpuFirmware));
    OSDictionary *files = __atomic_exchange_n(&owner, nullptr, __ATOMIC_ACQ_REL);
    if (files) files->release();
}

const char *vendorFirmwareBoardName()
{
    return vendorFirmwareLabel(__atomic_load_n(&activeBoard, __ATOMIC_ACQUIRE));
}

bool vendorFirmwareIsPiano()
{
    return __atomic_load_n(&activeBoard, __ATOMIC_ACQUIRE) == kVendorFirmwarePiano;
}
