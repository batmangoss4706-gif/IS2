// Metal GS renderer (see gs_gpu.h). The kernel is a port of GS::drawPixelT, the
// triangle/sprite pixel loops and the VRAM addressing of gs.cpp; keep them in step.
#include "ps2core/gs_gpu.h"
#include "gs_metal_shader.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <array>
#include <chrono>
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
struct RasterInfo { uint32_t width, height, fmt, fbp, fbw, zbp, useZ, want; int32_t x0, y0, x1, y1; };
constexpr MTLPixelFormat kTileFormats[3] = {MTLPixelFormatR32Uint, MTLPixelFormatR32Uint, MTLPixelFormatR8Uint};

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
        static id<MTLLibrary> kept = nil;                // compiling takes a while, and every game gets a renderer of its own
        if (!kept) kept = [dev_ newLibraryWithSource:[NSString stringWithUTF8String:kGsShader] options:opt error:&err];
        id<MTLLibrary> lib = kept;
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
        // The textures' and shapes' own memory (gpu_memory.h). Without it they travel with each run.
        texMem_ = [dev_ newBufferWithLength:GpuRing::kSegments * kTexWords * 4ull options:MTLResourceStorageModeShared];
        primMem_ = [dev_ newBufferWithLength:GpuRing::kSegments * kPrimWords * 4ull options:MTLResourceStorageModeShared];
        if (texMem_) texRing_.init(static_cast<uint32_t*>(texMem_.contents), kTexWords);
        if (primMem_) primRing_.init(static_cast<uint32_t*>(primMem_.contents), kPrimWords);
        initRaster();
        return true;
    }

    bool draw(const GpuRun& run) override {
        const bool ok = submit(run);
        finish(~0ull);
        return ok && !failed_;
    }
    bool submit(const GpuRun& run) override {
        @autoreleasepool {                               // called on the GS render thread, which has no pool
            const uint64_t before = seq_;
            const bool ok = submitRun(run);
            const uint64_t seq = seq_ != before ? seq_ : 0;
            texRing_.sent(seq); primRing_.sent(seq);
            return ok;
        }
    }
    GpuRing* textures() override { return texRing_.ready() ? &texRing_ : nullptr; }
    GpuRing* primitives() override { return primRing_.ready() ? &primRing_ : nullptr; }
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
        if (raster_ && rasterRun(run)) return true;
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
        if (!putRun(run, states, prims, pals, texels) || !put(tileStart, counts_.data(), counts_.size() * 4) ||
            !put(tileList, list_.data(), list_.size() * 4)) return false;
        if (!openEncoder()) return false;
        if (run.nSnap && !copySnap(run)) return false;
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
    bool submitBlocks(const uint32_t* blocks, uint32_t n, const uint32_t* image) override {
        if (!blockPipe_ || !n) return false;
        @autoreleasepool {
            Slice data, list;
            if (!put(data, nullptr, n * 256ull) || !put(list, nullptr, n * 4ull) || !openEncoder()) return false;
            uint32_t* to = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data.buf.contents) + data.off);
            uint32_t* at = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(list.buf.contents) + list.off);
            for (uint32_t k = 0; k < n; ++k) { std::memcpy(to + k * 64ull, image + (blocks[k] & 0xFFFFu) * 64ull, 256); at[k] = blocks[k]; }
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
    void setCalm(bool on) override { calm_ = on; }
    uint64_t starts() const override { return starts_; }
    bool setRaster(bool on) override { raster_ = on && rasterOk_; return raster_; }
    uint64_t rasterRuns() const override { return rasterRuns_; }
    uint64_t rasterPasses() const override { return rasterPasses_; }
    int kernels() const override { int n = 1; for (const auto& p : pipes_) if (p.second) ++n; return n; }
    const char* name() const override { return name_.c_str(); }
    std::string name_;

