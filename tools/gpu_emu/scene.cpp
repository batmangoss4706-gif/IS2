// Random GS scenes (points, lines, triangles, sprites; many states) drawn by the CPU path
// and by the emulated Metal kernel: VRAM must come out the same. Built by build.sh as
// OUT_DIR/scene; run: scene [SCENES] [SEED]
#include "ps2core/gs.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
using namespace ps2;

int main(int argc, char** argv) {
    const int scenes = argc > 1 ? std::atoi(argv[1]) : 300;
    const unsigned seed0 = argc > 2 ? static_cast<unsigned>(std::atoi(argv[2])) : 1;
    int bad = 0; uint64_t onGpu = 0, onCpu = 0, ups = 0, shadow = 0;
    for (int n = 0; n < scenes; ++n) {
        std::mt19937 rng(seed0 * 100000u + static_cast<unsigned>(n));
        auto R = [&](uint32_t k) { return static_cast<uint32_t>(rng() % k); };
        std::vector<uint64_t> q;                                  // A+D packets
        auto reg = [&](uint32_t r, uint64_t v) { q.push_back(v); q.push_back(r); };
        auto fl = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); return static_cast<uint64_t>(u); };
        const uint32_t fpsms[] = {0, 0, 0, 1, 2, 10}, zpsms[] = {0, 1, 2, 10}, tpsms[] = {0, 0, 1, 2, 10, 0x13, 0x14, 0x1B};
        // A buffer keeps its format within a scene, unless asked for (MIX=1).
        // FEEDBACK=1: textures that are the frame being drawn (undefined where a shape samples itself).
        const bool feedback = std::getenv("FEEDBACK") != nullptr;
        const bool mix = std::getenv("MIX") != nullptr;
        const uint32_t fmtA = fpsms[R(6)], fmtB = fpsms[R(6)], fmtZ = zpsms[R(4)];
        for (int s = 0; s < 6; ++s) {
            const uint32_t which = R(2), fbp = which * 0x40, zbp = 0x80, tbp = feedback && R(3) == 0 ? fbp * 32 : 0x1800 + R(4) * 0x100;
            reg(0x4C, fbp | (4ull << 16) | (uint64_t(mix ? fpsms[R(6)] : which ? fmtB : fmtA) << 24) | (R(4) == 0 ? 0xFF000000ull << 32 : 0));     // FRAME
            reg(0x4E, zbp | (uint64_t(mix ? zpsms[R(4)] : fmtZ) << 24) | (uint64_t(R(2)) << 32));                                    // ZBUF
            reg(0x40, uint64_t(R(40)) | (uint64_t(150 + R(100)) << 16) | (uint64_t(R(40)) << 32) | (uint64_t(150 + R(100)) << 48));  // SCISSOR
            reg(0x18, 0);                                                                                               // XYOFFSET
            reg(0x47, R(4) ? 0x30000 | (uint64_t(R(3)) << 17) : (uint64_t(rng()) & 0x7FFFF) | 0x10000);                 // TEST
            reg(0x42, (rng() & 0xFF) | (uint64_t(R(256)) << 32));                                                       // ALPHA
            reg(0x06, tbp | (4ull << 14) | (uint64_t(tpsms[R(8)]) << 20) | (uint64_t(5 + R(3)) << 26) | (uint64_t(5 + R(3)) << 30) |
                      (uint64_t(R(2)) << 34) | (uint64_t(R(4)) << 35) | (0x1F00ull << 37));                             // TEX0
            reg(0x14, (R(2) ? 0x60 : 0));                                                                               // TEX1
            reg(0x08, R(3) ? R(16) & 5 : (R(16) | (uint64_t(R(64)) << 4) | (uint64_t(64 + R(64)) << 14) | (uint64_t(R(64)) << 24) | (uint64_t(64 + R(64)) << 34)));
            reg(0x3B, R(256) | (uint64_t(R(2)) << 15) | (uint64_t(R(256)) << 32));                                      // TEXA
            reg(0x3D, rng() & 0xFFFFFF);                                                                                // FOGCOL
            reg(0x46, R(2)); reg(0x49, R(8) == 0); reg(0x4A, R(8) == 0);                                                // COLCLAMP PABE FBA
            // UPLOAD=1: image data written over textures, palettes and frames between shapes.
            const bool uploads = std::getenv("UPLOAD") != nullptr;
            for (int p = 0; p < 12; ++p) {
                if (uploads && R(2)) {
                    static const uint32_t ups[] = {0, 0, 0, 2, 0x13, 0x14, 1, 0x1B};
                    const uint32_t psm = ups[R(8)], where = R(4);
                    const uint32_t bp = where == 0 ? 0x1F00 : where == 1 ? fbp * 32 + R(64) : tbp + R(16);
                    const uint32_t w = 16u << R(3), h = R(6) ? 16u << R(3) : 8 + R(30), dx = R(4) ? 0 : R(5) * 8, dy = R(4) ? 0 : R(5) * 8;
                    const uint32_t bpp = psm == 0 ? 32 : psm == 1 ? 24 : psm == 2 ? 16 : psm == 0x14 ? 4 : 8;
                    reg(0x50, (uint64_t(bp) << 32) | (uint64_t(1 + R(4)) << 48) | (uint64_t(psm) << 56));               // BITBLTBUF
                    reg(0x51, (uint64_t(dx) << 32) | (uint64_t(dy) << 48));                                             // TRXPOS
                    reg(0x52, w | (uint64_t(h) << 32));                                                                 // TRXREG
                    reg(0x53, 0);                                                                                       // TRXDIR
                    for (uint32_t k = 0; k < (w * h * bpp + 63) / 64; ++k) reg(0x54, (uint64_t(rng()) << 32) | rng());  // HWREG
                }
                if (uploads && R(3) == 0)
                    reg(0x06, tbp | (4ull << 14) | (uint64_t(tpsms[R(8)]) << 20) | (uint64_t(5 + R(3)) << 26) | (uint64_t(5 + R(3)) << 30) |
                              (uint64_t(R(2)) << 34) | (uint64_t(R(4)) << 35) | (0x1F00ull << 37) | (uint64_t(R(2) ? 0 : 2) << 51) | (1ull << 61));   // TEX0 with a palette load
                const uint32_t type = R(7);
                reg(0x00, type | (R(2) << 3) | (R(2) << 4) | (R(2) << 5) | (R(2) << 6) | (R(2) << 8));                  // PRIM
                const int nv = type == 0 ? 1 : type == 1 || type == 6 ? 2 : type == 3 ? 3 : 4 + static_cast<int>(R(5));
                const uint32_t cx = R(256), cy = R(256), sz = 8 + R(120);
                for (int v = 0; v < nv; ++v) {
                    const float w = 0.5f + static_cast<float>(R(100)) / 100.0f;
                    reg(0x01, (rng() & 0xFFFFFFFFull) | (fl(w) << 32));                                                 // RGBAQ
                    reg(0x02, fl(w * static_cast<float>(R(300)) / 200.0f) | (fl(w * static_cast<float>(R(300)) / 200.0f) << 32));   // ST
                    reg(0x03, R(4096) | (uint64_t(R(4096)) << 16));                                                     // UV
                    const uint64_t x = (cx + R(sz)) * 16 + R(16), y = (cy + R(sz)) * 16 + R(16);
                    if (R(2)) reg(0x04, x | (y << 16) | (uint64_t(rng() & 0xFFFFFFFFu) << 32));                         // XYZF2
                    else reg(0x05, x | (y << 16) | (uint64_t(rng()) << 32));                                            // XYZ2
                }
            }
        }
        std::vector<uint32_t> out[2];
        std::vector<uint64_t> pkt; pkt.push_back((q.size() / 2) | (1ull << 15) | (1ull << 60)); pkt.push_back(0xE);
        pkt.insert(pkt.end(), q.begin(), q.end());
        for (int g = 0; g < 2; ++g) {
            auto gs = std::make_unique<GS>();
            std::mt19937 fill(77u + static_cast<unsigned>(n));
            for (uint32_t& w : gs->vram) w = static_cast<uint32_t>(fill());
            std::string why;
            if (g && !gs->setGpu(true, &why)) { std::printf("no gpu: %s\n", why.c_str()); return 1; }
            gs->gifData(pkt.data(), pkt.size() / 2, 3);
            gs->flush();
            out[g].assign(gs->vram.begin(), gs->vram.end());
            if (g) { onGpu += gs->gpuRuns; onCpu += gs->cpuRuns; ups += gs->gpuUploads; shadow += gs->gpuShadowReads; }
        }
        size_t diff = 0, first = 0;
        for (size_t k = 0; k < out[0].size(); ++k) if (out[0][k] != out[1][k]) { if (!diff) first = k; ++diff; }
        if (diff) { ++bad; if (bad <= 8) std::printf("scene %d: %zu words differ, first %zx: cpu %08x gpu %08x\n", n, diff, first, out[0][first], out[1][first]); }
    }
    std::printf("%d scenes, %d differ (%llu runs on the GPU path, %llu on the CPU; %llu uploads by the GPU, %llu reads from the copy)\n", scenes, bad, (unsigned long long)onGpu, (unsigned long long)onCpu, (unsigned long long)ups, (unsigned long long)shadow);
    return bad != 0;
}
