// The GS compute kernel (Metal Shading Language), used by gs_metal.mm.
#pragma once

static const char* const kGsShader = R"MSL(
#include <metal_stdlib>
using namespace metal;
#if __METAL_VERSION__ >= 320
#pragma METAL fp math_mode(safe)
#pragma METAL fp contract(off)
#endif

// Layouts shared with gs_gpu.h.
struct GpuState {
    uint flags, mode, target, pal;
    uint fbp, fbw, zbp, fbmsk;
    uint texOff, texW; int tw, th;
    int minU, maxU, minV, maxV;
    float scaleU, scaleV; uint fmt, misc;
    uint fog, tbp, tbw, texaLo;
    uint texaHi, pad0, pad1, pad2;
};
struct GpuPrim {
    int x0, y0, x1, y1;
    uint type, state, tl, flatRgba;
    float e[3][4];
    uint zbLo, zbHi, zxLo, zxHi, zyLo, zyHi, flatFog, sZ;
    float pr[3], pg[3], pb[3], pa[3], ps[3], pt[3], pq[3], pf[3];
};
struct RunInfo { int left, top; uint tilesX, tilesY; };

constant uint kTme = 1u, kFst = 2u, kFge = 4u, kAbe = 8u, kLinear = 16u, kTcc = 32u, kAem = 64u, kPabe = 128u,
              kFba = 256u, kColclamp = 512u, kAte = 1024u, kDate = 2048u, kDatm = 4096u, kZte = 8192u,
              kZmsk = 16384u, kFb16 = 32768u, kGouraud = 65536u, kTexVram = 131072u,
              kTexSnap = 262144u, kTexIndexed = 524288u, kAlias = 1048576u, kTexSelf = 2097152u;
// FEATURES (gpuFeatures in gs_gpu.h): what this version of the kernel can meet. The rest is
// left out by the compiler.
constant uint kFeatures [[function_constant(0)]];
constant uint kFlagBits = 0x3FFFFFu;
#define ONLY_TRI ((kFeatures & (1u << 25)) == 0u)
#define ONLY_SPRITE ((kFeatures & (1u << 24)) == 0u)
#define ONLY_WIDE ((kFeatures & (1u << 26)) == 0u)
#define NO_REGION ((kFeatures & (1u << 27)) == 0u)
#define ONE_TARGET ((kFeatures & (1u << 28)) == 0u)
constant uint PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A, PSMT8 = 0x13, PSMT4 = 0x14,
              PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C, PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A;
constant uint kVramWords = 1u << 20;

constant uchar kBlock32[4][8] = {{0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31}};
constant uchar kBlock16[4][8][4] = {
    {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
     {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}},       // CT16
    {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
     {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}},           // CT16S
    {{24, 26, 16, 18}, {25, 27, 17, 19}, {28, 30, 20, 22}, {29, 31, 21, 23},
     {8, 10, 0, 2}, {9, 11, 1, 3}, {12, 14, 4, 6}, {13, 15, 5, 7}},                 // Z16
    {{24, 26, 8, 10}, {25, 27, 9, 11}, {16, 18, 0, 2}, {17, 19, 1, 3},
     {28, 30, 12, 14}, {29, 31, 13, 15}, {20, 22, 4, 6}, {21, 23, 5, 7}}};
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

