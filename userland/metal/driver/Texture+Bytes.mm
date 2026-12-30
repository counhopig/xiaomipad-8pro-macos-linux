// SPDX-License-Identifier: BSD-2-Clause-Patent
// The CPU's access to texels.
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

}  // namespace

@implementation AdrenoTexture (Bytes)

- (void)copy:(char *)bytes
        bytesPerRow:(NSUInteger)bytesPerRow
      bytesPerImage:(NSUInteger)bytesPerImage
             region:(MTLRegion)region
              level:(NSUInteger)level
              slice:(NSUInteger)slice
          toTexture:(bool)toTexture {
    format::Info info = format::info(_shape.pixelFormat);
    const format::Coded *coded = info.blockBytes ? nullptr : format::coded(_shape.pixelFormat);
    if (coded && coded->second == MTLPixelFormatInvalid) info.blockBytes = coded->texelBytes;
    const NSUInteger rowBytes = (region.size.width + info.blockWidth - 1) / info.blockWidth * info.blockBytes;
    const NSUInteger rows = (region.size.height + info.blockHeight - 1) / info.blockHeight;
    if (!info.blockBytes || (_aspects & (_aspects - 1))) return logRefusal(@"CPU access to a texture without a defined layout");
    if (!bytesPerRow) bytesPerRow = rowBytes;
    if (_rows) {
        for (NSUInteger y = 0; y < rows; y++) {
            char *row = _rows + (region.origin.y / info.blockHeight + y) * _bytesPerRow + region.origin.x / info.blockWidth * info.blockBytes;
            char *line = bytes + y * bytesPerRow;
            memcpy(toTexture ? row : line, toTexture ? line : row, rowBytes);
        }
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
        [self move:reinterpret_cast<char *>(texels.data())
                       as:info
              bytesPerRow:rowBytes
            bytesPerImage:rowBytes * rows
                   region:region
                    level:level
                    slice:slice
                toTexture:toTexture];
        if (!toTexture) forEach([](uint32_t texel, char *word) { texel = eightBit(texel), memcpy(word, &texel, sizeof texel); });
        return;
    }
    if (!coded) return [self move:bytes as:info bytesPerRow:bytesPerRow bytesPerImage:bytesPerImage region:region level:level slice:slice toTexture:toTexture];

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
    [self move:reinterpret_cast<char *>(colors.get())
                   as:format::info(MTLPixelFormatRGBA16Float)
          bytesPerRow:region.size.width * sizeof(Color)
        bytesPerImage:colorsPerImage * sizeof(Color)
               region:region
                level:level
                slice:slice
            toTexture:toTexture];
    if (!toTexture) forEach([&](const Color &color, char *codes) { format::encode(*coded, color, codes); });
}

// Texels as the image holds them.
- (void)move:(char *)bytes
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
    if (_hostTransfer) {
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
            vkCopyMemoryToImage(device, &copy);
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
            vkCopyImageToMemory(device, &copy);
        }
        return;
    }
    // The GPU's own layout: it moves the texels.
    const NSUInteger rowBytes = (region.size.width + info.blockWidth - 1) / info.blockWidth * info.blockBytes;
    const NSUInteger rows = (region.size.height + info.blockHeight - 1) / info.blockHeight, imageBytes = rowBytes * rows;
    AdrenoBuffer *staging = [[AdrenoBuffer alloc] initWithDevice:_device
                                                          length:imageBytes * region.size.depth
                                                         options:MTLResourceStorageModeShared];
    if (!staging) return;
    auto forEachRow = [&](auto &&move) {
        for (NSUInteger z = 0; z < region.size.depth; z++)
            for (NSUInteger y = 0; y < rows; y++)
                move(static_cast<char *>(staging.contents) + z * imageBytes + y * rowBytes, bytes + z * bytesPerImage + y * bytesPerRow);
    };
    if (toTexture) forEachRow([&](char *texel, const char *line) { memcpy(texel, line, rowBytes); });
    const VkBufferImageCopy part = {.imageSubresource = layers, .imageOffset = offset, .imageExtent = extent};
    const VkImage image = _image;
    [_device run:[&](VkCommandBuffer commands) {
        if (toTexture) adreno::copy(commands, staging->_address, image, part);
        else adreno::copy(commands, image, staging->_address, part);
    } on:_memory];
    if (!toTexture) forEachRow([&](const char *texel, char *line) { memcpy(line, texel, rowBytes); });
}

@end
