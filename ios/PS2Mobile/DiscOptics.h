// What a disc's underside does with light, and where a disc or a sheet of paper is in a photo. Plain C++, so that it can be
// tried out away from the phone too (tools/disc).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace optics {

struct V3 { float x, y, z; };
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 unit(V3 a) { return a * (1.0f / std::sqrt(std::max(1e-12f, dot(a, a)))); }
inline float bell(float x) { return x * x > 12.0f ? 0.0f : std::exp(-x * x); }
inline float step(float a, float b, float x) { const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3 - 2 * t); }

/// The colour of light of one wavelength (in nanometres).
inline V3 spectrum(float nm) {
    return {bell((nm - 612) / 42) + 0.28f * bell((nm - 437) / 22), 0.95f * bell((nm - 542) / 42), 1.05f * bell((nm - 456) / 32)};
}

/// The room's lights: directions as the player sees them (x right, y down, z towards the player), colour, and how wide they are.
struct Light { V3 to, colour; float wide; };
inline const Light* lights() {
    static const Light all[6] = {
        {unit({0.62f, -0.70f, 0.75f}), {1.00f, 0.93f, 0.82f}, 0.07f},      // the lamp
        {unit({-0.85f, -0.30f, 0.62f}), {0.62f, 0.74f, 1.00f}, 0.13f},     // the window
        {unit({0.10f, 0.95f, 0.70f}), {0.42f, 0.36f, 0.46f}, 0.16f},       // off the table
        {unit({0.20f, -0.12f, 1.00f}), {0.45f, 0.45f, 0.50f}, 0.10f},      // from behind the player
        {unit({-0.35f, -1.00f, 0.45f}), {0.75f, 0.70f, 0.62f}, 0.10f},     // a second lamp, high up
        {unit({1.00f, 0.35f, 0.40f}), {0.55f, 0.50f, 0.72f}, 0.12f},       // the wall on the right
    };
    return all;
}

/// Paints the underside into n x n pixels (RGBA). `right` and `down` are the picture's directions in the room. Its fine
/// tracks run round and round; light comes off them in its colours to where the distance between two tracks sends each.
/// A DVD's are 740 nm apart, a CD's 1600, and the CDs of this console are dark blue. The disc's rim is the picture's edge.
inline void discBack(uint8_t* px, int n, V3 right, V3 down, bool blue) {
    const V3 across = unit(right), along = unit(down);
    const V3 up = {across.y * along.z - across.z * along.y, across.z * along.x - across.x * along.z, across.x * along.y - across.y * along.x};
    const float side = up.z < 0 ? -1.0f : 1.0f;
    const V3 normal = up * side;                                    // the side the player sees
    const V3 eye = {0, 0, 6.0f};
    const float pitch = blue ? 1600.0f : 740.0f;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x, px += 4) {
            const float u = (x + 0.5f) * 2 / n - 1, v = (y + 0.5f) * 2 / n - 1, r = std::sqrt(u * u + v * v);
            const V3 at = across * u + along * v, out = r > 1e-3f ? at * (1 / r) : across;
            const V3 round = {normal.y * out.z - normal.z * out.y, normal.z * out.x - normal.x * out.z, normal.x * out.y - normal.y * out.x};
            const V3 view = unit(eye - at);
            // A dim room in the mirror: lighter above, a pale wall on one side.
            const V3 back = normal * (2 * dot(normal, view)) - view;
            const float grey = 0.045f + 0.06f * step(0.5f, -0.9f, back.y) + 0.12f * bell((back.x - 0.35f) / 0.20f) + 0.05f * bell((back.x + 0.55f) / 0.16f);
            V3 c = {grey, grey * 0.985f, grey * 1.03f};
            for (int i = 0; i < 6; ++i) {
                const Light& l = lights()[i];
                if (dot(l.to, normal) <= 0) continue;
                const V3 h = l.to + view;
                // Along the tracks it has to come out even; across them it may be off by whole wavelengths.
                const float even = bell(dot(h, round) / (l.wide * 2.1f));
                if (even < 0.004f) continue;
                const float off = std::fabs(dot(h, out));
                c = c + l.colour * (even * 0.50f * bell(off / (l.wide * 1.0f)));
                for (int m = 1; m <= 4; ++m) {
                    const float nm = off * pitch / m;
                    if (nm < 350) break;
                    if (nm > 760) continue;
                    const V3 s = spectrum(nm);
                    const float k = even * 1.75f / (0.6f + 0.55f * m);
                    c = c + V3{s.x * l.colour.x, s.y * l.colour.y, s.z * l.colour.z} * k;
                }
            }
            if (blue) c = {c.x * 0.40f + 0.015f, c.y * 0.42f + 0.02f, c.z * 0.95f + 0.13f};
            // What was written looks a little different from what wasn't.
            c = c * (0.94f + 0.06f * step(0.93f, 0.945f, r));
            const float value[3] = {c.x, c.y, c.z};
            for (int k = 0; k < 3; ++k) {
                const float w = value[k] * 1.12f;
                px[k] = static_cast<uint8_t>(255.0f * std::sqrt(std::clamp(w / (0.82f + 0.32f * w), 0.0f, 1.0f)) + 0.5f);
            }
            px[3] = 255;
        }
}

