// Checks that Metal works on the build machine: makes a device, runs a tiny compute
// kernel and reads the result back. Used to decide whether a GPU renderer can be
// tested automatically on CI.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <cstdio>

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { std::printf("metal: no device\n"); return 1; }
        std::printf("metal: device %s\n", dev.name.UTF8String);
        NSString* src = @"#include <metal_stdlib>\nusing namespace metal;\n"
                         "kernel void k(device uint* o [[buffer(0)]], uint i [[thread_position_in_grid]]) { o[i] = i * 3 + 1; }";
        NSError* err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
        if (!lib) { std::printf("metal: compile failed %s\n", err.localizedDescription.UTF8String); return 1; }
        id<MTLComputePipelineState> ps = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"k"] error:&err];
        id<MTLBuffer> buf = [dev newBufferWithLength:64 * 4 options:MTLResourceStorageModeShared];
        id<MTLCommandQueue> q = [dev newCommandQueue];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e setComputePipelineState:ps];
        [e setBuffer:buf offset:0 atIndex:0];
        [e dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [e endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        const uint32_t* o = static_cast<const uint32_t*>(buf.contents);
        std::printf("metal: compute %s (o[10]=%u)\n", o[10] == 31 ? "works" : "WRONG", o[10]);
    }
    return 0;
}
