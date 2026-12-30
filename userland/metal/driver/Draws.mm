// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "Draws.h"
#import "IndirectCommands.h"
#import "States.h"

#include <algorithm>

namespace {

constexpr uint32_t queriesPerPool = 64;

VkIndexType vulkanType(MTLIndexType type) { return type == MTLIndexTypeUInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32; }

}  // namespace

const Draws::Topology Draws::topologies[] = {
    {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_LINE_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, true},
    {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false},
    {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, true},
    {adreno::lineLoop, true},                          // this and the next have no name in Metal; the system's OpenGL ES draws them
    {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, true},
};
static_assert(MTLPrimitiveTypePoint == 0 && MTLPrimitiveTypeTriangleStrip == 4);
const Draws::Topology Draws::patches = {VK_PRIMITIVE_TOPOLOGY_PATCH_LIST, false};

Draws::Draws(Recording &recording, RenderPass &pass, PassPart &part, Upkeep &upkeep)
    : upkeep(upkeep), _recording(recording), _pass(pass), _part(part) {
    _commands = _part.commands = pass.beginPart(recording.device->_gpu);
    upkeep.retain(_commands);
    const MTLViewport whole = {0, 0, double(pass.width()), double(pass.height()), 0, 1};
    setViewports(&whole, 1);
    setCullMode(MTLCullModeNone);
    setFrontFacing(MTLWindingClockwise);
    setFillMode(MTLTriangleFillModeFill);
    setLineWidth(1);
    setDepthClipMode(MTLDepthClipModeClip);
    setDepthBias(0, 0, 0);
    setDepthBounds(0, 1);
    setBlendColor(0, 0, 0, 0);
    setStencilReferences(0, 0);
    setDepthStencil(nil);
}

void Draws::end() {
    endQuery();
    placeColors(alike);                                // for the next encoder of the same pass
    if (vkEndCommandBuffer(_commands) != VK_SUCCESS) _recording.failWithoutMemoryFor(@"commands");
}

// ---- state

void Draws::setPipeline(AdrenoRenderPipeline *pipeline) {
    if (pipeline == _pipeline) return;
    upkeep.retain(pipeline);
    _pipeline = pipeline;
    _pipelineChanged = true;
}

void Draws::setDepthStencil(AdrenoDepthStencil *state) {
    if (state) return [state setIn:_commands];
    vkCmdSetDepthTestEnable(_commands, false);
    vkCmdSetDepthWriteEnable(_commands, false);
    vkCmdSetStencilTestEnable(_commands, false);
}

void Draws::setViewports(const MTLViewport *viewports, NSUInteger count) {
    VkViewport flipped[16];
    for (NSUInteger i = 0; i < count; i++) {
        const MTLViewport &one = viewports[i];         // Metal's clip space points up, Vulkan's down
        flipped[i] = {float(one.originX), float(one.originY + one.height), float(one.width), float(-one.height), float(one.znear), float(one.zfar)};
    }
    vkCmdSetViewportWithCount(_commands, uint32_t(count), flipped);
    if (count != _viewports) {
        _viewports = uint32_t(count);
        applyScissors();
    }
}

void Draws::setScissors(const MTLScissorRect *rects, NSUInteger count) {
    for (NSUInteger i = 0; i < count; i++) {
        const uint32_t x = uint32_t(std::min<NSUInteger>(rects[i].x, _pass.width())), y = uint32_t(std::min<NSUInteger>(rects[i].y, _pass.height()));
        const uint32_t width = uint32_t(std::min<NSUInteger>(rects[i].width, _pass.width() - x));
        const uint32_t height = uint32_t(std::min<NSUInteger>(rects[i].height, _pass.height() - y));
        _scissors[i] = {{int32_t(x), int32_t(y)}, {width, height}};
    }
    _scissorsSet = uint32_t(count);
    applyScissors();
}

// Vulkan wants one for each viewport. Metal's are the whole target until they are set.
void Draws::applyScissors() {
    _scissor = {};
    for (uint32_t i = 0; i < _viewports; i++) {
        if (i >= _scissorsSet) _scissors[i] = {{0, 0}, {_pass.width(), _pass.height()}};
        _scissor = join(_scissor, _scissors[i]);
    }
    vkCmdSetScissorWithCount(_commands, _viewports, _scissors);
}