/// The shine on something printed and glossy that lies in the same way: white, and how much of it (RGBA, multiplied).
inline void gloss(uint8_t* px, int n, V3 right, V3 down) {
    const V3 across = unit(right), along = unit(down);
    V3 normal = {across.y * along.z - across.z * along.y, across.z * along.x - across.x * along.z, across.x * along.y - across.y * along.x};
    if (normal.z < 0) normal = normal * -1.0f;
    const V3 eye = {0, 0, 5.0f};
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x, px += 4) {
            const V3 at = across * ((x + 0.5f) * 2 / n - 1) + along * ((y + 0.5f) * 2 / n - 1), view = unit(eye - at);
            const V3 back = normal * (2 * dot(normal, view)) - view;
            float a = 0.02f;
            for (int i = 0; i < 3; ++i) {
                const Light& l = lights()[i];
                const float miss = std::sqrt(std::max(0.0f, 2 - 2 * dot(back, l.to)));
                a += (i == 2 ? 0.12f : 0.34f) * bell(miss / (0.34f + l.wide)) + 0.10f * bell(miss / 0.75f);
            }
            const uint8_t w = static_cast<uint8_t>(255 * std::clamp(a, 0.0f, 0.62f));
            px[0] = px[1] = px[2] = px[3] = w;
        }
}

// ---- pictures the player adds ----

struct Photo {
    const uint8_t* px; int w, h;                                    // RGBA
    const uint8_t* at(int x, int y) const { return px + 4 * (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)); }
};
inline float apart(const uint8_t* a, const float* b) { return std::max({std::fabs(a[0] - b[0]), std::fabs(a[1] - b[1]), std::fabs(a[2] - b[2])}); }

/// Centre and radius, all three as parts of the picture's width (y too).
struct Circle { float x, y, r; bool sure; };

