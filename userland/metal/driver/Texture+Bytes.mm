// SPDX-License-Identifier: BSD-2-Clause-Patent
// The CPU's access to texels.
#import "Barriers.h"
#import "Buffer.h"
#import "Texture.h"

#include <vector>

namespace {

// A texel of the compositor's frames, red in the lowest bits, and the BGRA8 one that a client has for it.
uint32_t eightBit(uint32_t texel) {
    const auto channel = [&](int shift) { return ((texel >> shift & 1023) * 255 + 511) / 1023; };
    return (texel >> 30) * 85 << 24 | channel(0) << 16 | channel(10) << 8 | channel(20);
}
uint32_t tenBit(uint32_t texel) {
    const auto channel = [&](int shift) { return ((texel >> shift & 255) * 1023 + 127) / 255; };
    return ((texel >> 24) * 3 + 127) / 255 << 30 | channel(0) << 20 | channel(8) << 10 | channel(16);
}

struct TextureTransfer {
    AdrenoTexture *texture;
    AdrenoBuffer *staging;
    VkBufferImageCopy part;
    bool upload;
    char *bytes;
    NSUInteger bytesPerRow, bytesPerImage, rowBytes, rows;
    adreno::Device *gpu = texture->_device->_gpu;
    adreno::Queue *queue = texture->_device->_transferQueue;
    VkCommandBuffer commands = nullptr;

    void copyRows() {
        char *packed = static_cast<char *>(staging.contents);
        for (NSUInteger z = 0; z < part.imageExtent.depth; ++z)
            for (NSUInteger y = 0; y < rows; ++y) {
                char *line = bytes + z * bytesPerImage + y * bytesPerRow;
                memcpy(upload ? packed : line, upload ? line : packed, rowBytes);
                packed += rowBytes;
            }
    }
    bool begin() {
        commands = adreno::beginTransfer(gpu);
        return commands != nullptr;
    }
    bool recordAndEnd() {
        if (upload) adreno::copy(commands, staging->_address, texture->_image, part);
        else {
            adreno::copy(commands, texture->_image, staging->_address, part);
            Barrier host;
            host.add(bit(UnitTransfer), bit(UnitMemory));
            record(commands, host);
        }
        return vkEndCommandBuffer(commands) == VK_SUCCESS;
    }
    adreno::Submission submit() {
        AdrenoMemory *memory = texture->_memory;
        const adreno::SurfaceUse surface = {memory->_allocation.memory, true};
        return adreno::submitChecked(gpu, queue, {&commands, 1}, {&surface, memory->_surface ? 1u : 0u}, {}, {});
    }
    bool wait(uint64_t point) { return adreno::wait(gpu, queue, point, UINT64_MAX); }
    uint64_t completed() { return adreno::completed(queue); }
    uint64_t fault() { return adreno::newestFault(queue); }
    bool lost() { return adreno::lost(gpu); }
    void recycle() { adreno::recycle(gpu, commands); }
    void unpack() { copyRows(); }
};

}  // namespace

@implementation AdrenoTexture (Bytes)

