// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "Compiler.h"

#include <vector>

NS_ASSUME_NONNULL_BEGIN

class Recording;

// What an encoder needs of a pipeline's stage: its arguments, and the samplers the function brings itself.
struct StageInterface {
    shader::Arguments arguments;
    uint32_t constantSamplers[16];                     // heap slots
};

struct VertexBuffers {
    uint32_t used;                                     // the Vulkan bindings the hardware fetches attributes from
    uint32_t dynamicStrides;                           // those whose stride comes with the buffer
    uint32_t strides[32];
    uint64_t offsets[32];                              // shifted out of attributes wider than the hardware's 12-bit offset
    uint8_t sources[32];                               // Metal buffer index for each Vulkan binding
    bool shifted;                                      // any binding shifts its buffer or uses a slot other than its Metal index
};

// An object or mesh function, which runs as a compute function, see shader::MeshDraw; and a tile function, which is one.
struct KernelFunction {
    VkPipeline pipeline;                               // null: there is none
    StageInterface interface;
    MTLSize requiredThreads;
    uint32_t threadgroupBytes, mostThreads, executionWidth;
};

// A texture that holds codes changes the code of the functions that read it, and which textures do is known only when they are bound.
// So a pipeline makes itself again for each set of coded textures it meets in a draw or dispatch, and fails their RECORDING if it cannot.
@interface AdrenoRenderPipeline : _MTLRenderPipelineState {
@public
    AdrenoDevice *__unsafe_unretained _device;
    MTLRenderPipelineDescriptor *_descriptor;
    uint64_t _origin;                                  // see AdrenoFunctionHandle
    VkPipeline _pipeline;
    StageInterface _vertex, _fragment;
    KernelFunction _object, _mesh;                     // instead of a vertex function
    KernelFunction _tile;                              // instead of all the others, and of _descriptor
    MTLTileRenderPipelineDescriptor *_Nullable _tileDescriptor;
    uint32_t _corners;                                 // of the mesh's primitives
    bool _sharesVertices;                              // they do
    uint32_t _payloadBytes;                            // of an object threadgroup
    NSUInteger _mostLaunched;                          // mesh threadgroups by one of those, if the descriptor says so
    VertexBuffers _vertexBuffers;
    shader::Tessellation _tessellation;
    MTLTessellationFactorStepFunction _factorStep;
    bool _scalesFactors;
    float _mostFactor;
    uint8_t _usedColors;                               // the colour attachments its fragments or tiles read or may write
    uint32_t _imageblockBytes;                         // of a pixel, for an imageblock whose layout its functions give
    bool _takesCommands;                               // from indirect command buffers
    bool _amplifies;                                   // its vertices may be of two views, see shader::viewPlace
    bool _mapsColors;                                  // to attachments by the encoder's map
    bool _ordered;                                     // its fragments wait for those of the primitives before, or read what they wrote
    const shader::RenderPipeline *_Nullable _forCommands;               // how those of indirect command buffers bind it, unless refused
    MTL4PipelineDescriptor *_Nullable _unspecialized;                   // that leaves something of the attachments open
    MTLRenderPipelineReflection *_Nullable _reflection;                 // when Metal 4 was asked for it
}
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device
                             descriptor:(MTLRenderPipelineDescriptor *)descriptor
                                 object:(nullable AdrenoFunctionVariant *)object
                                 vertex:(AdrenoFunctionVariant *)vertex                       // or the mesh function
                               fragment:(nullable AdrenoFunctionVariant *)fragment
                                  error:(NSString *_Nullable *_Nullable)error;
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device
                         tileDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor
                                   tile:(AdrenoFunctionVariant *)tile
                                  error:(NSString *_Nullable *_Nullable)error;
- (nullable AdrenoRenderPipeline *)pipelineForCodedTextures:(uint64_t)codedTextures in:(Recording &)recording;
// The same for a pass with a rate map, or whose attachments for these colours have ten bits.
- (VkPipeline)pipelineForRates:(bool)rates tenBitColors:(uint8_t)tenBitColors;
- (nullable NSString *)refusalForCommands;             // why commands cannot bring it
- (uint64_t)addressForCommands;                        // of _forCommands, or zero
@end
// One of those pipelines that a shader may give to a command, since it knows the ID or copies another command.
AdrenoRenderPipeline *_Nullable chosenPipeline(AdrenoDevice *device, NSUInteger samples);
// The vertex buffers whose stride one of them has and another leaves open.
uint32_t disputedStrides(AdrenoDevice *device);

@interface AdrenoComputePipeline : _MTLComputePipelineState {
@public
    AdrenoDevice *__unsafe_unretained _device;
    MTLComputePipelineDescriptor *_descriptor;
    uint64_t _origin;
    VkPipeline _pipeline;
    StageInterface _kernel;
    MTLSize _requiredThreads;                          // zero: whatever a dispatch asks for
    uint32_t _threadgroupBytes;                        // that the function declares itself
    uint32_t _imageblockBytes;                         // of a pixel
    const shader::KernelPipeline *_Nullable _forCommands;               // how those of indirect command buffers bind it, if they may
    MTLComputePipelineReflection *_Nullable _reflection;                // when Metal 4 was asked for it
}
- (nullable instancetype)initWithDevice:(AdrenoDevice *)device
                             descriptor:(MTLComputePipelineDescriptor *)descriptor
                                 kernel:(AdrenoFunctionVariant *)kernel
                                  error:(NSString *_Nullable *_Nullable)error;
- (nullable AdrenoComputePipeline *)pipelineForCodedTextures:(uint64_t)codedTextures in:(Recording &)recording;
- (nullable AdrenoComputePipeline *)pipelineForThreadgroup:(MTLSize)size in:(Recording &)recording;
- (nullable AdrenoComputePipeline *)pipelineForCommandsIn:(Recording &)recording;           // with _forCommands
- (bool)takesThreadgroup:(MTLSize)size;                // as it is
@end

NS_ASSUME_NONNULL_END