/// Where a disc is in a scan or photo of one. The best circle: all the way round it, the picture changes from inside to
/// outside. Without a clear one: the largest in the middle.
inline Circle findDisc(const Photo& p) {
    const float half = 0.5f * std::min(p.w, p.h), mx = 0.5f * p.w, my = 0.5f * p.h;
    Circle none{0.5f, my / p.w, half / p.w, false};
    if (p.w < 40 || p.h < 40) return none;
    const float d = std::max(1.0f, half * 0.02f);
    auto look = [&](float x, float y) { return p.at(std::clamp(static_cast<int>(x), 0, p.w - 1), std::clamp(static_cast<int>(y), 0, p.h - 1)); };
    constexpr int kAround = 72;
    float cs[kAround], sn[kAround];
    for (int k = 0; k < kAround; ++k) { cs[k] = std::cos(6.2831853f * k / kAround); sn[k] = std::sin(6.2831853f * k / kAround); }
    // How much changes across the circle, a little at every place counting more than a lot at a few; and how much
    // of what is outside looks the same all round.
    auto score = [&](float cx, float cy, float r) {
        float sum = 0, mean[3] = {}, around = 0; int seen = 0;
        for (int k = 0; k < kAround; ++k) {
            const float ox = cx + (r + d) * cs[k], oy = cy + (r + d) * sn[k];
            if (ox < 0 || oy < 0 || ox >= p.w || oy >= p.h) continue;
            const uint8_t *in = look(cx + (r - d) * cs[k], cy + (r - d) * sn[k]), *out = look(ox, oy);
            const float o[3] = {static_cast<float>(out[0]), static_cast<float>(out[1]), static_cast<float>(out[2])};
            sum += std::min(48.0f, std::max(apart(in, o), std::fabs(static_cast<float>(in[3]) - out[3])));
            for (int c = 0; c < 3; ++c) mean[c] += o[c];
            ++seen;
        }
        if (seen < kAround * 6 / 10) return 0.0f;
        for (float& m : mean) m /= seen;
        for (int k = 0; k < kAround; k += 2) around += std::min(60.0f, apart(look(cx + (r + d) * cs[k], cy + (r + d) * sn[k]), mean));
        around /= kAround / 2;
        return sum / seen * (0.45f + 0.55f * seen / kAround) * (1 - 0.35f * around / 60) * (0.75f + 0.25f * r / half);
    };
    float best = 0, bx = mx, by = my, br = half;
    const float s = half * 0.05f;
    for (float cy = my - (my - half * 0.6f); cy <= my + (my - half * 0.6f) + 0.5f; cy += s)
        for (float cx = mx - (mx - half * 0.6f); cx <= mx + (mx - half * 0.6f) + 0.5f; cx += s)
            for (float r = half * 0.55f; r <= half * 1.01f; r += half * 0.02f) {
                if (cx - r < -half * 0.06f || cy - r < -half * 0.06f || cx + r > p.w + half * 0.06f || cy + r > p.h + half * 0.06f) continue;
                const float v = score(cx, cy, r);
                if (v > best) { best = v; bx = cx; by = cy; br = r; }
            }
    if (best < 9) return none;
    for (float k = s * 0.5f; k > 0.2f; k *= 0.6f)
        for (int again = 0; again < 3; ++again) {
            const float x0 = bx, y0 = by, r0 = br;
            for (int i = -1; i <= 1; ++i) for (int j = -1; j <= 1; ++j) for (int m = -1; m <= 1; ++m) {
                const float v = score(x0 + i * k, y0 + j * k, r0 + m * k * 0.6f);
                if (v > best) { best = v; bx = x0 + i * k; by = y0 + j * k; br = r0 + m * k * 0.6f; }
            }
        }
    return {bx / p.w, by / p.w, br / p.w, true};
}

/// Parts of the picture (0...1).
struct Box { float x0, y0, x1, y1; };