void Draws::setCullMode(MTLCullMode mode) {
    static constexpr VkCullModeFlags modes[] = {VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT};
    vkCmdSetCullMode(_commands, modes[mode]);
}
void Draws::setFrontFacing(MTLWinding winding) {
    vkCmdSetFrontFace(_commands, winding == MTLWindingClockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
}
void Draws::setFillMode(MTLTriangleFillMode mode) {
    vkCmdSetPolygonModeEXT(_commands, mode == MTLTriangleFillModeFill ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE);
}
void Draws::setDepthClipMode(MTLDepthClipMode mode) {
    vkCmdSetDepthClampEnableEXT(_commands, mode == MTLDepthClipModeClamp);
    vkCmdSetDepthClipEnableEXT(_commands, mode == MTLDepthClipModeClip);
}
void Draws::setDepthBias(float bias, float slope, float clamp) {
    vkCmdSetDepthBiasEnable(_commands, bias != 0 || slope != 0);
    vkCmdSetDepthBias(_commands, bias, clamp, slope);
}
void Draws::setDepthBounds(float min, float max) {
    vkCmdSetDepthBoundsTestEnable(_commands, min > 0 || max < 1);
    vkCmdSetDepthBounds(_commands, min, max);
}
void Draws::setBlendColor(float red, float green, float blue, float alpha) {
    const float constants[4] = {red, green, blue, alpha};
    vkCmdSetBlendConstants(_commands, constants);
}
void Draws::setStencilReferences(uint32_t front, uint32_t back) {
    vkCmdSetStencilReference(_commands, VK_STENCIL_FACE_FRONT_BIT, front);
    vkCmdSetStencilReference(_commands, VK_STENCIL_FACE_BACK_BIT, back);
}
void Draws::setLineWidth(float width) { vkCmdSetLineWidth(_commands, std::clamp(width, 1.f, _recording.device.limits->maxLineWidth)); }

void Draws::setTessellationFactors(uint64_t address, AdrenoMemory *memory, NSUInteger instanceStride) {
    _factorMemory = memory;
    _factors.address = address;
    _factors.instanceStride = uint32_t(instanceStride);
    _vertex.rewrite();
}
void Draws::setTessellationFactorScale(float scale) {
    _factors.scale = scale;
    _vertex.rewrite();
}
void Draws::setControlPointIndices(uint64_t address) {
    _factors.controlPointIndices = address;
    _vertex.rewrite();
}

void Draws::setTable(const StageArguments &table, MTLRenderStages stages) {
    if (stages & MTLRenderStageVertex) _vertex.set(table);
    if (stages & MTLRenderStageFragment) _fragment.set(table);
    if (stages & MTLRenderStageObject) meshStages().object.bound.set(table);
    if (stages & MTLRenderStageMesh) meshStages().mesh.bound.set(table);
    if (stages & MTLRenderStageTile) tileStage().bound.set(table);
}

// ---- counting visible samples

void Draws::endQuery() {
    if (_counting) vkCmdEndQuery(_commands, _queries, _queriesUsed - 1);
    _counting = false;
}

void Draws::setVisibilityResult(MTLVisibilityResultMode mode, NSUInteger offset) {
    endQuery();
    if (mode == MTLVisibilityResultModeDisabled) return;
    if (!_pass.hasVisibilityBuffer()) return _recording.fail(@"setVisibilityResultMode: without a visibility result buffer");
    if (!_queries || _queriesUsed == queriesPerPool) {
        const VkQueryPoolCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_OCCLUSION,
            .queryCount = queriesPerPool,
        };
        if (vkCreateQueryPool(_recording.device->_gpu->handle, &info, nullptr, &_queries) != VK_SUCCESS)
            return _recording.failWithoutMemoryFor(@"queries");
        upkeep.retain(_queries);
        _queriesUsed = 0;
    }
    _part.queries.push_back({_queries, _queriesUsed, offset});
    vkCmdBeginQuery(_commands, _queries, _queriesUsed++, mode == MTLVisibilityResultModeCounting ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    _counting = true;
}

void Draws::setColorMap(MTLLogicalToPhysicalColorAttachmentMap *map) {
    _colorMap = alike;
    if (map) for (uint32_t i = 0; i < 8; i++) _colorMap[i] = uint32_t([map getPhysicalIndexForLogicalIndex:i]);
    _colorMapChanged = true;
}

void Draws::setViews(NSUInteger count, const MTLVertexAmplificationViewMapping *mappings) {
    _views = 0;
    for (unsigned i = 0; i < count; i++) {
        const MTLVertexAmplificationViewMapping place = mappings ? mappings[i] : MTLVertexAmplificationViewMapping{};
        _views |= shader::viewPlace(i, place.renderTargetArrayIndexOffset, place.viewportArrayIndexOffset);
    }
    _viewsChanged = true;
}

// ---- draws

void Draws::use(AdrenoMemory *__unsafe_unretained memory, Units units, bool written) {
    Access &access = _part.accesses[memory];
    access.reads |= units;
    if (written) access.writes |= units;
}

void Draws::push(uint32_t offset, const auto &constants) {
    vkCmdPushConstants(_commands, _recording.device->_gpu->layout, VK_SHADER_STAGE_ALL, offset, sizeof constants, &constants);
}

void Draws::writeArguments(BoundArguments &bound, const StageInterface &function, shader::Stage stage, const void *draw) {
    const shader::Arguments &arguments = function.arguments;
    const Units unit = bit(stage == shader::Stage::Vertex ? UnitVertex : UnitFragment);
    bool reads = false, writes = false;                // what an ordered fragment wrote, and at all
    bound->forEachMemory(arguments, [&](AdrenoMemory *__unsafe_unretained memory, bool written) {
        reads |= !written && _part.accesses[memory].writes & unit;
        writes |= written;
        use(memory, unit, written);
    });
    if (stage == shader::Stage::Fragment && _pipeline->_ordered) {
        // Metal's fragments see what the ones they wait for wrote, whatever draw those are of. The GPU's order leaves the texture cache as
        // it was, so a read of a texture may still find what it held before.
        if (reads && _orderedWrites) barrier(MTLRenderStageFragment, MTLRenderStageFragment, false);
        _orderedWrites |= writes;
    }
    bound->forEachCopy(arguments, [&](AdrenoTexture *__unsafe_unretained texture, bool written) { _part.copies.add(texture, written); });
    push(shader::recordAddressOffset(stage), bound->write(upkeep, function, {.threadgroup = _tileMemory, .draw = draw}));
    bound.written();
    if (!arguments.buffersApart) return;
    push(shader::bufferTableOffset(stage), bound->writeBuffers(upkeep, arguments));
    if (stage == shader::Stage::Vertex) push(shader::baseVertexOffset, uint64_t(0));       // and baseInstanceOffset
}

void Draws::bindVertexBuffers(const VertexBuffers &wanted) {
    if (!wanted.used) return;
    adreno::Memory buffers[32] = {};
    VkDeviceSize strides[32] = {};
    forEachBit(wanted.used, [&](unsigned i) {
        const BoundBuffer &bound = _vertex->buffer(wanted.shifted ? wanted.sources[i] : i);
        const uint64_t shift = wanted.shifted ? wanted.offsets[i] : 0, address = bound.address(), bytes = bound.bytes();
        buffers[i] = address && bytes > shift ? adreno::Memory{address + shift, bytes - shift} : adreno::Memory{};
        strides[i] = wanted.dynamicStrides >> i & 1 ? bound.stride : wanted.strides[i];
        if (bound.memory) use(bound.memory, bit(UnitVertex), false);
    });
    // The whole range at once: each call has the GPU load every buffer again.
    const uint32_t first = std::countr_zero(wanted.used), count = std::bit_width(wanted.used) - first;
    adreno::bindVertexBuffers(_commands, first, {buffers + first, count}, strides + first);
}

bool Draws::prepare(MTLPrimitiveType type) {
    if (type < std::size(topologies)) return prepare(topologies[type]);
    _recording.fail([NSString stringWithFormat:@"a draw of primitive type %lu", type]);
    return false;
}

// The functions of a pipeline and its blending know colours, the pass has attachments.
void Draws::placeColors() {
    EachColor placed = alike;
    uint8_t used = _pipeline->_usedColors;
    if (_pipeline->_mapsColors) {
        placed.fill(VK_ATTACHMENT_UNUSED);
        used = 0;
        for (uint32_t color = 0; color < 8; color++) {
            if (!(_pipeline->_usedColors >> color & 1)) continue;
            placed[_colorMap[color]] = color;
            used |= 1 << _colorMap[color];
        }
    }
    _part.usedColors |= used;
    placeColors(placed);
}
void Draws::placeColors(const EachColor &placed) {
    if (placed == _placed) return;
    _placed = placed;
    const VkRenderingAttachmentLocationInfo written = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO,
        .colorAttachmentCount = _pass.colors(),
        .pColorAttachmentLocations = placed.data(),
    };
    const VkRenderingInputAttachmentIndexInfo read = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INPUT_ATTACHMENT_INDEX_INFO,
        .colorAttachmentCount = _pass.colors(),
        .pColorAttachmentInputIndices = placed.data(),
    };
    vkCmdSetRenderingAttachmentLocations(_commands, &written);
    vkCmdSetRenderingInputAttachmentIndices(_commands, &read);
}