// Within a page, blocks and columns are laid out by interleaving coordinate bits (the
// tables in gs.cpp written as bit moves); the depth formats swap the block's top two bits.
inline uint swizzle32(uint x, uint y) {
    return (x & 1u) | ((y & 1u) << 1) | ((x & 6u) << 1) | ((y & 6u) << 3) | ((x & 8u) << 3) | ((y & 8u) << 4) | ((x & 16u) << 4) | ((y & 16u) << 5) | ((x & 32u) << 5);
}
inline uint addr32(uint bp, uint bw, uint x, uint y) {
    const uint page = (x >> 6) + (y >> 5) * max(1u, bw);
    return (bp * 64 + page * 2048 + swizzle32(x, y)) & (kVramWords - 1);
}
inline uint addr32Z(uint bp, uint bw, uint x, uint y) {
    const uint page = (x >> 6) + (y >> 5) * max(1u, bw);
    return (bp * 64 + page * 2048 + (swizzle32(x, y) ^ 1536u)) & (kVramWords - 1);
}
inline uint addr16(uint bp, uint bw, uint x, uint y, int variant) {
    const uint page = (x >> 6) + (y >> 6) * max(1u, bw);
    const uint col = ((x >> 3) & 1u) | ((x & 1u) << 1) | ((y & 1u) << 2) | ((x & 6u) << 2) | ((y & 6u) << 4);
    uint blk = ((y >> 3) & 1u) | ((x >> 3) & 2u);                                  // y3, x4
    if ((variant & 1) == 0) blk |= ((y >> 2) & 4u) | ((x >> 2) & 8u) | ((y >> 1) & 16u);       // y4, x5, y5
    else blk |= ((y >> 3) & 4u) | ((y >> 1) & 8u) | ((x >> 1) & 16u);                          // y5, y4, x5
    if (variant >= 2) blk ^= 24u;
    return (bp * 128 + page * 4096 + blk * 128 + col) & (kVramWords * 2 - 1);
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
    if (ONLY_WIDE) {                                            // 32/24-bit colour or depth
        const uint v = vram[(psm & 0x30u) != 0u ? addr32Z(bp, bw, x, y) : addr32(bp, bw, x, y)];
        return (psm & 1u) != 0u ? v & 0xFFFFFFu : v;
    }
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
    if (ONLY_WIDE) {
        const uint w = (psm & 0x30u) != 0u ? addr32Z(bp, bw, x, y) : addr32(bp, bw, x, y);
        vram[w] = (psm & 1u) != 0u ? (vram[w] & 0xFF000000u) | (v & 0xFFFFFFu) : v;
        return;
    }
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
    if (NO_REGION) return mode == 0u ? c & (size - 1) : c < 0 ? 0 : c >= size ? size - 1 : c;
    switch (mode) {
    case 0: return c & (size - 1);
    case 1: return c < 0 ? 0 : c >= size ? size - 1 : c;
    case 2: return c < mn ? mn : c > mx ? mx : c;
    default: return (c & mn) | mx;
    }
}

