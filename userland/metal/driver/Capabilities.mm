// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the device says it can do. The base class answers a query from the limits and the families below, as it does for Apple's own
// GPUs; the methods here are the answers in which this GPU or this driver differs.
#import "CounterSamples.h"
#import "Texture.h"

#include <algorithm>
#include <stdlib.h>

namespace {

// Core Image needs Apple2, QuartzCore batches draws with Apple3, and ANGLE and WebGPU need Mac2, which contains Mac1 and the common ones.
constexpr MTLGPUFamily families[] = {
    MTLGPUFamilyApple1, MTLGPUFamilyApple2, MTLGPUFamilyApple3, MTLGPUFamily(2001) /* Mac1 */, MTLGPUFamilyMac2,
    MTLGPUFamilyCommon1, MTLGPUFamilyCommon2, MTLGPUFamilyCommon3, MTLGPUFamilyMetal4,
};

// The first number after the Macs' that Metal knows. Those three are for GPUs that get no new features: their shaders reach the compiler
// translated back to AIR 2.7, without what is newer. What else goes by the number, this device answers itself.
constexpr NSUInteger macFeatureProfile = 10003;

constexpr uint32_t threadgroupMemory = 32768;          // the A830's cs_shared_mem_size, freedreno_devices.py

MTLDeviceLimits limitsFor(const adreno::Device *gpu) {
    return {
        .maxFramebufferStorageBits = 1024,
        .maxColorAttachments = 8, .maxVertexAttributes = 31,
        .maxVertexBuffers = 31, .maxVertexTextures = 128, .maxVertexSamplers = 16, .maxVertexInlineDataSize = 4096, .maxInterpolants = 32,
        .maxFragmentBuffers = 31, .maxFragmentTextures = 128, .maxFragmentSamplers = 16, .maxFragmentInlineDataSize = 4096,
        .maxComputeBuffers = 31, .maxComputeTextures = 128, .maxComputeSamplers = 16, .maxComputeInlineDataSize = 4096,
        .maxComputeLocalMemorySizes = 31,
        .maxTotalComputeThreadsPerThreadgroup = shader::mostThreads, .maxComputeThreadgroupMemory = threadgroupMemory,
        .maxLineWidth = 127.5, .maxPointSize = 511,
        .maxVisibilityQueryOffset = 262136,
        .minConstantBufferAlignmentBytes = 4, .minBufferNoCopyAlignmentBytes = uint32_t(vm_page_size),
        .maxTextureWidth1D = 16384, .maxTextureWidth2D = 16384, .maxTextureHeight2D = 16384,
        .maxTextureWidth3D = 2048, .maxTextureHeight3D = 2048, .maxTextureDepth3D = 2048,
        .maxTextureDimensionCube = 16384, .maxTextureLayers = 2048,
        .linearTextureAlignmentBytes = gpu->limits.linearTextureAlignment,
        // As an Apple GPU has it: Core Animation and Core Image take it for what a surface must have, and refuse others themselves. Where
        // the GPU needs more, the texture is a copy, see AdrenoTexture.
        .iosurfaceTextureAlignmentBytes = 16, .iosurfaceReadOnlyTextureAlignmentBytes = 16,
        .deviceLinearTextureAlignmentBytes = gpu->limits.linearTextureAlignment,
        .deviceLinearReadOnlyTextureAlignmentBytes = gpu->limits.linearTextureAlignment,
        .maxFunctionConstantIndices = 65536, .maxComputeThreadgroupMemoryAlignmentBytes = 16, .maxInterpolatedComponents = 124,
        .maxTessellationFactor = 64,
        .maxIndirectBuffers = 500000, .maxIndirectTextures = 500000, .maxIndirectSamplers = 500000, .maxIndirectSamplersPerDevice = 2048,
        .maxFenceInstances = 32768, .maxViewportCount = 16, .maxCustomSamplePositions = 8,
        .maxVertexAmplificationFactor = 2, .maxVertexAmplificationCount = 2,
        .maxTextureBufferWidth = 1 << 27, .maxComputeAttributes = 31,
        .maxAccelerationStructureLevels = 32, .maxConstantBufferArguments = 31,
        .maxBufferLength = gpu->limits.maxBufferBytes,
    };
}

}  // namespace

@implementation AdrenoDevice (Capabilities)

- (NSUInteger)featureProfile { return macFeatureProfile; }
- (void)initLimits { *const_cast<MTLDeviceLimits *>(self.limits) = limitsFor(_gpu); }

- (BOOL)supportsFamily:(MTLGPUFamily)family { return std::ranges::find(families, family) != std::end(families); }

- (BOOL)supportsFeatureSet:(NSUInteger)set {
    // MTLFeatureSet_iOS_GPUFamily1_v1 to iOS_GPUFamily5_v1 are Apple families at a system version; 10000 up are the Mac's.
    static constexpr uint8_t apple[] = {1, 2, 1, 2, 3, 1, 2, 3, 1, 2, 3, 4, 1, 2, 3, 4, 5};
    if (set < std::size(apple)) return [self supportsFamily:MTLGPUFamily(1000 + apple[set])];
    return set >= 10000 && set <= 10005;
}

