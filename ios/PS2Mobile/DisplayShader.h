// The picture on its way to the screen (Metal Shading Language), used by GameDisplay.mm.
//   smoothEdges  at the game's own resolution: takes out colour bands, finds stair-steps
//                and blends them away
//   enlarge      to screen size: 12 nearby pixels weighted along the local edge direction,
//                so edges stay lines instead of turning into squares or blur
//   sharpen      a little contrast back, limited so that no halos appear
//   retro        instead of the last two: old TV, arcade monitor, video tape and so on
// smoothEdges follows the idea of FXAA (Timothy Lottes, NVIDIA), enlarge and sharpen those
// of AMD FidelityFX Super Resolution 1 (EASU, RCAS; MIT licence, (c) 2021 AMD).
// tools/display/preview.cpp runs the same code on the CPU.
#pragma once

static const char* const kDisplayShader = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VOut { float4 pos [[position]]; };
vertex VOut fullScreen(uint id [[vertex_id]]) {
    VOut o;
    o.pos = float4{id == 1u ? 3.0f : -1.0f, id == 2u ? 3.0f : -1.0f, 0.0f, 1.0f};
    return o;
}

// PICTURE
struct DisplayInfo { float srcW, srcH, dstW, dstH, sharp, style, time, amount, bands; };   // bands: 1 for a 16-bit picture

inline float luma(float3 c) { return c.x * 0.299f + c.y * 0.587f + c.z * 0.114f; }
inline float3 at(texture2d<float> t, int x, int y) {
    const int w = int(t.get_width()), h = int(t.get_height());
    return t.read(uint2{uint(clamp(x, 0, w - 1)), uint(clamp(y, 0, h - 1))}).xyz;
}

// Many PS2 games show a 16-bit picture: 32 steps per colour, seen as bands across paint and
// sky. Where the neighbours are at most one step away the surface is a gradient, and their
// average is its real shade. Anything with more contrast is left alone.
inline float3 withoutBands(texture2d<float> t, float3 c, int x, int y) {
    float3 sum = c; float n = 1.0f;
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
            if ((dx == 0 && dy == 0) || dx * dx + dy * dy > 5) continue;
            const float3 v = at(t, x + dx, y + dy);
            const float far = max(abs(v.x - c.x), max(abs(v.y - c.y), abs(v.z - c.z)));
            if (far < 0.034f) { sum = sum + v; n += 1.0f; }              // one step is 8/255
        }
    return sum * (1.0f / n);
}

inline float3 smoothEdges(texture2d<float> t, DisplayInfo d, int x, int y) {
    const float3 raw = at(t, x, y);
    const float3 c = d.bands > 0.5f ? withoutBands(t, raw, x, y) : raw;
    const float m = luma(raw);
    const float n = luma(at(t, x, y - 1)), s = luma(at(t, x, y + 1)), w = luma(at(t, x - 1, y)), e = luma(at(t, x + 1, y));
    const float hi = max(m, max(max(n, s), max(w, e))), lo = min(m, min(min(n, s), min(w, e)));
    const float range = hi - lo;
    if (range < max(0.035f, hi * 0.11f)) return c;                       // flat enough
    const float nw = luma(at(t, x - 1, y - 1)), ne = luma(at(t, x + 1, y - 1));
    const float sw = luma(at(t, x - 1, y + 1)), se = luma(at(t, x + 1, y + 1));
    const float eh = abs(nw + sw - 2.0f * w) + 2.0f * abs(n + s - 2.0f * m) + abs(ne + se - 2.0f * e);
    const float ev = abs(nw + ne - 2.0f * n) + 2.0f * abs(w + e - 2.0f * m) + abs(sw + se - 2.0f * s);
    const bool horizontal = eh >= ev;
    // The edge runs between this pixel and its steeper neighbour across it.
    const float a = horizontal ? n : w, b = horizontal ? s : e;
    const bool first = abs(a - m) >= abs(b - m);
    const float other = first ? a : b, grad = abs(other - m) * 0.25f, mid = (other + m) * 0.5f;
    const int ox = horizontal ? 0 : (first ? -1 : 1), oy = horizontal ? (first ? -1 : 1) : 0;
    const int dx = horizontal ? 1 : 0, dy = horizontal ? 0 : 1;
    // Walk along it both ways until it ends.
    int d1 = 1, d2 = 1; float l1 = 0.0f, l2 = 0.0f;
    for (; d1 <= 12; ++d1) {
        l1 = (luma(at(t, x - dx * d1, y - dy * d1)) + luma(at(t, x - dx * d1 + ox, y - dy * d1 + oy))) * 0.5f - mid;
        if (abs(l1) >= grad) break;
    }
    for (; d2 <= 12; ++d2) {
        l2 = (luma(at(t, x + dx * d2, y + dy * d2)) + luma(at(t, x + dx * d2 + ox, y + dy * d2 + oy))) * 0.5f - mid;
        if (abs(l2) >= grad) break;
    }
    const float len = float(d1 + d2), nearer = float(min(d1, d2));
    const float endL = d1 < d2 ? l1 : l2;
    float blend = 0.0f;
    if ((m - mid < 0.0f) != (endL < 0.0f)) blend = 0.5f - nearer / len;
    // Single bright or dark pixels: a little of the neighbourhood.
    const float avg = (2.0f * (n + s + w + e) + nw + ne + sw + se) / 12.0f;
    const float sub = clamp(abs(avg - m) / range, 0.0f, 1.0f);
    const float subBlend = sub * sub * (3.0f - 2.0f * sub);
    blend = max(blend, subBlend * subBlend * 0.35f);
    return c + (at(t, x + ox, y + oy) - c) * blend;
}

