// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "RenderPass.h"

#include <algorithm>

namespace {

bool resolves(MTLStoreAction action) {
    return action == MTLStoreActionMultisampleResolve || action == MTLStoreActionStoreAndMultisampleResolve;
}
bool stores(MTLStoreAction action) {
    return action == MTLStoreActionStore || action == MTLStoreActionStoreAndMultisampleResolve || action == MTLStoreActionCustomSampleDepthStore;
}

bool picks(const Attachment &one) {
    const bool byDepth = one.resolveMode == VK_RESOLVE_MODE_MIN_BIT || one.resolveMode == VK_RESOLVE_MODE_MAX_BIT;
    return byDepth && one.resolveTexture && resolves(one.store);
}

VkClearValue clearColor(MTLClearColor color, MTLPixelFormat pixelFormat) {
    const double channels[4] = {color.red, color.green, color.blue, color.alpha};
    VkClearValue clear = {};
    for (int i = 0; i < 4; i++) {
        switch (format::info(pixelFormat).values) {
        case format::Values::Float: clear.color.float32[i] = float(channels[i]); break;
        case format::Values::Unsigned: clear.color.uint32[i] = uint32_t(std::clamp(channels[i], 0.0, double(UINT32_MAX))); break;
        case format::Values::Signed:
            clear.color.int32[i] = int32_t(std::clamp(channels[i], double(INT32_MIN), double(INT32_MAX)));
            break;
        }
    }
    if (pixelFormat == MTLPixelFormatBGR10_XR)          // the code of the colour, see shader::ColorCode
        for (int i = 0; i < 3; i++) clear.color.float32[i] = clear.color.float32[i] * 510 / 1023 + 384.0f / 1023;
    return clear;
}

Attachment attachment(MTLRenderPassAttachmentDescriptor *descriptor) {
    auto *texture = (AdrenoTexture *)descriptor.texture, *resolve = (AdrenoTexture *)descriptor.resolveTexture;
    const bool volume = texture && texture->_shape.type == MTLTextureType3D;
    const bool resolveVolume = resolve && resolve->_shape.type == MTLTextureType3D;
    return {
        .texture = texture,
        .resolveTexture = resolve,
        .level = descriptor.level,
        .slice = volume ? descriptor.depthPlane : descriptor.slice,
        .resolveLevel = descriptor.resolveLevel,
        .resolveSlice = resolveVolume ? descriptor.resolveDepthPlane : descriptor.resolveSlice,
        .load = descriptor.loadAction,
        .store = descriptor.storeAction,
    };
}

VkFormat formatOf(const Attachment &attachment) { return attachment.texture ? attachment.texture->_format : VK_FORMAT_UNDEFINED; }

VkRenderingAttachmentInfo renderingInfo(const Attachment &attachment, uint32_t layers, bool kept = false) {
    VkRenderingAttachmentInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = attachment.load == MTLLoadActionLoad    ? VK_ATTACHMENT_LOAD_OP_LOAD
                  : attachment.load == MTLLoadActionClear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                          : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = stores(attachment.store) || kept ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = attachment.clear,
    };
    if (!attachment.texture) return info;
    info.imageView = [attachment.texture attachmentViewOfLevel:attachment.level slice:attachment.slice layers:layers];
    if (resolves(attachment.store) && attachment.resolveTexture && !picks(attachment)) {
        info.resolveMode = attachment.resolveMode;
        info.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        info.resolveImageView = [attachment.resolveTexture attachmentViewOfLevel:attachment.resolveLevel
                                                                           slice:attachment.resolveSlice
                                                                          layers:layers];
    }
    return info;
}

}  // namespace