- (MTLArgumentBuffersTier)argumentBuffersSupport { return MTLArgumentBuffersTier2; }
- (MTLReadWriteTextureTier)readWriteTextureSupport { return MTLReadWriteTextureTier2; }
- (NSUInteger)maxArgumentBufferSamplerCount { return self.limits->maxIndirectSamplersPerDevice; }
- (NSUInteger)maxBufferLength { return _gpu->limits.maxBufferBytes; }
- (NSUInteger)maxThreadgroupMemoryLength { return threadgroupMemory; }
- (MTLSize)maxThreadsPerThreadgroup { return MTLSizeMake(shader::mostThreads, shader::mostThreads, shader::mostThreads); }
- (NSUInteger)gpuCoreCount { return _gpu->limits.cores; }

- (BOOL)supportsTextureSampleCount:(NSUInteger)count { return count == 1 || count == 2 || count == 4 || count == 8; }
- (BOOL)supportsSampleCount:(NSUInteger)count { return [self supportsTextureSampleCount:count]; }
- (BOOL)supportsVertexAmplificationCount:(NSUInteger)count { return count == 1 || count == 2; }
- (BOOL)supportsVertexAmplification { return YES; }
- (NSUInteger)maxRasterizationRateLayerCount { return 1; }
// Between draws, dispatches or copies the GPU would have to wait for each before the next.
- (BOOL)supportsCounterSampling:(MTLCounterSamplingPoint)point { return point == MTLCounterSamplingPointAtStageBoundary; }
- (NSArray<id<MTLCounterSet>> *)counterSets { return counterSets(); }
- (BOOL)isDepth24Stencil8PixelFormatSupported { return NO; }
- (BOOL)areProgrammableSamplePositionsSupported { return YES; }

// Reading the attachment a fragment is drawn over, which the general pipelines of the compositor are written with.
- (BOOL)isFramebufferReadSupported { return YES; }
- (BOOL)supportsProgrammableBlending { return YES; }
- (BOOL)supportsRasterOrderGroupsColorAttachment { return YES; }
- (BOOL)areRasterOrderGroupsSupported { return YES; }
- (BOOL)supportsMSAADepthResolveFilter { return YES; }
- (BOOL)supportsMSAAStencilResolveFilter { return YES; }
- (BOOL)supportsMemorylessRenderTargets { return YES; }
- (BOOL)supportsIndirectTessellation { return YES; }
- (BOOL)supportsIndirectStageInRegion { return YES; }
- (BOOL)supportsMeshShaders { return YES; }            // as compute functions in front of the pass, see MeshDraws.h
- (BOOL)supportsMeshShadersInICB { return NO; }
- (BOOL)supportsMeshRenderDynamicLibraries { return YES; }
- (BOOL)requiresMeshShaderEmulation { return NO; }     // Metal's own, which the base class takes any driver to need

// The base class asks an Apple GPU's family for each part of Metal 4. Planes of a tensor besides its data are not here.
- (BOOL)supportsMTL4CommandQueue { return YES; }
- (BOOL)supportsMTL4CommandAllocator { return YES; }
- (BOOL)supportsMTL4RenderCommandEncoder { return YES; }
- (BOOL)supportsMTL4ComputeCommandEncoder { return YES; }
- (BOOL)supportsMTL4Compiler { return YES; }
- (BOOL)supportsMTL4PSOSpecialization { return YES; }
- (BOOL)supportsMTL4Counters { return YES; }
- (BOOL)supportsMTL4LateBoundRenderTargets { return YES; }
- (BOOL)supportsMTL4PlacementSparse { return YES; }
- (BOOL)supportsMTLTextureViewPools { return YES; }
- (BOOL)supportsTensors { return YES; }
- (BOOL)supportsMultiPlaneTensors { return NO; }
- (BOOL)supportsMachineLearningCommandEncoders { return YES; }

// The base class knows the sizes of tiles, and has Apple's GPUs from Apple6 on make sparse resources.
- (BOOL)supportsPlacementSparse { return YES; }
- (BOOL)supportsSparseHeaps { return YES; }
- (BOOL)supportsSparseTextures { return YES; }
- (BOOL)supportsSparseDepthAttachments { return YES; }

// Memory is one for the CPU and the GPU.
- (BOOL)hasUnifiedMemory { return YES; }
- (BOOL)supportsSharedStorageTextures { return YES; }
- (BOOL)supportsSharedStorageHeapResources { return YES; }
- (BOOL)supportsNonPrivateDepthStencilTextures { return YES; }
- (BOOL)supportsSeparateDepthStencil { return YES; }
- (BOOL)supportsNonPrivateMSAATextures { return YES; }
- (BOOL)supportsTextureViewMinLOD { return YES; }
- (BOOL)supportsRenderToLinearTextures { return YES; }
- (BOOL)supportsBufferWithIOSurface { return YES; }
// Textures over client memory go through a buffer, whose rows are the client's own.
- (BOOL)supportsBufferlessClientStorageTexture { return NO; }

