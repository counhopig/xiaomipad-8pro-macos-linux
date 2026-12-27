// SPDX-License-Identifier: BSD-2-Clause-Patent
// The time that structures of meshes take, and of a ray traced picture: 400 balls over a floor, which turn from frame to frame, with one
// light, shadows and mirrors.
//
//   metal-rays [--driver BUNDLE] [--frames N] [--picture FILE.png]
//
// A line has the median, the 5th and 95th percentiles of the GPU's time. The meshes are of 1, 8, 64 and 512 thousand triangles and move
// before each build and each refit. A frame of the picture builds the structure of the instances and traces it at 1920 x 1200 in a kernel.
// "camera rays" has one ray in each pixel that finds the nearest triangle. "picture" adds a ray to the light from what it hits, and both
// again from a mirror.
#import "MetalDevice.h"
#import <ImageIO/ImageIO.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <simd/simd.h>
#include <string>
#include <vector>

namespace {

constexpr uint32_t width = 1920, height = 1200, side = 20;                               // balls in a row

id<MTLDevice> device;
id<MTLCommandQueue> queue;

[[noreturn]] void quit(NSString *what, NSError *error = nil) {
    fprintf(stderr, "%s: %s\n", what.UTF8String, error.localizedDescription.UTF8String ?: "no reason given");
    exit(1);
}

NSString *const shaders = @R"metal(
using namespace metal::raytracing;

constant uint bounces [[function_constant(0)]];

struct Instance { float4 color; };                         // w of what it mirrors
struct Camera { float3 from, right, down, ahead; };

kernel void picture(instance_acceleration_structure scene [[buffer(0)]], constant Camera &camera [[buffer(1)]],
                    constant Instance *instances [[buffer(2)]], texture2d<float, access::write> image [[texture(0)]],
                    uint2 at [[thread_position_in_grid]]) {
    const float3 light = float3(8, 14, -6);
    float2 place = (float2(at) + 0.5f) / float2(image.get_width(), image.get_height()) * 2 - 1;
    ray along(camera.from, normalize(camera.ahead + camera.right * place.x + camera.down * place.y), 0.001f, 1000);
    float3 color = 0, share = 1;
    for (uint bounce = 0; bounce <= bounces; bounce++) {
        intersector<triangle_data, instancing> nearest;
        nearest.assume_geometry_type(geometry_type::triangle);
        nearest.force_opacity(forced_opacity::opaque);
        auto hit = nearest.intersect(along, scene, 1);
        if (hit.type == intersection_type::none) {
            color += share * mix(float3(0.9f, 0.95f, 1), float3(0.3f, 0.5f, 0.9f), saturate(along.direction.y * 2));
            break;
        }
        // The balls' vertices are their normals, and the data of a triangle.
        const device packed_float3 *normals = (const device packed_float3 *)hit.primitive_data;
        float2 weights = hit.triangle_barycentric_coord;
        float3 normal = float3(normals[0]) * (1 - weights.x - weights.y) + float3(normals[1]) * weights.x + float3(normals[2]) * weights.y;
        float3 point = along.origin + along.direction * hit.distance;
        Instance instance = instances[hit.user_instance_id];
        if (hit.user_instance_id == 0) {
            normal = float3(0, 1, 0);
            int2 tile = int2(floor(point.xz / 2));
            if ((tile.x + tile.y) & 1) instance.color.xyz *= 0.4f;
        }
        normal = normalize(normal);
        float3 toLight = light - point;
        float lit = saturate(dot(normal, normalize(toLight)));
        if (bounces && lit > 0) {
            intersector<triangle_data, instancing> any;
            any.assume_geometry_type(geometry_type::triangle);
            any.force_opacity(forced_opacity::opaque);
            any.accept_any_intersection(true);
            ray shadow(point + normal * 0.002f, toLight, 0, 1);
            if (any.intersect(shadow, scene, 1).type != intersection_type::none) lit = 0;
        }
        color += share * (1 - instance.color.w) * instance.color.xyz * (0.15f + 0.85f * lit);
        share *= instance.color.w;
        if (share.x < 0.01f) break;
        along.origin = point + normal * 0.002f;
        along.direction = along.direction - 2 * dot(along.direction, normal) * normal;
    }
    image.write(float4(sqrt(saturate(color)), 1), at);
}
)metal";

template <class T> id<MTLBuffer> buffer(const std::vector<T> &values) {
    return [device newBufferWithBytes:values.data() length:values.size() * sizeof(T) options:MTLResourceStorageModeShared];
}

double run(void (^record)(id<MTLCommandBuffer>)) {
    id<MTLCommandBuffer> commands = [queue commandBuffer];
    record(commands);
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.error) quit(@"a command buffer fails", commands.error);
    return commands.GPUEndTime - commands.GPUStartTime;
}

