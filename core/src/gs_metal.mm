// Metal GS renderer (see gs_gpu.h). The kernel is a port of GS::drawPixelT, the
// triangle/sprite pixel loops and the VRAM addressing of gs.cpp; keep them in step.
#include "ps2core/gs_gpu.h"
#include "gs_metal_shader.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace ps2 {

static_assert(sizeof(GpuState) == 28 * 4, "GpuState layout is shared with the shader");
static_assert(sizeof(GpuPrim) == 52 * 4, "GpuPrim layout is shared with the shader");

namespace {



struct RunInfo { int32_t left, top; uint32_t tilesX, tilesY; };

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
        lib_ = lib;
        id<MTLFunction> full = kernelFor(kGsAllFeatures, &err);
        if (!full) { if (why) *why = std::string("kernel: ") + err.localizedDescription.UTF8String; return false; }
        pipe_ = [dev_ newComputePipelineStateWithFunction:full error:&err];
        if (!pipe_) { if (why) *why = std::string("pipeline: ") + err.localizedDescription.UTF8String; return false; }
        copyPipe_ = [dev_ newComputePipelineStateWithFunction:[lib newFunctionWithName:@"copyPages"] error:&err];
        if (!copyPipe_) { if (why) *why = std::string("pipeline: ") + err.localizedDescription.UTF8String; return false; }
        // The kernel is written for 8x8 groups; every Apple GPU since the A11 allows them.
        if (pipe_.maxTotalThreadsPerThreadgroup < 64) { if (why) *why = "threadgroups too small"; return false; }
        snap_ = [dev_ newBufferWithLength:bytes options:MTLResourceStorageModePrivate];
        blockPipe_ = [dev_ newComputePipelineStateWithFunction:[lib newFunctionWithName:@"copyBlocks"] error:&err];
        if (!snap_) { if (why) *why = "no memory for the VRAM copy"; return false; }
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
        if (run.right <= run.left || run.bottom <= run.top) return true;
        // Bin the primitives into 32x32 tiles, keeping their order. The grid starts on a
        // multiple of 8, so an 8x8 threadgroup never shares a VRAM word with another.
        const int left = run.left & ~7, top = run.top & ~7;
        const int w = run.right - left, h = run.bottom - top;
        const uint32_t tilesX = static_cast<uint32_t>((w + 31) / 32), tilesY = static_cast<uint32_t>((h + 31) / 32);
        counts_.assign(tilesX * tilesY + 1, 0);
        for (uint32_t i = 0; i < run.nPrims; ++i) {
            const GpuPrim& p = run.prims[i];
            const int tx0 = std::max(0, (p.x0 - left) / 32), tx1 = std::min<int>(tilesX - 1, (p.x1 - 1 - left) / 32);
            const int ty0 = std::max(0, (p.y0 - top) / 32), ty1 = std::min<int>(tilesY - 1, (p.y1 - 1 - top) / 32);
            for (int ty = ty0; ty <= ty1; ++ty) for (int tx = tx0; tx <= tx1; ++tx) ++counts_[ty * tilesX + tx + 1];
        }
        for (size_t t = 1; t < counts_.size(); ++t) counts_[t] += counts_[t - 1];
        const uint32_t total = counts_.back();
        fill_.assign(counts_.begin(), counts_.end() - 1);
        list_.resize(std::max<uint32_t>(1, total));
        for (uint32_t i = 0; i < run.nPrims; ++i) {
            const GpuPrim& p = run.prims[i];
            const int tx0 = std::max(0, (p.x0 - left) / 32), tx1 = std::min<int>(tilesX - 1, (p.x1 - 1 - left) / 32);
            const int ty0 = std::max(0, (p.y0 - top) / 32), ty1 = std::min<int>(tilesY - 1, (p.y1 - 1 - top) / 32);
            for (int ty = ty0; ty <= ty1; ++ty) for (int tx = tx0; tx <= tx1; ++tx) list_[fill_[ty * tilesX + tx]++] = i;
        }
        RunInfo info{left, top, tilesX, tilesY};
        // The run's data goes into memory chunks owned by the command buffer being filled;
        // they are reused once it is done.
        Slice states, prims, pals, tileStart, tileList, texels;
        if (!put(states, run.states, run.nStates * sizeof(GpuState)) || !put(prims, run.prims, run.nPrims * sizeof(GpuPrim)) ||
            !put(pals, run.pals, std::max<uint32_t>(1, run.nPals) * 256 * 4) || !put(tileStart, counts_.data(), counts_.size() * 4) ||
            !put(tileList, list_.data(), list_.size() * 4) || !put(texels, run.texels, static_cast<size_t>(run.nTexels) * 4)) return false;
        if (!openEncoder()) return false;
        if (run.nSnap) {                                     // copy what the run samples and draws over
            uint32_t pages[512];
            const uint32_t n = std::min<uint32_t>(run.nSnap, 512);
            for (uint32_t k = 0; k < n; ++k) pages[k] = run.snapPages[k];
            [enc_ setComputePipelineState:copyPipe_];
            [enc_ setBuffer:snap_ offset:0 atIndex:1];       // buffer 0 is VRAM already
            [enc_ setBytes:pages length:n * 4 atIndex:2];
            [enc_ dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(n) * 512, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            [enc_ setBuffer:vram_ offset:0 atIndex:1];
        }
        [enc_ setComputePipelineState:pipeFor(gpuFeatures(run))];
        [enc_ setBytes:&info length:sizeof info atIndex:2];
        [enc_ setBuffer:states.buf offset:states.off atIndex:3];
        [enc_ setBuffer:prims.buf offset:prims.off atIndex:4];
        [enc_ setBuffer:pals.buf offset:pals.off atIndex:5];
        [enc_ setBuffer:tileStart.buf offset:tileStart.off atIndex:6];
        [enc_ setBuffer:tileList.buf offset:tileList.off atIndex:7];
        [enc_ setBuffer:texels.buf offset:texels.off atIndex:8];
        [enc_ dispatchThreadgroups:MTLSizeMake(static_cast<NSUInteger>((w + 7) / 8), static_cast<NSUInteger>((h + 7) / 8), 1)
             threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        queued();
        return true;
    }
    bool submitBlocks(const uint16_t* blocks, uint32_t n, const uint32_t* image) override {
        if (!blockPipe_ || !n) return false;
        @autoreleasepool {
            Slice data, list;
            if (!put(data, nullptr, n * 256ull) || !put(list, nullptr, n * 4ull) || !openEncoder()) return false;
            uint32_t* to = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data.buf.contents) + data.off);
            uint32_t* at = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(list.buf.contents) + list.off);
            for (uint32_t k = 0; k < n; ++k) { std::memcpy(to + k * 64ull, image + blocks[k] * 64ull, 256); at[k] = blocks[k]; }
            [enc_ setComputePipelineState:blockPipe_];
            [enc_ setBuffer:data.buf offset:data.off atIndex:0];
            [enc_ setBuffer:list.buf offset:list.off atIndex:2];
            [enc_ dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(n) * 16, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            [enc_ setBuffer:vram_ offset:0 atIndex:0];       // as the drawing kernel expects it
            queued();
        }
        return true;
    }
    double busySeconds() const override { return busy_; }
    int kernels() const override { int n = 1; for (const auto& p : pipes_) if (p.second) ++n; return n; }
    const char* name() const override { return name_.c_str(); }
    std::string name_;