// Straight from VRAM (kTexVram: textures the game keeps drawing into) or from the copy
// made before the run. u, v are wrapped already.
inline uint texelVram(device const uint* mem, device const GpuState& p, device const uint* pal, int u, int v) {
    const uint tpsm = (p.fmt >> 16) & 255u;
    const uint raw = readPixel(mem, tpsm, p.tbp, p.tbw, uint(u) & 2047u, uint(v) & 2047u);
    if (ONLY_WIDE) return (tpsm & 1u) != 0u ? raw | ((((p.flags & kFeatures & kAem) != 0u) && raw == 0u) ? 0u : (((p.misc >> 16) & 255u) << 24)) : raw;
    switch (tpsm) {
    case PSMCT32: case PSMZ32: return raw;
    case PSMCT24: case PSMZ24: return raw | ((((p.flags & kAem) != 0) && raw == 0u) ? 0u : (((p.misc >> 16) & 255u) << 24));
    case PSMT8: case PSMT8H: return pal[raw];
    case PSMT4: case PSMT4HL: case PSMT4HH: return pal[((p.fmt >> 24) * 16 + raw) & 255u];
    default: return expand16(raw, p.texaLo, p.texaHi, true);   // 16-bit
    }
}
// A decoded texel (GS::texelFast); indexed formats go through the palette.
inline uint texelDecoded(device const uint* texels, device const GpuState& p, device const uint* pal, int u, int v) {
    const uint at = uint(min(v, p.th - 1)) * p.texW + uint(min(u, p.tw - 1));   // a region clamp can reach past the texture
    if (!(p.flags & kFeatures & kTexIndexed)) return texels[p.texOff + at];
    const uint t = (texels[p.texOff + (at >> 2)] >> ((at & 3u) * 8u)) & 255u;    // palette indices: four to a word
    const uint tpsm = (p.fmt >> 16) & 255u;
    const bool four = tpsm == PSMT4 || tpsm == PSMT4HL || tpsm == PSMT4HH;
    return pal[four ? (((p.fmt >> 24) * 16 + t) & 255u) : t];
}
inline uint sampleTex(device const uint* vram, device const uint* snap, device const uint* texels, device const GpuState& p,
                      device const uint* pal, float u, float v) {
    const bool lin = (p.flags & kLinear) != 0;
    if (lin) { u -= 0.5f; v -= 0.5f; }
    const float flu = floor(u), flv = floor(v);
    const int iu = int(flu), iv = int(flv);
    const uint wmS = (p.mode >> 17) & 3u, wmT = (p.mode >> 19) & 3u;
    const int u0 = wrapCoord(iu, wmS, p.tw, p.minU, p.maxU), v0 = wrapCoord(iv, wmT, p.th, p.minV, p.maxV);
    const bool direct = (p.flags & kFeatures & kTexVram) != 0;
    if (!lin) {
        if (!direct) return texelDecoded(texels, p, pal, u0, v0);
        return (p.flags & kFeatures & kTexSnap) ? texelVram(snap, p, pal, u0, v0) : texelVram(vram, p, pal, u0, v0);
    }
    const int u1 = wrapCoord(iu + 1, wmS, p.tw, p.minU, p.maxU), v1 = wrapCoord(iv + 1, wmT, p.th, p.minV, p.maxV);
    const int fu = int((u - flu) * 256.0f), fv = int((v - flv) * 256.0f);
    uint c00, c10, c01, c11;
    if (!direct) {
        c00 = texelDecoded(texels, p, pal, u0, v0); c10 = texelDecoded(texels, p, pal, u1, v0);
        c01 = texelDecoded(texels, p, pal, u0, v1); c11 = texelDecoded(texels, p, pal, u1, v1);
    } else if (p.flags & kFeatures & kTexSnap) {
        c00 = texelVram(snap, p, pal, u0, v0); c10 = texelVram(snap, p, pal, u1, v0);
        c01 = texelVram(snap, p, pal, u0, v1); c11 = texelVram(snap, p, pal, u1, v1);
    } else {
        c00 = texelVram(vram, p, pal, u0, v0); c10 = texelVram(vram, p, pal, u1, v0);
        c01 = texelVram(vram, p, pal, u0, v1); c11 = texelVram(vram, p, pal, u1, v1);
    }
    const uint4 t00 = uint4(as_type<uchar4>(c00)), t10 = uint4(as_type<uchar4>(c10));
    const uint4 t01 = uint4(as_type<uchar4>(c01)), t11 = uint4(as_type<uchar4>(c11));
    const uint wu0 = uint(256 - fu), wu1 = uint(fu), wv0 = uint(256 - fv), wv1 = uint(fv);
    const uint4 A = t00 * wu0 + t10 * wu1, B = t01 * wu0 + t11 * wu1;
    const uint4 c = (A * wv0 + B * wv1 + 32768u) >> 16;
    return (c.x & 255u) | ((c.y & 255u) << 8) | ((c.z & 255u) << 16) | ((c.w & 255u) << 24);
}

// The texture is the frame buffer and the texel this very pixel (32/24-bit): what it holds by now.
inline uint texelOwn(uint c, device const GpuState& p) {
    if (((p.fmt >> 16) & 1u) == 0u) return c;
    c &= 0xFFFFFFu;
    return c | ((((p.flags & kAem) != 0u) && c == 0u) ? 0u : (((p.misc >> 16) & 255u) << 24));
}