- (BOOL)isASTCPixelFormatsSupported { return YES; }
- (BOOL)supportsASTCTextureCompression { return YES; }
- (BOOL)supportsNativeHardwareFP16 { return YES; }
- (BOOL)supportsShaderBarycentricCoordinates { return YES; }
- (BOOL)supportsPullModelInterpolation { return YES; }
- (BOOL)supportsAtomicUlongVoidMinMax { return YES; }
- (BOOL)supportsUnalignedVertexFetch { return YES; }
// Displays flip only the compositor's eight bit frames, so it must not choose these formats; it draws the layers of others that do, and
// CAMetalLayer raises an exception for them where the answer is no.
- (BOOL)supportsExtendedXR10Formats { return strcmp(getprogname(), "WindowServer") != 0; }

// Libraries of functions. The system has other code for GPUs without them.
- (BOOL)supportsDynamicLibraries { return YES; }
- (BOOL)supportsStatefulDynamicLibraries { return NO; }
- (BOOL)supportsRenderDynamicLibraries { return YES; }
- (BOOL)supportsFunctionPointers { return YES; }
- (BOOL)supportsFunctionPointersFromRender { return YES; }
- (BOOL)supportsPerformanceStateAssertion { return NO; }
- (BOOL)supportsGPUStatistics { return NO; }

// Ray tracing, if the GPU's intersection unit is on. It has no primitives that move and no curves, and no structure leaves the device.
- (BOOL)supportsRaytracing { return _gpu->limits.rayTracing; }
- (BOOL)supportsRaytracingFromRender { return _gpu->limits.rayTracing; }
- (BOOL)requiresRaytracingEmulation { return NO; }
- (BOOL)supportsHeapAccelerationStructureAllocation { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingExtendedVertexFormats { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingPerPrimitiveData { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingMatrixLayout { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingIndirectInstanceAccelerationStructureBuild { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingMultiLevelInstancing { return _gpu->limits.rayTracing; }
- (BOOL)supportsIntersectionFunctionBuffers { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingBuffersFromTables { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingGPUTableUpdateBuffers { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingICBs { return _gpu->limits.rayTracing; }
- (BOOL)supportsRayTracingDirectIntersectionResultAccess { return _gpu->limits.rayTracing; }
- (BOOL)supportsPrimitiveMotionBlur { return NO; }
- (BOOL)supportsRayTracingPerComponentMotionInterpolation { return NO; }
- (BOOL)supportsRayTracingCurves { return NO; }
- (BOOL)supportsRayTracingTraversalMetrics { return NO; }
- (BOOL)supportsRayTracingAccelerationStructureCPUDeserialization { return NO; }

// The bits the system's own drivers report: denormals, infinities, rounding and fused multiplication.
- (NSUInteger)halfFPConfig { return 0xe; }
- (NSUInteger)singleFPConfig { return 0x54; }
- (NSUInteger)doubleFPConfig { return 0; }

- (NSUInteger)minLinearTextureAlignmentForPixelFormat:(MTLPixelFormat)format {
    return _gpu->limits.linearTextureAlignment;
}
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(MTLPixelFormat)format { return _gpu->limits.linearTextureAlignment; }
- (NSUInteger)recommendedMaxWorkingSetSize { return _gpu->limits.workingSetBytes; }
- (uint64_t)sharedMemorySize { return _gpu->limits.workingSetBytes; }
- (uint64_t)dedicatedMemorySize { return 0; }

// OpenGL knows its renderer's work-arounds by the vendor, looking for "ATI" first, and gives up on one it does not know. This name has it
// in CORPORATION, and so gets the set that asks least of a driver.
- (NSString *)vendorName { return @"QUALCOMM CORPORATION"; }
- (NSString *)familyName { return @"Adreno"; }
- (NSString *)productName { return @"830"; }
- (MTLDeviceLocation)location { return MTLDeviceLocationBuiltIn; }
- (NSUInteger)locationNumber { return 0; }
- (uint64_t)maxTransferRate { return 0; }
- (uint64_t)peerGroupID { return 0; }
- (uint32_t)peerIndex { return 0; }
- (uint32_t)peerCount { return 0; }
- (BOOL)isBuiltIn { return YES; }
- (BOOL)isLowPower { return NO; }
- (BOOL)isHeadless { return NO; }
- (BOOL)isRemovable { return NO; }
- (BOOL)isSlotted { return NO; }
- (BOOL)supportPriorityBand { return NO; }
- (BOOL)supportsBackgroundAppRole { return NO; }
- (BOOL)metalAssertionsEnabled { return NO; }
- (void)setMetalAssertionsEnabled:(BOOL)enabled {}

@end