// Those of the pipeline's colours whose attachments have ten bits.
uint8_t Draws::tenBitColors() const {
    const uint8_t attachments = _pass.tenBitColors();
    if (!_pipeline->_mapsColors || !attachments) return attachments;
    uint8_t colors = 0;
    for (uint32_t color = 0; color < 8; color++)
        if (_colorMap[color] < 8 && attachments >> _colorMap[color] & 1) colors |= 1 << color;
    return colors;
}

// Everything a draw needs besides itself; false when it cannot be drawn.
bool Draws::prepare(const Topology &topology, bool meshed) {
    if (!_pipeline || _pipeline->_tile.pipeline || (_pipeline->_mesh.pipeline && !meshed)) {
        _recording.fail(!_pipeline ? @"a draw without a render pipeline" : @"a draw of vertices with a mesh or tile pipeline");
        return false;
    }
    if (_pipelineChanged || _colorMapChanged || _fragment.changed()) {
        // The fragment function is compiled for the textures that hold codes.
        AdrenoRenderPipeline *fitting = [_pipeline pipelineForCodedTextures:_fragment->coded(_pipeline->_fragment.arguments) in:_recording];
        if (!fitting) return false;
        const VkPipeline wanted = [fitting pipelineForRates:_pass.rates() != nil tenBitColors:tenBitColors()];
        if (!wanted) {
            _recording.failWithoutMemoryFor(@"a pipeline");
            return false;
        }
        if (wanted != _bound) {
            vkCmdBindPipeline(_commands, VK_PIPELINE_BIND_POINT_GRAPHICS, wanted);
            _bound = wanted;
        }
        shader::PassArguments pass = {};
        if (fitting->_fragment.arguments.readsPositions) pass.positions = _pass.samplePositions(_recording.device);
        if (fitting->_fragment.arguments.readsTiles && !(pass.tiles = tiles())) return false;
        writeArguments(_fragment, fitting->_fragment, shader::Stage::Fragment, &pass);
    }
    if (!meshed && (_pipelineChanged || _vertex.changed())) {
        if (_vertex->coded(_pipeline->_vertex.arguments)) {
            _recording.fail(@"a texture of video or an extended range in a vertex function");
            return false;
        }
        const bool tessellated = _pipeline->_tessellation.vertices != 0;
        shader::TessellationFactors factors = _factors;
        if (tessellated) {
            const MTLTessellationFactorStepFunction step = _pipeline->_factorStep;
            const bool perPatch = step == MTLTessellationFactorStepFunctionPerPatch || step == MTLTessellationFactorStepFunctionPerPatchAndPerInstance;
            const bool perInstance = step == MTLTessellationFactorStepFunctionPerInstance || step == MTLTessellationFactorStepFunctionPerPatchAndPerInstance;
            const uint32_t bytes = _pipeline->_tessellation.vertices == 3 ? sizeof(MTLTriangleTessellationFactorsHalf) : sizeof(MTLQuadTessellationFactorsHalf);
            factors.patchStride = perPatch ? bytes : 0;
            if (!perInstance) factors.instanceStride = 0;
            if (!_pipeline->_scalesFactors) factors.scale = 1;
            factors.most = _pipeline->_mostFactor;
            if (_pipeline->_takesCommands) {
                push(shader::patchOffset, shader::PatchConstants{factors.address, factors.controlPointIndices, factors.instanceStride, 0});
                factors.instanceStride = perInstance ? ~0u : 0;
            }
            if (_factorMemory) use(_factorMemory, bit(UnitVertex), false);
        }
        bindVertexBuffers(_pipeline->_vertexBuffers);
        writeArguments(_vertex, _pipeline->_vertex, shader::Stage::Vertex, tessellated ? &factors : nullptr);
    }
    if (_pipeline->_amplifies && std::exchange(_viewsChanged, false))
        vkCmdPushConstants(_commands, _recording.device->_gpu->layout, VK_SHADER_STAGE_ALL, shader::viewsOffset, sizeof _views, &_views);
    if (_pipelineChanged || _colorMapChanged) placeColors();
    _pipelineChanged = _colorMapChanged = false;
    if (topology.vulkan != _topology) {
        _topology = topology.vulkan;
        vkCmdSetPrimitiveTopology(_commands, topology.vulkan);
        vkCmdSetPrimitiveRestartEnable(_commands, topology.restarts);
    }
    _part.drawn = join(_part.drawn, _scissor);
    _part.draws = true;
    return true;
}

