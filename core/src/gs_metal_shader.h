// The GS compute kernel (Metal Shading Language), used by gs_metal.mm.
#pragma once

static const char* const kGsShader = R"MSL(
#include <metal_stdlib>
using namespace metal;
#if __METAL_VERSION__ >= 320
#pragma METAL fp math_mode(safe)
#pragma METAL fp contract(off)
#endif

struct GpuState {
    uint flags; int scx0, scx1, scy0, scy1;
    uint tbp, tbw, tpsm, cpsm, csa, tfx; int tw, th; uint wmS, wmT; int minU, maxU, minV, maxV;
    float scaleU, scaleV; uint ta0, ta1; uint atst, afail; int aref; uint ztst;
    uint fbp, fbw, fpsm, fbmsk, zbp, zpsm; uint A, B, C, D; int fix, fogR, fogG, fogB;
    uint pal; uint texaLo, texaHi;
    uint texOff, texW, texIndexed;
};
struct GpuPrim {
    uint type, state; int x0, y0, x1, y1;
    float e[3][4]; uint tl;
    float pr[3], pg[3], pb[3], pa[3], ps[3], pt[3], pq[3], pu[3], pv[3], pf[3];
    uint zbLo, zbHi, zxLo, zxHi, zyLo, zyHi;
    uint flatRgba, flatFog;
    float sLx, sTy, sInvX, sInvY, sLu, sRu, sTv, sDv, sLs, sRs, sTt, sDt, sQ;
    uint sZ; uint pad[2];
};
struct RunInfo { int left, top, right, bottom; uint tilesX; uint pad[3]; };

constant uint kTme = 1u, kFst = 2u, kFge = 4u, kAbe = 8u, kLinear = 16u, kTcc = 32u, kAem = 64u, kPabe = 128u,
              kFba = 256u, kColclamp = 512u, kAte = 1024u, kDate = 2048u, kDatm = 4096u, kZte = 8192u,
              kZmsk = 16384u, kFb16 = 32768u, kGouraud = 65536u, kTexVram = 131072u;
constant uint PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A, PSMT8 = 0x13, PSMT4 = 0x14,
              PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C, PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A;
constant uint kVramWords = 1u << 20;

constant uchar kBlock32[4][8] = {{0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31}};
constant uchar kBlockZ32[4][8] = {{24,25,28,29,8,9,12,13},{26,27,30,31,10,11,14,15},{16,17,20,21,0,1,4,5},{18,19,22,23,2,3,6,7}};
constant uchar kColumn32[8][8] = {{0,1,4,5,8,9,12,13},{2,3,6,7,10,11,14,15},{16,17,20,21,24,25,28,29},{18,19,22,23,26,27,30,31},
                                  {32,33,36,37,40,41,44,45},{34,35,38,39,42,43,46,47},{48,49,52,53,56,57,60,61},{50,51,54,55,58,59,62,63}};
constant uchar kBlock16[4][8][4] = {
    {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
     {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}},       // CT16
    {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
     {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}},           // CT16S
    {{24, 26, 16, 18}, {25, 27, 17, 19}, {28, 30, 20, 22}, {29, 31, 21, 23},
     {8, 10, 0, 2}, {9, 11, 1, 3}, {12, 14, 4, 6}, {13, 15, 5, 7}},                 // Z16
    {{24, 26, 8, 10}, {25, 27, 9, 11}, {16, 18, 0, 2}, {17, 19, 1, 3},
     {28, 30, 12, 14}, {29, 31, 13, 15}, {20, 22, 4, 6}, {21, 23, 5, 7}}};
constant uchar kColumn16[8][16] = {
    {0,2,8,10,16,18,24,26,1,3,9,11,17,19,25,27},{4,6,12,14,20,22,28,30,5,7,13,15,21,23,29,31},
    {32,34,40,42,48,50,56,58,33,35,41,43,49,51,57,59},{36,38,44,46,52,54,60,62,37,39,45,47,53,55,61,63},
    {64,66,72,74,80,82,88,90,65,67,73,75,81,83,89,91},{68,70,76,78,84,86,92,94,69,71,77,79,85,87,93,95},
    {96,98,104,106,112,114,120,122,97,99,105,107,113,115,121,123},{100,102,108,110,116,118,124,126,101,103,109,111,117,119,125,127}};