inline void tap(thread float3& sum, thread float& weight, float2 off, float2 dir, float2 len, float lob, float clp, float3 c) {
    float2 v = float2{off.x * dir.x + off.y * dir.y, off.y * dir.x - off.x * dir.y};
    v = v * len;
    const float d2 = min(v.x * v.x + v.y * v.y, clp);
    float wb = 0.4f * d2 - 1.0f, wa = lob * d2 - 1.0f;                   // Lanczos-like, without sine or root
    wb = wb * wb; wa = wa * wa;
    wb = 1.5625f * wb - 0.5625f;
    const float w = wb * wa;
    sum = sum + c * w; weight += w;
}
inline void edge(thread float2& dir, thread float& len, float w, float la, float lb, float lc, float ld, float le) {
    // a above, b left, c centre, d right, e below
    const float dc = ld - lc, cb = lc - lb;
    const float lx = max(abs(dc), abs(cb)), dx = ld - lb;
    dir.x += dx * w;
    const float fx = lx > 0.0f ? clamp(abs(dx) / lx, 0.0f, 1.0f) : 0.0f;
    const float ec = le - lc, ca = lc - la;
    const float ly = max(abs(ec), abs(ca)), dy = le - la;
    dir.y += dy * w;
    const float fy = ly > 0.0f ? clamp(abs(dy) / ly, 0.0f, 1.0f) : 0.0f;
    len += (fx * fx + fy * fy) * w;
}
inline float3 enlarge(texture2d<float> t, DisplayInfo d, float px, float py) {
    const float sx = px * d.srcW / d.dstW - 0.5f, sy = py * d.srcH / d.dstH - 0.5f;
    const float bx = floor(sx), by = floor(sy);
    const float2 p = float2{sx - bx, sy - by};
    const int x = int(bx), y = int(by);
    //     b c
    //   e f g h
    //   i j k l
    //     n o
    const float3 f = at(t, x, y), g = at(t, x + 1, y), j = at(t, x, y + 1), k = at(t, x + 1, y + 1);
    // Nothing to see between them (the result stays within these four anyway): that's a good part of most pictures.
    const float3 low4 = min(min(f, g), min(j, k)), span = max(max(f, g), max(j, k)) - low4;
    if (max(span.x, max(span.y, span.z)) < 0.018f) return (f * (1.0f - p.x) + g * p.x) * (1.0f - p.y) + (j * (1.0f - p.x) + k * p.x) * p.y;
    const float3 b = at(t, x, y - 1), c = at(t, x + 1, y - 1);
    const float3 e = at(t, x - 1, y), h = at(t, x + 2, y);
    const float3 i = at(t, x - 1, y + 1), l = at(t, x + 2, y + 1);
    const float3 n = at(t, x, y + 2), o = at(t, x + 1, y + 2);
    const float bL = luma(b), cL = luma(c), eL = luma(e), fL = luma(f), gL = luma(g), hL = luma(h);
    const float iL = luma(i), jL = luma(j), kL = luma(k), lL = luma(l), nL = luma(n), oL = luma(o);
    float2 dir = float2{0.0f, 0.0f}; float len = 0.0f;
    edge(dir, len, (1.0f - p.x) * (1.0f - p.y), bL, eL, fL, gL, jL);
    edge(dir, len, p.x * (1.0f - p.y), cL, fL, gL, hL, kL);
    edge(dir, len, (1.0f - p.x) * p.y, fL, iL, jL, kL, nL);
    edge(dir, len, p.x * p.y, gL, jL, kL, lL, oL);
    const float dd = dir.x * dir.x + dir.y * dir.y;
    if (dd < 1.0f / 32768.0f) dir = float2{1.0f, 0.0f};
    else dir = dir * (1.0f / sqrt(dd));
    len = len * 0.5f; len = len * len;
    const float stretch = 1.0f / max(abs(dir.x), abs(dir.y));
    const float2 len2 = float2{1.0f + (stretch - 1.0f) * len, 1.0f - 0.5f * len};
    const float lob = 0.5f - 0.29f * len, clp = 1.0f / lob;
    float3 sum = float3{0.0f, 0.0f, 0.0f}; float weight = 0.0f;
    tap(sum, weight, float2{0.0f, -1.0f} - p, dir, len2, lob, clp, b); tap(sum, weight, float2{1.0f, -1.0f} - p, dir, len2, lob, clp, c);
    tap(sum, weight, float2{-1.0f, 1.0f} - p, dir, len2, lob, clp, i); tap(sum, weight, float2{0.0f, 1.0f} - p, dir, len2, lob, clp, j);
    tap(sum, weight, float2{0.0f, 0.0f} - p, dir, len2, lob, clp, f); tap(sum, weight, float2{-1.0f, 0.0f} - p, dir, len2, lob, clp, e);
    tap(sum, weight, float2{1.0f, 1.0f} - p, dir, len2, lob, clp, k); tap(sum, weight, float2{2.0f, 1.0f} - p, dir, len2, lob, clp, l);
    tap(sum, weight, float2{2.0f, 0.0f} - p, dir, len2, lob, clp, h); tap(sum, weight, float2{1.0f, 0.0f} - p, dir, len2, lob, clp, g);
    tap(sum, weight, float2{1.0f, 2.0f} - p, dir, len2, lob, clp, o); tap(sum, weight, float2{0.0f, 2.0f} - p, dir, len2, lob, clp, n);
    const float3 lo = min(min(f, g), min(j, k)), hi = max(max(f, g), max(j, k));
    return min(hi, max(lo, sum * (1.0f / weight)));                      // no ringing
}