VkRect2D join(const VkRect2D &a, const VkRect2D &b) {
    if (!a.extent.width || !a.extent.height) return b;
    if (!b.extent.width || !b.extent.height) return a;
    const int32_t left = std::min(a.offset.x, b.offset.x), top = std::min(a.offset.y, b.offset.y);
    const int32_t right = std::max(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
    const int32_t bottom = std::max(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
    return {{left, top}, {uint32_t(right - left), uint32_t(bottom - top)}};
}

bool RenderPass::make(MTLRenderPassDescriptor *descriptor, NSString **problem) {
    if ((*problem = describe(descriptor))) {
        *this = {};                                    // something small that an encoder can still record for
        _width = _height = 1;
    }
    return !*problem;
}

NSString *RenderPass::describe(MTLRenderPassDescriptor *descriptor) {
    for (uint32_t i = 0; i < 8; i++) {
        MTLRenderPassColorAttachmentDescriptor *color = descriptor.colorAttachments[i];
        if (!color.texture) continue;
        const AdrenoTexture *texture = (AdrenoTexture *)color.texture;
        const MTLPixelFormat pixelFormat = texture->_shape.pixelFormat;
        if (!(texture->_features & VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT) || texture->_aspects != VK_IMAGE_ASPECT_COLOR_BIT ||
            (texture->_format != format::info(pixelFormat).format && !texture->_tenBit))
            return [NSString stringWithFormat:@"pixel format %lu as a colour attachment", pixelFormat];
        _color[i] = attachment(color);
        _color[i].clear = clearColor(color.clearColor, pixelFormat);
        const bool averages = format::info(pixelFormat).values == format::Values::Float;
        _color[i].resolveMode = averages ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        _colors = i + 1;
    }
    if (MTLRenderPassDepthAttachmentDescriptor *depth = descriptor.depthAttachment; depth.texture) {
        _depth = attachment(depth);
        _depth.clear.depthStencil.depth = float(depth.clearDepth);
        _depth.resolveMode = depth.depthResolveFilter == MTLMultisampleDepthResolveFilterMin   ? VK_RESOLVE_MODE_MIN_BIT
                             : depth.depthResolveFilter == MTLMultisampleDepthResolveFilterMax ? VK_RESOLVE_MODE_MAX_BIT
                                                                                               : VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    }
    if (MTLRenderPassStencilAttachmentDescriptor *stencil = descriptor.stencilAttachment; stencil.texture) {
        _stencil = attachment(stencil);
        _stencil.clear.depthStencil.stencil = stencil.clearStencil;
        const bool follows = stencil.stencilResolveFilter == MTLMultisampleStencilResolveFilterDepthResolvedSample && _depth.texture;
        _stencil.resolveMode = follows ? _depth.resolveMode : VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    }

    NSUInteger width = NSUIntegerMax, height = NSUIntegerMax, samples = 0;
    forEachAttachment([&](const Attachment &one) {
        if (!one.texture) return;
        const MTLSize size = one.texture->_shape.sizeOfLevel(one.level);
        width = std::min(width, size.width);
        height = std::min(height, size.height);
        samples = one.texture->_shape.samples;
    });
    // The GPU hangs in the first draw with them.
    if (_depth.texture && _stencil.texture && _depth.texture->_format == VK_FORMAT_D16_UNORM) return @"Depth16Unorm with a stencil attachment";

    const bool attached = width != NSUIntegerMax;
    if (!attached && (!descriptor.renderTargetWidth || !descriptor.renderTargetHeight)) return @"neither attachments nor a size";
    _width = uint32_t(descriptor.renderTargetWidth ? std::min(width, descriptor.renderTargetWidth) : width);
    _height = uint32_t(descriptor.renderTargetHeight ? std::min(height, descriptor.renderTargetHeight) : height);
    _layers = uint32_t(std::max<NSUInteger>(descriptor.renderTargetArrayLength, 1));
    if (descriptor.tileWidth) _tile.width = uint32_t(descriptor.tileWidth);
    if (descriptor.tileHeight) _tile.height = uint32_t(descriptor.tileHeight);
    if ((_tile.width != 16 && _tile.width != 32) || (_tile.height != 16 && _tile.height != 32))
        return [NSString stringWithFormat:@"tiles of %u by %u pixels", _tile.width, _tile.height];
    _samples = VkSampleCountFlagBits(std::max<NSUInteger>(attached ? samples : descriptor.defaultRasterSampleCount, 1));
    // Metal takes no other count here than 0 and the one the program set.
    const NSUInteger positions = [descriptor getSamplePositions:nil count:0];
    if (positions && positions != _samples) return [NSString stringWithFormat:@"%lu positions for %u samples", positions, _samples];
    if (positions) [descriptor getSamplePositions:_positions count:positions];
    _hasPositions = positions;
    _rateMap = (AdrenoRateMap *)descriptor.rasterizationRateMap;
    _visibility = (AdrenoBuffer *)descriptor.visibilityResultBuffer;
    _accumulates = descriptor.visibilityResultType == MTLVisibilityResultTypeAccumulate;
    return nil;
}

uint8_t RenderPass::tenBitColors() const {
    uint8_t colors = 0;
    for (uint32_t i = 0; i < _colors; i++)
        if (_color[i].texture && _color[i].texture->_tenBit) colors |= 1 << i;
    return colors;
}

VkCommandBuffer RenderPass::beginPart(adreno::Device *gpu) const {
    VkFormat formats[8];
    for (uint32_t i = 0; i < _colors; i++) formats[i] = formatOf(_color[i]);
    const VkCommandBufferInheritanceRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
        .colorAttachmentCount = _colors,
        .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = formatOf(_depth),
        .stencilAttachmentFormat = formatOf(_stencil),
        .rasterizationSamples = _samples,
    };
    const VkCommandBufferInheritanceInfo inheritance = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &rendering};
    VkCommandBuffer commands = adreno::begin(gpu, VK_COMMAND_BUFFER_LEVEL_SECONDARY, &inheritance);
    vkCmdSetSampleLocationsEnableEXT(commands, _hasPositions);
    if (!_hasPositions) return commands;
    VkSampleLocationEXT locations[8];
    std::ranges::transform(_positions, locations, [](MTLSamplePosition one) { return VkSampleLocationEXT{one.x, one.y}; });
    const VkSampleLocationsInfoEXT places = {
        .sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT,
        .sampleLocationsPerPixel = _samples,
        .sampleLocationGridSize = {1, 1},
        .sampleLocationsCount = _samples,
        .pSampleLocations = locations,
    };
    vkCmdSetSampleLocationsEXT(commands, &places);
    return commands;
}