constant uchar kColumn8[8][16] = {
    {0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54},
    {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
    {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23},
    {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31},
    {96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86},
    {104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94},
    {65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119},
    {73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127}};
constant uchar kColumn4[8][32] = {
    {0,8,32,40,64,72,96,104,2,10,34,42,66,74,98,106,4,12,36,44,68,76,100,108,6,14,38,46,70,78,102,110},
    {16,24,48,56,80,88,112,120,18,26,50,58,82,90,114,122,20,28,52,60,84,92,116,124,22,30,54,62,86,94,118,126},
    {65,73,97,105,1,9,33,41,67,75,99,107,3,11,35,43,69,77,101,109,5,13,37,45,71,79,103,111,7,15,39,47},
    {81,89,113,121,17,25,49,57,83,91,115,123,19,27,51,59,85,93,117,125,21,29,53,61,87,95,119,127,23,31,55,63},
    {192,200,224,232,128,136,160,168,194,202,226,234,130,138,162,170,196,204,228,236,132,140,164,172,198,206,230,238,134,142,166,174},
    {208,216,240,248,144,152,176,184,210,218,242,250,146,154,178,186,212,220,244,252,148,156,180,188,214,222,246,254,150,158,182,190},
    {129,137,161,169,193,201,225,233,131,139,163,171,195,203,227,235,133,141,165,173,197,205,229,237,135,143,167,175,199,207,231,239},
    {145,153,177,185,209,217,241,249,147,155,179,187,211,219,243,251,149,157,181,189,213,221,245,253,151,159,183,191,215,223,247,255}};

inline uint addr32(uint bp, uint bw, uint x, uint y) {
    if (!bw) bw = 1;
    const uint page = (x >> 6) + (y >> 5) * bw;
    return (bp * 64 + page * 2048 + uint(kBlock32[(y >> 3) & 3][(x >> 3) & 7]) * 64 + uint(kColumn32[y & 7][x & 7])) & (kVramWords - 1);
}
inline uint addr32Z(uint bp, uint bw, uint x, uint y) {
    if (!bw) bw = 1;
    const uint page = (x >> 6) + (y >> 5) * bw;
    return (bp * 64 + page * 2048 + uint(kBlockZ32[(y >> 3) & 3][(x >> 3) & 7]) * 64 + uint(kColumn32[y & 7][x & 7])) & (kVramWords - 1);
}
inline uint addr16(uint bp, uint bw, uint x, uint y, int variant) {
    if (!bw) bw = 1;
    const uint page = (x >> 6) + (y >> 6) * bw;
    return (bp * 128 + page * 4096 + uint(kBlock16[variant][(y >> 3) & 7][(x >> 4) & 3]) * 128 + uint(kColumn16[y & 7][x & 15])) & (kVramWords * 2 - 1);
}
inline uint addr8(uint bp, uint bw, uint x, uint y) {
    bw = max(1u, bw >> 1);
    const uint page = (x >> 7) + (y >> 6) * bw;
    const uint col = uint(kColumn8[y & 7][x & 15]) + ((y & 8) ? 128u : 0u);
    return (bp * 256 + page * 8192 + uint(kBlock32[(y >> 4) & 3][(x >> 4) & 7]) * 256 + col) & (kVramWords * 4 - 1);
}
inline uint addr4(uint bp, uint bw, uint x, uint y) {
    bw = max(1u, bw >> 1);
    const uint page = (x >> 7) + (y >> 7) * bw;
    const uint col = uint(kColumn4[y & 7][x & 31]) + ((y & 8) ? 256u : 0u);
    return (bp * 512 + page * 16384 + uint(kBlock16[0][(y >> 4) & 7][(x >> 5) & 3]) * 512 + col) & (kVramWords * 8 - 1);
}

inline uint readPixel(device const uint* vram, uint psm, uint bp, uint bw, uint x, uint y) {
    switch (psm) {
    case PSMCT32: return vram[addr32(bp, bw, x, y)];
    case PSMCT24: return vram[addr32(bp, bw, x, y)] & 0xFFFFFFu;
    case PSMZ32: return vram[addr32Z(bp, bw, x, y)];
    case PSMZ24: return vram[addr32Z(bp, bw, x, y)] & 0xFFFFFFu;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: {
        const int var = psm == PSMCT16 ? 0 : psm == PSMCT16S ? 1 : psm == PSMZ16 ? 2 : 3;
        const uint h = addr16(bp, bw, x, y, var);
        return (vram[h >> 1] >> ((h & 1) * 16)) & 0xFFFFu; }
    case PSMT8: { const uint b = addr8(bp, bw, x, y); return (vram[b >> 2] >> ((b & 3) * 8)) & 0xFFu; }
    case PSMT4: { const uint n = addr4(bp, bw, x, y); return (vram[n >> 3] >> ((n & 7) * 4)) & 0xFu; }
    case PSMT8H: return vram[addr32(bp, bw, x, y)] >> 24;
    case PSMT4HL: return (vram[addr32(bp, bw, x, y)] >> 24) & 0xFu;
    case PSMT4HH: return vram[addr32(bp, bw, x, y)] >> 28;
    default: return vram[addr32(bp, bw, x, y)];
    }
}
// Formats where neighbouring pixels share a word are merged atomically.
inline void writePixel(device uint* vram, device atomic_uint* va, uint psm, uint bp, uint bw, uint x, uint y, uint v) {
    switch (psm) {
    case PSMCT32: vram[addr32(bp, bw, x, y)] = v; break;
    case PSMCT24: { const uint w = addr32(bp, bw, x, y); vram[w] = (vram[w] & 0xFF000000u) | (v & 0xFFFFFFu); break; }
    case PSMZ32: vram[addr32Z(bp, bw, x, y)] = v; break;
    case PSMZ24: { const uint w = addr32Z(bp, bw, x, y); vram[w] = (vram[w] & 0xFF000000u) | (v & 0xFFFFFFu); break; }
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: {
        const int var = psm == PSMCT16 ? 0 : psm == PSMCT16S ? 1 : psm == PSMZ16 ? 2 : 3;
        const uint h = addr16(bp, bw, x, y, var);
        const uint sh = (h & 1) * 16;
        atomic_fetch_and_explicit(&va[h >> 1], ~(0xFFFFu << sh), memory_order_relaxed);
        atomic_fetch_or_explicit(&va[h >> 1], (v & 0xFFFFu) << sh, memory_order_relaxed);
        break; }
    case PSMT8: { const uint b = addr8(bp, bw, x, y); const uint sh = (b & 3) * 8;
        atomic_fetch_and_explicit(&va[b >> 2], ~(0xFFu << sh), memory_order_relaxed);
        atomic_fetch_or_explicit(&va[b >> 2], (v & 0xFFu) << sh, memory_order_relaxed); break; }
    case PSMT4: { const uint n = addr4(bp, bw, x, y); const uint sh = (n & 7) * 4;
        atomic_fetch_and_explicit(&va[n >> 3], ~(0xFu << sh), memory_order_relaxed);
        atomic_fetch_or_explicit(&va[n >> 3], (v & 0xFu) << sh, memory_order_relaxed); break; }
    case PSMT8H: { const uint w = addr32(bp, bw, x, y); vram[w] = (vram[w] & 0x00FFFFFFu) | (v << 24); break; }
    case PSMT4HL: { const uint w = addr32(bp, bw, x, y); vram[w] = (vram[w] & ~0x0F000000u) | ((v << 24) & 0x0F000000u); break; }
    case PSMT4HH: { const uint w = addr32(bp, bw, x, y); vram[w] = (vram[w] & ~0xF0000000u) | ((v << 28) & 0xF0000000u); break; }
    default: vram[addr32(bp, bw, x, y)] = v; break;
    }
}

inline int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
inline uint expand16(uint v, uint texaLo, uint texaHi, bool useTexa) {
    const uint r = (v & 31) << 3, g = ((v >> 5) & 31) << 3, b = ((v >> 10) & 31) << 3;
    uint a;
    if (!useTexa) a = (v & 0x8000u) ? 0x80u : 0u;
    else if (v & 0x8000u) a = texaHi & 255u;
    else a = (((texaLo >> 15) & 1u) && !(v & 0x7FFFu)) ? 0u : (texaLo & 255u);
    return r | (g << 8) | (b << 16) | (a << 24);
}
inline uint pack16(uint c) {
    return ((c >> 3) & 31) | (((c >> 11) & 31) << 5) | (((c >> 19) & 31) << 10) | ((c >> 31) ? 0x8000u : 0u);
}
inline int wrapCoord(int c, uint mode, int size, int mn, int mx) {
    switch (mode) {
    case 0: return c & (size - 1);
    case 1: return c < 0 ? 0 : c >= size ? size - 1 : c;
    case 2: return c < mn ? mn : c > mx ? mx : c;
    default: return (c & mn) | mx;
    }
}
// A texel from the decoded texture (GS::texelFast), indexed formats through the palette;
// or, for kTexVram, straight from VRAM (GS::texelVram: textures the game keeps drawing into).
inline uint texel(device const uint* vram, device const uint* texels, device const GpuState& p, device const uint* pal, int u, int v) {
    u = wrapCoord(u, p.wmS, p.tw, p.minU, p.maxU);
    v = wrapCoord(v, p.wmT, p.th, p.minV, p.maxV);
    if (p.flags & kTexVram) {
        const uint ux = uint(u) & 2047u, vy = uint(v) & 2047u;
        const uint raw = readPixel(vram, p.tpsm, p.tbp, p.tbw, ux, vy);
        switch (p.tpsm) {
        case PSMCT32: case PSMZ32: return raw;
        case PSMCT24: case PSMZ24: return raw | ((((p.flags & kAem) != 0) && raw == 0u) ? 0u : (p.ta0 << 24));
        case PSMT8: case PSMT8H: return pal[raw];
        case PSMT4: case PSMT4HL: case PSMT4HH: return pal[(p.csa * 16 + raw) & 255u];
        default: return expand16(raw, p.texaLo, p.texaHi, true);   // 16-bit
        }
    }
    u = min(u, p.tw - 1); v = min(v, p.th - 1);              // a region clamp can reach past the texture
    const uint t = texels[p.texOff + uint(v) * p.texW + uint(u)];
    if (!p.texIndexed) return t;
    uint idx = t;
    if (p.tpsm == PSMT4 || p.tpsm == PSMT4HL || p.tpsm == PSMT4HH) idx = (p.csa * 16 + idx) & 255u;
    return pal[idx];
}
inline uint sampleTex(device const uint* vram, device const uint* texels, device const GpuState& p, device const uint* pal, float u, float v) {
    if (!(p.flags & kLinear)) return texel(vram, texels, p, pal, int(floor(u)), int(floor(v)));
    u -= 0.5f; v -= 0.5f;
    const int iu = int(floor(u)), iv = int(floor(v));
    const int fu = int((u - float(iu)) * 256.0f), fv = int((v - float(iv)) * 256.0f);
    const uint4 t00 = uint4(as_type<uchar4>(texel(vram, texels, p, pal, iu, iv)));
    const uint4 t10 = uint4(as_type<uchar4>(texel(vram, texels, p, pal, iu + 1, iv)));
    const uint4 t01 = uint4(as_type<uchar4>(texel(vram, texels, p, pal, iu, iv + 1)));
    const uint4 t11 = uint4(as_type<uchar4>(texel(vram, texels, p, pal, iu + 1, iv + 1)));
    const uint wu0 = uint(256 - fu), wu1 = uint(fu), wv0 = uint(256 - fv), wv1 = uint(fv);
    const uint4 A = t00 * wu0 + t10 * wu1, B = t01 * wu0 + t11 * wu1;
    const uint4 c = (A * wv0 + B * wv1 + 32768u) >> 16;
    return (c.x & 255u) | ((c.y & 255u) << 8) | ((c.z & 255u) << 16) | ((c.w & 255u) << 24);
}

// GS::drawPixelT<0> (the general path).
inline void drawPixel(device uint* vram, device atomic_uint* va, device const GpuState& p, device const uint* pal, device const uint* texels,
                      int x, int y, uint z, int r, int g, int b, int a, float s, float t, float q, float u, float v, int fog) {
    if (x < p.scx0 || x > p.scx1 || y < p.scy0 || y > p.scy1) return;
    if (x < 0 || y < 0 || x >= 2048 || y >= 2048) return;
    const uint ux = uint(x), uy = uint(y);
    const bool fb16 = (p.flags & kFb16) != 0;
    const uint dst = readPixel(vram, p.fpsm, p.fbp, p.fbw, ux, uy);
    if (p.flags & kDate) {
        const bool bit = fb16 ? ((dst >> 15) & 1u) != 0 : ((dst >> 31) & 1u) != 0;
        if (bit != ((p.flags & kDatm) != 0)) return;
    }
    uint zz = z;
    if (p.flags & kZte) {
        if (p.zpsm == PSMZ24) zz = min(z, 0xFFFFFFu);
        else if (p.zpsm == PSMZ16 || p.zpsm == PSMZ16S) zz = min(z, 0xFFFFu);
        switch (p.ztst) {
        case 0: return;
        case 1: break;
        case 2: if (zz < readPixel(vram, p.zpsm, p.zbp, p.fbw, ux, uy)) return; break;
        default: if (zz <= readPixel(vram, p.zpsm, p.zbp, p.fbw, ux, uy)) return; break;
        }
    }
    int cr = r, cg = g, cb = b, ca = a;
    if (p.flags & kTme) {
        if (!(p.flags & kFst)) {
            const float iq = q != 0 ? precise::divide(1.0f, q) : 0.0f;
            u = s * iq * p.scaleU;
            v = t * iq * p.scaleV;
        }
        const uint tx = sampleTex(vram, texels, p, pal, u, v);
        const int tr = int(tx & 255u), tg = int((tx >> 8) & 255u), tb = int((tx >> 16) & 255u), ta = int(tx >> 24);
        const bool tcc = (p.flags & kTcc) != 0;
        switch (p.tfx) {
        case 0: cr = (cr * tr) >> 7; cg = (cg * tg) >> 7; cb = (cb * tb) >> 7; if (tcc) ca = (ca * ta) >> 7; break;
        case 1: cr = tr; cg = tg; cb = tb; if (tcc) ca = ta; break;
        case 2: cr = ((cr * tr) >> 7) + ca; cg = ((cg * tg) >> 7) + ca; cb = ((cb * tb) >> 7) + ca; if (tcc) ca = ta + ca; break;
        default: cr = ((cr * tr) >> 7) + ca; cg = ((cg * tg) >> 7) + ca; cb = ((cb * tb) >> 7) + ca; if (tcc) ca = ta; break;
        }
        cr = clamp8(cr); cg = clamp8(cg); cb = clamp8(cb); ca = clamp8(ca);
    }
    if (p.flags & kFge) {
        cr = (fog * cr + (255 - fog) * p.fogR) >> 8; cg = (fog * cg + (255 - fog) * p.fogG) >> 8; cb = (fog * cb + (255 - fog) * p.fogB) >> 8;
    }
    bool writeFb = true, writeZ = true, writeAlpha = true;
    if (p.flags & kAte) {
        bool pass;
        switch (p.atst) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = ca < p.aref; break;
        case 3: pass = ca <= p.aref; break;
        case 4: pass = ca == p.aref; break;
        case 5: pass = ca >= p.aref; break;
        case 6: pass = ca > p.aref; break;
        default: pass = ca != p.aref; break;
        }
        if (!pass) {
            switch (p.afail) {
            case 0: return;
            case 1: writeZ = false; break;
            case 2: writeFb = false; break;
            default: writeZ = false; writeAlpha = false; break;
            }
        }
    }
    if ((p.flags & kZte) && writeZ && !(p.flags & kZmsk)) writePixel(vram, va, p.zpsm, p.zbp, p.fbw, ux, uy, zz);
    if (!writeFb) return;
    uint d = fb16 ? expand16(dst, 0, 0, false) : dst;
    if (p.fpsm == PSMCT24) d |= 0x80u << 24;
    if ((p.flags & kAbe) && (!(p.flags & kPabe) || (ca & 0x80))) {
        const int dr = int(d & 255u), dg = int((d >> 8) & 255u), db = int((d >> 16) & 255u), da = int(d >> 24);
        const int cc = p.C == 0 ? ca : p.C == 1 ? da : p.fix;
        const int vr[4] = {cr, dr, 0, 0}, vg[4] = {cg, dg, 0, 0}, vb[4] = {cb, db, 0, 0};
        cr = (((vr[p.A & 3] - vr[p.B & 3]) * cc) >> 7) + vr[p.D & 3];
        cg = (((vg[p.A & 3] - vg[p.B & 3]) * cc) >> 7) + vg[p.D & 3];
        cb = (((vb[p.A & 3] - vb[p.B & 3]) * cc) >> 7) + vb[p.D & 3];
    }
    if (p.flags & kColclamp) { cr = clamp8(cr); cg = clamp8(cg); cb = clamp8(cb); }
    else { cr &= 255; cg &= 255; cb &= 255; }
    if (p.flags & kFba) ca |= 0x80;
    uint out = uint(cr) | (uint(cg) << 8) | (uint(cb) << 16) | (uint(ca & 255) << 24);
    if (!writeAlpha) out = (out & 0xFFFFFFu) | (d & 0xFF000000u);
    if (fb16) { out = pack16(out); out = (out & ~p.fbmsk) | (dst & p.fbmsk & 0xFFFFu); }
    else out = (out & ~p.fbmsk) | (dst & p.fbmsk);
    writePixel(vram, va, p.fpsm, p.fbp, p.fbw, ux, uy, out);
}

