// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual wrappers. Real descriptor copies, opaque resource tokens, no GPU submission.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <initializer_list>

enum Kind { Render, RenderOptions, Compute, ComputeOptions, Descriptor, Short, Tile, Count };
struct Run {
    Kind kind = Render;
    bool fail = false, nested = false, noHandler = false;
    MTLPipelineOption options = MTLPipelineOptionNone;
    dispatch_group_t live = dispatch_group_create();
    dispatch_semaphore_t entered = dispatch_semaphore_create(0), allow = dispatch_semaphore_create(0);
    std::atomic<int> calls{0}, callbacks{0};
    __weak id function, fragment, library, linked, privateFunction, preload, archive;
};
static thread_local bool submitting;
static std::atomic<int> active;
// Time limits are harness deadlock bounds. Only gates and counters decide ordering.
static dispatch_time_t bound() { return dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC); }

@interface Witness : NSObject
@property(nonatomic, strong) dispatch_group_t group;
@property(nonatomic, strong) Witness *origin;
@property(nonatomic) MTLFunctionType functionType;
@property(nonatomic, copy) NSString *name;
- (instancetype)initWithRun:(Run *)run;
@end
@implementation Witness
- (instancetype)initWithRun:(Run *)run {
    if ((self = [super init])) {
        _group = run->live;
        dispatch_group_enter(_group);
    }
    return self;
}
- (MTLPatchType)patchType { return MTLPatchTypeNone; }
- (NSInteger)patchControlPointCount { return -1; }
- (void)dealloc { dispatch_group_leave(_group); }
@end
static Witness *token(Run *r) { return [[Witness alloc] initWithRun:r]; }

static Witness *functionToken(Run *r, MTLFunctionType type, NSString *name) {
    Witness *f = token(r);
    f.origin = token(r);
    f.functionType = type;
    f.name = name;
    return f;
}

static id input(Run *r) {
    const bool vertex = r->kind == Render || r->kind == RenderOptions;
    Witness *function = functionToken(r, vertex ? MTLFunctionTypeVertex : MTLFunctionTypeKernel,
                                    vertex ? @"v" : (r->kind == Tile ? @"tile" : @"k"));
    r->library = function.origin;
    r->function = function;
    if (r->kind == Compute || r->kind == ComputeOptions) return function;
    MTLLinkedFunctions *linked = [MTLLinkedFunctions new];
    linked.functions = @[(id)functionToken(r, MTLFunctionTypeVisible, @"linked")];
    r->linked = linked.functions.firstObject;
    linked.privateFunctions = @[(id)functionToken(r, MTLFunctionTypeVisible, @"privateLinked")];
    r->privateFunction = linked.privateFunctions.firstObject;
    NSArray *libraries = @[token(r)], *archives = @[token(r)];
    r->preload = libraries.firstObject;
    r->archive = archives.firstObject;
    if (r->kind == Render || r->kind == RenderOptions) {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.label = @"before";
        d.vertexFunction = (id)function;
        d.fragmentFunction = (id)functionToken(r, MTLFunctionTypeFragment, @"f");
        r->fragment = d.fragmentFunction;
        d.vertexDescriptor = [MTLVertexDescriptor vertexDescriptor];
        d.vertexDescriptor.attributes[0].format = MTLVertexFormatFloat;
        d.vertexDescriptor.layouts[0].stride = 4;
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        d.fragmentLinkedFunctions = linked;
        d.vertexPreloadedLibraries = libraries;
        d.binaryArchives = archives;
        return d;
    }
    if (r->kind == Tile) {
        MTLTileRenderPipelineDescriptor *d = [MTLTileRenderPipelineDescriptor new];
        d.tileFunction = (id)function;
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        d.tileBuffers[0].mutability = MTLMutabilityImmutable;
        d.linkedFunctions = linked;
        d.preloadedLibraries = libraries;
        d.binaryArchives = archives;
        return d;
    }
    MTLComputePipelineDescriptor *d = [MTLComputePipelineDescriptor new];
    d.computeFunction = (id)function;
    d.stageInputDescriptor = [MTLStageInputOutputDescriptor stageInputOutputDescriptor];
    d.stageInputDescriptor.attributes[0].format = MTLAttributeFormatFloat;
    d.stageInputDescriptor.layouts[0].stride = 4;
    d.buffers[0].mutability = MTLMutabilityImmutable;
    d.linkedFunctions = linked;
    d.preloadedLibraries = libraries;
    d.binaryArchives = archives;
    return d;
}

