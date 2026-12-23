// The picture on its way to the screen (Metal Shading Language), used by GameDisplay.mm.
//   smoothEdges  at the game's own resolution: takes out colour bands, finds stair-steps
//                and blends them away
//   enlarge      to screen size: 12 nearby pixels weighted along the local edge direction,
//                so edges stay lines instead of turning into squares or blur
//   sharpen      a little contrast back, limited so that no halos appear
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
struct DisplayInfo { float srcW, srcH, dstW, dstH, sharp, pad0, pad1, pad2; };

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

inline float3 smoothEdges(texture2d<float> t, int x, int y) {
    const float3 raw = at(t, x, y);
    const float3 c = withoutBands(t, raw, x, y);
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
    const float3 b = at(t, x, y - 1), c = at(t, x + 1, y - 1);
    const float3 e = at(t, x - 1, y), f = at(t, x, y), g = at(t, x + 1, y), h = at(t, x + 2, y);
    const float3 i = at(t, x - 1, y + 1), j = at(t, x, y + 1), k = at(t, x + 1, y + 1), l = at(t, x + 2, y + 1);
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
// ENTRY POINTS

fragment float4 smoothPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]]) {
    return float4(smoothEdges(t, int(v.pos.x), int(v.pos.y)), 1.0f);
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
// The picture as it is, in squares (for comparison).
fragment float4 plainPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    return float4(at(t, int(v.pos.x * d.srcW / d.dstW), int(v.pos.y * d.srcH / d.dstH)), 1.0f);
}
fragment float4 sharpenPass(VOut v [[stage_in]], texture2d<float> t [[texture(0)]], constant DisplayInfo& d [[buffer(0)]]) {
    return float4(sharpen(t, d, int(v.pos.x), int(v.pos.y)), 1.0f);
}
)MSL";
