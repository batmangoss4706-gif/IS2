// Shapes textured with the picture they are drawn into: hundreds in one go have to come out as one after the other.
// Counting in the alpha with every pixel its own texel (shadows in Jak and Daxter and Ratchet & Clank), one colour made
// from others of the same picture through an 8-bit texture (Hulk), and things that only look like either.
// Usage: own_unit [gpu]   (gpu: with the drawing kernel, where there is one: tools/gpu_emu)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include "ps2core/gs.h"

using ps2::GS;

static uint64_t two(float a, float b) { uint32_t x, y; std::memcpy(&x, &a, 4); std::memcpy(&y, &b, 4); return x | static_cast<uint64_t>(y) << 32; }

enum Kind { Shadow, ShadowUv, Shadow24, OffByOne, Bent, Filtered, Shuffle, ShuffleItself, Kinds };
static const char* const names[] = {"alpha counted with STQ", "alpha counted with UV", "a 24-bit picture", "one pixel beside itself", "another Q at each corner",
                                    "filtered", "green from red and blue", "red and blue from what is being drawn"};

// The same shapes, `apart`: each drawn and finished before the next begins.
static std::vector<uint32_t> scene(Kind kind, uint32_t seed, bool gpu, bool apart, uint64_t* runs) {
    auto gs = std::make_unique<GS>();
    std::string why;
    if (gpu && !gs->setGpu(true, &why)) { std::printf("no GPU: %s\n", why.c_str()); std::exit(2); }
    std::mt19937 rng(seed);
    auto R = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    for (uint32_t& w : gs->vram) w = rng();
    const bool shuffle = kind == Shuffle || kind == ShuffleItself;
    const uint64_t psm = kind == Shadow24 ? 1 : 0, bw = 4;
    gs->writeReg(0x1A, 1);
    gs->writeReg(0x4C, bw << 16 | psm << 24 | static_cast<uint64_t>(shuffle ? 0xFFFF00FFu : kind == Shadow24 ? 0 : 0x00FFFFFFu) << 32);      // FRAME: at 0
    gs->writeReg(0x4E, 0x80 | 1ull << 32);
    gs->writeReg(0x47, 0x30000);
    gs->writeReg(0x40, 255ull << 16 | 223ull << 48);
    gs->writeReg(0x3B, 0x40 | 0x80ull << 32);                                    // TEXA
    gs->writeReg(0x14, kind == Filtered ? 0x60 : 0);
    gs->writeReg(0x08, 2 | 2 << 2 | 255ull << 14 | 223ull << 34);                // CLAMP: the picture
    gs->writeReg(0x42, 0x44);
    for (uint32_t i = 0; i < 256; ++i) gs->vram[0x3C00 * 64 + i] = i * 0x01010101u;
    if (shuffle) {
        gs->writeReg(0x08, 0);
        gs->writeReg(0x06, (bw * 2) << 14 | 0x13ull << 20 | 9ull << 26 | 9ull << 30 | 1ull << 34 | 1ull << 35 | 0x3C00ull << 37 | 1ull << 61);       // as 8 bits, each its own colour
    } else gs->writeReg(0x06, bw << 14 | psm << 20 | 8ull << 26 | 8ull << 30 | 1ull << 34);      // TEX0: the picture itself
    for (int n = 0; n < 300; ++n) {
        if (shuffle) {
            // Two rows of red and blue (or, not apart, of green and alpha) into the green next to them.
            const uint32_t x = R(14) * 16, y = R(110) * 2, u = R(16) * 16, v = R(100) * 4 + (kind == ShuffleItself ? 2 * R(2) : 0), w = 8u << R(2);
            gs->writeReg(0x00, 6 | 1 << 4 | 1 << 8);
            gs->writeReg(0x03, u * 16 | static_cast<uint64_t>(v * 16) << 16); gs->writeReg(0x05, x * 16 | static_cast<uint64_t>(y * 16) << 16);
            gs->writeReg(0x03, (u + w) * 16 | static_cast<uint64_t>((v + 2) * 16) << 16); gs->writeReg(0x05, (x + w) * 16 | static_cast<uint64_t>((y + 2) * 16) << 16);
        } else {
            const bool sprite = R(5) == 0, uv = kind == ShadowUv;
            gs->writeReg(0x00, (sprite ? 6 : 3) | 1 << 4 | (uv ? 1 << 8 : 0));
            const uint32_t cx = R(240), cy = R(210), size = 10 + R(120), a = R(2) ? 0x82 : 0x7F;
            const float off = kind == OffByOne ? 1.5f : 0.5f;
            const float q0 = 0.25f + static_cast<float>(R(100)) / 50.0f;
            for (int c = 0; c < (sprite ? 2 : 3); ++c) {
                const uint32_t x = (cx + R(size)) * 16 + R(16), y = (cy + R(size)) * 16 + R(16);
                const float q = kind == Bent ? 0.25f + static_cast<float>(R(100)) / 50.0f : q0;
                float w = q; uint32_t wi; std::memcpy(&wi, &w, 4);
                gs->writeReg(0x01, (a << 24 | 0x808080u) | static_cast<uint64_t>(wi) << 32);
                if (uv) gs->writeReg(0x03, (x + 8) | static_cast<uint64_t>(y + 8) << 16);
                else gs->writeReg(0x02, two((static_cast<float>(x) / 16 + off) / 256 * q, (static_cast<float>(y) / 16 + off) / 256 * q));
                gs->writeReg(0x05, x | static_cast<uint64_t>(y) << 16);
            }
        }
        if (apart) gs->finishDrawing();
    }
    gs->flush();
    gs->finishDrawing();
    if (runs) *runs = gs->gpuRuns;
    return {gs->vram.begin(), gs->vram.end()};
}

int main(int argc, char** argv) {
    const bool gpu = argc > 1 && std::string(argv[1]) == "gpu";
    int fails = 0;
    for (int kind = 0; kind < Kinds; ++kind) {
        uint64_t runs = 0, most = 0;
        for (uint32_t seed = 1; seed <= 12; ++seed) {
            const auto one = scene(static_cast<Kind>(kind), seed, false, true, nullptr), all = scene(static_cast<Kind>(kind), seed, gpu, false, &runs);
            most = std::max(most, runs);
            size_t off = 0;
            for (size_t i = 0; i < one.size(); ++i) off += one[i] != all[i];
            // (A shape that reads what it has itself just drawn has no one right answer.)
            const bool settled = kind != OffByOne && kind != Bent && kind != Filtered && kind != ShuffleItself;
            if (off && (settled || !gpu)) { if (settled) { ++fails; std::printf("FAILED: %s: %zu pixels differ (scene %u)\n", names[kind], off, seed); } }
        }
        if (gpu) std::printf("%s: up to %llu runs\n", names[kind], static_cast<unsigned long long>(most));
        const bool together = kind == Shadow || kind == ShadowUv || kind == Shadow24 || kind == Shuffle;
        if (gpu && (together ? most > 20 : most < 30)) { ++fails; std::printf("FAILED: %s: %llu runs\n", names[kind], static_cast<unsigned long long>(most)); }
    }
    if (fails) return 1;
    std::printf("pictures drawn from themselves: all good\n");
}