private:
    bool openEncoder() {
        if (open_) return true;
        open_ = [queue_ commandBuffer];
        enc_ = [open_ computeCommandEncoder];                // serial: each dispatch sees the ones before it
        if (!open_ || !enc_) { open_ = nil; enc_ = nil; return false; }
        [enc_ setBuffer:vram_ offset:0 atIndex:0];
        [enc_ setBuffer:vram_ offset:0 atIndex:1];
        [enc_ setBuffer:snap_ offset:0 atIndex:9];
        [enc_ setThreadgroupMemoryLength:16 atIndex:0];      // one bit for each of 128 primitives
        openFirst_ = seq_ + 1; openRuns_ = 0;
        return true;
    }
    void queued() {                                          // one more run in the open command buffer
        ++seq_; ++openRuns_;
        while (!flights_.empty() && flights_.front().cb.status >= MTLCommandBufferStatusCompleted) retire();
        // Send it when the GPU has nothing to do, or enough has piled up.
        if (flights_.empty() || openRuns_ >= 32 || openBytes_ > (24u << 20)) commitOpen();
        // Keep the memory queued bounded.
        while (flights_.size() > 6) { [flights_.front().cb waitUntilCompleted]; retire(); }
    }
    // The kernel with only the parts a run needs. It is compiled in the background; until it
    // is there (and if it can't be made) the full one draws.
    id<MTLFunction> kernelFor(uint32_t features, NSError** err) {
        MTLFunctionConstantValues* c = [MTLFunctionConstantValues new];
        [c setConstantValue:&features type:MTLDataTypeUInt atIndex:0];
        return [lib_ newFunctionWithName:@"drawRun" constantValues:c error:err];
    }
    struct Variants { std::mutex m; int building = 0; std::unordered_map<uint32_t, id<MTLComputePipelineState>> ready; };
    id<MTLComputePipelineState> pipeFor(uint32_t features) {
        const auto it = pipes_.find(features);
        if (it != pipes_.end() && it->second) return it->second;
        if (it != pipes_.end()) {                        // asked for: has it arrived?
            std::lock_guard<std::mutex> lk(variants_->m);
            const auto r = variants_->ready.find(features);
            if (r == variants_->ready.end()) return pipe_;
            return it->second = r->second;
        }
        if (pipes_.size() >= 48) return pipe_;
        std::shared_ptr<Variants> v = variants_;         // outlives this object if need be
        {
            // A new scene needs several at once: one at a time, so that the compiler doesn't
            // take the cores the game needs. The others are asked for again by later runs.
            std::lock_guard<std::mutex> lk(v->m);
            if (v->building > 0) return pipe_;
            ++v->building;
        }
        id<MTLComputePipelineState> full = pipe_;
        id<MTLDevice> dev = dev_;
        pipes_[features] = nil;
        void (^done)(id<MTLComputePipelineState>) = ^(id<MTLComputePipelineState> p) {
            std::lock_guard<std::mutex> lk(v->m);
            --v->building;
            v->ready[features] = p && p.maxTotalThreadsPerThreadgroup >= 64 ? p : full;
        };
        // Both steps run the compiler, so neither may happen on this (the drawing) thread.
        MTLFunctionConstantValues* c = [MTLFunctionConstantValues new];
        uint32_t value = features;
        [c setConstantValue:&value type:MTLDataTypeUInt atIndex:0];
        [lib_ newFunctionWithName:@"drawRun" constantValues:c completionHandler:^(id<MTLFunction> fn, NSError* e) {
            (void)e;
            if (!fn) { done(nil); return; }
            [dev newComputePipelineStateWithFunction:fn completionHandler:^(id<MTLComputePipelineState> p, NSError* e2) {
                (void)e2;
                done(p);
            }];
        }];
        return full;
    }
    id<MTLLibrary> lib_ = nil;
    std::unordered_map<uint32_t, id<MTLComputePipelineState>> pipes_;   // nil: still being compiled
    std::shared_ptr<Variants> variants_ = std::make_shared<Variants>();
    id<MTLDevice> dev_ = nil;
    id<MTLComputePipelineState> pipe_ = nil, copyPipe_ = nil, blockPipe_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLBuffer> vram_ = nil, snap_ = nil;              // snap_: copies of pages a run samples while drawing over them
    double busy_ = 0;                                    // seconds the GPU spent on finished command buffers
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
        else busy_ += f.cb.GPUEndTime - f.cb.GPUStartTime;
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
