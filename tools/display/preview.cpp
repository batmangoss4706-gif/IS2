// See preview.sh. Clang only (its vector types match Metal's).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
typedef unsigned uint;
typedef float float2 __attribute__((ext_vector_type(2)));
typedef float float3 __attribute__((ext_vector_type(3)));
typedef float float4 __attribute__((ext_vector_type(4)));
typedef uint uint2 __attribute__((ext_vector_type(2)));
#define thread
static float min(float a, float b) { return a < b ? a : b; }
static float max(float a, float b) { return a > b ? a : b; }
static int min(int a, int b) { return a < b ? a : b; }
static float3 min(float3 a, float3 b) { return {min(a.x, b.x), min(a.y, b.y), min(a.z, b.z)}; }
static float3 max(float3 a, float3 b) { return {max(a.x, b.x), max(a.y, b.y), max(a.z, b.z)}; }
static float clamp(float v, float a, float b) { return min(max(v, a), b); }
static int clamp(int v, int a, int b) { return v < a ? a : v > b ? b : v; }
static float abs(float a) { return std::fabs(a); }
using std::floor; using std::sqrt; using std::sin; using std::cos;
struct Image { int w = 0, h = 0; std::vector<float4> px; };
template <class T> struct texture2d {
    const Image* i;
    uint get_width() const { return i->w; }
    uint get_height() const { return i->h; }
    float4 read(uint2 p) const { return i->px[p.y * i->w + p.x]; }
};
#include "ps2_display_msl.h"
static Image make(int w, int h) { Image m; m.w = w; m.h = h; m.px.resize(size_t(w) * h); return m; }
static void put(Image& m, int x, int y, float3 c) {              // 10 bits per channel, as on the phone
    for (int k = 0; k < 3; ++k) m.px[y * m.w + x][k] = std::round(clamp(c[k], 0.0f, 1.0f) * 1023.0f) / 1023.0f;
}
int main(int argc, char** argv) {
    if (argc < 5) return 2;
    std::ifstream f(argv[1], std::ios::binary); std::string magic; int w, h, mx; f >> magic >> w >> h >> mx; f.get();
    std::vector<unsigned char> raw(size_t(w) * h * 3); f.read(reinterpret_cast<char*>(raw.data()), raw.size());
    const int W = std::atoi(argv[3]), H = std::atoi(argv[4]);
    const std::string mode = argc > 6 ? argv[6] : "full";
    DisplayInfo d{float(w), float(h), float(W), float(H), argc > 5 ? float(std::atof(argv[5])) : 0.6f};
    unsigned bits = 0; for (unsigned char v : raw) bits |= v;
    d.bands = !(bits & 7);
    Image src = make(w, h), a = make(w, h), b = make(W, H), c = make(W, H);
    for (int i = 0; i < w * h; ++i) for (int k = 0; k < 3; ++k) src.px[i][k] = raw[i * 3 + k] / 255.0f;
    texture2d<float> ts{&src}, ta{&a}, tb{&b};
    if (mode.compare(0, 5, "retro") == 0) {                         // retroSTYLE, then AMOUNT and TIME
        d.sharp = 1; d.style = float(std::atof(mode.c_str() + 5));
        d.amount = argc > 7 ? float(std::atof(argv[7])) : 1.0f; d.time = argc > 8 ? float(std::atof(argv[8])) : 1.0f;
        const bool pixels = d.style > 3.5f && d.style < 5.5f;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) put(a, x, y, pixels ? at(ts, x, y) : smoothEdges(ts, d, x, y));
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) put(c, x, y, retro(ta, d, x + 0.5f, y + 0.5f));
    } else if (mode == "blocky") { for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) c.px[y * W + x] = src.px[(y * h / H) * w + x * w / W]; }
    else {
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) put(a, x, y, mode == "nosmooth" ? at(ts, x, y) : smoothEdges(ts, d, x, y));
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) put(b, x, y, enlarge(ta, d, x + 0.5f, y + 0.5f));
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) put(c, x, y, sharpen(tb, d, x, y));
    }
    std::ofstream o(argv[2], std::ios::binary); o << "P6\n" << W << " " << H << "\n255\n";
    for (auto& p : c.px) for (int k = 0; k < 3; ++k) o.put(char(int(p[k] * 255.0f + 0.5f)));
}