inline float3 sharpen(texture2d<float> t, DisplayInfo d, int x, int y) {
    const float3 b = at(t, x, y - 1), dd = at(t, x - 1, y), e = at(t, x, y), f = at(t, x + 1, y), h = at(t, x, y + 1);
    const float3 mn = min(min(b, dd), min(f, h)), mx = max(max(b, dd), max(f, h));
    const float3 one = float3{1.0f, 1.0f, 1.0f}, tiny = one * 0.0001f;
    const float3 hitMin = min(mn, e) / max(mx * 4.0f, tiny);
    const float3 hitMax = (one - max(mx, e)) / min(mn * 4.0f - one * 4.0f, tiny * -1.0f);
    const float3 lobe3 = max(hitMin * -1.0f, hitMax);
    float lobe = max(-0.1875f, min(max(lobe3.x, max(lobe3.y, lobe3.z)), 0.0f)) * d.sharp;
    return ((b + dd + f + h) * lobe + e) * (1.0f / (4.0f * lobe + 1.0f));
}

// ---- retro looks. d.style: 1 old TV, 2 arcade monitor, 3 video tape, 4 16-bit console,
// 5 pocket console, 6 black and white TV. d.amount: how strong. d.sharp 0: without the glow
// (hot phone). Everything in one pass, right at screen size.