private:
    bool openBuffer() {
        if (open_) return true;
        open_ = [queue_ commandBuffer];
        if (!open_) return false;
        openFirst_ = seq_ + 1; openRuns_ = 0; openSince_ = std::chrono::steady_clock::now();
        return true;
    }
    bool openEncoder() {
        if (enc_) return true;
        if (!openBuffer()) return false;
        closePass();
        enc_ = [open_ computeCommandEncoder];                // serial: each dispatch sees the ones before it
        if (!enc_) return false;
        [enc_ setBuffer:vram_ offset:0 atIndex:0];
        [enc_ setBuffer:vram_ offset:0 atIndex:1];
        [enc_ setBuffer:snap_ offset:0 atIndex:9];
        [enc_ setThreadgroupMemoryLength:16 atIndex:0];      // one bit for each of 128 primitives
        return true;
    }

    // ---- the GPU's own rasterizer (see the end of the shader) ----
    struct TilePipes { id<MTLRenderPipelineState> load = nil, store = nil; };
    struct RasterVariants { std::mutex m; int building = 0; std::unordered_map<uint32_t, id<MTLRenderPipelineState>> ready; };
    static id<MTLRenderPipelineState> rasterPipe(id<MTLDevice> dev, id<MTLLibrary> lib, NSString* vertex, NSString* fragment, uint32_t features, NSError** err) {
        MTLFunctionConstantValues* c = [MTLFunctionConstantValues new];
        [c setConstantValue:&features type:MTLDataTypeUInt atIndex:0];
        id<MTLFunction> v = [lib newFunctionWithName:vertex constantValues:c error:err], f = [lib newFunctionWithName:fragment constantValues:c error:err];
        if (!v || !f) return nil;
        MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = v; d.fragmentFunction = f;
        for (int k = 0; k < 3; ++k) d.colorAttachments[k].pixelFormat = kTileFormats[k];
        return [dev newRenderPipelineStateWithDescriptor:d error:err];
    }
    void initRaster() {
        if (![dev_ supportsFamily:MTLGPUFamilyApple4]) { rasterWhy_ = "not an Apple GPU"; NSLog(@"3D hardware drawing off: %s", rasterWhy_.c_str()); return; }   // reads tile memory
        NSError* err = nil;
        // Pixels in and out of tile memory: one version for 32/24-bit buffers, one for all.
        bool ok = true;
        for (int odd = 0; odd < 2 && ok; ++odd) {
            const uint32_t features = odd ? kGsAllFeatures & ~kGsSwitches : 0u;
            tilePipes_[odd].load = rasterPipe(dev_, lib_, @"rectVertex", @"loadPixel", features, &err);
            tilePipes_[odd].store = rasterPipe(dev_, lib_, @"rectVertex", @"storePixel", features, &err);
            ok = tilePipes_[odd].load && tilePipes_[odd].store;
        }
        if (ok) allRaster_ = rasterPipe(dev_, lib_, @"primVertex", @"drawPixel", kGsAllFeatures & ~kGsSwitches, &err);
        rasterOk_ = allRaster_ != nil;
        if (!rasterOk_) {
            rasterWhy_ = err ? err.localizedDescription.UTF8String : "no pipeline";
            NSLog(@"3D hardware drawing off: %s", rasterWhy_.c_str());
        }
        raster_ = rasterOk_;
    }
    // As pipeFor: slimmed-down versions, made in the background one at a time.
    id<MTLRenderPipelineState> rasterPipeFor(uint32_t features) {
        const auto it = rasterReady_.find(features);
        if (it != rasterReady_.end() && it->second) return it->second;
        std::shared_ptr<RasterVariants> v = rasterVariants_;
        {
            std::lock_guard<std::mutex> lk(v->m);
            if (it != rasterReady_.end()) {
                const auto r = v->ready.find(features);
                if (r == v->ready.end()) return allRaster_;
                return it->second = r->second ? r->second : allRaster_;
            }
            if (rasterReady_.size() >= 64 || v->building > 0) return allRaster_;
            ++v->building;
        }
        rasterReady_[features] = nil;
        id<MTLDevice> dev = dev_; id<MTLLibrary> lib = lib_;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ @autoreleasepool {
            id<MTLRenderPipelineState> p = rasterPipe(dev, lib, @"primVertex", @"drawPixel", features, nullptr);
            std::lock_guard<std::mutex> lk(v->m);
            --v->building;
            v->ready[features] = p;
        } });
        return allRaster_;
    }
    bool openPass(const RasterPart& part) {
        if (renc_ && part.fbp == pass_.fbp && part.fbw == pass_.fbw && part.fpsm == pass_.fpsm &&
            (!part.useZ || (pass_.useZ && part.zbp == pass_.zbp && part.zpsm == pass_.zpsm)) && part.right <= passW_ && part.bottom <= passH_) {
            pass_.left = std::min(pass_.left, part.left); pass_.top = std::min(pass_.top, part.top);
            pass_.right = std::max(pass_.right, part.right); pass_.bottom = std::max(pass_.bottom, part.bottom);
            return true;
        }
        if (!openBuffer()) return false;
        closePass();
        if (enc_) { [enc_ endEncoding]; enc_ = nil; }
        pass_ = part;
        // Tile memory only: these pictures never exist in main memory.
        rasterSize(part, passW_, passH_);
        const uint32_t size = static_cast<uint32_t>(passW_) << 16 | static_cast<uint32_t>(passH_);
        auto& tex = tiles_[size];
        for (int k = 0; k < 3 && !tex[k]; ++k) {
            MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:kTileFormats[k] width:static_cast<NSUInteger>(passW_) height:static_cast<NSUInteger>(passH_) mipmapped:NO];
            d.usage = MTLTextureUsageRenderTarget;
            d.storageMode = MTLStorageModeMemoryless;
            tex[k] = [dev_ newTextureWithDescriptor:d];
        }
        if (!tex[2]) return false;
        MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
        for (int k = 0; k < 3; ++k) {
            rp.colorAttachments[k].texture = tex[k];
            rp.colorAttachments[k].loadAction = k == 2 ? MTLLoadActionClear : MTLLoadActionDontCare;
            rp.colorAttachments[k].storeAction = MTLStoreActionDontCare;
        }
        rp.colorAttachments[2].clearColor = MTLClearColorMake(0, 0, 0, 0);
        renc_ = [open_ renderCommandEncoderWithDescriptor:rp];
        if (!renc_) return false;
        ++rasterPasses_;
        [renc_ setFragmentBuffer:vram_ offset:0 atIndex:0];
        [renc_ setFragmentBuffer:vram_ offset:0 atIndex:1];
        [renc_ setFragmentBuffer:snap_ offset:0 atIndex:9];
        [renc_ setCullMode:MTLCullModeNone];
        return true;
    }
    const TilePipes& tilePipe() const {
        auto wide = [](uint32_t psm) { return psm == 0x00 || psm == 0x01 || psm == 0x30 || psm == 0x31; };
        return tilePipes_[wide(pass_.fpsm) && (!pass_.useZ || wide(pass_.zpsm)) ? 0 : 1];
    }
    void passInfo(int x0, int y0, int x1, int y1, uint32_t want = 0) {
        const RasterInfo r{static_cast<uint32_t>(passW_), static_cast<uint32_t>(passH_), pass_.fpsm | (pass_.zpsm << 8), pass_.fbp, pass_.fbw, pass_.zbp,
                           pass_.useZ ? 1u : 0u, want, x0, y0, x1, y1};
        [renc_ setVertexBytes:&r length:sizeof r atIndex:2];
        [renc_ setFragmentBytes:&r length:sizeof r atIndex:2];
    }
    // What was drawn goes back to VRAM, and the pass ends.
    void closePass() {
        if (!renc_) return;
        [renc_ setRenderPipelineState:tilePipe().store];
        passInfo(pass_.left, pass_.top, pass_.right, pass_.bottom);
        [renc_ drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        [renc_ endEncoding];
        renc_ = nil;
    }
    bool rasterRun(const GpuRun& run) {
        if (!rasterParts(run, parts_)) return false;
        if (run.right > 2048 || run.bottom > 2048) return false;
        Slice states, prims, pals, texels, index;
        if (!putRun(run, states, prims, pals, texels) || !put(index, nullptr, run.nPrims * 6ull * 4)) return false;
        // Textures sampled straight from VRAM may be what an open pass has drawn and not stored yet.
        bool readsVram = run.nSnap != 0;
        for (uint32_t i = 0; i < run.nStates; ++i) readsVram |= (run.states[i].flags & kGsTexVram) != 0;
        if (readsVram) closePass();
        if (run.nSnap && !copySnap(run)) return false;
        id<MTLRenderPipelineState> pipe = rasterPipeFor(gpuFeatures(run) & ~kGsSwitches);
        uint32_t* const idx = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(index.buf.contents) + index.off);
        uint32_t n = 0;
        for (const RasterPart& part : parts_) {
            if (!openPass(part)) return false;               // (nothing of this part is queued then)
            passInfo(part.left, part.top, part.right, part.bottom, part.want);
            if (part.want) {
                [renc_ setRenderPipelineState:tilePipe().load];
                [renc_ drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            }
            const uint32_t from = n;
            for (uint32_t i = part.first; i < part.first + part.count; ++i) {
                const uint32_t v = i * 4;
                idx[n] = v; idx[n + 1] = v + 1; idx[n + 2] = v + 2; n += 3;
                if (run.prims[i].type != 0) { idx[n] = v + 2; idx[n + 1] = v + 1; idx[n + 2] = v + 3; n += 3; }
            }
            [renc_ setRenderPipelineState:pipe];
            [renc_ setVertexBuffer:prims.buf offset:prims.off atIndex:4];
            [renc_ setFragmentBuffer:states.buf offset:states.off atIndex:3];
            [renc_ setFragmentBuffer:prims.buf offset:prims.off atIndex:4];
            [renc_ setFragmentBuffer:pals.buf offset:pals.off atIndex:5];
            [renc_ setFragmentBuffer:texels.buf offset:texels.off atIndex:8];
            [renc_ drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:n - from indexType:MTLIndexTypeUInt32
                             indexBuffer:index.buf indexBufferOffset:index.off + from * 4ull];
        }
        ++rasterRuns_;
        queued();
        return true;
    }
    bool copySnap(const GpuRun& run) {                       // copy what the run samples and draws over
        if (!openEncoder()) return false;
        uint32_t pages[512];
        const uint32_t n = std::min<uint32_t>(run.nSnap, 512);
        for (uint32_t k = 0; k < n; ++k) pages[k] = run.snapPages[k];
        [enc_ setComputePipelineState:copyPipe_];
        [enc_ setBuffer:snap_ offset:0 atIndex:1];           // buffer 0 is VRAM already
        [enc_ setBytes:pages length:n * 4 atIndex:2];
        [enc_ dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(n) * 512, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [enc_ setBuffer:vram_ offset:0 atIndex:1];
        return true;
    }
    bool raster_ = false, rasterOk_ = false;
    std::string rasterWhy_;
    id<MTLRenderPipelineState> allRaster_ = nil;
    TilePipes tilePipes_[2];                                 // [1]: formats other than 32/24-bit
    std::unordered_map<uint32_t, id<MTLRenderPipelineState>> rasterReady_;
    std::shared_ptr<RasterVariants> rasterVariants_ = std::make_shared<RasterVariants>();
    std::unordered_map<uint32_t, std::array<id<MTLTexture>, 3>> tiles_;
    id<MTLRenderCommandEncoder> renc_ = nil;                 // the open pass...
    RasterPart pass_{};                                      // ...its buffers and the pixels it covers so far
    int passW_ = 0, passH_ = 0;
    std::vector<RasterPart> parts_;
    uint64_t rasterRuns_ = 0, rasterPasses_ = 0, starts_ = 0;

    void queued() {                                          // one more run in the open command buffer
        ++seq_; ++openRuns_;
        while (!flights_.empty() && flights_.front().cb.status >= MTLCommandBufferStatusCompleted) retire();
        // Send it when the GPU has nothing to do, or enough has piled up.
        // (With the rasterizer a few are worth waiting for: their pixels can stay in tile memory.)
        // With time to spare it waits two milliseconds: each time the GPU starts it wakes from its sleep, and
        // what its tile memory holds has to go out and come back in.
        const bool go = calm_ ? std::chrono::steady_clock::now() - openSince_ > std::chrono::milliseconds(2) : !renc_ || openRuns_ >= 4;
        if ((flights_.empty() && go) || openRuns_ >= (calm_ ? 256 : 32) || openBytes_ > (24u << 20)) commitOpen();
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
    std::chrono::steady_clock::time_point openSince_{};
    bool calm_ = false;
    bool failed_ = false;

    static constexpr uint32_t kTexWords = 3u << 20, kPrimWords = 3u << 19;   // a segment: 12 MB of textures, 6 MB of primitives
    id<MTLBuffer> texMem_ = nil, primMem_ = nil;
    GpuRing texRing_, primRing_;
    // What a run brings along: what isn't in the two rings already goes into the open command buffer's memory.
    bool putRun(const GpuRun& run, Slice& states, Slice& prims, Slice& pals, Slice& texels) {
        const uint32_t* const p = reinterpret_cast<const uint32_t*>(run.prims);
        if (!put(states, run.states, run.nStates * sizeof(GpuState)) || !put(pals, nullptr, run.nPals * 1024ull)) return false;
        for (uint32_t k = 0; k < run.nPals; ++k) std::memcpy(static_cast<uint8_t*>(pals.buf.contents) + pals.off + k * 1024ull, run.pals[k], 1024);
        if (primRing_.ready() && p >= primRing_.memory() && p < primRing_.memory() + GpuRing::kSegments * size_t(kPrimWords)) { prims.buf = primMem_; prims.off = static_cast<size_t>(p - primRing_.memory()) * 4; }
        else if (!put(prims, run.prims, run.nPrims * sizeof(GpuPrim))) return false;
        if (texRing_.ready() && run.texels == texRing_.memory()) { texels.buf = texMem_; texels.off = 0; }
        else if (!put(texels, run.texels, static_cast<size_t>(run.nTexels) * 4)) return false;
        return true;
    }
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
        closePass();
        if (enc_) [enc_ endEncoding];
        [open_ commit];
        ++starts_;
        Flight f; f.cb = open_; f.first = openFirst_; f.chunks.swap(openChunks_);
        flights_.push_back(std::move(f));
        open_ = nil; enc_ = nil; chunkUsed_ = openBytes_ = 0; openRuns_ = 0;
    }
    void retire() {                                      // the oldest one is done
        Flight& f = flights_.front();
        if (f.cb.status != MTLCommandBufferStatusCompleted) failed_ = true;
        else busy_ += f.cb.GPUEndTime - f.cb.GPUStartTime;
        for (id<MTLBuffer> c : f.chunks) if (c.length == kChunk && free_.size() < 6) free_.push_back(c);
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
