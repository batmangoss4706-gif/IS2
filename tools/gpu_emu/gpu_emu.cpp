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

namespace ps2 {
namespace {
class EmuRenderer : public GpuRenderer {
    struct Saved { GpuRun run; uint64_t seq = 0; std::vector<GpuState> states; std::vector<GpuPrim> prims; std::vector<uint32_t> pals, texels, words; std::vector<uint16_t> snap, blocks; };
public:
    explicit EmuRenderer(uint32_t* vram) : vram_(vram) {}
    bool draw(const GpuRun& run) override {
        if (!run.nPrims || run.right <= run.left || run.bottom <= run.top) return true;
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
                    for (uint32_t k : hit) gpuemu::drawPrim(q, vram_, vram_, snap_.data(), st, run.pals, run.texels, pr[k], x, y);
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
        if (!defer) return draw(run);
        Saved sv;
        sv.states.assign(run.states, run.states + run.nStates); sv.prims.assign(run.prims, run.prims + run.nPrims);
        sv.pals.assign(run.pals, run.pals + std::max<uint32_t>(1, run.nPals) * 256);
        sv.texels.assign(run.texels, run.texels + run.nTexels);
        sv.snap.assign(run.snapPages, run.snapPages + run.nSnap);
        sv.run = run; sv.seq = seq_;
        queue_.push_back(std::move(sv));
        return true;
    }
    bool submitBlocks(const uint16_t* blocks, uint32_t n, const uint32_t* image) override {
        ++seq_;
        if (model()) { readyAt_ = std::max(readyAt_, Clock::now()) + std::chrono::microseconds(static_cast<int>(8 * model())); ends_.push_back({seq_, readyAt_}); busy_ += 8e-6 * model(); return true; }
        Saved sv; sv.seq = seq_;
        sv.blocks.assign(blocks, blocks + n);
        for (uint32_t k = 0; k < n; ++k) sv.words.insert(sv.words.end(), image + blocks[k] * 64ull, image + blocks[k] * 64ull + 64);
        if (std::getenv("PS2_GPU_EMU_DEFER")) queue_.push_back(std::move(sv)); else place(sv);
        return true;
    }
    void place(const Saved& sv) { for (size_t k = 0; k < sv.blocks.size(); ++k) std::memcpy(&vram_[sv.blocks[k] * 64u], &sv.words[k * 64], 256); }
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
            if (!sv.blocks.empty()) { place(sv); continue; }
            GpuRun r = sv.run;
            r.states = sv.states.data(); r.prims = sv.prims.data(); r.pals = sv.pals.data(); r.texels = sv.texels.data(); r.snapPages = sv.snap.data();
            draw(r);
        }
        queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(n));
        return n != 0;
    }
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
    std::vector<uint32_t> snap_ = std::vector<uint32_t>(1u << 20);
    uint64_t seq_ = 0;
    std::vector<Saved> queue_;
};
std::unique_ptr<GpuRenderer> makeEmu(uint32_t* vram, size_t, std::string*) { return std::make_unique<EmuRenderer>(vram); }
struct Install { Install() { gpuFactoryOverride = &makeEmu; } } install;
} // namespace
} // namespace ps2