// Mutate through the original getters after return, while the receiver is blocked.
static void descriptor(Run *r, id item, bool mutate) {
    if (r->kind == Compute || r->kind == ComputeOptions) {
        assert(item == r->function && r->library);
        return;
    }
    MTLLinkedFunctions *linked;
    NSArray *libraries, *archives;
    id function;
    if (r->kind == Render || r->kind == RenderOptions) {
        MTLRenderPipelineDescriptor *d = item;
        linked = d.fragmentLinkedFunctions;
        if (mutate) {
            d.label = @"after";
            d.vertexDescriptor.layouts[0].stride = 8;
            d.vertexDescriptor.attributes[0].format = MTLVertexFormatFloat2;
            d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            id v = d.vertexFunction, f = d.fragmentFunction;
            d.vertexFunction = (id)functionToken(r, MTLFunctionTypeVertex, @"v2");
            d.fragmentFunction = (id)functionToken(r, MTLFunctionTypeFragment, @"f2");
            assert(d.vertexFunction && d.vertexFunction != v);
            assert(d.fragmentFunction && d.fragmentFunction != f);
            d.vertexPreloadedLibraries = @[(id)token(r)];
            d.binaryArchives = @[(id)token(r)];
        }
        assert(mutate || ([d.label isEqual:@"before"] && d.vertexDescriptor.attributes[0].format == MTLVertexFormatFloat &&
                          d.vertexDescriptor.layouts[0].stride == 4 && d.colorAttachments[0].pixelFormat == MTLPixelFormatRGBA8Unorm));
        assert(mutate || (r->fragment && r->fragment == d.fragmentFunction));
        function = d.vertexFunction;
        libraries = d.vertexPreloadedLibraries;
        archives = d.binaryArchives;
    } else if (r->kind == Tile) {
        MTLTileRenderPipelineDescriptor *d = item;
        linked = d.linkedFunctions;
        if (mutate) {
            d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            d.tileBuffers[0].mutability = MTLMutabilityMutable;
            id tile = d.tileFunction;
            d.tileFunction = (id)functionToken(r, MTLFunctionTypeKernel, @"tile2");
            assert(d.tileFunction && d.tileFunction != tile);
            d.preloadedLibraries = @[(id)token(r)];
            d.binaryArchives = @[(id)token(r)];
        }
        assert(mutate || (d.tileBuffers[0].mutability == MTLMutabilityImmutable &&
                          d.colorAttachments[0].pixelFormat == MTLPixelFormatRGBA8Unorm));
        function = d.tileFunction;
        libraries = d.preloadedLibraries;
        archives = d.binaryArchives;
    } else {
        MTLComputePipelineDescriptor *d = item;
        linked = d.linkedFunctions;
        if (mutate) {
            d.stageInputDescriptor.layouts[0].stride = 8;
            d.stageInputDescriptor.attributes[0].format = MTLAttributeFormatFloat2;
            d.buffers[0].mutability = MTLMutabilityMutable;
            id kernel = d.computeFunction;
            d.computeFunction = (id)functionToken(r, MTLFunctionTypeKernel, @"k2");
            assert(d.computeFunction && d.computeFunction != kernel);
            d.preloadedLibraries = @[(id)token(r)];
            d.binaryArchives = @[(id)token(r)];
        }
        assert(mutate || (d.buffers[0].mutability == MTLMutabilityImmutable &&
                          d.stageInputDescriptor.attributes[0].format == MTLAttributeFormatFloat &&
                          d.stageInputDescriptor.layouts[0].stride == 4));
        function = d.computeFunction;
        libraries = d.preloadedLibraries;
        archives = d.binaryArchives;
    }
    if (mutate) {
        linked.functions = @[(id)functionToken(r, MTLFunctionTypeVisible, @"linked2")];
        linked.privateFunctions = @[(id)functionToken(r, MTLFunctionTypeVisible, @"privateLinked2")];
        return;
    }
    assert(function && function == r->function && r->library);
    assert(r->linked && linked.functions.firstObject == r->linked);
    assert(r->privateFunction && linked.privateFunctions.firstObject == r->privateFunction);
    assert(r->preload && libraries.firstObject == r->preload);
    assert(r->archive && archives.firstObject == r->archive);
}

static id make(Run *r, Kind k, id arg, MTLPipelineOption options, bool slot, NSError **error) {
    assert(!submitting && r->kind == k && r->options == options && ++r->calls == 1);
    assert(slot == (k == RenderOptions || k == ComputeOptions || k == Descriptor || k == Tile));
    assert(++active == 1);
    dispatch_semaphore_signal(r->entered);
    assert(!dispatch_semaphore_wait(r->allow, bound()));
    descriptor(r, arg, false);
    --active;
    *error = r->fail ? [NSError errorWithDomain:@"fixture" code:7 userInfo:@{@"witness":token(r)}] : nil;
    return r->fail ? nil : token(r);
}