void Draws::draw(MTLPrimitiveType type, NSUInteger start, NSUInteger count, NSUInteger instances, NSUInteger baseInstance) {
    if (prepare(type)) vkCmdDraw(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), uint32_t(baseInstance));
}
void Draws::drawIndexed(MTLPrimitiveType type, const adreno::Memory &indices, MTLIndexType indexType, NSUInteger count, NSUInteger instances,
                        NSInteger baseVertex, NSUInteger baseInstance) {
    if (!prepare(type)) return;
    adreno::bindIndices(_commands, indices, vulkanType(indexType));
    vkCmdDrawIndexed(_commands, uint32_t(count), uint32_t(instances), 0, int32_t(baseVertex), uint32_t(baseInstance));
}

// Metal and Vulkan lay the arguments of indirect draws out alike.
void Draws::drawIndirect(MTLPrimitiveType type, uint64_t arguments) {
    static_assert(sizeof(MTLDrawPrimitivesIndirectArguments) == sizeof(VkDrawIndirectCommand));
    if (!prepare(type)) return;
    readArguments();
    adreno::drawIndirect(_commands, arguments);
}
void Draws::drawIndexedIndirect(MTLPrimitiveType type, const adreno::Memory &indices, MTLIndexType indexType, uint64_t arguments) {
    static_assert(sizeof(MTLDrawIndexedPrimitivesIndirectArguments) == sizeof(VkDrawIndexedIndirectCommand));
    if (!prepare(type)) return;
    readArguments();
    adreno::bindIndices(_commands, indices, vulkanType(indexType));
    adreno::drawIndexedIndirect(_commands, arguments);
}