double build(id<MTLAccelerationStructure> structure, MTLAccelerationStructureDescriptor *descriptor, id<MTLBuffer> scratch) {
    return run(^(id<MTLCommandBuffer> commands) {
        id<MTLAccelerationStructureCommandEncoder> encoder = [commands accelerationStructureCommandEncoder];
        [encoder buildAccelerationStructure:structure descriptor:descriptor scratchBuffer:scratch scratchBufferOffset:0];
        [encoder endEncoding];
    });
}

struct Built { id<MTLAccelerationStructure> structure; id<MTLBuffer> scratch; };
Built built(MTLAccelerationStructureDescriptor *descriptor) {
    const MTLAccelerationStructureSizes sizes = [device accelerationStructureSizesWithDescriptor:descriptor];
    Built made = {[device newAccelerationStructureWithSize:sizes.accelerationStructureSize],
                  [device newBufferWithLength:sizes.buildScratchBufferSize options:MTLResourceStorageModePrivate]};
    if (!made.structure || !made.scratch) quit(@"no acceleration structure");
    build(made.structure, descriptor, made.scratch);
    return made;
}

// A structure of these triangles, which have their corners as data.
Built builtOf(const std::vector<MTLPackedFloat3> &corners) {
    MTLAccelerationStructureTriangleGeometryDescriptor *geometry = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
    geometry.vertexBuffer = geometry.primitiveDataBuffer = buffer(corners);
    geometry.vertexStride = sizeof corners[0];
    geometry.triangleCount = corners.size() / 3;
    geometry.primitiveDataStride = geometry.primitiveDataElementSize = 3 * sizeof corners[0];
    MTLPrimitiveAccelerationStructureDescriptor *descriptor = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    descriptor.geometryDescriptors = @[geometry];
    return built(descriptor);
}

// An octahedron whose faces are divided into four, five times: 8192 triangles.
std::vector<MTLPackedFloat3> ball() {
    using Face = std::array<simd_float3, 3>;
    std::vector<Face> faces;
    for (float x : {-1.f, 1.f})
        for (float y : {-1.f, 1.f})
            for (float z : {-1.f, 1.f}) faces.push_back({simd_float3{x, 0, 0}, simd_float3{0, y, 0}, simd_float3{0, 0, z}});
    for (int i = 0; i < 5; i++) {
        std::vector<Face> finer;
        for (const auto &[a, b, c] : faces) {
            const simd_float3 ab = simd_normalize(a + b), bc = simd_normalize(b + c), ca = simd_normalize(c + a);
            for (const Face &face : {Face{a, ab, ca}, Face{ab, b, bc}, Face{ca, bc, c}, Face{ab, bc, ca}}) finer.push_back(face);
        }
        faces = std::move(finer);
    }
    std::vector<MTLPackedFloat3> corners;
    for (const Face &face : faces)
        for (simd_float3 corner : face) corners.push_back(MTLPackedFloat3Make(corner.x, corner.y, corner.z));
    return corners;
}

void print(const char *name, std::vector<double> seconds) {
    std::sort(seconds.begin(), seconds.end());
    const auto at = [&](double part) { return seconds[std::min(seconds.size() - 1, size_t(part * double(seconds.size())))] * 1000; };
    printf("%-34s %9.3f ms   %9.3f %9.3f   n %zu\n", name, at(0.5), at(0.05), at(0.95), seconds.size());
}