@interface Receiver : Witness {
@public Run *run;
}
@end
@implementation Receiver
#include "pipeline_async.inc"
- (id)newRenderPipelineStateWithDescriptor:(id)d error:(NSError **)e {
    return make(run, Render, d, 0, false, e);
}
- (id)newComputePipelineStateWithFunction:(id)f error:(NSError **)e {
    return make(run, Compute, f, 0, false, e);
}
- (id)newRenderPipelineStateWithDescriptor:(id)d options:(MTLPipelineOption)o reflection:(id *)p error:(NSError **)e {
    id result = make(run, RenderOptions, d, o, p != nullptr, e);
    if (p) *p = result && o ? token(run) : nil;
    return result;
}
- (id)newComputePipelineStateWithFunction:(id)f options:(MTLPipelineOption)o reflection:(id *)p error:(NSError **)e {
    id result = make(run, ComputeOptions, f, o, p != nullptr, e);
    if (p) *p = result && o ? token(run) : nil;
    return result;
}
- (id)newComputePipelineStateWithDescriptor:(id)d options:(MTLPipelineOption)o reflection:(id *)p error:(NSError **)e {
    id result = make(run, p ? Descriptor : Short, d, o, p != nullptr, e);
    if (p) *p = result && o ? token(run) : nil;
    return result;
}
- (id)newRenderPipelineStateWithTileDescriptor:(id)d options:(MTLPipelineOption)o reflection:(id *)p error:(NSError **)e {
    id result = make(run, Tile, d, o, p != nullptr, e);
    if (p) *p = result && o ? token(run) : nil;
    return result;
}
@end

static void submit(Run *);
static void finish(Run *);
static void receive(Run *r, Witness *capture, id state, id reflection, NSError *error) {
    assert(!submitting && capture.group == r->live && ++r->callbacks == 1);
    assert(r->fail ? (!state && error.code == 7 && error.userInfo[@"witness"]) : (state && !error));
    assert(!!reflection == (!r->fail && r->options != 0));
    if (r->nested) {
        Run child;
        child.kind = Compute;
        child.fail = true;
        submit(&child);
        finish(&child);
    }
}
static void submit(Run *r) {
    @autoreleasepool {
        Receiver *device = [[Receiver alloc] initWithRun:r];
        device->run = r;
        id d = input(r);
        Witness *capture = token(r);
        void (^plain)(id, NSError *) = ^(id s, NSError *e){ receive(r, capture, s, nil, e); };
        void (^full)(id, id, NSError *) = ^(id s, id p, NSError *e){ receive(r, capture, s, p, e); };
        submitting = true;
        switch (r->kind) {
        case Render: [device newRenderPipelineStateWithDescriptor:d completionHandler:plain]; break;
        case RenderOptions: [device newRenderPipelineStateWithDescriptor:d options:r->options completionHandler:full]; break;
        case Compute: [device newComputePipelineStateWithFunction:d completionHandler:plain]; break;
        case ComputeOptions: [device newComputePipelineStateWithFunction:d options:r->options completionHandler:full]; break;
        case Descriptor: [device newComputePipelineStateWithDescriptor:d options:r->options completionHandler:full]; break;
        case Short:
            if (r->noHandler) [device newComputePipelineStateWithDescriptor:d completionHandler:nil];
            else [device newComputePipelineStateWithDescriptor:d completionHandler:plain];
            break;
        case Tile: [device newRenderPipelineStateWithTileDescriptor:d options:r->options completionHandler:full]; break;
        case Count: abort();
        }
        submitting = false;
        descriptor(r, d, true);
    }
}
static void finish(Run *r) {
    assert(!dispatch_semaphore_wait(r->entered, bound()));
    assert(!r->callbacks);
    dispatch_semaphore_signal(r->allow);
    assert(!dispatch_group_wait(r->live, bound()));
    assert(r->calls == 1 && r->callbacks == !r->noHandler);
    assert(!r->library && !r->function && !r->fragment && !r->archive && !r->linked && !r->privateFunction && !r->preload);
}
int main(int argc, char **) {
    @autoreleasepool {
        if (argc > 1) {
            // Exit with one job in the gated selector and another queued. No shutdown drain.
            Run *pending = new Run[2];
            submit(&pending[0]);
            assert(!dispatch_semaphore_wait(pending[0].entered, bound()));
            submit(&pending[1]);
            std::exit(0);
        }
        for (bool fail : {false, true}) {
            Run batch[Count];
            for (int i = 0; i < Count; ++i) {
                Run &r = batch[i];
                r.kind = Kind(i);
                r.fail = fail;
                if (i == RenderOptions || i == ComputeOptions || i == Descriptor || i == Tile)
                    r.options = MTLPipelineOptionBindingInfo | MTLPipelineOptionFailOnBinaryArchiveMiss;
                submit(&r);
            }
            for (auto &r : batch) finish(&r);
        }
        Run noHandler, nested;
        noHandler.kind = Short;
        noHandler.noHandler = true;
        submit(&noHandler);
        finish(&noHandler);
        nested.kind = Descriptor;
        nested.nested = true;
        submit(&nested);
        finish(&nested);
    }
}