// A patch is one vertex, whose index is the patch's; see shader::TessellationFactors.
void Draws::drawPatches(NSUInteger start, NSUInteger count, const adreno::Memory &indices, NSUInteger instances, NSUInteger baseInstance) {
    if (!prepare(patches)) return;
    if (!indices.address) return vkCmdDraw(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), uint32_t(baseInstance));
    adreno::bindIndices(_commands, indices, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(_commands, uint32_t(count), uint32_t(instances), uint32_t(start), 0, uint32_t(baseInstance));
}
void Draws::drawPatchesIndirect(const adreno::Memory &indices, uint64_t arguments) {
    static_assert(sizeof(MTLDrawPatchIndirectArguments) == sizeof(VkDrawIndirectCommand));
    if (!prepare(patches)) return;
    readArguments();
    if (!indices.address) return adreno::drawIndirect(_commands, arguments);
    // With indices Vulkan's arguments have a base vertex, which is zero, before the base instance.
    constexpr uint32_t alike = offsetof(VkDrawIndexedIndirectCommand, vertexOffset);
    const Slice indexed = upkeep.allocate(sizeof(VkDrawIndexedIndirectCommand));
    memset(indexed.contents, 0, sizeof(VkDrawIndexedIndirectCommand));
    adreno::copyArguments(_commands, arguments, indexed.address, alike / sizeof(uint32_t));
    adreno::copyArguments(_commands, arguments + alike, indexed.address + offsetof(VkDrawIndexedIndirectCommand, firstInstance), 1);
    adreno::bindIndices(_commands, indices, VK_INDEX_TYPE_UINT32);
    adreno::drawIndexedIndirect(_commands, indexed.address);
}

