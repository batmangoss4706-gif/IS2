// Metal GS renderer (see gs_gpu.h). The kernel is a port of GS::drawPixelT, the
// triangle/sprite pixel loops and the VRAM addressing of gs.cpp; keep them in step.
#include "ps2core/gs_gpu.h"
#include "gs_metal_shader.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <cstring>
#include <deque>
#include <cstring>
#include <vector>

namespace ps2 {

static_assert(sizeof(GpuState) == 47 * 4, "GpuState layout is shared with the shader");
static_assert(sizeof(GpuPrim) % 4 == 0, "GpuPrim layout is shared with the shader");

namespace {



struct RunInfo { int32_t left, top, right, bottom; uint32_t tilesX; uint32_t pad[3]; };

class MetalRenderer : public GpuRenderer {
public:
    ~MetalRenderer() override { finish(~0ull); }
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
        finish(~0ull);
        return ok && !failed_;
    }
    bool submit(const GpuRun& run) override {
        @autoreleasepool { return submitRun(run); }      // called on the GS render thread, which has no pool
    }
    uint64_t lastSeq() const override { return seq_; }
    bool finish(uint64_t seq) override {
        @autoreleasepool {
            if (open_ && (seq == ~0ull || openFirst_ <= seq)) commitOpen();
            bool waited = false;
            while (!flights_.empty() && flights_.front().first <= seq) {
                Flight& f = flights_.front();
                if (f.cb.status < MTLCommandBufferStatusCompleted) { [f.cb waitUntilCompleted]; waited = true; }
                retire();
            }
            return waited;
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
        // The run's data goes into memory chunks owned by the command buffer being filled;
        // they are reused once it is done.
        Slice states, prims, pals, tileStart, tileList, texels;
        if (!put(states, run.states, run.nStates * sizeof(GpuState)) || !put(prims, run.prims, run.nPrims * sizeof(GpuPrim)) ||
            !put(pals, run.pals, std::max<uint32_t>(1, run.nPals) * 256 * 4) || !put(tileStart, counts_.data(), counts_.size() * 4) ||
            !put(tileList, list_.data(), list_.size() * 4) || !put(texels, run.texels, static_cast<size_t>(run.nTexels) * 4)) return false;
        if (!open_) {
            open_ = [queue_ commandBuffer];
            enc_ = [open_ computeCommandEncoder];            // serial: each dispatch sees the ones before it
            if (!open_ || !enc_) { open_ = nil; enc_ = nil; return false; }
            [enc_ setComputePipelineState:pipe_];
            [enc_ setBuffer:vram_ offset:0 atIndex:0];
            [enc_ setBuffer:vram_ offset:0 atIndex:1];
            openFirst_ = seq_ + 1; openRuns_ = 0;
        }
        [enc_ setBytes:&info length:sizeof info atIndex:2];
        [enc_ setBuffer:states.buf offset:states.off atIndex:3];
        [enc_ setBuffer:prims.buf offset:prims.off atIndex:4];
        [enc_ setBuffer:pals.buf offset:pals.off atIndex:5];
        [enc_ setBuffer:tileStart.buf offset:tileStart.off atIndex:6];
        [enc_ setBuffer:tileList.buf offset:tileList.off atIndex:7];
        [enc_ setBuffer:texels.buf offset:texels.off atIndex:8];
        [enc_ dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(w), static_cast<NSUInteger>(h), 1)
            threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        ++seq_; ++openRuns_;
        while (!flights_.empty() && flights_.front().cb.status >= MTLCommandBufferStatusCompleted) retire();
        // Send it when the GPU has nothing to do, or enough has piled up.
        if (flights_.empty() || openRuns_ >= 32 || openBytes_ > (24u << 20)) commitOpen();
        // Keep the memory queued bounded.
        while (flights_.size() > 6) { [flights_.front().cb waitUntilCompleted]; retire(); }
        return true;
    }
    const char* name() const override { return name_.c_str(); }
    std::string name_;

private:
    id<MTLDevice> dev_ = nil;
    id<MTLComputePipelineState> pipe_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLBuffer> vram_ = nil;
    static constexpr size_t kChunk = 4u << 20;
    struct Slice { id<MTLBuffer> buf = nil; size_t off = 0; };
    struct Flight { id<MTLCommandBuffer> cb = nil; uint64_t first = 0; std::vector<id<MTLBuffer>> chunks; };   // first: its first run
    std::deque<Flight> flights_;                         // committed, oldest first
    std::vector<id<MTLBuffer>> free_, openChunks_;       // spare chunks; those of the open command buffer
    size_t chunkUsed_ = 0, openBytes_ = 0;
    id<MTLCommandBuffer> open_ = nil;                    // being filled, not sent yet
    id<MTLComputeCommandEncoder> enc_ = nil;
    uint64_t seq_ = 0, openFirst_ = 0;
    int openRuns_ = 0;
    bool failed_ = false;

    bool put(Slice& s, const void* data, size_t bytes) {
        const size_t len = (std::max<size_t>(bytes, 16) + 255) & ~size_t(255);
        if (openChunks_.empty() || chunkUsed_ + len > openChunks_.back().length) {
            id<MTLBuffer> c = nil;
            if (len <= kChunk && !free_.empty()) { c = free_.back(); free_.pop_back(); }
            else c = [dev_ newBufferWithLength:std::max(kChunk, len) options:MTLResourceStorageModeShared];
            if (!c) return false;
            openChunks_.push_back(c); chunkUsed_ = 0;
        }
        s.buf = openChunks_.back(); s.off = chunkUsed_;
        if (data && bytes) std::memcpy(static_cast<uint8_t*>(s.buf.contents) + s.off, data, bytes);
        chunkUsed_ += len; openBytes_ += len;
        return true;
    }
    void commitOpen() {
        if (!open_) return;
        [enc_ endEncoding];
        [open_ commit];
        Flight f; f.cb = open_; f.first = openFirst_; f.chunks.swap(openChunks_);
        flights_.push_back(std::move(f));
        open_ = nil; enc_ = nil; chunkUsed_ = openBytes_ = 0; openRuns_ = 0;
    }
    void retire() {                                      // the oldest one is done
        Flight& f = flights_.front();
        if (f.cb.status != MTLCommandBufferStatusCompleted) failed_ = true;
        for (id<MTLBuffer> c : f.chunks) if (c.length == kChunk && free_.size() < 12) free_.push_back(c);
        flights_.pop_front();
    }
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