// What one pixel holds while the primitives over it are drawn: its frame and depth buffer
// values stay here and go back to VRAM at the end, or when another buffer is drawn to.
struct Pix {
    uint target;                                  // GpuState::target of the values held (~0: none)
    uint fmt, fbp, fbw, zbp;
    uint c, z;
    bool haveZ, setC, setZ;
};
inline void pixStore(thread Pix& q, device uint* vram, device atomic_uint* va, uint x, uint y) {
    if (q.setZ) writePixel(vram, va, (q.fmt >> 8) & 255u, q.zbp, q.fbw, x, y, q.z);
    if (q.setC) writePixel(vram, va, q.fmt & 255u, q.fbp, q.fbw, x, y, q.c);
    q.setC = false; q.setZ = false;
}

inline long fix64(uint lo, uint hi) { return long(ulong(lo) | (ulong(hi) << 32)); }

// Can the primitive touch a pixel of the 8x8 block at (bx, by)? The edges are evaluated at
// the corner that suits each best, with the arithmetic of the per-pixel test, so nothing
// that test would accept is lost.
inline bool touches(device const GpuPrim& pr, int bx, int by) {
    if (pr.x0 >= bx + 8 || pr.x1 <= bx || pr.y0 >= by + 8 || pr.y1 <= by) return false;
    if (ONLY_SPRITE || (!ONLY_TRI && pr.type != 0)) return true;
    for (int k = 0; k < 3; ++k) {
        const float dx = pr.e[k][2], dy = pr.e[k][3];
        const float py = float(dx > 0 ? by + 7 : by), px = float(dy > 0 ? bx : bx + 7);
        if (dx * (py - pr.e[k][1]) - dy * (px - pr.e[k][0]) < 0) return false;
    }
    return true;
}

