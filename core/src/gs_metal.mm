// Metal GS renderer (see gs_gpu.h). The kernel is a port of GS::drawPixelT, the
// triangle/sprite pixel loops and the VRAM addressing of gs.cpp; keep them in step.
#include "ps2core/gs_gpu.h"
#include "gs_metal_shader.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <cstring>
#include <vector>

namespace ps2 {

static_assert(sizeof(GpuState) == 47 * 4, "GpuState layout is shared with the shader");
static_assert(sizeof(GpuPrim) % 4 == 0, "GpuPrim layout is shared with the shader");

namespace {



struct RunInfo { int32_t left, top, right, bottom; uint32_t tilesX; uint32_t pad[3]; };

class MetalRenderer : public GpuRenderer {
public:
    ~MetalRenderer() override {
        finish();                                        // completion handlers point at this
        while (inFlight_.load() > 0) std::this_thread::yield();
    }
    bool init(uint32_t* vram, size_t bytes, std::string* why) {
        dev_ = MTLCreateSystemDefaultDevice();
        if (!dev_) { if (why) *why = "no Metal device"; return false; }
        NSError* err = nil;
        MTLCompileOptions* opt = [MTLCompileOptions new];
        if (@available(macOS 15.0, iOS 18.0, *)) opt.mathMode = MTLMathModeSafe;
        else opt.fastMathEnabled = NO;
        id<MTLLibrary> lib = [dev_ newLibraryWithSource:[NSString stringWithUTF8String:kGsShader] options:opt error:&err];
        if (!lib) { if (why) *why = std::string("shader: ") + err.localizedDescription.UTF8String; return false; }
        pipe_ = [dev_ newComputePipelineStateWithFunction:[lib newFunctionWithName:@"drawRun"] error:&err];
        if (!pipe_) { if (why) *why = std::string("pipeline: ") + err.localizedDescription.UTF8String; return false; }
        vram_ = [dev_ newBufferWithBytesNoCopy:vram length:bytes options:MTLResourceStorageModeShared deallocator:nil];
        if (!vram_) { if (why) *why = "VRAM can't be shared with the GPU"; return false; }
        queue_ = [dev_ newCommandQueue];
        return true;
    }