/// A cover without the plain edge a scanner or a site leaves round it.
inline Box findPaper(const Photo& p) {
    Box whole{0, 0, 1, 1};
    if (p.w < 40 || p.h < 40) return whole;
    float edge[3];
    for (int c = 0; c < 3; ++c) edge[c] = (p.at(1, 1)[c] + p.at(p.w - 2, 1)[c] + p.at(1, p.h - 2)[c] + p.at(p.w - 2, p.h - 2)[c]) / 4.0f;
    for (int k = 0; k < 4; ++k) if (apart(p.at(k & 1 ? p.w - 2 : 1, k & 2 ? p.h - 2 : 1), edge) > 22) return whole;        // the corners differ: there is none
    auto plain = [&](int at, bool column) {
        const int n = column ? p.h : p.w; int other = 0;
        for (int k = 0; k < n; ++k) other += apart(column ? p.at(at, k) : p.at(k, at), edge) > 20;
        return other * 50 < n;                                      // (a little dirt is all right)
    };
    int x0 = 0, x1 = p.w, y0 = 0, y1 = p.h;
    while (x0 < p.w / 4 && plain(x0, true)) ++x0;
    while (x1 > p.w * 3 / 4 && plain(x1 - 1, true)) --x1;
    while (y0 < p.h / 4 && plain(y0, false)) ++y0;
    while (y1 > p.h * 3 / 4 && plain(y1 - 1, false)) --y1;
    // Dark art on a dark edge: a quarter gone on a side means that it was no edge.
    if (x0 >= p.w / 4 || y0 >= p.h / 4 || x1 <= p.w * 3 / 4 || y1 <= p.h * 3 / 4) return whole;
    // Without an edge a picture has the shape of the paper: a front or a whole sleeve. Art that is one colour all round
    // looks like an edge too, but without it the shape is further from both.
    auto far = [](float shape) { return std::min(std::fabs(std::log(shape / 0.7038f)), std::fabs(std::log(shape / 1.4837f))); };
    if (far(static_cast<float>(x1 - x0) / (y1 - y0)) > far(static_cast<float>(p.w) / p.h) - 0.004f) return whole;
    return {static_cast<float>(x0) / p.w, static_cast<float>(y0) / p.h, static_cast<float>(x1) / p.w, static_cast<float>(y1) / p.h};
}

/// The two folds beside the spine of a sleeve laid flat, as parts of `paper`'s width. Where nothing is to be seen: where they
/// are on paper of the usual size.
struct Folds { float from, to; bool sure; };
inline Folds findFolds(const Photo& p, const Box& paper) {
    constexpr float kFrom = 0.4744f, kTo = 0.5256f;
    const Folds usual{kFrom, kTo, false};
    const int x0 = static_cast<int>(paper.x0 * p.w), y0 = static_cast<int>(paper.y0 * p.h), w = static_cast<int>((paper.x1 - paper.x0) * p.w), h = static_cast<int>((paper.y1 - paper.y0) * p.h);
    if (w < 200 || h < 100) return usual;
    // For every place across: on how much of the height does the picture change there?
    std::vector<float> line(static_cast<size_t>(w), 0.0f);
    for (int x = w * 40 / 100; x < w * 60 / 100; ++x) {
        int n = 0;
        for (int y = h / 50; y < h - h / 50; ++y) {
            const uint8_t *a = p.at(x0 + x - 1, y0 + y), *b = p.at(x0 + x + 1, y0 + y);
            n += std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 36;
        }
        line[static_cast<size_t>(x)] = static_cast<float>(n) / h;
    }
    float best = 0; Folds found = usual;
    for (int a = static_cast<int>(w * (kFrom - 0.022f)); a <= w * (kFrom + 0.022f); ++a)
        for (int b = static_cast<int>(w * (kTo - 0.022f)); b <= w * (kTo + 0.022f); ++b) {
            const float wide = static_cast<float>(b - a) / w, middle = (static_cast<float>(a + b) / 2) / w;
            if (wide < 0.036f || wide > 0.066f || std::fabs(middle - 0.5f) > 0.014f) continue;
            const float la = line[static_cast<size_t>(a)], lb = line[static_cast<size_t>(b)];
            const float v = std::min(la, lb) + 0.25f * std::max(la, lb) - 2.0f * std::fabs(wide - (kTo - kFrom)) - 2.0f * std::fabs(middle - 0.5f);
            if (v > best && std::min(la, lb) > 0.45f) { best = v; found = {static_cast<float>(a) / w, static_cast<float>(b) / w, true}; }
        }
    return found;
}

} // namespace optics
