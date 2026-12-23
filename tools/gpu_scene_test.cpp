// Draws random synthetic scenes with the CPU renderer and with the GPU renderer and
// compares local memory word for word. No game data. Exit code 0 = identical.
//   gpu_scene_test [scenes] [seed]
#include "ps2core/gs.h"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <cstring>
#include <vector>
#include <string>

namespace {
std::mt19937 rng;
uint32_t rnd(uint32_t n) { return static_cast<uint32_t>(rng() % n); }
uint64_t bits(uint64_t v, int at) { return v << at; }

struct Scene {
    // Registers to write, in order (reg, value); both GSs get the same list.
    std::vector<std::pair<uint8_t, uint64_t>> regs;
    void w(uint8_t r, uint64_t v) { regs.push_back({r, v}); }
};

const uint32_t kFbFmts[] = {0x00, 0x01, 0x02, 0x0A};
const uint32_t kZFmts[] = {0x30, 0x31, 0x32, 0x3A};
const uint32_t kTexFmts[] = {0x00, 0x01, 0x02, 0x0A, 0x13, 0x14};

void upload(Scene& s, uint32_t dbp, uint32_t dbw, uint32_t psm, uint32_t w, uint32_t h) {
    s.w(0x50, bits(dbp, 32) | bits(dbw, 48) | bits(psm, 56));
    s.w(0x51, 0);
    s.w(0x52, bits(w, 0) | bits(h, 32));
    s.w(0x53, 0);
    const uint32_t bpp = psm == 0x14 ? 4 : psm == 0x13 ? 8 : (psm == 0x02 || psm == 0x0A) ? 16 : psm == 0x01 ? 24 : 32;
    const uint64_t qw = (static_cast<uint64_t>(w) * h * bpp + 63) / 64;
    for (uint64_t i = 0; i < qw; ++i) s.w(0x54, (static_cast<uint64_t>(rng()) << 32) | rng());
}

Scene makeScene() {
    Scene s;
    // Frame 256x256 at block 0, Z at 0x1000 blocks, textures from 0x2000.
    const uint32_t fpsm = kFbFmts[rnd(4)], zpsm = kZFmts[rnd(4)];
    const uint32_t fbw = 4;                                  // 256 pixels
    upload(s, 0, fbw, fpsm == 0x01 ? 0x00 : fpsm, 256, 256);    // random starting picture
    upload(s, 0x1000, fbw, zpsm == 0x31 ? 0x30 : zpsm, 256, 256);
    // Two textures and a 256-colour CLUT.
    const uint32_t tpsm = kTexFmts[rnd(6)], tw = 3 + rnd(4), th = 3 + rnd(4);   // 8..64
    upload(s, 0x2000, 2, tpsm == 0x01 ? 0x00 : tpsm, 1u << tw, 1u << th);
    const uint32_t cpsm = rnd(2) ? 0x00 : 0x02;
    upload(s, 0x3000, 1, cpsm, 16, 16);
    s.w(0x4C, bits(0, 0) | bits(fbw, 16) | bits(fpsm, 24) | (rnd(4) == 0 ? bits(static_cast<uint64_t>(rng()) & 0x0F0F0F0Fu, 32) : 0));
    s.w(0x4E, bits(0x1000 / 32, 0) | bits(zpsm & 0xF, 24) | bits(rnd(4) == 0, 32));
    s.w(0x40, bits(rnd(16), 0) | bits(200 + rnd(56), 16) | bits(rnd(16), 32) | bits(200 + rnd(56), 48));
    s.w(0x18, 0);
    s.w(0x3B, bits(rnd(256), 0) | bits(rnd(2), 15) | bits(rnd(256), 32));
    s.w(0x3D, rng() & 0xFFFFFF);
    s.w(0x46, rnd(2));
    s.w(0x49, rnd(2));
    s.w(0x4A, rnd(2));
    const int prims = 20 + rnd(60);
    for (int n = 0; n < prims; ++n) {
        if (n == 0 || rnd(6) == 0) {
            const uint64_t test = bits(rnd(2), 0) | bits(rnd(8), 1) | bits(rnd(256), 4) | bits(rnd(4), 12) | bits(rnd(3) == 0, 14) |
                                  bits(rnd(2), 15) | bits(rnd(3) != 0, 16) | bits(1 + rnd(3), 17);
            s.w(0x47, test);
            s.w(0x42, bits(rnd(3), 0) | bits(rnd(3), 2) | bits(rnd(3), 4) | bits(rnd(3), 6) | bits(rnd(256), 32));
            s.w(0x06, bits(0x2000, 0) | bits(2, 14) | bits(tpsm, 20) | bits(tw, 26) | bits(th, 30) | bits(rnd(2), 34) |
                      bits(rnd(4), 35) | bits(0x3000, 37) | bits(cpsm, 51) | bits(rnd(16), 56) | bits(1 + rnd(3) % 2, 61));
            s.w(0x14, bits(rnd(2), 5));
            const uint32_t wm = rnd(3);
            s.w(0x08, bits(wm, 0) | bits(rnd(3), 2) | bits(rnd(1u << tw), 4) | bits(rnd(1u << tw), 14) | bits(rnd(1u << th), 24) | bits(rnd(1u << th), 34));
        }
        const uint32_t type = std::vector<uint32_t>{3, 4, 5, 6}[rnd(4)];
        const uint64_t prim = bits(type, 0) | bits(rnd(2), 3) | bits(rnd(2), 4) | bits(rnd(2), 5) | bits(rnd(2), 6) | bits(rnd(2), 8);
        s.w(0x00, prim);
        const int verts = type == 6 ? 2 : type == 3 ? 3 : 3 + rnd(4);
        for (int v = 0; v < verts; ++v) {
            const float q = 0.25f + rnd(1000) / 400.0f;
            const float sv = rnd(2000) / 1000.0f * q, tv = rnd(2000) / 1000.0f * q;
            uint32_t qb; std::memcpy(&qb, &q, 4);
            uint32_t sb, tb; std::memcpy(&sb, &sv, 4); std::memcpy(&tb, &tv, 4);
            s.w(0x01, bits(rnd(256), 0) | bits(rnd(256), 8) | bits(rnd(256), 16) | bits(rnd(256), 24) | bits(qb, 32));
            s.w(0x02, bits(sb, 0) | bits(tb, 32));
            s.w(0x03, bits(rnd(1 << (tw + 4 + 1)), 0) | bits(rnd(1 << (th + 4 + 1)), 16));
            s.w(0x0A, bits(rnd(256), 56));
            s.w(0x04, bits(rnd(256 * 16 + 400) , 0) | bits(rnd(256 * 16 + 400), 16) | bits(rng() & 0xFFFFFF, 32) | bits(rnd(256), 56));
        }
    }
    return s;
}
} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const int scenes = argc > 1 ? std::atoi(argv[1]) : 200;
    rng.seed(argc > 2 ? std::atoi(argv[2]) : 1);
    ps2::GS cpu, gpu;
    std::string why;
    if (!gpu.setGpu(true, &why)) { std::printf("no GPU renderer: %s\n", why.c_str()); return 2; }
    int failed = 0;
    for (int i = 0; i < scenes; ++i) {
        const Scene s = makeScene();
        cpu.reset(); gpu.reset();
        for (auto& [r, v] : s.regs) { cpu.writeReg(r, v); gpu.writeReg(r, v); }
        cpu.finishDrawing(); gpu.finishDrawing();
        size_t diff = 0, first = 0;
        for (size_t k = 0; k < cpu.vram.size(); ++k)
            if (cpu.vram[k] != gpu.vram[k]) { if (!diff++) first = k; }
        if (diff) {
            ++failed;
            if (failed <= 10) std::printf("scene %d: %zu words differ (first %zu: cpu %08x gpu %08x)\n", i, diff, first, cpu.vram[first], gpu.vram[first]);
        }
    }
    std::printf("%d of %d scenes differ; GPU runs %llu, CPU fallbacks %llu (%s)\n", failed, scenes,
                (unsigned long long)gpu.gpuRuns, (unsigned long long)gpu.cpuRuns, why.empty() ? "GPU" : why.c_str());
    std::printf("3D hardware: %s, %llu runs in %llu passes; GPU busy %.3f s\n", gpu.gpuRasterOn() ? "on" : "off",
                (unsigned long long)gpu.gpuRasterRuns(), (unsigned long long)gpu.gpuRasterPasses(), gpu.gpuBusySeconds());
    return failed ? 1 : 0;
}
