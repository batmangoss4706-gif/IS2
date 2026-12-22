// Runs the Metal GS kernel's code on the CPU, one pixel at a time, through the same
// GpuRenderer interface (ps2run --gpu-emu). Lets the GPU path be checked against the
// CPU renderer on machines without Metal. Built only by tools/gpu_emu/build.sh.
#include "ps2core/gs_gpu.h"
#include "gs_kernel_emu.h"
#include <vector>
#include <cstdlib>

namespace ps2 {
namespace {
class EmuRenderer : public GpuRenderer {
public:
    explicit EmuRenderer(uint32_t* vram) : vram_(vram) {}
    bool draw(const GpuRun& run) override {
        const int w = run.right - run.left, h = run.bottom - run.top;
        if (!run.nPrims || w <= 0 || h <= 0) return true;
        const uint32_t tilesX = (w + 31) / 32, tilesY = (h + 31) / 32;
        std::vector<uint32_t> counts(tilesX * tilesY + 1, 0), fill, list;
        auto each = [&](const GpuPrim& p, auto fn) {
            const int tx0 = std::max(0, (p.x0 - run.left) / 32), tx1 = std::min<int>(tilesX - 1, (p.x1 - 1 - run.left) / 32);
            const int ty0 = std::max(0, (p.y0 - run.top) / 32), ty1 = std::min<int>(tilesY - 1, (p.y1 - 1 - run.top) / 32);
            for (int ty = ty0; ty <= ty1; ++ty) for (int tx = tx0; tx <= tx1; ++tx) fn(ty * tilesX + tx);
        };
        for (uint32_t i = 0; i < run.nPrims; ++i) each(run.prims[i], [&](uint32_t t) { ++counts[t + 1]; });
        for (size_t t = 1; t < counts.size(); ++t) counts[t] += counts[t - 1];
        fill.assign(counts.begin(), counts.end() - 1);
        list.resize(std::max<uint32_t>(1, counts.back()));
        for (uint32_t i = 0; i < run.nPrims; ++i) each(run.prims[i], [&](uint32_t t) { list[fill[t]++] = i; });
        gpuemu::RunInfo info{run.left, run.top, run.right, run.bottom, tilesX, {0, 0, 0}};
        auto* st = reinterpret_cast<const gpuemu::GpuState*>(run.states);
        auto* pr = reinterpret_cast<const gpuemu::GpuPrim*>(run.prims);
        for (uint32_t y = 0; y < uint32_t(h); ++y)
            for (uint32_t x = 0; x < uint32_t(w); ++x)
                gpuemu::drawRun(vram_, vram_, info, st, pr, run.pals, counts.data(), list.data(), run.texels, gpuemu::uint2{x, y});
        return true;
    }
    // PS2_GPU_EMU_DEFER=1: queued runs are only drawn at finish(), like a GPU that is
    // still busy. Any CPU use of VRAM the caller forgets to wait for then shows up as a
    // difference in the pictures.
    bool submit(const GpuRun& run) override {
        static const bool defer = std::getenv("PS2_GPU_EMU_DEFER") != nullptr;
        ++seq_;
        if (!defer) return draw(run);
        Saved sv;
        sv.states.assign(run.states, run.states + run.nStates); sv.prims.assign(run.prims, run.prims + run.nPrims);
        sv.pals.assign(run.pals, run.pals + std::max<uint32_t>(1, run.nPals) * 256);
        sv.texels.assign(run.texels, run.texels + run.nTexels);
        sv.run = run; sv.seq = seq_;
        queue_.push_back(std::move(sv));
        return true;
    }
    uint64_t lastSeq() const override { return seq_; }
    bool finish(uint64_t seq) override {
        size_t n = 0;
        for (Saved& sv : queue_) {
            if (sv.seq > seq) break;
            ++n;
            GpuRun r = sv.run;
            r.states = sv.states.data(); r.prims = sv.prims.data(); r.pals = sv.pals.data(); r.texels = sv.texels.data();
            draw(r);
        }
        queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(n));
        return n != 0;
    }
    const char* name() const override { return "Metal kernel (emulated)"; }
private:
    uint32_t* vram_;
    uint64_t seq_ = 0;
    struct Saved { GpuRun run; uint64_t seq = 0; std::vector<GpuState> states; std::vector<GpuPrim> prims; std::vector<uint32_t> pals, texels; };
    std::vector<Saved> queue_;
};
std::unique_ptr<GpuRenderer> makeEmu(uint32_t* vram, size_t, std::string*) { return std::make_unique<EmuRenderer>(vram); }
struct Install { Install() { gpuFactoryOverride = &makeEmu; } } install;
} // namespace
} // namespace ps2
