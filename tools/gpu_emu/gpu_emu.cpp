// Runs the Metal GS kernel's code on the CPU, one pixel at a time, through the same
// GpuRenderer interface (ps2run --gpu-emu). Lets the GPU path be checked against the
// CPU renderer on machines without Metal. Built only by tools/gpu_emu/build.sh.
#include "ps2core/gs_gpu.h"
#include "gs_kernel_emu.h"
#include <algorithm>
#include <chrono>
#include <deque>
#include <thread>
#include <random>
#include <vector>
#include <cstdlib>
#include <cstdio>
#include <cmath>

namespace ps2 {
namespace {
class EmuRenderer : public GpuRenderer {
    struct Saved { GpuRun run; uint64_t seq = 0; std::vector<GpuState> states; std::vector<GpuPrim> prims; std::vector<uint32_t> pals, texels, words; std::vector<uint16_t> snap; std::vector<uint32_t> blocks; };
public:
    explicit EmuRenderer(uint32_t* vram) : vram_(vram) {
        // PS2_GPU_EMU_RING=words: how much a segment holds (small ones are used over again often).
        const char* e = std::getenv("PS2_GPU_EMU_RING");
        const uint32_t words = e ? static_cast<uint32_t>(std::max(1 << 20, std::atoi(e))) : 3u << 20;
        texMem_.resize(static_cast<size_t>(words) * GpuRing::kSegments); primMem_.resize(static_cast<size_t>(words) * GpuRing::kSegments);
        if (!std::getenv("PS2_GPU_EMU_NORING")) { texRing_.init(texMem_.data(), words); primRing_.init(primMem_.data(), words); }
    }
    GpuRing* textures() override { return texRing_.ready() ? &texRing_ : nullptr; }
    GpuRing* primitives() override { return primRing_.ready() ? &primRing_ : nullptr; }
    bool draw(const GpuRun& run) override {
        if (!run.nPrims || run.right <= run.left || run.bottom <= run.top) return true;
        pals_.resize(run.nPals * 256ull);
        for (uint32_t k = 0; k < run.nPals; ++k) std::memcpy(&pals_[k * 256ull], run.pals[k], 1024);
        if (raster()) { if (rasterDraw(run)) return true; closePass(); }
        gpuemu::kFeatures = gpuFeatures(run);              // as the slimmed-down kernels
        const int left = run.left & ~7, top = run.top & ~7;
        const int w = run.right - left, h = run.bottom - top;
        const uint32_t tilesX = (w + 31) / 32, tilesY = (h + 31) / 32;
        std::vector<uint32_t> counts(tilesX * tilesY + 1, 0), fill, list;
        auto each = [&](const GpuPrim& p, auto fn) {
            const int tx0 = std::max(0, (p.x0 - left) / 32), tx1 = std::min<int>(tilesX - 1, (p.x1 - 1 - left) / 32);
            const int ty0 = std::max(0, (p.y0 - top) / 32), ty1 = std::min<int>(tilesY - 1, (p.y1 - 1 - top) / 32);
            for (int ty = ty0; ty <= ty1; ++ty) for (int tx = tx0; tx <= tx1; ++tx) fn(ty * tilesX + tx);
        };
        for (uint32_t i = 0; i < run.nPrims; ++i) each(run.prims[i], [&](uint32_t t) { ++counts[t + 1]; });
        for (size_t t = 1; t < counts.size(); ++t) counts[t] += counts[t - 1];
        fill.assign(counts.begin(), counts.end() - 1);
        list.resize(std::max<uint32_t>(1, counts.back()));
        for (uint32_t i = 0; i < run.nPrims; ++i) each(run.prims[i], [&](uint32_t t) { list[fill[t]++] = i; });
        for (uint32_t k = 0; k < run.nSnap; ++k) std::memcpy(&snap_[run.snapPages[k] * 2048u], &vram_[run.snapPages[k] * 2048u], 8192);
        auto* st = reinterpret_cast<const gpuemu::GpuState*>(run.states);
        auto* pr = reinterpret_cast<const gpuemu::GpuPrim*>(run.prims);
        // As drawRun does it, one 8x8 group after the other.
        std::vector<uint32_t> hit;
        // PS2_GPU_EMU_SHUFFLE=1: in random order, as a real GPU may; the picture must not change.
        const int gw = (w + 7) / 8, gh = (h + 7) / 8;
        static const bool shuffle = std::getenv("PS2_GPU_EMU_SHUFFLE") != nullptr;
        std::vector<int> order(static_cast<size_t>(gw) * gh);
        for (size_t k = 0; k < order.size(); ++k) order[k] = static_cast<int>(k);
        if (shuffle) std::shuffle(order.begin(), order.end(), rng_);
        for (const int g : order) {
            const int gx = g % gw, gy = g / gw;
            {
                const int bx = left + gx * 8, by = top + gy * 8;
                const uint32_t tile = (gy >> 2) * tilesX + (gx >> 2);
                hit.clear();
                for (uint32_t k = counts[tile]; k < counts[tile + 1]; ++k) if (gpuemu::touches(pr[list[k]], bx, by)) hit.push_back(list[k]);
                if (hit.empty()) continue;
                for (int i = 0; i < 64; ++i) {
                    const int x = bx + (i & 7), y = by + (i >> 3);
                    gpuemu::Pix q{0xFFFFFFFFu, 0, 0, 0, 0, 0, 0, false, false, false};
                    for (uint32_t k : hit) gpuemu::drawPrim(q, vram_, vram_, snap_.data(), st, pals_.data(), run.texels, pr[k], x, y);
                    gpuemu::pixStore(q, vram_, vram_, uint32_t(x), uint32_t(y));
                }
            }
        }
        return true;
    }
    // PS2_GPU_EMU_DEFER=1: queued runs are only drawn at finish(), like a GPU that is
    // still busy. Any CPU use of VRAM the caller forgets to wait for then shows up as a
    // difference in the pictures.
    bool submit(const GpuRun& run) override {
        const bool ok = queue(run);
        texRing_.sent(seq_); primRing_.sent(seq_);
        return ok;
    }
    bool queue(const GpuRun& run) {
        static const bool defer = std::getenv("PS2_GPU_EMU_DEFER") != nullptr;
        ++seq_;
        if (model()) {                                     // timing only, see below
            const double cost = 1e-6 * model() * (4.0 + run.nPrims * 0.12 + (run.right - run.left) * double(run.bottom - run.top) * 0.0004);
            const auto now = Clock::now();
            readyAt_ = std::max(readyAt_, now) + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(cost));
            busy_ += cost;
            ends_.push_back({seq_, readyAt_});
            return true;
        }
        if (!defer) { const bool ok = draw(run); closePass(); return ok; }
        Saved sv;
        sv.states.assign(run.states, run.states + run.nStates);
        for (uint32_t k = 0; k < run.nPals; ++k) sv.pals.insert(sv.pals.end(), run.pals[k], run.pals[k] + 256);
        // (What lies in the rings stays there, as with a real GPU: whoever writes over it too early shows.)
        if (!primRing_.ready()) sv.prims.assign(run.prims, run.prims + run.nPrims);
        if (!texRing_.ready()) sv.texels.assign(run.texels, run.texels + run.nTexels);
        sv.snap.assign(run.snapPages, run.snapPages + run.nSnap);
        sv.run = run; sv.seq = seq_;
        queue_.push_back(std::move(sv));
        return true;
    }
    bool submitBlocks(const uint32_t* blocks, uint32_t n, const uint32_t* image) override {
        ++seq_;
        if (model()) { readyAt_ = std::max(readyAt_, Clock::now()) + std::chrono::microseconds(static_cast<int>(8 * model())); ends_.push_back({seq_, readyAt_}); busy_ += 8e-6 * model(); return true; }
        Saved sv; sv.seq = seq_;
        sv.blocks.assign(blocks, blocks + n);
        for (uint32_t k = 0; k < n; ++k) sv.words.insert(sv.words.end(), image + (blocks[k] & 0xFFFFu) * 64ull, image + (blocks[k] & 0xFFFFu) * 64ull + 64);
        if (std::getenv("PS2_GPU_EMU_DEFER")) queue_.push_back(std::move(sv)); else place(sv);
        return true;
    }
    void place(const Saved& sv) { for (size_t k = 0; k < sv.blocks.size(); ++k) for (uint32_t c = 0; c < 4; ++c) if ((sv.blocks[k] >> (16 + c)) & 1) std::memcpy(&vram_[(sv.blocks[k] & 0xFFFFu) * 64u + c * 16], &sv.words[k * 64 + c * 16], 64); }
    uint64_t lastSeq() const override { return seq_; }
    bool finish(uint64_t seq) override {
        if (model()) {
            bool waited = false;
            while (!ends_.empty() && ends_.front().first <= seq) {
                if (ends_.front().second > Clock::now()) { std::this_thread::sleep_until(ends_.front().second); waited = true; }
                ends_.pop_front();
            }
            return waited;
        }
        size_t n = 0;
        for (Saved& sv : queue_) {
            if (sv.seq > seq) break;
            ++n;
            if (!sv.blocks.empty()) { closePass(); place(sv); continue; }
            GpuRun r = sv.run;
            std::vector<const uint32_t*> pals;
            for (uint32_t k = 0; k < r.nPals; ++k) pals.push_back(&sv.pals[k * 256ull]);
            r.states = sv.states.data(); r.pals = pals.data(); r.snapPages = sv.snap.data();
            if (!primRing_.ready()) r.prims = sv.prims.data();
            if (!texRing_.ready()) r.texels = sv.texels.data();
            draw(r);
        }
        closePass();
        queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(n));
        return n != 0;
    }
    // PS2_GPU_EMU_RASTER=1: as gs_metal.mm's rasterRun draws it. The hardware's part (which
    // pixels, in 1/256 steps, top-left rule) is done here; pixels stay in "tile memory" until
    // the pass is closed. A pixel the shader would draw but the hardware wouldn't find is counted.
    static bool raster() { static const bool r = std::getenv("PS2_GPU_EMU_RASTER") != nullptr; return r; }
    struct Tile { uint32_t c, z, f; };
    std::vector<Tile> tiles_; RasterPart pass_{}; bool passOpen_ = false; std::vector<RasterPart> parts_;
public:
    uint64_t passes = 0, rasters = 0, computes = 0, missed = 0, loads = 0, stores = 0, frags = 0, passTiles = 0;
    ~EmuRenderer() override {
        if (raster()) std::fprintf(stderr, "[raster] %llu runs in %llu passes, %llu left to compute, %llu pixels missed by the hardware; %llu values loaded, %llu stored, %llu pixels drawn, %llu tiles\n",
            (unsigned long long)rasters, (unsigned long long)passes, (unsigned long long)computes, (unsigned long long)missed, (unsigned long long)loads, (unsigned long long)stores, (unsigned long long)frags, (unsigned long long)passTiles);
    }
    bool setRaster(bool on) override { return on && raster(); }
    uint64_t rasterRuns() const override { return rasters; }
    uint64_t rasterPasses() const override { return passes; }
private:
    static uint32_t oddFormats(const RasterPart& p) {
        auto wide = [](uint32_t psm) { return psm == 0x00 || psm == 0x01 || psm == 0x30 || psm == 0x31; };
        return wide(p.fpsm) && (!p.useZ || wide(p.zpsm)) ? 0u : kGsAllFeatures & ~kGsSwitches;
    }
    void closePass() {
        if (!passOpen_) return;
        passOpen_ = false;
        gpuemu::kFeatures = oddFormats(pass_);
        for (int y = pass_.top; y < pass_.bottom; ++y) for (int x = pass_.left; x < pass_.right; ++x) {
            Tile& t = tiles_[static_cast<size_t>(y) * 2048 + x];
            if (t.f & 2) gpuemu::writePixel(vram_, vram_, pass_.zpsm, pass_.zbp, pass_.fbw, x, y, t.z);
            if (t.f & 1) gpuemu::writePixel(vram_, vram_, pass_.fpsm, pass_.fbp, pass_.fbw, x, y, t.c);
            stores += (t.f & 1) + (t.f >> 1 & 1);
            t.f = 0;
        }
    }
    bool rasterDraw(const GpuRun& run) {
        if (!rasterParts(run, parts_)) { ++computes; return false; }
        ++rasters;
        if (tiles_.empty()) tiles_.resize(2048 * 2048);
        bool readsVram = run.nSnap != 0;
        for (uint32_t i = 0; i < run.nStates; ++i) readsVram |= (run.states[i].flags & kGsTexVram) != 0;
        if (readsVram) closePass();
        for (uint32_t k = 0; k < run.nSnap; ++k) std::memcpy(&snap_[run.snapPages[k] * 2048u], &vram_[run.snapPages[k] * 2048u], 8192);
        auto* st = reinterpret_cast<const gpuemu::GpuState*>(run.states);
        auto* pr = reinterpret_cast<const gpuemu::GpuPrim*>(run.prims);
        for (const RasterPart& part : parts_) {
            if (passOpen_ && part.fbp == pass_.fbp && part.fbw == pass_.fbw && part.fpsm == pass_.fpsm &&
                (!part.useZ || (pass_.useZ && part.zbp == pass_.zbp && part.zpsm == pass_.zpsm)) && [&] { int w, h; rasterSize(pass_, w, h); return part.right <= w && part.bottom <= h; }()) {
                pass_.left = std::min(pass_.left, part.left); pass_.top = std::min(pass_.top, part.top);
                pass_.right = std::max(pass_.right, part.right); pass_.bottom = std::max(pass_.bottom, part.bottom);
            } else { closePass(); pass_ = part; passOpen_ = true; ++passes; int w, h; rasterSize(part, w, h); passTiles += uint64_t(w / 32) * (h / 32); }
            gpuemu::kFeatures = oddFormats(pass_);
            for (int y = part.top; y < part.bottom; ++y) for (int x = part.left; x < part.right; ++x) {
                Tile& t = tiles_[static_cast<size_t>(y) * 2048 + x];
                if (!(t.f & 15)) t.c = t.z = 0xDEADBEEF;             // (as good as anything: nobody may look at it)
                if ((part.want & 1) && !(t.f & 5)) { t.c = gpuemu::readPixel(vram_, pass_.fpsm, pass_.fbp, pass_.fbw, x, y); t.f |= 4; ++loads; }
                if ((part.want & 2) && !(t.f & 10)) { t.z = gpuemu::readPixel(vram_, pass_.zpsm, pass_.zbp, pass_.fbw, x, y); t.f |= 8; ++loads; }
            }
            gpuemu::kFeatures = gpuFeatures(run) & ~uint32_t(kGsSwitches);
            for (uint32_t i = part.first; i < part.first + part.count; ++i) {
                const GpuPrim& p = run.prims[i];
                int64_t vx[3], vy[3];
                if (p.type == 0) {
                    for (int k = 0; k < 3; ++k) { vx[k] = std::llround((p.e[k][0] + 0.5) * 256); vy[k] = std::llround((p.e[k][1] + 0.5) * 256); }
                    if ((vx[1] - vx[0]) * (vy[2] - vy[0]) - (vx[2] - vx[0]) * (vy[1] - vy[0]) < 0) { std::swap(vx[1], vx[2]); std::swap(vy[1], vy[2]); }
                }
                for (int y = p.y0; y < p.y1; ++y) for (int x = p.x0; x < p.x1; ++x) {
                    bool hw = true;
                    if (p.type == 0) for (int k = 0; k < 3; ++k) {
                        const int64_t ax = vx[k], ay = vy[k], dx = vx[(k + 1) % 3] - ax, dy = vy[(k + 1) % 3] - ay;
                        const int64_t w = dx * (y * 256 + 128 - ay) - dy * (x * 256 + 128 - ax);
                        if (w < 0 || (w == 0 && !((dy == 0 && dx > 0) || dy < 0))) hw = false;
                    }
                    Tile& t = tiles_[static_cast<size_t>(y) * 2048 + x];
                    if (!hw) {
                        const auto& g = pr[i];
                        bool in = true;
                        for (int k = 0; k < 3; ++k) { const float w = g.e[k][2] * (float(y) - g.e[k][1]) - g.e[k][3] * (float(x) - g.e[k][0]); if (w < 0 || (w == 0 && !(g.tl & (1u << k)))) in = false; }
                        missed += in;
                        continue;
                    }
                    ++frags;
                    gpuemu::Pix q{0, pass_.fpsm | (pass_.zpsm << 8), pass_.fbp, pass_.fbw, pass_.zbp, t.c, t.z, true, false, false};
                    gpuemu::drawPrim(q, vram_, vram_, snap_.data(), st, pals_.data(), run.texels, pr[i], x, y);
                    t.c = q.c; t.z = q.z; t.f |= (q.setC ? 1u : 0u) | (q.setZ ? 2u : 0u);
                }
            }
        }
        return true;
    }
public:
    const char* name() const override { return "Metal kernel (emulated)"; }
    double busySeconds() const override { return busy_; }
private:
    // PS2_GPU_EMU_TIME=X: draws nothing, but takes as long as a phone's GPU would (X = 1 is
    // roughly an iPhone 16), while the CPU goes on. For timing how well the two overlap.
    using Clock = std::chrono::steady_clock;
    static double model() { static const double m = std::getenv("PS2_GPU_EMU_TIME") ? std::atof(std::getenv("PS2_GPU_EMU_TIME")) : 0; return m; }
    Clock::time_point readyAt_{};
    std::deque<std::pair<uint64_t, Clock::time_point>> ends_;
    double busy_ = 0;
    uint32_t* vram_;
    std::mt19937 rng_{12345};
    std::vector<uint32_t> texMem_, primMem_, pals_;
    GpuRing texRing_, primRing_;
    std::vector<uint32_t> snap_ = std::vector<uint32_t>(1u << 20);
    uint64_t seq_ = 0;
    std::vector<Saved> queue_;
};
std::unique_ptr<GpuRenderer> makeEmu(uint32_t* vram, size_t, std::string*) { return std::make_unique<EmuRenderer>(vram); }
struct Install { Install() { gpuFactoryOverride = &makeEmu; } } install;
} // namespace
} // namespace ps2
