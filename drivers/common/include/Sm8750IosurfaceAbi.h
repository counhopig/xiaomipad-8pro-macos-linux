// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared verified Itanium-mangled IOSurface.kext ABI declarations used by both
// NativeGopDisplay and Sm8750Video.
#ifndef SM8750_IOSURFACE_ABI_H
#define SM8750_IOSURFACE_ABI_H

#include <stdint.h>

#ifdef __cplusplus
class OSObject;
class IOMemoryDescriptor;

namespace sm8750iosurface {

IOMemoryDescriptor *getMemoryDescriptor(const OSObject *surface)
    __asm("__ZNK9IOSurface19getMemoryDescriptorEv");
uint32_t getPixelFormat(const OSObject *surface)
    __asm("__ZNK9IOSurface14getPixelFormatEv");
uint32_t getPlaneCount(const OSObject *surface)
    __asm("__ZNK9IOSurface13getPlaneCountEv");
uint64_t getPlaneWidth(const OSObject *surface, uint32_t plane)
    __asm("__ZNK9IOSurface13getPlaneWidthEj");
uint64_t getPlaneHeight(const OSObject *surface, uint32_t plane)
    __asm("__ZNK9IOSurface14getPlaneHeightEj");
uint64_t getPlaneOffset(const OSObject *surface, uint32_t plane)
    __asm("__ZNK9IOSurface14getPlaneOffsetEj");
uint64_t getPlaneBytesPerRow(const OSObject *surface, uint32_t plane)
    __asm("__ZNK9IOSurface19getPlaneBytesPerRowEj");

}  // namespace sm8750iosurface
#endif

#endif