- (void)copy:(char *)bytes
        bytesPerRow:(NSUInteger)bytesPerRow
      bytesPerImage:(NSUInteger)bytesPerImage
             region:(MTLRegion)region
              level:(NSUInteger)level
              slice:(NSUInteger)slice
          toTexture:(bool)toTexture {
    // Resources hold an unretained device. Keep its pool alive through waits and
    // destruction of both callers' local buffers, including on failed transfers.
    __attribute__((objc_precise_lifetime)) AdrenoDevice *owner = _device;
    format::Info info = format::info(_shape.pixelFormat);
    const format::Coded *coded = info.blockBytes ? nullptr : format::coded(_shape.pixelFormat);
    if (coded && coded->second == MTLPixelFormatInvalid) info.blockBytes = coded->texelBytes;
    if (!info.blockBytes || !info.blockWidth || !info.blockHeight || (_aspects & (_aspects - 1)))
        return logRefusal(@"CPU access to a texture without a defined layout");
    if (level >= _shape.levels || level >= 64 || slice >= _shape.slices()) return logRefusal(@"texture subresource");
    const MTLSize size = _shape.sizeOfLevel(level);
    const auto fits = [](NSUInteger start, NSUInteger length, NSUInteger limit, NSUInteger block) {
        return length && start <= limit && length <= limit - start && !(start % block) &&
               (!(length % block) || length == limit - start);
    };
    if (!bytes || size.width > INT32_MAX || size.height > INT32_MAX || size.depth > INT32_MAX ||
        !fits(region.origin.x, region.size.width, size.width, info.blockWidth) ||
        !fits(region.origin.y, region.size.height, size.height, info.blockHeight) ||
        !fits(region.origin.z, region.size.depth, size.depth, 1)) return logRefusal(@"texture byte region");
    // Dimensions are bounded by the image. Client pitches, unlike tight rows, can be arbitrary.
    const NSUInteger rowBytes = (region.size.width + info.blockWidth - 1) / info.blockWidth * info.blockBytes;
    const NSUInteger rows = (region.size.height + info.blockHeight - 1) / info.blockHeight;
    if (coded && region.size.width > SIZE_MAX / 8 / rows / region.size.depth) return logRefusal(@"texture conversion size");
    if (!bytesPerRow) bytesPerRow = rowBytes;
    if (bytesPerRow < rowBytes || bytesPerRow > SIZE_MAX / rows) return logRefusal(@"texture row pitch");
    if (!bytesPerImage) bytesPerImage = bytesPerRow * rows;
    const NSUInteger plane = (rows - 1) * bytesPerRow + rowBytes;
    if (region.size.depth > 1 && (bytesPerImage < plane || bytesPerImage > (SIZE_MAX - plane) / (region.size.depth - 1)))
        return logRefusal(@"texture image pitch");
    if (_rows) {
        if (!owner->_staging.direct([&] {
            for (NSUInteger y = 0; y < rows; y++) {
                char *row = _rows + (region.origin.y / info.blockHeight + y) * _bytesPerRow + region.origin.x / info.blockWidth * info.blockBytes;
                char *line = bytes + y * bytesPerRow;
                memcpy(toTexture ? row : line, toTexture ? line : row, rowBytes);
            }
            return true;
        })) logRefusal(@"linear texture transfer");
        return;
    }
    if (_tenBit) {                                     // two dimensions, one level
        std::vector<uint32_t> texels(region.size.width * rows);
        const auto forEach = [&](auto &&convert) {
            for (NSUInteger y = 0; y < rows; y++)
                for (NSUInteger x = 0; x < region.size.width; x++)
                    convert(texels[y * region.size.width + x], bytes + y * bytesPerRow + x * sizeof(uint32_t));
        };
        if (toTexture) forEach([](uint32_t &texel, const char *word) { memcpy(&texel, word, sizeof texel), texel = tenBit(texel); });
        if (![self move:reinterpret_cast<char *>(texels.data())
                       as:info
              bytesPerRow:rowBytes
            bytesPerImage:rowBytes * rows
                   region:region
                    level:level
                    slice:slice
                toTexture:toTexture]) return;
        if (!toTexture) forEach([](uint32_t texel, char *word) { texel = eightBit(texel), memcpy(word, &texel, sizeof texel); });
        return;
    }
    if (!coded) {
        [self move:bytes as:info bytesPerRow:bytesPerRow bytesPerImage:bytesPerImage region:region level:level slice:slice toTexture:toTexture];
        return;
    }

    // The image holds the colours that the codes are for.
    using Color = __fp16[4];
    const NSUInteger colorsPerImage = region.size.width * rows;
    const auto colors = std::make_unique<Color[]>(colorsPerImage * region.size.depth);
    const auto forEach = [&](auto &&convert) {
        for (NSUInteger z = 0; z < region.size.depth; z++)
            for (NSUInteger y = 0; y < rows; y++)
                for (NSUInteger x = 0; x < region.size.width; x++)
                    convert(colors[z * colorsPerImage + y * region.size.width + x], bytes + z * bytesPerImage + y * bytesPerRow + x * info.blockBytes);
    };
    if (toTexture) forEach([&](Color &color, const char *codes) { format::decode(*coded, codes, color); });
    if (![self move:reinterpret_cast<char *>(colors.get())
                   as:format::info(MTLPixelFormatRGBA16Float)
          bytesPerRow:region.size.width * sizeof(Color)
        bytesPerImage:colorsPerImage * sizeof(Color)
               region:region
                level:level
                slice:slice
            toTexture:toTexture]) return;
    if (!toTexture) forEach([&](const Color &color, char *codes) { format::encode(*coded, color, codes); });
}