// ---- tiles

uint64_t Draws::tiles() {
    if (_pass.layers() > 1) {
        _recording.fail(@"functions that reach into the tiles of a pass of several layers");
        return 0;
    }
    if (!_part.tiles.address) _part.tiles = upkeep.allocate(sizeof(shader::Tiles));
    _part.pixelBytes = std::max(_part.pixelBytes, _pipeline->_imageblockBytes);
    return _part.tiles.address;
}

void Draws::setThreadgroupMemory(NSUInteger bytes, NSUInteger offset, NSUInteger index) {
    _part.tileBytes = std::max(_part.tileBytes, uint32_t(offset + bytes));
    _tileMemory[index] = uint32_t(offset);
    _fragment.rewrite();
    tileStage().bound.rewrite();
}

KernelStage &Draws::tileStage() {
    if (!_tileStage) _tileStage = std::make_unique<KernelStage>();
    return *_tileStage;
}

void Draws::dispatchThreadsPerTile(MTLSize threads) {
    if (!_pipeline || !_pipeline->_tile.pipeline) return _recording.fail(@"dispatchThreadsPerTile: without a tile pipeline");
    const shader::PassArguments arguments = {tiles(), {uint32_t(threads.width), uint32_t(threads.height)}, {}};
    MeshDraw::Run run = {};
    if (!arguments.tiles || !prepare(tileStage(), _pipeline->_tile, threads, &arguments, run)) return;
    vkCmdBindPipeline(_commands, VK_PIPELINE_BIND_POINT_COMPUTE, run.pipeline);
    vkCmdPushConstants(_commands, _recording.device->_gpu->layout, VK_SHADER_STAGE_ALL, shader::recordAddressOffset(shader::Stage::Compute),
                       sizeof run.record, &run.record);
    adreno::dispatchTiles(_commands, arguments.tiles, arguments.threads, run.dispatch.threadgroupBytes);
    _vertex.rewrite();                                 // whose record had its address there
    _part.usedColors |= _pipeline->_usedColors;
    _part.drawn = {{0, 0}, {_pass.width(), _pass.height()}};
    _part.draws = true;
}

// ---- commands of an indirect command buffer

// Commands bring pipelines that are not known here, and only PIPELINE's samples are theirs too.
void Draws::expectPipelines(AdrenoIndirectCommands *commands) {
    _part.usedColors = 0xff;
    if (!commands->_layout.work) {                     // any of the encoder's buffers may be theirs
        // A pipeline's own stride stays until another pipeline's or a command's.
        if (disputedStrides(_recording.device))
            return _recording.fail(@"commands with the encoder's vertex buffers, whose strides only some of the pipelines a shader may choose have");
        static constexpr StageInterface any = {{.buffers = 0x7fffffff, .writtenBuffers = 0x7fffffff, .buffersApart = 1}};
        VertexBuffers bound = {.dynamicStrides = ~0u};
        for (unsigned i = 0; i < 31; i++) if (_vertex->buffer(i).start) bound.used |= 1u << i;
        bindVertexBuffers(bound);
        writeArguments(_vertex, any, shader::Stage::Vertex, nullptr);
        writeArguments(_fragment, any, shader::Stage::Fragment, nullptr);
    }
    adreno::expectPipelines(_commands);
    // The next draw starts anew.
    _bound = VK_NULL_HANDLE;
    _vertex.rewrite();
    _fragment.rewrite();
}

