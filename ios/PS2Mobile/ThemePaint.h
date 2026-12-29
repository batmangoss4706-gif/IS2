// Paints the app's pictures (room, console, controller, buttons) in the colours of a theme.
//
// Every picture comes in layers of light, as a camera would add them up: the room lit by its
// lamps with a black console in it, and what is added by a white console (plain, metal, or
// see-through), by the lights of the devices and by the two lights on the wall. A theme only
// says how much of which colour to take of each. The sum then goes through the same film
// curve the pictures were rendered with (a table, 33 x 33 x 33).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace theme {

struct Rgb { float r = 0, g = 0, b = 0; };
inline Rgb operator+(Rgb a, Rgb b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
inline Rgb operator*(Rgb a, Rgb b) { return {a.r * b.r, a.g * b.g, a.b * b.b}; }
inline Rgb operator*(Rgb a, float k) { return {a.r * k, a.g * k, a.b * k}; }
inline Rgb linear(uint32_t hex) {
    auto f = [](uint32_t v) { const float c = float(v & 255) / 255.0f; return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    return {f(hex >> 16), f(hex >> 8), f(hex)};
}
inline Rgb screen(uint32_t hex) { return {float(hex >> 16 & 255) / 255.0f, float(hex >> 8 & 255) / 255.0f, float(hex & 255) / 255.0f}; }

/// Colours as 0xRRGGBB; the three shares say what the shell is made of.
struct Look {
    uint32_t shell = 0, light = 0, wallLeft = 0, wallRight = 0, ink = 0;
    float plain = 1, metal = 0, clear = 0;
    bool pale = false;                      // light buttons: their signs are printed dark, not lit
};

/// RGBA, 8 bits each, without gaps; nothing in it means there is no such layer.
struct Picture {
    const uint8_t *px = nullptr;
    int w = 0, h = 0;
    explicit operator bool() const { return px != nullptr; }
    const uint8_t *at(int x, int y) const { return px + (size_t(y) * size_t(w) + size_t(x)) * 4; }
};

/// The layers hold light from 0 to 4 on a logarithmic scale.
struct Decode {
    float v[256];
    Decode() { for (int i = 0; i < 256; ++i) v[i] = (std::exp2(float(i) / 255.0f * std::log2(801.0f)) - 1.0f) / 200.0f; }
    Rgb operator()(const uint8_t *p) const { return {v[p[0]], v[p[1]], v[p[2]]}; }
};

/// The film curve. `table` is a picture of 33 tiles side by side (blue), red across, green down.
class Film {
public:
    static constexpr int N = 33;
    explicit Film(Picture table) : t_(table) {
        // log2 is the slow part: look it up from the bits of the number.
        for (int i = 0; i < 1024; ++i) log_[i] = std::log2(1.0f + (float(i) + 0.5f) / 1024.0f);
    }
    bool ok() const { return t_ && t_.w == N * N && t_.h == N; }
    Rgb operator()(Rgb c) const {
        int i[3]; float f[3];
        place(c.r, i[0], f[0]); place(c.g, i[1], f[1]); place(c.b, i[2], f[2]);
        float o[3] = {0, 0, 0};
        for (int k = 0; k < 8; ++k) {
            const int x = k & 1, y = k >> 1 & 1, z = k >> 2;
            const float w = (x ? f[0] : 1 - f[0]) * (y ? f[1] : 1 - f[1]) * (z ? f[2] : 1 - f[2]);
            const uint8_t *p = t_.at((i[2] + z) * N + i[0] + x, i[1] + y);
            o[0] += w * p[0]; o[1] += w * p[1]; o[2] += w * p[2];
        }
        return {o[0] / 255.0f, o[1] / 255.0f, o[2] / 255.0f};
    }
private:
    void place(float v, int &i, float &f) const {
        constexpr float low = -11.0f, high = 5.0f, step = (high - low) / float(N - 1);
        const float first = 0.0006905340f;                       // 2^(low + step): below it, straight down to black
        if (!(v > first)) { i = 0; f = v > 0 ? v / first : 0; return; }
        uint32_t bits; std::memcpy(&bits, &v, 4);
        const float l = float(int(bits >> 23) - 127) + log_[bits >> 13 & 1023];
        const float q = std::min((l - low) / step, float(N - 1) - 0.001f);
        i = std::max(0, int(q)); f = q - float(i);
    }
    Picture t_;
    float log_[1024];
};

inline uint8_t byte(float v) { return uint8_t(std::min(255.0f, std::max(0.0f, v * 255.0f + 0.5f))); }
inline Rgb mixed(Rgb a, Rgb b, float k) { return a * (1 - k) + b * k; }

/// A room or shelf. `plain`, `metal` and `clear` cover the part (x, y) onwards.
struct Scene {
    Picture base, devices, wallLeft, wallRight, plain, metal, clear;
    int x = 0, y = 0;
    float deviceLight = 1;                  // the console's lights: less until a disc is in it
    int logo = -1;                          // rows of `plain` that may have the logo in them (-1: the upper 70 percent)
};

/// Rows `from` to `to` into `out` (RGBA, as large as the base layer).
inline void paint(const Scene &s, const Look &look, const Film &film, uint8_t *out, int from, int to) {
    static const Decode decode;
    const Rgb shell = linear(look.shell), light = linear(look.light), left = linear(look.wallLeft), right = linear(look.wallRight);
    // Inside a see-through shell: its own colour, and more of the light the paler it is.
    const int logo = s.logo >= 0 ? s.logo : s.plain.h * 7 / 10;
    const Rgb inner = shell * 0.9f + light * (0.08f + 0.85f * std::max(shell.r, std::max(shell.g, shell.b)));
    for (int y = from; y < to; ++y) {
        uint8_t *o = out + size_t(y) * size_t(s.base.w) * 4;
        for (int x = 0; x < s.base.w; ++x, o += 4) {
            Rgb c = decode(s.base.at(x, y));
            if (s.devices) {
                const Rgb d = decode(s.devices.at(x, y));
                // On a pale shell the logo is dark with the light on it, or it could not be told apart.
                // (The logo is in the upper part of what the console covers, clear of the lights on the table.)
                if (look.pale && x >= s.x && x < s.x + s.plain.w && y >= s.y && y - s.y < logo) c = c * (1 - 0.88f * std::min(1.0f, d.g / 0.12f));
                c = c + d * light * s.deviceLight;
            }
            if (s.wallLeft) c = c + decode(s.wallLeft.at(x, y)) * left;
            if (s.wallRight) c = c + decode(s.wallRight.at(x, y)) * right;
            const int sx = x - s.x, sy = y - s.y;
            if (s.plain && sx >= 0 && sy >= 0 && sx < s.plain.w && sy < s.plain.h) {
                c = c + decode(s.plain.at(sx, sy)) * shell * look.plain;
                if (look.metal > 0 && s.metal) c = c + decode(s.metal.at(sx, sy)) * shell * look.metal;
                if (look.clear > 0 && s.clear) c = c + decode(s.clear.at(sx, sy)) * inner * look.clear;
            }
            const Rgb p = film(c);
            o[0] = byte(p.r); o[1] = byte(p.g); o[2] = byte(p.b); o[3] = 255;
        }
    }
}

/// Purple print and lights of a small picture (boxes) in the theme's colour.
inline void tint(uint8_t *px, size_t count, const Look &look) {
    const Rgb c = screen(look.light);
    for (size_t i = 0; i < count; ++i, px += 4) {
        const int low = std::min({px[0], px[1], px[2]}), high = std::max({px[0], px[1], px[2]});
        if (px[2] != high || high - low < 12) continue;          // not purple, or hardly
        const float k = std::min(1.0f, float(high - low - 12) / 24.0f), d = float(high - low);
        const float to[3] = {float(low) + d * c.r, float(low) + d * c.g, float(low) + d * c.b};
        for (int j = 0; j < 3; ++j) px[j] = uint8_t(std::min(255.0f, float(px[j]) * (1 - k) + to[j] * k));
    }
}

// The on-screen controller ------------------------------------------------------------------

/// A control: where it is in the layers, and where in the finished picture it goes, by itself
/// and as the light laid over it while it is held (once for each direction of the cross).
struct Control {
    enum Kind { key, cross, well, knob } kind;
    int x, y, w, h;
    int restX, restY;
    int lightX[4], lightY[4];               // cross: up, down, left, right
};

struct Pad {
    Picture shape;                          // how solid each pixel is
    Picture base, plain, metal, held;       // light, as in a scene; held: what a held button gives off
    Picture signs;                          // red: letters and signs; green and blue: their near and far glow
};

struct Glass { Rgb c; float a = 0; };       // colour already times a

inline float ramp(float v) { v = std::min(1.0f, std::max(0.0f, v)); return v * v * (3 - 2 * v); }
inline float luma(Rgb c) { return 0.299f * c.r + 0.587f * c.g + 0.114f * c.b; }
inline float most(Rgb c) { return std::max(c.r, std::max(c.g, c.b)); }

/// `print`: a dark sign on a pale button, not a lit one. `strong`: how much colour the button has (0 to 1).
inline Glass withSign(Glass under, float sign, float near, float far, bool on, const Look &look, bool print, float strong, Rgb held) {
    const Rgb light = screen(look.light), white{1, 1, 1};
    const Rgb core = print ? (on ? held : screen(look.ink)) : mixed(light, white, on ? 0.80f + 0.2f * strong : 0.48f + 0.44f * strong);
    const Rgb one = mixed(light, white, on ? 0.32f : 0.16f), two = mixed(light, white, on ? 0.08f : 0.0f);
    const float some = print ? (on ? 0.45f : 0.0f) : 1.0f;
    const float a = std::min(1.0f, near * (on ? 1.6f : 1.1f)) * some, b = std::min(1.0f, far * (on ? 2.3f : 1.3f)) * some;
    auto lit = [&](float u, float p, float q) { return 1 - (1 - a * p) * (1 - b * q) * (1 - u); };
    Rgb c{lit(under.c.r, one.r, two.r), lit(under.c.g, one.g, two.g), lit(under.c.b, one.b, two.b)};
    const Rgb glow{1 - (1 - a * one.r) * (1 - b * two.r), 1 - (1 - a * one.g) * (1 - b * two.g), 1 - (1 - a * one.b) * (1 - b * two.b)};
    c = mixed(c, core, sign);
    const float solid = std::max(1 - (1 - under.a) * (1 - most(glow)), sign);
    return {c, std::max(solid, most(c))};
}

/// What to lay over `from` to see `to`.
inline Glass over(Rgb from, Rgb to) {
    float a = 0;
    auto need = [&](float u, float d) { a = std::max(a, d > u ? (d - u) / std::max(1 - u, 1e-3f) : u - d > 0.006f ? 1 - d / std::max(u, 1e-3f) : 0.0f); };
    need(from.r, to.r); need(from.g, to.g); need(from.b, to.b);
    if (a < 0.006f) return {};
    a = std::min(a, 1.0f);
    auto rest = [&](float u, float d) { return std::min(a, std::max(0.0f, d - (1 - a) * u)); };
    return {{rest(from.r, to.r), rest(from.g, to.g), rest(from.b, to.b)}, a};
}

/// One control into `out` (RGBA, colours times alpha, `width` pixels a row, black and empty at first).
inline void paint(const Pad &p, const Control &k, const Look &look, const Film &film, uint8_t *out, int width) {
    static const Decode decode;
    const Rgb shell = linear(look.shell), light = linear(look.light);
    const bool print = look.pale && k.kind != Control::knob;                       // (the sticks stay black)
    const float strong = std::min(1.0f, most(linear(look.shell)) / 0.45f);       // on a strong colour the signs are nearly white
    // A held button's sign lights up, unless its light is hard to see on the button: then it stays dark.
    const Rgb held = std::fabs(luma(screen(look.light)) - luma(screen(look.shell))) > 0.2f ? screen(look.light) : screen(look.ink);
    // A see-through button has little of its own colour and some of the light in it.
    const float plain = look.plain + look.clear * 0.55f, metal = look.metal + look.clear * 0.25f;
    auto store = [&](int x, int y, Glass g) {
        uint8_t *o = out + (size_t(y) * size_t(width) + size_t(x)) * 4;
        o[3] = byte(g.a);
        o[0] = std::min(o[3], byte(g.c.r)); o[1] = std::min(o[3], byte(g.c.g)); o[2] = std::min(o[3], byte(g.c.b));
    };
    const float cx = float(k.w) / 2, cy = float(k.h) / 2;
    for (int y = 0; y < k.h; ++y) for (int x = 0; x < k.w; ++x) {
        const int lx = k.x + x, ly = k.y + y;
        const float solid = float(p.shape.at(lx, ly)[0]) / 255.0f;
        const uint8_t *s = p.signs.at(lx, ly);
        if (solid <= 0 && s[1] == 0 && s[2] == 0) continue;
        const float sign = k.kind == Control::well ? 0 : float(s[0]) / 255.0f, near = k.kind == Control::well ? 0 : float(s[1]) / 255.0f, far = k.kind == Control::well ? 0 : float(s[2]) / 255.0f;
        Rgb c = decode(p.base.at(lx, ly));
        if (k.kind != Control::knob) c = c + decode(p.plain.at(lx, ly)) * shell * plain + decode(p.metal.at(lx, ly)) * shell * metal;
        const Rgb glowing = c + decode(p.held.at(lx, ly)) * light * (look.pale ? 1.5f : 1.0f);
        const Glass up{film(c) * solid, solid}, down{film(glowing) * solid, solid};
        const Glass rest = withSign(up, sign, near, far, false, look, print, strong, held);
        store(k.restX + x, k.restY + y, rest);
        if (k.kind != Control::cross) {
            store(k.lightX[0] + x, k.lightY[0] + y, over(rest.c, withSign(down, sign, near, far, true, look, print, strong, held).c));
            continue;
        }
        const float dx = float(x) + 0.5f - cx, dy = float(y) + 0.5f - cy, r = std::sqrt(dx * dx + dy * dy) + 1e-3f;
        static constexpr float ways[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (int d = 0; d < 4; ++d) {
            const float along = (dx * ways[d][0] + dy * ways[d][1]) / r;
            const float body = ramp((along - 0.60f) / 0.30f) * std::min(1.0f, std::max(0.0f, (r / 3 - 6) / 16));
            const float arrow = ramp((along - 0.45f) / 0.30f);
            const Glass half{mixed(up.c, down.c, body), solid};
            const Rgb off = withSign(half, sign, near, far, false, look, print, strong, held).c, on = withSign(half, sign, near, far, true, look, print, strong, held).c;
            store(k.lightX[d] + x, k.lightY[d] + y, over(rest.c, mixed(off, on, arrow)));
        }
    }
}

}  // namespace theme