inline float wave(float turns) { return 0.5f + 0.5f * cos(turns * 6.2831853f); }          // 1 at whole numbers
inline float ramp(float a, float b, float v) { const float u = clamp((v - a) / (b - a), 0.0f, 1.0f); return u * u * (3.0f - 2.0f * u); }
inline float grain(float x, float y, float z) {                         // 0 to 1, no pattern (after D. Hoskins)
    float a = x * 0.1031f, b = y * 0.1030f, c = z * 0.0973f;
    a = a - floor(a); b = b - floor(b); c = c - floor(c);
    const float s = a * (b + 33.33f) + b * (c + 33.33f) + c * (a + 33.33f);
    const float v = (a + b + 2.0f * s) * (c + s);
    return v - floor(v);
}
inline float3 blendAt(texture2d<float> t, float sx, float sy) {        // between the four nearest pixels
    sx -= 0.5f; sy -= 0.5f;
    const float bx = floor(sx), by = floor(sy), fx = sx - bx, fy = sy - by;
    const int x = int(bx), y = int(by);
    const float3 top = at(t, x, y) * (1.0f - fx) + at(t, x + 1, y) * fx;
    const float3 low = at(t, x, y + 1) * (1.0f - fx) + at(t, x + 1, y + 1) * fx;
    return top * (1.0f - fy) + low * fy;
}
// Light spilling over from bright places nearby.
inline float3 glow(texture2d<float> t, float sx, float sy) {
    const int x = int(sx), y = int(sy);
    const float3 near = at(t, x - 3, y - 1) + at(t, x + 3, y + 1) + at(t, x + 1, y - 3) + at(t, x - 1, y + 3);
    const float3 wide = at(t, x - 6, y + 4) + at(t, x + 6, y - 4) + at(t, x - 4, y - 6) + at(t, x + 4, y + 6);
    const float3 g = near * 0.15f + wide * 0.1f;
    return g * g;
}
// Screen pixels per line of a 240-line picture: whole, so that all lines look the same.
inline float linePixels(DisplayInfo d) { return max(3.0f, floor(d.dstH / 240.0f + 0.5f)); }
inline float dither(int x, int y) {                                     // 4 x 4 ordered pattern, -0.5 to 0.5
    const int a = x & 3, b = y & 3, c = a ^ b;
    const int v = ((c & 1) << 3) | ((b & 1) << 2) | (c & 2) | ((b & 2) >> 1);
    return (float(v) + 0.5f) / 16.0f - 0.5f;
}