// A ball of COLUMNS x ROWS squares, whose surface moves: how long it takes to build its structure, fast or well, and to refit it.
void buildMeshes(uint32_t columns, uint32_t rows, int times) {
    std::vector<uint32_t> indices;
    for (uint32_t row = 0; row < rows; row++)
        for (uint32_t column = 0; column < columns; column++) {
            const uint32_t at = row * (columns + 1) + column, below = at + columns + 1;
            indices.insert(indices.end(), {at, at + 1, below, below, at + 1, below + 1});
        }
    id<MTLBuffer> vertices = [device newBufferWithLength:(rows + 1) * (columns + 1) * sizeof(MTLPackedFloat3) options:MTLResourceStorageModeShared];
    const auto move = [&](int time) {
        auto *all = static_cast<MTLPackedFloat3 *>(vertices.contents);
        for (uint32_t row = 0; row <= rows; row++)
            for (uint32_t column = 0; column <= columns; column++) {
                const float down = float(row) / float(rows) * float(M_PI), around = float(column) / float(columns) * float(2 * M_PI),
                            far = 1 + 0.2f * std::sin(5 * down + float(time) * 0.1f) * std::sin(3 * around);
                *all++ = MTLPackedFloat3Make(far * std::sin(down) * std::cos(around), far * std::cos(down), far * std::sin(down) * std::sin(around));
            }
    };
    move(0);
    MTLAccelerationStructureTriangleGeometryDescriptor *geometry = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
    geometry.vertexBuffer = vertices;
    geometry.vertexStride = sizeof(MTLPackedFloat3);
    geometry.indexBuffer = buffer(indices);
    geometry.indexType = MTLIndexTypeUInt32;
    geometry.triangleCount = indices.size() / 3;
    MTLPrimitiveAccelerationStructureDescriptor *descriptor = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    descriptor.geometryDescriptors = @[geometry];
    const struct { const char *name; MTLAccelerationStructureUsage usage; bool refits; } ways[] = {
        {"build", MTLAccelerationStructureUsageNone, false},
        {"fast build", MTLAccelerationStructureUsagePreferFastBuild, false},
        {"refit", MTLAccelerationStructureUsageRefit, true},
    };
    for (const auto &way : ways) {
        descriptor.usage = way.usage;
        const Built made = built(descriptor);
        const NSUInteger least = [device accelerationStructureSizesWithDescriptor:descriptor].refitScratchBufferSize;
        id<MTLBuffer> scratch = way.refits ? [device newBufferWithLength:std::max<NSUInteger>(least, 16) options:MTLResourceStorageModePrivate]
                                           : made.scratch;
        std::vector<double> all;
        for (int i = 0; i < times; i++) @autoreleasepool {
            move(i);
            all.push_back(!way.refits ? build(made.structure, descriptor, scratch) : run(^(id<MTLCommandBuffer> commands) {
                id<MTLAccelerationStructureCommandEncoder> encoder = [commands accelerationStructureCommandEncoder];
                [encoder refitAccelerationStructure:made.structure descriptor:descriptor destination:nil scratchBuffer:scratch scratchBufferOffset:0];
                [encoder endEncoding];
            }));
        }
        print([NSString stringWithFormat:@"%s, %zu triangles", way.name, indices.size() / 3].UTF8String, all);
    }
}

void write(id<MTLTexture> image, NSString *path) {
    std::vector<uint8_t> pixels(width * height * 4);
    [image getBytes:pixels.data() bytesPerRow:width * 4 fromRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0];
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(pixels.data(), width, height, 8, width * 4, space, uint32_t(kCGImageAlphaNoneSkipLast));
    CGImageRef picture = CGBitmapContextCreateImage(context);
    CGImageDestinationRef file = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], CFSTR("public.png"), 1, nullptr);
    if (!file) quit([@"cannot write " stringByAppendingString:path]);
    CGImageDestinationAddImage(file, picture, nullptr);
    if (!CGImageDestinationFinalize(file)) quit([@"cannot write " stringByAppendingString:path]);
}

id<MTLComputePipelineState> pipeline(uint32_t bounces) {
    NSError *error;
    id<MTLLibrary> library = [device newLibraryWithSource:[@"#include <metal_stdlib>\nusing namespace metal;\n" stringByAppendingString:shaders]
                                                  options:nil
                                                    error:&error];
    if (!library) quit(@"the shaders do not compile", error);
    MTLFunctionConstantValues *constants = [MTLFunctionConstantValues new];
    [constants setConstantValue:&bounces type:MTLDataTypeUInt atIndex:0];
    id<MTLFunction> function = [library newFunctionWithName:@"picture" constantValues:constants error:&error];
    id<MTLComputePipelineState> state = function ? [device newComputePipelineStateWithFunction:function error:&error] : nil;
    if (!state) quit(@"no pipeline", error);
    return state;
}

}  // namespace

