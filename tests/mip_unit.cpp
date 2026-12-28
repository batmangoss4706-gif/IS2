// Textures with smaller versions of themselves (mipmaps): which one is drawn with, and from where in memory.
#include <cstdio>
#include <cstring>
#include "ps2core/gs.h"

using ps2::GS;

static int fails = 0;
static void check(bool ok, const char* what) { if (!ok) { ++fails; std::printf("FAILED: %s\n", what); } }

static uint64_t bitsOf(float s, float t) { uint32_t a, b; std::memcpy(&a, &s, 4); std::memcpy(&b, &t, 4); return a | static_cast<uint64_t>(b) << 32; }

struct Setup {
    GS gs;
    uint32_t colors[4] = {0x800000FFu, 0x8000FF00u, 0x80FF0000u, 0x80808080u};
    uint32_t tbp[4] = {0x1000, 0x1100, 0x1140, 0x1150};
    Setup() {
        for (int l = 0; l < 4; ++l)                                              // (each takes up whole blocks, one after the other)
            for (uint32_t i = 0; i < 4096u >> (2 * l); ++i) gs.vram[tbp[l] * 64 + i] = colors[l];
        gs.writeReg(0x1A, 1);                                                    // PRMODECONT
        gs.writeReg(0x4C, 1ull << 16);                                           // FRAME_1: at 0, 64 wide
        gs.writeReg(0x4E, 1ull << 32);                                           // ZBUF_1: not written
        gs.writeReg(0x47, 1ull << 16 | 1ull << 17);                              // TEST_1: always
        gs.writeReg(0x40, 63ull << 16 | 63ull << 48);                            // SCISSOR_1
        gs.writeReg(0x06, tbp[0] | 1ull << 14 | 6ull << 26 | 6ull << 30 | 1ull << 34 | 1ull << 35);     // TEX0_1: 64x64, as it is
        gs.writeReg(0x34, tbp[1] | 1ull << 14 | static_cast<uint64_t>(tbp[2]) << 20 | 1ull << 34 | static_cast<uint64_t>(tbp[3]) << 40 | 1ull << 54);
    }
    // A sprite with this Q (or with texel positions instead); the colour it came out in.
    uint32_t draw(uint64_t tex1, float q, bool uv = false) {
        gs.writeReg(0x14, tex1);
        gs.writeReg(0x00, 6 | 1 << 4 | (uv ? 1 << 8 : 0));
        auto at = [&](int x, int y, float s, float t) {
            if (uv) gs.writeReg(0x03, static_cast<uint64_t>(s * 64 * 16) | static_cast<uint64_t>(t * 64 * 16) << 16);
            else { gs.writeReg(0x02, bitsOf(s * q, t * q)); uint32_t w; std::memcpy(&w, &q, 4); gs.writeReg(0x01, 0x80808080u | static_cast<uint64_t>(w) << 32); }
            gs.writeReg(0x05, static_cast<uint64_t>(x * 16) | static_cast<uint64_t>(y * 16) << 16);
        };
        at(0, 0, 0, 0); at(32, 32, 1, 1);
        gs.finishDrawing();
        return gs.vram[6 * 64 + 3];                                              // at 17,9
    }
};

int main() {
    Setup s;
    auto tex1 = [](int lcm, int mxl, int mmin, int l, float k) {
        return static_cast<uint64_t>(lcm) | static_cast<uint64_t>(mxl) << 2 | static_cast<uint64_t>(mmin) << 6 | static_cast<uint64_t>(l) << 19 |
               (static_cast<uint64_t>(static_cast<int>(k * 16)) & 0xFFF) << 32;
    };
    const uint32_t* c = s.colors;
    check(s.draw(tex1(0, 3, 2, 0, 0), 1.0f) == c[0], "near: the full size");
    check(s.draw(tex1(0, 3, 2, 0, 0), 0.5f) == c[1], "twice as far: the first smaller one");
    check(s.draw(tex1(0, 3, 2, 0, 0), 0.25f) == c[2], "four times: the second");
    check(s.draw(tex1(0, 3, 2, 0, 0), 0.001f) == c[3], "very far: the last there is");
    check(s.draw(tex1(0, 1, 2, 0, 0), 0.001f) == c[1], "MXL says which is the last");
    check(s.draw(tex1(0, 0, 2, 0, 0), 0.001f) == c[0], "or that there is none");
    check(s.draw(tex1(0, 3, 0, 0, 0), 0.25f) == c[0], "MMIN may leave them out");
    check(s.draw(tex1(0, 3, 2, 0, -1), 0.25f) == c[1], "K moves the distances");
    check(s.draw(tex1(0, 3, 2, 1, 0), 0.5f) == c[2], "L stretches them");
    check(s.draw(tex1(1, 3, 2, 0, 2), 1.0f) == c[2], "LCM: K alone decides");
    check(s.draw(tex1(1, 3, 2, 0, 1), 1.0f, true) == c[1], "also with texel positions, which are the full size's");
    s.gs.mipmaps = false;
    check(s.draw(tex1(0, 3, 2, 0, 0), 0.25f) == c[0], "switched off to compare");
    std::printf(fails ? "%d checks failed\n" : "mipmaps: all checks passed\n", fails);
    return fails ? 1 : 0;
}