inline float3 tube(texture2d<float> t, DisplayInfo d, float px, float py) {
    const bool arcade = d.style > 1.5f && d.style < 2.5f, mono = d.style > 5.5f;
    const float k = d.amount;
    // Curved glass: the corners come in, the middle of each side stays, so nothing is cut off.
    float cx = px / d.dstW * 2.0f - 1.0f, cy = py / d.dstH * 2.0f - 1.0f;
    const float bend = (arcade ? 0.012f : 0.034f) * k, xx = cx * cx, yy = cy * cy;
    cx *= 1.0f + bend * yy; cy *= 1.0f + bend * 1.25f * xx;
    const float ax = 1.0f - abs(cx), ay = 1.0f - abs(cy);
    const float round_ = 0.055f * k, ex = max(round_ - ax, 0.0f), ey = max(round_ - ay * 0.75f, 0.0f);
    const float inside = ramp(-0.004f, 0.006f, round_ - sqrt(ex * ex + ey * ey)) * (ax > 0.0f && ay > 0.0f ? 1.0f : 0.0f);
    if (inside <= 0.0f) return float3{0.0f, 0.0f, 0.0f};
    const float u = cx * 0.5f + 0.5f, v = cy * 0.5f + 0.5f, sx = u * d.srcW, sy = v * d.srcH;
    const float lines = d.dstH / linePixels(d), beam = v * lines;
    float3 c;
    if (arcade) {                                                       // sharp, each line one row of the picture
        const float row = (floor(beam) + 0.5f) / lines * d.srcH;
        c = blendAt(t, sx, sy * 0.35f + row * 0.65f);
    } else {                                                            // the signal's softness, sideways only
        const float o = (mono ? 1.5f : 0.9f) * k;
        c = blendAt(t, sx, sy) * 0.5f + (blendAt(t, sx - o, sy) + blendAt(t, sx + o, sy)) * 0.25f;
    }
    if (d.sharp > 0.0f) c = c + glow(t, sx, sy) * (float3{1.0f, 1.0f, 1.0f} - min(c, float3{1.0f, 1.0f, 1.0f})) * ((arcade ? 0.45f : 0.38f) * k);
    if (mono) {
        const float g = luma(c) + (grain(floor(px * 0.5f), floor(py * 0.5f), d.time) - 0.5f) * 0.07f * k;
        c = float3{0.93f, 0.98f, 1.04f} * g;
    }
    // Scan lines, thinner where the picture is bright.
    const float l = clamp(luma(c), 0.0f, 1.0f);
    const float dark = (arcade ? 0.62f : 0.42f) * k * (1.0f - 0.55f * l);
    c = c * ((1.0f - dark * (1.0f - wave(beam - 0.5f))) * (1.0f + dark * (0.75f - 0.30f * l)));
    // The coloured dots or stripes on the glass.
    if (!mono) {
        const float period = arcade ? 4.0f : 6.0f, m = (arcade ? 0.20f : 0.26f) * k;
        const float step_ = arcade ? 0.0f : 0.5f * floor(py / (linePixels(d) * 2.0f)), p = px / period + step_;
        const float3 mask = float3{1.0f - m * (1.0f - wave(p)), 1.0f - m * (1.0f - wave(p - 0.3333f)), 1.0f - m * (1.0f - wave(p - 0.6667f))};
        c = c * mask * (1.0f + m * 0.55f);
        if (!arcade) c = c * float3{1.0f + 0.05f * k, 1.0f + 0.01f * k, 1.0f - 0.06f * k};
        else { const float g = luma(c); const float3 grey = float3{g, g, g}; c = grey + (c - grey) * (1.0f + 0.18f * k); }
    }
    const float r = xx + yy;
    return c * ((1.0f - (arcade ? 0.07f : 0.13f) * k * r) * inside);
}

// A colour tube seen from up close: a beam per line that gets thicker with brightness, the
// red, green and blue stripes of the glass, colours that miss each other a little at the sides.
inline float3 crtTv(texture2d<float> t, DisplayInfo d, float px, float py) {
    const float k = d.amount;
    float cx = px / d.dstW * 2.0f - 1.0f, cy = py / d.dstH * 2.0f - 1.0f;
    const float bend = 0.052f * k, xx = cx * cx, yy = cy * cy;
    cx *= 1.0f + bend * yy; cy *= 1.0f + bend * 1.25f * xx;
    const float ax = 1.0f - abs(cx), ay = 1.0f - abs(cy);
    const float round_ = 0.085f * k, ex = max(round_ - ax, 0.0f), ey = max(round_ - ay * 0.75f, 0.0f);
    const float depth = round_ - sqrt(ex * ex + ey * ey);
    const float inside = ramp(-0.004f, 0.008f, depth) * (ax > 0.0f && ay > 0.0f ? 1.0f : 0.0f);
    if (inside <= 0.0f) return float3{0.0f, 0.0f, 0.0f};
    const float v = cy * 0.5f + 0.5f, sx = (cx * 0.5f + 0.5f) * d.srcW, sy = v * d.srcH;
    // The two nearest lines, each with its own beam.
    const float lines = d.dstH / linePixels(d), beam = v * lines - 0.5f, first = floor(beam), f = beam - first;
    const float perLine = d.srcH / lines;
    const float3 a = blendAt(t, sx, (first + 0.5f) * perLine), b = blendAt(t, sx, (first + 1.5f) * perLine);
    const float la = clamp(luma(a), 0.0f, 1.0f), lb = clamp(luma(b), 0.0f, 1.0f);
    const float wa = 0.29f + 0.12f * la, wb = 0.29f + 0.12f * lb, g = 1.0f - f;
    const float ha = exp(-f * f / (2.0f * wa * wa)), hb = exp(-g * g / (2.0f * wb * wb));
    float3 c = (a * ha + b * hb) * k + (a * g + b * f) * (1.0f - k);
    // Red to one side, blue to the other, more so away from the middle.
    const float off = (0.35f + 1.1f * abs(cx)) * k, light = ha + hb;
    const float3 mid = a * g + b * f;
    const float share = light * k + 1.0f - k;
    c.x += (blendAt(t, sx - off, sy).x - mid.x) * 0.8f * share;
    c.z += (blendAt(t, sx + off, sy).z - mid.z) * 0.8f * share;
    c = max(c, float3{0.0f, 0.0f, 0.0f});
    // Stripes, broken up like bricks; bright light drowns them.
    const float l = clamp(luma(c), 0.0f, 1.0f), period = d.dstH >= 850.0f ? 6.0f : 4.0f, p = px / period;
    const float m = 0.62f * k * (1.0f - 0.42f * l);
    c = c * float3{1.0f - m * (1.0f - wave(p)), 1.0f - m * (1.0f - wave(p - 0.3333f)), 1.0f - m * (1.0f - wave(p - 0.6667f))};
    const float brick = floor(p + 0.1667f), odd = brick - 2.0f * floor(brick * 0.5f);
    c = c * (1.0f - 0.16f * k * (1.0f - l) * ramp(0.75f, 1.0f, wave(py / (period * 2.0f) + 0.5f * odd)));
    c = c * (1.0f + (0.72f - 0.50f * l) * k);
    if (d.sharp > 0.0f) c = c + glow(t, sx, sy) * (float3{1.0f, 1.0f, 1.0f} - min(c, float3{1.0f, 1.0f, 1.0f})) * (0.42f * k * (1.0f - 0.6f * l));
    // A faint band drifts down the picture, and the glass is a little darker at its edge.
    const float band = v - d.time * 0.11f;
    c = c * (1.0f + 0.022f * k * (wave(band) * 2.0f - 1.0f));
    const float edge_ = ramp(0.0f, 0.10f, min(ax, ay));
    return c * ((1.0f - 0.15f * k * (xx + yy)) * (1.0f - 0.30f * k * (1.0f - edge_)) * inside);
}