inline long fix64(uint lo, uint hi) { return long(ulong(lo) | (ulong(hi) << 32)); }

kernel void drawRun(device uint* vram [[buffer(0)]], device atomic_uint* va [[buffer(1)]],
                    constant RunInfo& run [[buffer(2)]], device const GpuState* states [[buffer(3)]],
                    device const GpuPrim* prims [[buffer(4)]], device const uint* pals [[buffer(5)]],
                    device const uint* tileStart [[buffer(6)]], device const uint* tileList [[buffer(7)]],
                    device const uint* texels [[buffer(8)]],
                    uint2 gid [[thread_position_in_grid]]) {
    const int x = run.left + int(gid.x), y = run.top + int(gid.y);
    if (x >= run.right || y >= run.bottom) return;
    const uint tile = (gid.y >> 5) * run.tilesX + (gid.x >> 5);
    const float px = float(x), py = float(y);
    for (uint k = tileStart[tile]; k < tileStart[tile + 1]; ++k) {
        device const GpuPrim& pr = prims[tileList[k]];
        if (x < pr.x0 || x >= pr.x1 || y < pr.y0 || y >= pr.y1) continue;
        device const GpuState& st = states[pr.state];
        device const uint* pal = pals + st.pal * 256;
        if (pr.type == 0) {
            const float w0 = pr.e[0][2] * (py - pr.e[0][1]) - pr.e[0][3] * (px - pr.e[0][0]);
            const float w1 = pr.e[1][2] * (py - pr.e[1][1]) - pr.e[1][3] * (px - pr.e[1][0]);
            const float w2 = pr.e[2][2] * (py - pr.e[2][1]) - pr.e[2][3] * (px - pr.e[2][0]);
            const bool tl0 = (pr.tl & 1u) != 0, tl1 = (pr.tl & 2u) != 0, tl2 = (pr.tl & 4u) != 0;
            const bool inside = !(w0 < 0 || w1 < 0 || w2 < 0) && !((w0 == 0 && !tl0) || (w1 == 0 && !tl1) || (w2 == 0 && !tl2));
            if (!inside) continue;
            uint z = 0;
            if ((st.flags & kZte) && (st.ztst >= 2 || !(st.flags & kZmsk))) {
                const long zf = fix64(pr.zbLo, pr.zbHi) + fix64(pr.zxLo, pr.zxHi) * long(x) + fix64(pr.zyLo, pr.zyHi) * long(y);
                z = zf <= 0 ? 0u : zf >= (long(0xFFFFFFFFu) << 16) ? 0xFFFFFFFFu : uint(zf >> 16);
            }
            int r, g, b, a;
            if (st.flags & kGouraud) {
                r = clamp8(int(pr.pr[0] + pr.pr[1] * px + pr.pr[2] * py)); g = clamp8(int(pr.pg[0] + pr.pg[1] * px + pr.pg[2] * py));
                b = clamp8(int(pr.pb[0] + pr.pb[1] * px + pr.pb[2] * py)); a = clamp8(int(pr.pa[0] + pr.pa[1] * px + pr.pa[2] * py));
            } else {
                r = int(pr.flatRgba & 255u); g = int((pr.flatRgba >> 8) & 255u); b = int((pr.flatRgba >> 16) & 255u); a = int(pr.flatRgba >> 24);
            }
            float s = 0, t = 0, q = 1, u = 0, v = 0;
            if (st.flags & kTme) {
                if (st.flags & kFst) { u = pr.pu[0] + pr.pu[1] * px + pr.pu[2] * py; v = pr.pv[0] + pr.pv[1] * px + pr.pv[2] * py; }
                else { s = pr.ps[0] + pr.ps[1] * px + pr.ps[2] * py; t = pr.pt[0] + pr.pt[1] * px + pr.pt[2] * py; q = pr.pq[0] + pr.pq[1] * px + pr.pq[2] * py; }
            }
            const int fog = (st.flags & kFge) ? clamp8(int(pr.pf[0] + pr.pf[1] * px + pr.pf[2] * py)) : 0;
            drawPixel(vram, va, st, pal, texels, x, y, z, r, g, b, a, s, t, q, u, v, fog);
        } else {
            const float fy = ((float(y) * 16.0f) - pr.sTy) * pr.sInvY;
            const float fx = ((float(x) * 16.0f) - pr.sLx) * pr.sInvX;
            float u = 0, v = 0, s = 0, tq = 0, q = 1;
            if (st.flags & kFst) {
                u = (pr.sLu + (pr.sRu - pr.sLu) * fx) * 0.0625f;
                v = (pr.sTv + (pr.sDv - pr.sTv) * fy) * 0.0625f;
            } else {
                s = pr.sLs + (pr.sRs - pr.sLs) * fx;
                tq = pr.sTt + (pr.sDt - pr.sTt) * fy;
                q = pr.sQ;
            }
            drawPixel(vram, va, st, pal, texels, x, y, pr.sZ, int(pr.flatRgba & 255u), int((pr.flatRgba >> 8) & 255u),
                      int((pr.flatRgba >> 16) & 255u), int(pr.flatRgba >> 24), s, tq, q, u, v, int(pr.flatFog));
        }
    }
}
)MSL";