int main(int argc, char **argv) {
    @autoreleasepool {
        std::map<std::string, NSString *> options;
        for (int i = 1; i + 1 < argc; i += 2) options[argv[i]] = @(argv[i + 1]);
        NSString *problem;
        device = openMetalDevice(options["--driver"], &problem);
        if (!device) quit(problem);
        if (!device.supportsRaytracing) quit(@"the device has no ray tracing");
        queue = [device newCommandQueue];
        const int frames = std::max(options["--frames"].intValue, 0) ?: 120;

        printf("device %s\n%-34s %9s      %9s %9s\n", device.name.UTF8String, "", "median", "5%", "95%");
        for (auto [columns, rows] : {std::pair{32u, 16u}, {64u, 64u}, {256u, 128u}, {1024u, 256u}}) buildMeshes(columns, rows, 40);

        const Built balls = builtOf(ball());
        const float far = 100;
        std::vector<MTLPackedFloat3> square;
        for (auto [x, z] : {std::pair{-far, -far}, {-far, far}, {far, -far}, {far, -far}, {-far, far}, {far, far}})
            square.push_back(MTLPackedFloat3Make(x, 0, z));
        const Built floor = builtOf(square);

        struct Instance { simd_float4 color; };
        std::vector<Instance> looks = {{{0.9f, 0.9f, 0.85f, 0.15f}}};
        for (uint32_t i = 0; i < side * side; i++) {
            const float turn = float(i) * 2.4f;
            looks.push_back(
                {{0.55f + 0.45f * std::sin(turn), 0.55f + 0.45f * std::sin(turn + 2), 0.55f + 0.45f * std::sin(turn + 4), i % 3 ? 0.1f : 0.7f}});
        }
        id<MTLBuffer> colors = buffer(looks);
        id<MTLBuffer> placed = [device newBufferWithLength:looks.size() * sizeof(MTLAccelerationStructureUserIDInstanceDescriptor)
                                                   options:MTLResourceStorageModeShared];
        auto place = [&](float time) {
            auto *all = static_cast<MTLAccelerationStructureUserIDInstanceDescriptor *>(placed.contents);
            for (uint32_t i = 0; i < looks.size(); i++) {
                MTLAccelerationStructureUserIDInstanceDescriptor one = {};
                one.mask = 1, one.accelerationStructureIndex = i ? 0 : 1, one.userID = i;
                const float size = i ? 0.45f + 0.2f * std::sin(float(i)) : 1, x = float((i - 1) % side) - side / 2.f + 0.5f,
                            z = float((i - 1) / side) - side / 2.f + 0.5f;
                const float angle = time + std::hypot(x, z) * 0.3f, c = std::cos(angle) * size, s = std::sin(angle) * size;
                one.transformationMatrix.columns[0] = i ? MTLPackedFloat3Make(c, 0, s) : MTLPackedFloat3Make(1, 0, 0);
                one.transformationMatrix.columns[1] = MTLPackedFloat3Make(0, size, 0);
                one.transformationMatrix.columns[2] = i ? MTLPackedFloat3Make(-s, 0, c) : MTLPackedFloat3Make(0, 0, 1);
                if (i) one.transformationMatrix.columns[3] = MTLPackedFloat3Make(x * 1.5f, size + 0.5f + 0.5f * std::sin(angle * 2), z * 1.5f);
                all[i] = one;
            }
        };
        place(0);
        MTLInstanceAccelerationStructureDescriptor *descriptor = [MTLInstanceAccelerationStructureDescriptor descriptor];
        descriptor.instancedAccelerationStructures = @[balls.structure, floor.structure];
        descriptor.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
        descriptor.instanceDescriptorBuffer = placed;
        descriptor.instanceDescriptorStride = sizeof(MTLAccelerationStructureUserIDInstanceDescriptor);
        descriptor.instanceCount = looks.size();
        const Built scene = built(descriptor);

        MTLTextureDescriptor *format = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:width height:height
                                                                                      mipmapped:NO];
        format.usage = MTLTextureUsageShaderWrite;
        format.storageMode = MTLStorageModeShared;
        id<MTLTexture> image = [device newTextureWithDescriptor:format];
        const simd_float3 from = {0, 9, -19}, ahead = simd_normalize(simd_float3{0, 0, -2} - from),
                          right = simd_normalize(simd_cross(simd_float3{0, 1, 0}, ahead));
        const struct {
            simd_float3 from, right, down, ahead;
        } camera = {from, right * 0.6f, simd_cross(right, ahead) * 0.6f * float(height) / width, ahead};

        printf("%zu instances of %zu triangles\n", looks.size() - 1, ball().size() / 3);
        std::vector<double> builds;
        for (auto [name, bounces] : {std::pair{"camera rays", 0u}, {"picture", 2u}}) {
            id<MTLComputePipelineState> state = pipeline(bounces);
            std::vector<double> times;
            for (int frame = 0; frame < frames; frame++) @autoreleasepool {
                place(float(frame) / 60);
                builds.push_back(build(scene.structure, descriptor, scene.scratch));
                times.push_back(run(^(id<MTLCommandBuffer> commands) {
                    id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
                    [encoder setComputePipelineState:state];
                    [encoder setAccelerationStructure:scene.structure atBufferIndex:0];
                    [encoder useResource:balls.structure usage:MTLResourceUsageRead];
                    [encoder useResource:floor.structure usage:MTLResourceUsageRead];
                    [encoder setBytes:&camera length:sizeof camera atIndex:1];
                    [encoder setBuffer:colors offset:0 atIndex:2];
                    [encoder setTexture:image atIndex:0];
                    [encoder dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                    [encoder endEncoding];
                }));
            }
            print(name, times);
            if (!bounces) {
                std::sort(times.begin(), times.end());
                printf("%-34s %9.1f million a second\n", "", width * height / times[times.size() / 2] / 1e6);
            }
        }
        print("build of the instances", builds);
        if (options["--picture"]) write(image, options["--picture"]);
        return 0;
    }
}