inline float3 videoTape(texture2d<float> t, DisplayInfo d, float px, float py) {
    const float k = d.amount, u = px / d.dstW, v = py / d.dstH, sy = v * d.srcH;
    const float line = floor(v * 240.0f), tick = floor(d.time * 12.0f);
    // Lines waver a little; the bottom ones, where the heads switch, a lot.
    float shift = (grain(line, tick, 1.0f) - 0.5f) * 0.9f + sin(v * 9.0f + d.time * 1.7f) * 0.6f;
    const float foot = ramp(0.972f, 0.985f, v);
    shift += foot * (14.0f + 22.0f * grain(floor(line * 0.5f), tick, 2.0f));
    const float sx = u * d.srcW + shift * k;
    // Brightness is soft, colour much softer and a little late.
    const float3 a = blendAt(t, sx - 1.1f * k, sy), b = blendAt(t, sx, sy), c = blendAt(t, sx + 1.1f * k, sy);
    float y = luma(a) * 0.3f + luma(b) * 0.4f + luma(c) * 0.3f;
    const float w = 2.6f * k, late = 2.2f * k;
    const float3 e = blendAt(t, sx - late - w * 2.0f, sy) + blendAt(t, sx - late - w, sy + k) + blendAt(t, sx - late, sy)
                   + blendAt(t, sx - late + w, sy - k) + blendAt(t, sx - late + w * 2.0f, sy);
    const float3 tint = e * 0.2f;
    const float ty = luma(tint);
    y += (grain(floor(px * 0.34f), floor(py * 0.5f), tick) - 0.5f) * (0.055f + 0.35f * foot) * k;
    // Now and then a short white streak where the tape has a flaw.
    const float flaw = grain(line, tick, 5.0f), from = grain(line, tick, 6.0f);
    if (flaw > 0.9975f && u > from && u < from + 0.09f) y += 0.35f * k * (1.0f - (u - from) / 0.09f);
    y = y * (1.0f - 0.10f * k) + 0.045f * k;
    float3 o = float3{y, y, y} + (tint - float3{ty, ty, ty}) * (1.0f - 0.12f * k);
    o = o * float3{1.0f + 0.03f * k, 1.0f - 0.01f * k, 1.0f + 0.02f * k};
    return o * (1.0f - 0.10f * k * (1.0f - wave(v * d.dstH / linePixels(d) - 0.5f)));
}