// Texels as the image holds them.
- (bool)move:(char *)bytes
                 as:(const format::Info &)info
        bytesPerRow:(NSUInteger)bytesPerRow
      bytesPerImage:(NSUInteger)bytesPerImage
             region:(MTLRegion)region
              level:(NSUInteger)level
              slice:(NSUInteger)slice
          toTexture:(bool)toTexture {
    const VkImageSubresourceLayers layers = [self layersOfLevel:level slice:slice count:1];
    const VkOffset3D offset = {int32_t(region.origin.x), int32_t(region.origin.y), int32_t(region.origin.z)};
    const VkExtent3D extent = {uint32_t(region.size.width), uint32_t(region.size.height), uint32_t(region.size.depth)};
    const VkDevice device = _device->_gpu->handle;
    if (_hostTransfer && !(bytesPerRow % info.blockBytes) && !(bytesPerImage % bytesPerRow) &&
        bytesPerRow / info.blockBytes <= UINT32_MAX / info.blockWidth && bytesPerImage / bytesPerRow <= UINT32_MAX / info.blockHeight) {
        bool done;
        const uint32_t rowTexels = uint32_t(bytesPerRow / info.blockBytes * info.blockWidth);
        const uint32_t imageRows = bytesPerImage ? uint32_t(bytesPerImage / bytesPerRow * info.blockHeight) : 0;
        if (toTexture) {
            const VkMemoryToImageCopy part = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY,
                .pHostPointer = bytes,
                .memoryRowLength = rowTexels,
                .memoryImageHeight = imageRows,
                .imageSubresource = layers,
                .imageOffset = offset,
                .imageExtent = extent,
            };
            const VkCopyMemoryToImageInfo copy = {
                .sType = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO,
                .dstImage = _image,
                .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                .regionCount = 1,
                .pRegions = &part,
            };
            done = _device->_staging.direct([&] { return vkCopyMemoryToImage(device, &copy) == VK_SUCCESS; });
        } else {
            const VkImageToMemoryCopy part = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY,
                .pHostPointer = bytes,
                .memoryRowLength = rowTexels,
                .memoryImageHeight = imageRows,
                .imageSubresource = layers,
                .imageOffset = offset,
                .imageExtent = extent,
            };
            const VkCopyImageToMemoryInfo copy = {
                .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO,
                .srcImage = _image,
                .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                .regionCount = 1,
                .pRegions = &part,
            };
            done = _device->_staging.direct([&] { return vkCopyImageToMemory(device, &copy) == VK_SUCCESS; });
        }
        if (!done) logRefusal(@"host texture transfer");
        return done;
    }
    const NSUInteger rowBytes = (region.size.width + info.blockWidth - 1) / info.blockWidth * info.blockBytes;
    const NSUInteger rows = (region.size.height + info.blockHeight - 1) / info.blockHeight;
    const VkBufferImageCopy part = {.imageSubresource = layers, .imageOffset = offset, .imageExtent = extent};
    if (rowBytes > SIZE_MAX / rows / region.size.depth) {
        logRefusal(@"texture staging size");
        return false;
    }
    // Compare whole Vulkan allocations, including all views and small suballocations.
    // Imported, sparse and heap resources may alias even across different handles.
    const bool independent = toTexture && storageMode(_options) == MTLStorageModePrivate &&
                             !_heap && !_sparse && !_copied && !self.buffer && _memory &&
                             !_memory->_surface && !_memory->_memoryless;
    const VkDeviceMemory destination = independent ? _memory->_allocation.memory : VK_NULL_HANDLE;
    TextureTransfer copy{self, nil, part, toTexture, bytes, bytesPerRow, bytesPerImage, rowBytes, rows};
    const size_t packedBytes = rowBytes * rows * region.size.depth;
    const bool done = _device->_staging.run(packedBytes, destination, [&](size_t length) {
        if (adreno::lost(_device->_gpu)) return (AdrenoBuffer *)nil;
        return [[AdrenoBuffer alloc] initWithDevice:_device length:length options:MTLResourceStorageModeShared];
    }, [&](AdrenoBuffer *buffer) {
        if (!buffer.contents) return false;
        copy.staging = buffer;
        if (toTexture) copy.copyRows();
        return true;
    }, [&](AdrenoBuffer *) {
        const auto result = checkedTransfer(toTexture, copy);
        if (result == Transfer::uncertain) _device->_quarantinedTexture = self;
        return result;
    });
    if (!done) logRefusal(toTexture ? @"staged texture upload" : @"staged texture readback");
    return done;
}

@end