    bool draw(const GpuRun& run) override {
        const bool ok = submit(run);
        finish();
        return ok && !failed_;
    }
    bool submit(const GpuRun& run) override {
        @autoreleasepool { return submitRun(run); }      // called on the GS render thread, which has no pool
    }
    void finish() override {
        @autoreleasepool {
            if (last_) { [last_ waitUntilCompleted]; last_ = nil; }
        }
    }
    bool submitRun(const GpuRun& run) {
        if (!run.nPrims) return true;
        const int w = run.right - run.left, h = run.bottom - run.top;
        if (w <= 0 || h <= 0) return true;
        // Bin the primitives into 32x32 tiles, keeping their order.
        const uint32_t tilesX = static_cast<uint32_t>((w + 31) / 32), tilesY = static_cast<uint32_t>((h + 31) / 32);
        counts_.assign(tilesX * tilesY + 1, 0);
        for (uint32_t i = 0; i < run.nPrims; ++i) {
            const GpuPrim& p = run.prims[i];
            const int tx0 = std::max(0, (p.x0 - run.left) / 32), tx1 = std::min<int>(tilesX - 1, (p.x1 - 1 - run.left) / 32);
            const int ty0 = std::max(0, (p.y0 - run.top) / 32), ty1 = std::min<int>(tilesY - 1, (p.y1 - 1 - run.top) / 32);
            for (int ty = ty0; ty <= ty1; ++ty) for (int tx = tx0; tx <= tx1; ++tx) ++counts_[ty * tilesX + tx + 1];
        }
        for (size_t t = 1; t < counts_.size(); ++t) counts_[t] += counts_[t - 1];
        const uint32_t total = counts_.back();
        fill_.assign(counts_.begin(), counts_.end() - 1);
        list_.resize(std::max<uint32_t>(1, total));
        for (uint32_t i = 0; i < run.nPrims; ++i) {
            const GpuPrim& p = run.prims[i];
            const int tx0 = std::max(0, (p.x0 - run.left) / 32), tx1 = std::min<int>(tilesX - 1, (p.x1 - 1 - run.left) / 32);
            const int ty0 = std::max(0, (p.y0 - run.top) / 32), ty1 = std::min<int>(tilesY - 1, (p.y1 - 1 - run.top) / 32);
            for (int ty = ty0; ty <= ty1; ++ty) for (int tx = tx0; tx <= tx1; ++tx) list_[fill_[ty * tilesX + tx]++] = i;
        }
        RunInfo info{run.left, run.top, run.right, run.bottom, tilesX, {0, 0, 0}};
        // Each queued run gets buffers of its own (the GPU may still read the last ones);
        // Metal frees them when the run's command buffer is done.
        auto make = [&](const void* data, size_t bytes) -> id<MTLBuffer> {
            const size_t len = std::max<size_t>(bytes, 16);
            if (data && bytes) return [dev_ newBufferWithBytes:data length:len options:MTLResourceStorageModeShared];
            return [dev_ newBufferWithLength:len options:MTLResourceStorageModeShared];
        };
        id<MTLBuffer> states = make(run.states, run.nStates * sizeof(GpuState));
        id<MTLBuffer> prims = make(run.prims, run.nPrims * sizeof(GpuPrim));
        id<MTLBuffer> pals = make(run.pals, std::max<uint32_t>(1, run.nPals) * 256 * 4);
        id<MTLBuffer> tileStart = make(counts_.data(), counts_.size() * 4);
        id<MTLBuffer> tileList = make(list_.data(), list_.size() * 4);
        id<MTLBuffer> texels = make(run.texels, static_cast<size_t>(run.nTexels) * 4);
        if (!states || !prims || !pals || !tileStart || !tileList || !texels) return false;
        // Keep the amount queued bounded (memory): past a few runs, wait for the oldest.
        if (inFlight_.load() >= 8 && last_) [last_ waitUntilCompleted];
        id<MTLCommandBuffer> cb = [queue_ commandBuffer];
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e setComputePipelineState:pipe_];
        [e setBuffer:vram_ offset:0 atIndex:0];
        [e setBuffer:vram_ offset:0 atIndex:1];
        [e setBytes:&info length:sizeof info atIndex:2];
        [e setBuffer:states offset:0 atIndex:3];
        [e setBuffer:prims offset:0 atIndex:4];
        [e setBuffer:pals offset:0 atIndex:5];
        [e setBuffer:tileStart offset:0 atIndex:6];
        [e setBuffer:tileList offset:0 atIndex:7];
        [e setBuffer:texels offset:0 atIndex:8];
        [e dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(w), static_cast<NSUInteger>(h), 1)
            threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [e endEncoding];
        inFlight_.fetch_add(1);
        std::atomic<int>* inFlight = &inFlight_;
        std::atomic<bool>* failed = &failed_;
        [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
            if (done.status != MTLCommandBufferStatusCompleted) failed->store(true);
            inFlight->fetch_sub(1);
        }];
        [cb commit];
        last_ = cb;                                      // a queue runs its command buffers in order
        return true;
    }
    const char* name() const override { return name_.c_str(); }
    std::string name_;

private:
    id<MTLDevice> dev_ = nil;
    id<MTLComputePipelineState> pipe_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLBuffer> vram_ = nil;
    id<MTLCommandBuffer> last_ = nil;                    // the newest queued run
    std::atomic<int> inFlight_{0};
    std::atomic<bool> failed_{false};
    std::vector<uint32_t> counts_, fill_, list_;
};

} // namespace

std::unique_ptr<GpuRenderer> GpuRenderer::create(uint32_t* vram, size_t bytes, std::string* why) {
    @autoreleasepool {
        auto r = std::make_unique<MetalRenderer>();
        if (!r->init(vram, bytes, why)) return nullptr;
        r->name_ = "Metal";
        return r;
    }
}

} // namespace ps2
