// The pictures a player adds have to land on the disc's edge and on the box's folds: made-up scans whose places are known.
// And the light on a disc's underside must be there from every side.
#include "../ios/PS2Mobile/DiscOptics.h"
#include <cstdio>
#include <random>

namespace {
struct Canvas {
    int w, h; std::vector<uint8_t> px;
    Canvas(int W, int H) : w(W), h(H), px(static_cast<size_t>(W) * static_cast<size_t>(H) * 4, 255) {}
    void set(int x, int y, int r, int g, int b, int a = 255) {
        uint8_t* p = &px[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4];
        p[0] = static_cast<uint8_t>(r); p[1] = static_cast<uint8_t>(g); p[2] = static_cast<uint8_t>(b); p[3] = static_cast<uint8_t>(a);
    }
};
// Something printed: patches of colour.
int print(int x, int y, int c, int seed) { return ((x / 9 * 73 + y / 11 * 151 + c * 61 + seed * 37) * 2654435761u >> 24) % 200 + 20; }
} // namespace

int main() {
    std::mt19937 rng(7);
    auto any = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    int bad = 0;
    for (int i = 0; i < 40; ++i) {
        const int w = 200 + static_cast<int>(any(0, 90)), h = 200 + static_cast<int>(any(0, 60));
        const float r = std::min(w, h) * 0.5f * any(0.72f, 0.98f), x = w * 0.5f + any(-1, 1) * (w * 0.5f - r), y = h * 0.5f + any(-1, 1) * (h * 0.5f - r);
        const bool clear = i % 4 == 3; const int ground = i % 4 == 0 ? 252 : i % 4 == 1 ? 3 : 0;
        Canvas c(w, h);
        for (int v = 0; v < h; ++v) for (int u = 0; u < w; ++u) {
            const bool in = std::hypot(u + 0.5f - x, v + 0.5f - y) < r;
            if (in) c.set(u, v, print(u, v, 0, i), print(u, v, 1, i), print(u, v, 2, i)); else c.set(u, v, ground, ground, ground, clear ? 0 : 255);
        }
        const optics::Circle f = optics::findDisc({c.px.data(), w, h});
        const float off = std::hypot(f.x * w - x, f.y * w - y) / r, size = std::fabs(f.r * w - r) / r;
        if (!f.sure || off > 0.03f || size > 0.03f) { ++bad; std::printf("disc %d: off %.3f, size %.3f, sure %d\n", i, off, size, f.sure); }
    }
    for (int i = 0; i < 12; ++i) {
        const int w = 900, h = 606, e = i % 3 * 13; const float from = 0.4744f + any(-0.01f, 0.01f), to = 0.5256f + any(-0.01f, 0.01f);
        Canvas c(w + 2 * e, h + 2 * e);
        for (int v = 0; v < h; ++v) for (int u = 0; u < w; ++u) {
            const bool spine = u >= static_cast<int>(w * from) && u < static_cast<int>(w * to);
            c.set(u + e, v + e, spine ? 14 : print(u, v, 0, i) / 2 + 100, spine ? 10 : print(u, v, 1, i) / 2 + 60, spine ? 30 : 90);
        }
        const optics::Photo p{c.px.data(), c.w, c.h};
        const optics::Box b = optics::findPaper(p); const optics::Folds f = optics::findFolds(p, b);
        const bool paper = std::fabs(b.x0 * c.w - e) < 2 && std::fabs(b.y0 * c.h - e) < 2 && std::fabs(b.x1 * c.w - e - w) < 2 && std::fabs(b.y1 * c.h - e - h) < 2;
        if (!paper || !f.sure || std::fabs(f.from - from) * w > 3 || std::fabs(f.to - to) * w > 3) { ++bad; std::printf("sleeve %d: paper %d, folds %d %.4f %.4f for %.4f %.4f\n", i, paper, f.sure, f.from, f.to, from, to); }
    }
    // A front whose art stands on plain black is no scan with an edge: it stays whole.
    {
        Canvas c(352, 500);
        for (int v = 0; v < 500; ++v) for (int u = 0; u < 352; ++u) { const bool in = u > 60 && u < 290 && v > 40 && v < 460; c.set(u, v, in ? print(u, v, 0, 5) : 2, in ? print(u, v, 1, 5) : 2, in ? print(u, v, 2, 5) : 2); }
        const optics::Box b = optics::findPaper({c.px.data(), 352, 500});
        if (b.x0 != 0 || b.y0 != 0 || b.x1 != 1 || b.y1 != 1) { ++bad; std::puts("cut off a cover's black"); }
    }
    // One colour all over, or next to nothing: no disc, and nothing breaks.
    const Canvas plain(120, 80), tiny(3, 2);
    if (optics::findDisc({plain.px.data(), 120, 80}).sure || optics::findDisc({tiny.px.data(), 3, 2}).sure || optics::findFolds({plain.px.data(), 120, 80}, {0, 0, 1, 1}).sure) { ++bad; std::puts("saw something in nothing"); }
    // All the way round: never black, and with colours in it.
    std::vector<uint8_t> px(48 * 48 * 4);
    for (int yaw = 0; yaw < 360; yaw += 5) for (int pitch = -55; pitch <= 55; pitch += 11) for (int blue = 0; blue < 2; ++blue) {
        const float a = yaw * 0.0174533f, t = pitch * 0.0174533f;
        optics::discBack(px.data(), 48, {std::cos(a), std::sin(a) * std::sin(t), -std::sin(a) * std::cos(t)}, {0, std::cos(t), std::sin(t)}, blue != 0);
        int least = 255, colour = 0;
        for (size_t k = 0; k < px.size(); k += 4) { const int hi = std::max({px[k], px[k + 1], px[k + 2]}), lo = std::min({px[k], px[k + 1], px[k + 2]}); least = std::min(least, hi); colour = std::max(colour, hi - lo); }
        if (least < 20 || colour < 50) { ++bad; std::printf("underside at %d, %d: dark %d, colour %d\n", yaw, pitch, least, colour); }
    }
    std::printf(bad ? "optics_unit: %d wrong\n" : "optics_unit: ok\n", bad);
    return bad != 0;
}