inline float3 bigPixels(texture2d<float> t, DisplayInfo d, float px, float py) {
    const float n = linePixels(d), k = d.amount;
    const int cx = int(floor(px / n)), cy = int(floor(py / n));
    const float stepX = n * d.srcW / d.dstW, stepY = n * d.srcH / d.dstH, x0 = float(cx) * stepX, y0 = float(cy) * stepY;
    const float3 c = (blendAt(t, x0 + stepX * 0.27f, y0 + stepY * 0.27f) + blendAt(t, x0 + stepX * 0.73f, y0 + stepY * 0.27f)
                    + blendAt(t, x0 + stepX * 0.27f, y0 + stepY * 0.73f) + blendAt(t, x0 + stepX * 0.73f, y0 + stepY * 0.73f)) * 0.25f;
    const float g = luma(c), pattern = dither(cx, cy);
    if (d.style < 4.5f) {                                               // few colours, mixed by a pattern of dots
        const float3 grey = float3{g, g, g}, rich = grey + (c - grey) * (1.0f + 0.22f * k);
        const float steps = 17.0f - 7.0f * k;
        const float3 q = rich * steps + float3{1.0f, 1.0f, 1.0f} * (pattern * 0.55f + 0.5f);
        return min(max(float3{floor(q.x), floor(q.y), floor(q.z)} * (1.0f / steps), float3{0.0f, 0.0f, 0.0f}), float3{1.0f, 1.0f, 1.0f});
    }
    // Four shades on a small green screen, with the gaps between its dots showing.
    const float shade = clamp(floor(clamp(sqrt(g) * 1.45f - 0.36f, 0.0f, 1.0f) * 3.0f + pattern * 0.6f + 0.5f), 0.0f, 3.0f) / 3.0f;
    const float3 ink = float3{0.070f, 0.140f, 0.090f}, paper = float3{0.760f, 0.810f, 0.450f};
    float3 o = ink + (paper - ink) * shade;
    const float fx = px - float(cx) * n, fy = py - float(cy) * n;
    if (fx < 1.0f || fy < 1.0f) o = o + (paper * 0.86f - o) * (0.34f * k);
    return o;
}

inline float3 retro(texture2d<float> t, DisplayInfo d, float px, float py) {
    if (d.style > 2.5f && d.style < 3.5f) return videoTape(t, d, px, py);
    if (d.style > 3.5f && d.style < 5.5f) return bigPixels(t, d, px, py);
    if (d.style > 6.5f) return crtTv(t, d, px, py);
    return tube(t, d, px, py);
}
// ENTRY POINTS

fragment float4 smoothPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    return float4(smoothEdges(t, d, int(v.pos.x), int(v.pos.y)), 1.0f);
}
fragment float4 enlargePass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    return float4(enlarge(t, d, v.pos.x, v.pos.y), 1.0f);
}
// Plain blending between the four nearest pixels: for a hot phone.
fragment float4 softPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    const float sx = v.pos.x * d.srcW / d.dstW - 0.5f, sy = v.pos.y * d.srcH / d.dstH - 0.5f;
    const float bx = floor(sx), by = floor(sy);
    const int x = int(bx), y = int(by);
    const float fx = sx - bx, fy = sy - by;
    const float3 top = at(t, x, y) * (1.0f - fx) + at(t, x + 1, y) * fx;
    const float3 low = at(t, x, y + 1) * (1.0f - fx) + at(t, x + 1, y + 1) * fx;
    return float4(top * (1.0f - fy) + low * fy, 1.0f);
}
fragment float4 retroPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    return float4(retro(t, d, v.pos.x, v.pos.y), 1.0f);
}
// The picture as it is, in squares (for comparison).
fragment float4 plainPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    return float4(at(t, int(v.pos.x * d.srcW / d.dstW), int(v.pos.y * d.srcH / d.dstH)), 1.0f);
}
fragment float4 sharpenPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    return float4(sharpen(t, d, int(v.pos.x), int(v.pos.y)), 1.0f);
}
)MSL";