// Everything draws of COMMANDS need besides themselves, with the encoder's pipeline or another. They bring their own topology, and with ANY
// their own pipelines.
bool Draws::prepareToExecute(AdrenoIndirectCommands *commands, AdrenoRenderPipeline *pipeline, bool any) {
    if (pipeline) setPipeline(pipeline);
    if (_pipeline && !_pipeline->_takesCommands) {
        _recording.fail(@"a render pipeline for an indirect command buffer without supportIndirectCommandBuffers, or of patches with open strides");
        return false;
    }
    if (_pipeline && _pipeline->_vertexBuffers.shifted && commands->_layout.work) {
        _recording.fail(@"a render pipeline with vertex attribute offsets over 4095 bytes for commands that bring their vertex buffers");
        return false;
    }
    if (any && _pass.tenBitColors()) {
        _recording.fail(@"commands that bring their pipelines, in a frame of the compositor's");
        return false;
    }
    const bool patched = _pipeline && _pipeline->_tessellation.vertices;
    if (patched && !commands->_layout.patches) {
        _recording.fail(@"a render pipeline of patches for an indirect command buffer that draws none");
        return false;
    }
    if (!(patched ? prepare(patches) : prepare(MTLPrimitiveTypeTriangle))) return false;
    if (any) expectPipelines(commands);
    if (commands->_layout.patches) adreno::expectPatches(_commands);
    readArguments();
    upkeep.retain(commands);
    use(commands->_memory, bit(UnitCommand) | bit(UnitVertex) | bit(UnitFragment), false);
    return true;
}
// Null unless a shader may have chosen their pipelines.
AdrenoRenderPipeline *Draws::anyPipelineOf(AdrenoIndirectCommands *commands) {
    return commands.mayHaveChosenPipelines ? chosenPipeline(_recording.device, _pass.samples()) : nil;
}
bool Draws::execute(AdrenoIndirectCommands *commands, NSRange range) {
    AdrenoRenderPipeline *own = _pipeline, *any = anyPipelineOf(commands);
    const bool executed = [commands forEachPartOf:range any:any draw:[&](AdrenoRenderPipeline *pipeline, NSRange part) {
        if (prepareToExecute(commands, pipeline, any && pipeline == any))
            adreno::draw(_commands, {commands->_buffer->_address, commands->_layout.stride, uint32_t(part.location), uint32_t(part.length)});
    }];
    setPipeline(own);
    return executed;
}
bool Draws::execute(AdrenoIndirectCommands *commands, uint64_t range) {
    static_assert(sizeof(MTLIndirectCommandBufferExecutionRange) == 2 * sizeof(uint32_t));
    AdrenoRenderPipeline *own = _pipeline, *any = anyPipelineOf(commands), *used = nil;
    int parts;
    const auto divide = [&] {
        parts = 0;
        return [commands forEachPartOf:NSMakeRange(0, commands.size) any:any draw:[&](AdrenoRenderPipeline *pipeline, NSRange part) {
            used = pipeline;
            parts++;
        }];
    };
    if (!divide()) return false;
    // Which parts the GPU means is not known here, so the commands have to bring their pipelines.
    if (parts > 1 && !any) {
        any = used;
        divide();
    }
    if (parts > 1 || (any && used == any && used.refusalForCommands)) {
        _recording.fail(@"a range that the GPU gives, of commands with several render pipelines, one of which they cannot bring");
        return true;
    }
    if (!parts || !prepareToExecute(commands, used, any && used == any)) return true;
    adreno::draw(_commands, rangeFromGPU(commands, range, upkeep));
    setPipeline(own);
    return true;
}

// ---- order

void Draws::readArguments() {
    _part.readsArguments = true;
    Barrier barrier;
    barrier.add(std::exchange(_beforeArguments, 0), bit(UnitCommand));
    record(_commands, barrier, VK_DEPENDENCY_BY_REGION_BIT);
}
void Draws::barrier(MTLRenderStages after, MTLRenderStages before, bool attachments, Units more) {
    if (before & stagesOfMeshes) {
        _meshesWait = true;
        _drawsBeforeMeshes |= _part.draws && (attachments || after & ~stagesOfMeshes);
    }
    // Those are done before the first draw. Tile functions wait for all that is in front of them, and all behind them does for them.
    after &= ~(stagesOfMeshes | MTLRenderStageTile);
    before &= ~(stagesOfMeshes | MTLRenderStageTile);
    // Draws find their arguments and commands before their vertex functions run.
    if (before & MTLRenderStageVertex) _beforeArguments |= unitsOf(after);
    if (after & before & MTLRenderStageFragment) _orderedWrites = false;
    Barrier barrier;
    barrier.add(unitsOf(after) | more, unitsOf(before) | more);
    // The client reads its attachments as textures now, at any place: naming the vertex functions as readers takes the pass out of tile
    // memory, where only an attachment's own pixel could be read.
    if (attachments) barrier.add(bit(UnitAttachment), unitsOf(before) | bit(UnitVertex));
    record(_commands, barrier, VK_DEPENDENCY_BY_REGION_BIT);
}