// One primitive at one pixel (GS::drawPixelT<0>, the general path).
inline void drawPrim(thread Pix& q, device uint* vram, device atomic_uint* va, device const uint* snap, device const GpuState* states,
                     device const uint* pals, device const uint* texels, device const GpuPrim& pr, int x, int y) {
    if (x < pr.x0 || x >= pr.x1 || y < pr.y0 || y >= pr.y1) return;
    const float px = float(x), py = float(y);
    const bool tri = ONLY_TRI || (!ONLY_SPRITE && pr.type == 0);
    if (tri) {
        const float w0 = pr.e[0][2] * (py - pr.e[0][1]) - pr.e[0][3] * (px - pr.e[0][0]);
        const float w1 = pr.e[1][2] * (py - pr.e[1][1]) - pr.e[1][3] * (px - pr.e[1][0]);
        const float w2 = pr.e[2][2] * (py - pr.e[2][1]) - pr.e[2][3] * (px - pr.e[2][0]);
        const uint tl = pr.tl;
        const bool inside = !(w0 < 0 || w1 < 0 || w2 < 0) &&
                            !((w0 == 0 && !(tl & 1u)) || (w1 == 0 && !(tl & 2u)) || (w2 == 0 && !(tl & 4u)));
        if (!inside) return;
    }
    device const GpuState& p = states[pr.state];
    const uint flags = p.flags & (kFeatures | ~kFlagBits), mode = p.mode;
    const uint ux = uint(x), uy = uint(y);
    if (!ONE_TARGET && (q.target != p.target || (flags & kAlias) != 0)) {
        pixStore(q, vram, va, ux, uy);
        q.target = p.target; q.fmt = p.fmt & 0xFFFFu; q.fbp = p.fbp; q.fbw = p.fbw; q.zbp = p.zbp;
        q.c = readPixel(vram, q.fmt & 255u, q.fbp, q.fbw, ux, uy);
        q.haveZ = false;
    }
    const uint fpsm = q.fmt & 255u, zpsm = q.fmt >> 8;
    const bool fb16 = (flags & kFb16) != 0;
    const uint dst = q.c;
    if (flags & kDate) {
        const bool bit = fb16 ? ((dst >> 15) & 1u) != 0 : ((dst >> 31) & 1u) != 0;
        if (bit != ((flags & kDatm) != 0)) return;
    }
    const uint ztst = (mode >> 5) & 3u;
    uint zz = 0;
    if (flags & kZte) {
        if (ztst == 0) return;
        if (ztst >= 2 || !(flags & kZmsk)) {
            if (tri) {
                const long zf = fix64(pr.zbLo, pr.zbHi) + fix64(pr.zxLo, pr.zxHi) * long(x) + fix64(pr.zyLo, pr.zyHi) * long(y);
                zz = zf <= 0 ? 0u : zf >= (long(0xFFFFFFFFu) << 16) ? 0xFFFFFFFFu : uint(zf >> 16);
            } else zz = pr.sZ;
            if (zpsm == PSMZ24) zz = min(zz, 0xFFFFFFu);
            else if (zpsm == PSMZ16 || zpsm == PSMZ16S) zz = min(zz, 0xFFFFu);
        }
        if (ztst >= 2) {
            if (!q.haveZ) { q.z = readPixel(vram, zpsm, q.zbp, q.fbw, ux, uy); q.haveZ = true; }
            if (ztst == 2 ? zz < q.z : zz <= q.z) return;
        }
    }
    int cr, cg, cb, ca, fog = 0;
    float s = 0, t = 0, qq = 1;                                 // S/T/Q, or U/V
    if (tri) {
        if (flags & kGouraud) {
            cr = clamp8(int(pr.pr[0] + pr.pr[1] * px + pr.pr[2] * py)); cg = clamp8(int(pr.pg[0] + pr.pg[1] * px + pr.pg[2] * py));
            cb = clamp8(int(pr.pb[0] + pr.pb[1] * px + pr.pb[2] * py)); ca = clamp8(int(pr.pa[0] + pr.pa[1] * px + pr.pa[2] * py));
        } else {
            const uint f = pr.flatRgba;
            cr = int(f & 255u); cg = int((f >> 8) & 255u); cb = int((f >> 16) & 255u); ca = int(f >> 24);
        }
        if (flags & kTme) {
            s = pr.ps[0] + pr.ps[1] * px + pr.ps[2] * py; t = pr.pt[0] + pr.pt[1] * px + pr.pt[2] * py;
            if (!(flags & kFst)) qq = pr.pq[0] + pr.pq[1] * px + pr.pq[2] * py;
        }
        if (flags & kFge) fog = clamp8(int(pr.pf[0] + pr.pf[1] * px + pr.pf[2] * py));
    } else {
        const uint f = pr.flatRgba;
        cr = int(f & 255u); cg = int((f >> 8) & 255u); cb = int((f >> 16) & 255u); ca = int(f >> 24);
        fog = int(pr.flatFog);
        // e: left, top, 1/width, 1/height | S (or U) left, right, T (or V) top, bottom | Q
        const float fy = ((py * 16.0f) - pr.e[0][1]) * pr.e[0][3];
        const float fx = ((px * 16.0f) - pr.e[0][0]) * pr.e[0][2];
        s = pr.e[1][0] + (pr.e[1][1] - pr.e[1][0]) * fx;
        t = pr.e[1][2] + (pr.e[1][3] - pr.e[1][2]) * fy;
        if (flags & kFst) { s *= 0.0625f; t *= 0.0625f; }
        qq = pr.e[2][0];
    }
    if (flags & kTme) {
        if (!(flags & kFst)) {
            const float iq = qq != 0 ? precise::divide(1.0f, qq) : 0.0f;
            s = s * iq * p.scaleU;
            t = t * iq * p.scaleV;
        }
        const uint tx = (flags & kTexSelf) ? texelOwn(q.c, p) : sampleTex(vram, snap, texels, p, pals + p.pal * 256, s, t);
        const int tr = int(tx & 255u), tg = int((tx >> 8) & 255u), tb = int((tx >> 16) & 255u), ta = int(tx >> 24);
        const bool tcc = (flags & kTcc) != 0;
        const uint tfx = (mode >> 7) & 3u;
        if (tfx == 1) { cr = tr; cg = tg; cb = tb; if (tcc) ca = ta; }
        else {
            const int add = tfx == 0 ? 0 : ca;
            cr = ((cr * tr) >> 7) + add; cg = ((cg * tg) >> 7) + add; cb = ((cb * tb) >> 7) + add;
            if (tcc) ca = tfx == 0 ? (ca * ta) >> 7 : tfx == 2 ? ta + ca : ta;
        }
        cr = clamp8(cr); cg = clamp8(cg); cb = clamp8(cb); ca = clamp8(ca);
    }
    if (flags & kFge) {
        const int fr = int(p.fog & 255u), fg = int((p.fog >> 8) & 255u), fb = int((p.fog >> 16) & 255u);
        cr = (fog * cr + (255 - fog) * fr) >> 8; cg = (fog * cg + (255 - fog) * fg) >> 8; cb = (fog * cb + (255 - fog) * fb) >> 8;
    }
    bool writeFb = true, writeZ = true, writeAlpha = true;
    if (flags & kAte) {
        const int aref = int(p.misc & 255u);
        bool pass;
        switch (mode & 7u) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = ca < aref; break;
        case 3: pass = ca <= aref; break;
        case 4: pass = ca == aref; break;
        case 5: pass = ca >= aref; break;
        case 6: pass = ca > aref; break;
        default: pass = ca != aref; break;
        }
        if (!pass) {
            switch ((mode >> 3) & 3u) {
            case 0: return;
            case 1: writeZ = false; break;
            case 2: writeFb = false; break;
            default: writeZ = false; writeAlpha = false; break;
            }
        }
    }
    if ((flags & kZte) && writeZ && !(flags & kZmsk)) { q.z = zz; q.haveZ = true; q.setZ = true; }
    if (!writeFb) return;
    uint d = fb16 ? expand16(dst, 0, 0, false) : dst;
    if (fpsm == PSMCT24) d |= 0x80u << 24;
    if ((flags & kAbe) && (!(flags & kPabe) || (ca & 0x80))) {
        const int dr = int(d & 255u), dg = int((d >> 8) & 255u), db = int((d >> 16) & 255u), da = int(d >> 24);
        const uint bA = (mode >> 9) & 3u, bB = (mode >> 11) & 3u, bC = (mode >> 13) & 3u, bD = (mode >> 15) & 3u;
        const int cc = bC == 0 ? ca : bC == 1 ? da : int((p.misc >> 8) & 255u);
        const int ar = bA == 0 ? cr : bA == 1 ? dr : 0, ag = bA == 0 ? cg : bA == 1 ? dg : 0, ab = bA == 0 ? cb : bA == 1 ? db : 0;
        const int br = bB == 0 ? cr : bB == 1 ? dr : 0, bg = bB == 0 ? cg : bB == 1 ? dg : 0, bb = bB == 0 ? cb : bB == 1 ? db : 0;
        const int er = bD == 0 ? cr : bD == 1 ? dr : 0, eg = bD == 0 ? cg : bD == 1 ? dg : 0, eb = bD == 0 ? cb : bD == 1 ? db : 0;
        cr = (((ar - br) * cc) >> 7) + er; cg = (((ag - bg) * cc) >> 7) + eg; cb = (((ab - bb) * cc) >> 7) + eb;
    }
    if (flags & kColclamp) { cr = clamp8(cr); cg = clamp8(cg); cb = clamp8(cb); }
    else { cr &= 255; cg &= 255; cb &= 255; }
    if (flags & kFba) ca |= 0x80;
    uint out = uint(cr) | (uint(cg) << 8) | (uint(cb) << 16) | (uint(ca & 255) << 24);
    if (!writeAlpha) out = (out & 0xFFFFFFu) | (d & 0xFF000000u);
    const uint keep = p.fbmsk;
    if (fb16) { out = pack16(out); out = ((out & ~keep) | (dst & keep)) & 0xFFFFu; }
    else { out = (out & ~keep) | (dst & keep); if (fpsm == PSMCT24) out &= 0xFFFFFFu; }
    q.c = out; q.setC = true;
}