shader::SamplePositions RenderPass::samplePositions(id<MTLDevice> device) const {
    MTLSamplePosition usual[8];
    if (!_hasPositions) [device getDefaultSamplePositions:usual count:_samples];
    const auto sixteenths = [](float at) { return uint8_t(std::clamp(at * 16, 0.f, 15.f)); };                 // as Turnip rounds them
    shader::SamplePositions packed = {};
    std::transform(_hasPositions ? _positions : usual, (_hasPositions ? _positions : usual) + _samples, packed.of,
                   [&](MTLSamplePosition one) { return sixteenths(one.x) | sixteenths(one.y) << 4; });
    return packed;
}

AdrenoTexture *RenderPass::rates() const {
    const MTLSize screen = _rateMap.screenSize;
    return _layers == 1 && _samples <= VK_SAMPLE_COUNT_4_BIT && _width <= screen.width && _height <= screen.height ? _rateMap->_rates : nil;
}

void RenderPass::setStoreAction(MTLStoreAction action, unsigned color) { _color[color].store = action; }

void RenderPass::storeAs(const RenderPass &last) {
    const auto take = [](Attachment &one, const Attachment &from) {
        one.store = from.store;
        one.resolveTexture = from.resolveTexture;
        one.resolveLevel = from.resolveLevel;
        one.resolveSlice = from.resolveSlice;
        one.resolveMode = from.resolveMode;
    };
    for (uint32_t i = 0; i < _colors; i++) take(_color[i], last._color[i]);
    take(_depth, last._depth);
    take(_stencil, last._stencil);
}

bool RenderPass::onlyLoads() {
    bool only = true;
    forEachAttachment([&](const Attachment &one) {
        if (one.texture && ((one.load == MTLLoadActionClear && stores(one.store)) || resolves(one.store))) only = false;
    });
    return only;
}

// Drops the colour attachments that no draw touches and the pass leaves as they were, or as nobody may read them: it would still find
// tile memory or memory for them. Core Animation gives each of its passes a memoryless one that few use.
void RenderPass::leaveOutUnused(uint8_t usedColors) {
    for (uint32_t i = 0; i < _colors; i++) {
        Attachment &one = _color[i];
        if (!one.texture) continue;
        const bool cleared = one.load == MTLLoadActionClear;
        if (!(usedColors >> i & 1) && !resolves(one.store) && !(cleared && stores(one.store))) one = {};
        else if (one.texture.storageMode == MTLStorageModeMemoryless && !cleared) {
            one.load = MTLLoadActionClear;             // to zero, as Metal's memoryless textures begin
            one.clear = clearColor({}, one.texture->_shape.pixelFormat);
        }
    }
}

// The GPU moves blocks between memory and its tile memory fast, and anything else by drawing it.
VkRect2D RenderPass::inWholeBlocks(VkRect2D area, const adreno::Device *gpu) const {
    const VkRenderingAreaInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_AREA_INFO};
    VkExtent2D block;
    vkGetRenderingAreaGranularity(gpu->handle, &info, &block);
    const uint32_t x = uint32_t(area.offset.x) / block.width * block.width, y = uint32_t(area.offset.y) / block.height * block.height;
    const uint32_t right = uint32_t(area.offset.x) + area.extent.width, bottom = uint32_t(area.offset.y) + area.extent.height;
    return {{int32_t(x), int32_t(y)},
            {std::min(_width, (right + block.width - 1) / block.width * block.width) - x,
             std::min(_height, (bottom + block.height - 1) / block.height * block.height) - y}};
}

void RenderPass::resolvePicked(Recording &recording) const {
    const NSUInteger pixels = NSUInteger(_width) * _height * _layers, depthBytes = _depth.texture->_format == VK_FORMAT_D16_UNORM ? 2 : 4;
    AdrenoBuffer *rows = [[AdrenoBuffer alloc] initWithDevice:recording.device length:pixels * (depthBytes + 1) options:MTLResourceStorageModePrivate];
    if (!rows) return recording.failWithoutMemoryFor(@"a depth resolve");
    recording.upkeep.retain(rows);
    const auto samplesOf = [&](const Attachment &one, MTLPixelFormat format) {
        AdrenoTexture *samples = (AdrenoTexture *)[one.texture newTextureViewWithPixelFormat:format
                                                                                 textureType:MTLTextureType2DMultisampleArray
                                                                                      levels:NSMakeRange(0, 1)
                                                                                      slices:NSMakeRange(one.slice, _layers)];
        if (!samples) recording.failWithoutMemoryFor(@"a depth resolve");
        recording.upkeep.retain(samples);
        return samples ? samples->_slot : 0;
    };
    adreno::DepthSamples samples = {
        .depthBytesPerRow = uint32_t(_width * depthBytes),
        .stencilBytesPerRow = _width,
        .depthBytes = uint32_t(depthBytes),
        .rows = _height,
        .samples = uint32_t(_samples),
        .greatest = _depth.resolveMode == VK_RESOLVE_MODE_MAX_BIT,
        .depthTexture = samplesOf(_depth, _depth.texture->_shape.pixelFormat),
    };
    if (picks(_depth)) samples.depth = rows->_address;
    if (picks(_stencil)) {
        const bool alone = _stencil.texture->_shape.pixelFormat == MTLPixelFormatStencil8;
        samples.stencil = rows->_address + pixels * depthBytes;
        samples.stencilTexture = samplesOf(_stencil, alone ? MTLPixelFormatStencil8 : MTLPixelFormatX32_Stencil8);
    }
    Hazards &hazards = recording.hazards;
    hazards.beginScope();
    recording.step(adreno::Step::PickSample, recording.upkeep.copy(&samples, sizeof samples).address, _width, _height * _layers,
                   {_depth.texture->_memory, samples.stencil ? _stencil.texture->_memory : nil}, rows->_memory);
    hazards.beginScope();
    hazards.access(rows->_memory, bit(UnitTransfer), 0);
    for (const Attachment *one : {&_depth, &_stencil})
        if (picks(*one)) hazards.access(one->resolveTexture->_memory, 0, bit(UnitTransfer));
    recording.recordBarrier();
    const auto fill = [&](const Attachment &one, uint64_t from, VkImageAspectFlags aspect) {
        VkBufferImageCopy copy = {
            .imageSubresource = [one.resolveTexture layersOfLevel:one.resolveLevel slice:one.resolveSlice count:_layers],
            .imageExtent = {_width, _height, 1},
        };
        copy.imageSubresource.aspectMask = aspect;
        adreno::copy(recording.commands(), from, one.resolveTexture->_image, copy);
    };
    if (samples.depth) fill(_depth, samples.depth, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (samples.stencil) fill(_stencil, samples.stencil, VK_IMAGE_ASPECT_STENCIL_BIT);
}

// What functions keep in the tiles besides the attachments ends with the pass, as what is in memoryless textures. False without memory for it.
bool RenderPass::describeTiles(Recording &recording, std::span<PassPart *const> parts) const {
    const auto across = [](uint32_t pixels, uint32_t side) { return (pixels + side - 1) / side; };
    shader::Tiles tiles = {.size = {_tile.width, _tile.height}, .count = {across(_width, _tile.width), across(_height, _tile.height)}};
    for (const PassPart *part : parts) {
        tiles.pixelBytes = std::max(tiles.pixelBytes, (part->pixelBytes + 3) & ~3u);
        tiles.tileBytes = std::max(tiles.tileBytes, (part->tileBytes + 15) & ~15u);
    }
    const uint64_t count = uint64_t(tiles.count[0]) * tiles.count[1], pixels = (count * _tile.width * _tile.height * tiles.pixelBytes + 15) & ~15ull;
    if (const uint64_t bytes = pixels + count * tiles.tileBytes) {
        AdrenoMemory *memory = [recording.device takeMemoryless:{bytes, 64}];
        if (!memory || !adreno::givePages(recording.device->_gpu, memory->_allocation)) return false;
        recording.hazards.access(memory, 0, bit(UnitFragment) | bit(UnitCompute));
        recording.upkeep.retain(memory);
        [recording.device giveMemoryless:memory];
        tiles.imageblocks = memory->_allocation.address;
        tiles.threadgroupMemory = tiles.imageblocks + pixels;
    }
    for (const PassPart *part : parts)
        if (part->tiles.address) memcpy(part->tiles.contents, &tiles, sizeof tiles);
    return true;
}

void RenderPass::record(Recording &recording, std::span<PassPart *const> parts) {
    if (recording.failure()) return;
    // setColorStoreAction: and a continued Metal 4 pass can change the resolve after the descriptor was read.
    for (uint32_t i = 0; i < _colors; i++) {
        const Attachment &one = _color[i];
        if (resolves(one.store) && one.texture && one.resolveTexture && one.resolveTexture->_tenBit != one.texture->_tenBit)
            return recording.fail(@"a resolve between eight-bit and ten-bit colour attachments");
    }
    Hazards &hazards = recording.hazards;
    VkCommandBuffer commands = recording.commands();

    bool matters = false;
    std::vector<uint64_t> tiles;
    VkRect2D drawn = {};
    uint8_t usedColors = 0;
    hazards.beginEncoder();
    for (PassPart *part : parts) {
        matters |= part->commandsMatter();
        drawn = join(drawn, part->drawn);
        usedColors |= part->usedColors;
        if (part->tiles.address) tiles.push_back(part->tiles.address);
        part->copies.refresh(recording);
    }
    leaveOutUnused(usedColors);
    Copies targets;
    forEachAttachment([&](const Attachment &one) {
        if (one.texture && one.texture->_copied) targets.add(one.texture, stores(one.store));
        if (one.resolveTexture && one.resolveTexture->_copied) targets.add(one.resolveTexture, resolves(one.store));
    });
    targets.refresh(recording);

    hazards.beginScope();
    for (PassPart *part : parts) {
        for (const PassPart::FenceUse &wait : part->waits) recording.waitForFence(wait.fence, wait.units);
        hazards.wait(part->before);
        if (part->readsArguments) hazards.readArguments();
        hazards.access(part->accesses);
        if (!part->meshes.empty())                     // what is there for every stage is there for theirs
            for (const auto &[memory, access] : part->accesses.entries())
                hazards.access(memory, access.reads & bit(UnitVertex) ? bit(UnitCompute) : 0, access.writes & bit(UnitVertex) ? bit(UnitCompute) : 0);
        for (const PassPart::Query &query : part->queries) vkCmdResetQueryPool(commands, query.pool, query.index, 1);
    }
    const bool partial = onlyLoads();
    if (matters || !partial) {
        bool found = true;
        forEachAttachment([&](const Attachment &one) { found &= !one.texture || [one.texture findMemory]; });
        if (!found) return recording.failWithoutMemoryFor(@"a memoryless texture");
        forEachAttachment([&](const Attachment &one) {
            if (!one.texture) return;
            // A memoryless one is of no use to anyone after its pass, and the commands do not refer to it: its memory is free for the next.
            if (!one.texture.isMemoryless) recording.upkeep.retain(one.texture);
            hazards.access(one.texture->_memory, one.load == MTLLoadActionLoad ? bit(UnitAttachment) : 0, bit(UnitAttachment));
            if (!resolves(one.store) || !one.resolveTexture) return;
            recording.upkeep.retain(one.resolveTexture);
            hazards.access(one.resolveTexture->_memory, 0, bit(UnitAttachment));
        });
        if (!tiles.empty() && !describeTiles(recording, parts)) return recording.failWithoutMemoryFor(@"imageblocks and threadgroup memory");
        recording.recordBarrier();
        for (PassPart *part : parts) runMeshes(recording, part->meshes);

        VkRenderingAttachmentInfo colors[8];
        for (uint32_t i = 0; i < _colors; i++) colors[i] = renderingInfo(_color[i], _layers);
        const VkRenderingAttachmentInfo depth = renderingInfo(_depth, _layers, picks(_depth) || picks(_stencil));
        const VkRenderingAttachmentInfo stencil = renderingInfo(_stencil, _layers, picks(_stencil));
        const VkRenderingFragmentShadingRateAttachmentInfoKHR shading = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR,
            .imageView = rates() ? [rates() attachmentViewOfLevel:0 slice:0 layers:1] : VK_NULL_HANDLE,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .shadingRateAttachmentTexelSize = {8, 8},
        };
        if (rates()) recording.upkeep.retain(rates());
        const VkRenderingInfo rendering = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .pNext = rates() ? &shading : nullptr,
            .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
            // What is not drawn to need not be loaded and stored again, if the pass does nothing else to it.
            .renderArea = partial && drawn.extent.width && drawn.extent.height ? inWholeBlocks(drawn, recording.device->_gpu)
                                                                               : VkRect2D{{0, 0}, {_width, _height}},
            .layerCount = _layers,
            .colorAttachmentCount = _colors,
            .pColorAttachments = colors,
            .pDepthAttachment = _depth.texture ? &depth : nullptr,
            .pStencilAttachment = _stencil.texture ? &stencil : nullptr,
        };
        if (!tiles.empty()) adreno::expectTileFunctions(commands, tiles, _tile);
        vkCmdBeginRendering(commands, &rendering);
        for (PassPart *part : parts)
            if (part->commandsMatter()) vkCmdExecuteCommands(commands, 1, &part->commands);
        vkCmdEndRendering(commands);
        if (picks(_depth) || picks(_stencil)) resolvePicked(recording);
        targets.writeBack(recording);
        for (PassPart *part : parts) part->copies.writeBack(recording);
    }

    bool counted = false;
    for (PassPart *part : parts) counted |= !part->queries.empty();
    // For a client's barriers and fences these results, and a resolve's, are the work of the pass's fragments.
    constexpr Units fragments = bit(UnitFragment) | bit(UnitAttachment), results = bit(UnitCommand) | bit(UnitTransfer);
    if (counted) {
        hazards.beginScope();
        hazards.wait(fragments, _accumulates ? results : bit(UnitTransfer));
        hazards.access(_visibility->_memory, _accumulates ? bit(UnitCommand) : 0, bit(UnitTransfer));
        if (_accumulates) hazards.readArguments();
        recording.recordBarrier();
        recording.upkeep.retain(_visibility);
    }
    for (PassPart *part : parts) {
        for (const PassPart::Query &query : part->queries) {
            const uint64_t result = _visibility->_address + query.offset;
            if (_accumulates) adreno::addResult(commands, query.pool, query.index, recording.upkeep.allocate(sizeof result).address, result);
            else adreno::copyResult(commands, query.pool, query.index, result);
        }
        for (const PassPart::FenceUse &update : part->updates) recording.updateFence(update.fence, update.units);
        recording.upkeep.absorb(std::move(part->upkeep));
    }
    if (counted || picks(_depth) || picks(_stencil)) {
        hazards.wait(results, fragments);
        recording.recordBarrier();
    }
    for (PassPart *part : parts) hazards.wait(part->after);
}