// KERNELS (tools/gpu_emu runs its own version of these two loops)
// Each 8x8 threadgroup first finds which primitives of its 32x32 tile can touch it
// (each thread tests some and sets their bits), then every thread draws those, in order,
// at its own pixel.
constant uint kGroupPrims = 128;
kernel void drawRun(device uint* vram [[buffer(0)]], device atomic_uint* va [[buffer(1)]],
                    constant RunInfo& run [[buffer(2)]], device const GpuState* states [[buffer(3)]],
                    device const GpuPrim* prims [[buffer(4)]], device const uint* pals [[buffer(5)]],
                    device const uint* tileStart [[buffer(6)]], device const uint* tileList [[buffer(7)]],
                    device const uint* texels [[buffer(8)]], device const uint* snap [[buffer(9)]],
                    threadgroup atomic_uint* mask [[threadgroup(0)]],
                    uint2 tg [[threadgroup_position_in_grid]], uint lid [[thread_index_in_threadgroup]]) {
    const int bx = run.left + int(tg.x) * 8, by = run.top + int(tg.y) * 8;
    const int x = bx + int(lid & 7u), y = by + int(lid >> 3);
    const uint tile = (tg.y >> 2) * run.tilesX + (tg.x >> 2);
    const uint first = tileStart[tile], count = tileStart[tile + 1] - first;
    if (count == 0) return;
    Pix q;
    q.target = 0xFFFFFFFFu; q.fmt = 0; q.fbp = 0; q.fbw = 0; q.zbp = 0; q.c = 0; q.z = 0;
    q.haveZ = false; q.setC = false; q.setZ = false;
    for (uint base = 0; base < count; base += kGroupPrims) {
        if (lid < kGroupPrims / 32) atomic_store_explicit(&mask[lid], 0u, memory_order_relaxed);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        const uint n = min(count - base, kGroupPrims);
        for (uint i = lid; i < n; i += 64)
            if (touches(prims[tileList[first + base + i]], bx, by))
                atomic_fetch_or_explicit(&mask[i >> 5], 1u << (i & 31u), memory_order_relaxed);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        for (uint w = 0; w * 32 < n; ++w) {
            uint m = atomic_load_explicit(&mask[w], memory_order_relaxed);
            while (m != 0) {
                const uint i = w * 32 + ctz(m);
                m &= m - 1;
                drawPrim(q, vram, va, snap, states, pals, texels, prims[tileList[first + base + i]], x, y);
            }
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    pixStore(q, vram, va, uint(x), uint(y));
}

// ---- the same drawing with the GPU's own rasterizer (gs_metal.mm, RasterPass) ----
// The hardware finds the pixels; the frame and depth buffer values live in tile memory for
// as long as the same buffers are drawn to, instead of going back and forth to VRAM. The
// pixel rules are drawPrim's. Overlapping primitives reach a pixel in order, as reading the
// colour attachments ("framebuffer fetch") guarantees.
struct RasterInfo { uint width, height, fmt, fbp; uint fbw, zbp, useZ, want; int x0, y0, x1, y1; };   // want: 1 colours, 2 depths
struct TilePix { uint c [[color(0)]]; uint z [[color(1)]]; uint f [[color(2)]]; };   // f: 1 colour written, 2 depth written, 4 colour loaded, 8 depth loaded
struct RasterVertex { float4 pos [[position]]; uint prim [[flat]]; };
inline float4 onScreen(float x, float y, constant RasterInfo& r) {
    return float4(x / float(r.width) * 2.0f - 1.0f, 1.0f - y / float(r.height) * 2.0f, 0.0f, 1.0f);
}
// vid: primitive * 4 + corner. The GS takes its samples at a pixel's top left, the GPU in the middle.
vertex RasterVertex primVertex(uint vid [[vertex_id]], constant RasterInfo& r [[buffer(2)]], device const GpuPrim* prims [[buffer(4)]]) {
    device const GpuPrim& p = prims[vid >> 2];
    const uint c = vid & 3u;
    RasterVertex o;
    o.prim = vid >> 2;
    if (p.type == 0) o.pos = onScreen(p.e[c][0] + 0.5f, p.e[c][1] + 0.5f, r);
    else o.pos = onScreen(float((c & 1u) ? p.x1 : p.x0), float((c & 2u) ? p.y1 : p.y0), r);
    return o;
}
vertex RasterVertex rectVertex(uint c [[vertex_id]], constant RasterInfo& r [[buffer(2)]]) {
    RasterVertex o;
    o.prim = 0;
    o.pos = onScreen(float((c & 1u) ? r.x1 : r.x0), float((c & 2u) ? r.y1 : r.y0), r);
    return o;
}
fragment TilePix loadPixel(RasterVertex in [[stage_in]], TilePix t, device const uint* vram [[buffer(0)]], constant RasterInfo& r [[buffer(2)]]) {
    const uint x = uint(in.pos.x), y = uint(in.pos.y);
    if ((r.want & 1u) != 0u && (t.f & 5u) == 0u) { t.c = readPixel(vram, r.fmt & 255u, r.fbp, r.fbw, x, y); t.f |= 4u; }
    if ((r.want & 2u) != 0u && (t.f & 10u) == 0u) { t.z = readPixel(vram, (r.fmt >> 8) & 255u, r.zbp, r.fbw, x, y); t.f |= 8u; }
    return t;
}
fragment TilePix drawPixel(RasterVertex in [[stage_in]], TilePix t, device uint* vram [[buffer(0)]], device atomic_uint* va [[buffer(1)]],
                           constant RasterInfo& r [[buffer(2)]], device const GpuState* states [[buffer(3)]], device const GpuPrim* prims [[buffer(4)]],
                           device const uint* pals [[buffer(5)]], device const uint* texels [[buffer(8)]], device const uint* snap [[buffer(9)]]) {
    Pix q;
    q.target = 0; q.fmt = r.fmt & 0xFFFFu; q.fbp = r.fbp; q.fbw = r.fbw; q.zbp = r.zbp;
    q.c = t.c; q.z = t.z; q.haveZ = true; q.setC = false; q.setZ = false;
    drawPrim(q, vram, va, snap, states, pals, texels, prims[in.prim], int(in.pos.x), int(in.pos.y));
    t.c = q.c; t.z = q.z; t.f |= (q.setC ? 1u : 0u) | (q.setZ ? 2u : 0u);
    return t;
}
fragment TilePix storePixel(RasterVertex in [[stage_in]], TilePix t, device uint* vram [[buffer(0)]], device atomic_uint* va [[buffer(1)]],
                            constant RasterInfo& r [[buffer(2)]]) {
    const uint x = uint(in.pos.x), y = uint(in.pos.y);
    if (t.f & 2u) writePixel(vram, va, (r.fmt >> 8) & 255u, r.zbp, r.fbw, x, y, t.z);
    if (t.f & 1u) writePixel(vram, va, r.fmt & 255u, r.fbp, r.fbw, x, y, t.c);
    t.f = 0u;
    return t;
}

// Copies 8 KB pages of VRAM (for runs that draw over what they sample).
kernel void copyPages(device const uint4* from [[buffer(0)]], device uint4* to [[buffer(1)]],
                      constant uint* pages [[buffer(2)]], uint gid [[thread_position_in_grid]]) {
    const uint at = pages[gid >> 9] * 512u + (gid & 511u);
    to[at] = from[at];
}
// Puts uploaded 256-byte blocks where they belong in VRAM: the quarters of each that bits 16-19 name.
kernel void copyBlocks(device const uint4* data [[buffer(0)]], device uint4* vram [[buffer(1)]],
                       device const uint* blocks [[buffer(2)]], uint gid [[thread_position_in_grid]]) {
    const uint block = blocks[gid >> 4], part = gid & 15u;
    if (((block >> (16u + (part >> 2))) & 1u) != 0u) vram[(block & 0xFFFFu) * 16u + part] = data[gid];
}
)MSL";
