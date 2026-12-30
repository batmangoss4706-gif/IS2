// Graphics Synthesizer: GIF packet parsing, registers, transfers, rasterizer, display.
#include "ps2core/gs.h"
#include "ps2core/workpool.h"
#include <atomic>
#include <utility>
#include <array>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__GNUC__) || defined(__clang__)
#define PS2_INLINE __attribute__((always_inline)) inline
#else
#define PS2_INLINE inline
#endif

namespace {
typedef int32_t gv4i __attribute__((vector_size(16)));
typedef uint32_t gv4u __attribute__((vector_size(16)));
typedef float gv4f __attribute__((vector_size(16)));
inline gv4i ldv(const int32_t* p) { gv4i v; std::memcpy(&v, p, 16); return v; }
inline gv4i clamp8v(gv4i v) {
    v = v & ~(v < 0);                                       // negative -> 0
    const gv4i over = v > 255;
    return (v & ~over) | (255 & over);
}
inline gv4i sel(gv4i m, gv4i a, gv4i b) { return (a & m) | (b & ~m); }
}

namespace ps2 {

namespace {

constexpr uint32_t kVramWords = 1u << 20;   // 4 MB

// Pixel storage modes
enum : uint32_t {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

const uint8_t kBlock32[4][8] = {
    {0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
    {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
const uint8_t kBlockZ32[4][8] = {
    {24, 25, 28, 29, 8, 9, 12, 13}, {26, 27, 30, 31, 10, 11, 14, 15},
    {16, 17, 20, 21, 0, 1, 4, 5}, {18, 19, 22, 23, 2, 3, 6, 7}};
const uint8_t kColumn32[8][8] = {
    {0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15},
    {16, 17, 20, 21, 24, 25, 28, 29}, {18, 19, 22, 23, 26, 27, 30, 31},
    {32, 33, 36, 37, 40, 41, 44, 45}, {34, 35, 38, 39, 42, 43, 46, 47},
    {48, 49, 52, 53, 56, 57, 60, 61}, {50, 51, 54, 55, 58, 59, 62, 63}};
const uint8_t kBlock16[4][8][4] = {
    {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
     {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}},       // CT16
    {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
     {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}},           // CT16S
    {{24, 26, 16, 18}, {25, 27, 17, 19}, {28, 30, 20, 22}, {29, 31, 21, 23},
     {8, 10, 0, 2}, {9, 11, 1, 3}, {12, 14, 4, 6}, {13, 15, 5, 7}},                 // Z16
    {{24, 26, 8, 10}, {25, 27, 9, 11}, {16, 18, 0, 2}, {17, 19, 1, 3},
     {28, 30, 12, 14}, {29, 31, 13, 15}, {20, 22, 4, 6}, {21, 23, 5, 7}}};          // Z16S
const uint8_t kColumn16[8][16] = {
    {0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27},
    {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31},
    {32, 34, 40, 42, 48, 50, 56, 58, 33, 35, 41, 43, 49, 51, 57, 59},
    {36, 38, 44, 46, 52, 54, 60, 62, 37, 39, 45, 47, 53, 55, 61, 63},
    {64, 66, 72, 74, 80, 82, 88, 90, 65, 67, 73, 75, 81, 83, 89, 91},
    {68, 70, 76, 78, 84, 86, 92, 94, 69, 71, 77, 79, 85, 87, 93, 95},
    {96, 98, 104, 106, 112, 114, 120, 122, 97, 99, 105, 107, 113, 115, 121, 123},
    {100, 102, 108, 110, 116, 118, 124, 126, 101, 103, 109, 111, 117, 119, 125, 127}};
const uint8_t kColumn8[8][16] = {
    {0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54},
    {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
    {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23},
    {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31},
    {96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86},
    {104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94},
    {65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119},
    {73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127}};
const uint8_t kColumn4[8][32] = {
    {0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106, 4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110},
    {16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122, 20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126},
    {65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43, 69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47},
    {81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59, 85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63},
    {192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170, 196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174},
    {208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186, 212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190},
    {129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235, 133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239},
    {145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251, 149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255}};

inline uint32_t bits(uint64_t v, int lo, int n) { return static_cast<uint32_t>((v >> lo) & ((1ull << n) - 1)); }
inline uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

inline uint32_t expand16(uint32_t v, uint64_t texa, bool useTexa) {
    uint32_t r = (v & 31) << 3, g = ((v >> 5) & 31) << 3, b = ((v >> 10) & 31) << 3;
    uint32_t a;
    if (!useTexa) a = (v & 0x8000) ? 0x80 : 0;
    else if (v & 0x8000) a = bits(texa, 32, 8);
    else a = ((texa >> 15) & 1) && !(v & 0x7FFF) ? 0 : bits(texa, 0, 8);
    return r | (g << 8) | (b << 16) | (a << 24);
}
inline uint32_t pack16(uint32_t c) {
    return ((c >> 3) & 31) | (((c >> 11) & 31) << 5) | (((c >> 19) & 31) << 10) | ((c >> 31) ? 0x8000u : 0);
}
void pageGeom(uint32_t psm, int& pw, int& ph, int& perBw);
inline bool isIndexed(uint32_t psm) {
    return psm == PSMT8 || psm == PSMT4 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH;
}

} // namespace

GS::GS() : vram(kVramWords) {
    reset();
    const char* env = std::getenv("PS2_GS_ASYNC");
    async_ = WorkPool::get().threads() >= 2 && !(env && env[0] == '0');
    if (async_) render_ = std::thread([this] { renderLoop(); });
}

GS::~GS() {
    if (render_.joinable()) {
        { std::lock_guard<std::mutex> lk(rm_); quit_ = true; }
        rcv_.notify_all();
        render_.join();
    }
}

void GS::reset() {
    if (const char* e = std::getenv("PS2_MIPMAPS")) mipmaps = e[0] != '0';
    // The render thread and its helpers may still be drawing queued batches with
    // cached textures: let them finish before anything is wiped or freed.
    waitIdle(kSyncOther);
    std::fill(vram.begin(), vram.end(), 0);
    inPacket_ = false;
    nloop_ = nreg_ = regIndex_ = flg_ = 0;
    prim_ = prmode_ = rgbaq_ = st_ = uv_ = fog_ = 0;
    prmodecont_ = 1; q_ = qPacked_ = 1.0f;
    for (Ctx& c : ctx_) c = Ctx{};
    std::memset(mip_, 0, sizeof mip_); setupKept_ = false;
    texclut_ = texa_ = fogcol_ = dimx_ = dthe_ = pabe_ = 0; colclamp_ = 1;
    bitbltbuf_ = trxpos_ = trxreg_ = 0; trxdir_ = 3; trxActive_ = false; rd_ = Trx{};
    trxPending_ = 0; trxPendingBits_ = 0;
    signal_ = finish_ = false; sigLblId_ = 0;
    vcount_ = 0;
    std::memset(clut_, 0, sizeof clut_);
    batch_.clear(); states_.clear(); batchPals_.clear(); batchArea_ = 0; std::memset(batchDirty_, 0, sizeof batchDirty_);
    decodes_.clear(); retired_.clear(); batchHeld_ = 0; clutOpsCur_ = 0; batchPalKey_ = ~0ull;      // (they point into what goes next)
    trxDeferred_ = trxWaitFirst_ = false; cbp_[0] = cbp_[1] = ~0u;
    texCache_.clear(); texCacheBytes_ = 0; texStore_.clear(); texStoreBytes_ = 0; rtCount_.clear(); std::fill(std::begin(pageHashOk_), std::end(pageHashOk_), false); tex_ = nullptr; palKey_ = ~0ull; ++clutVersion_;
    for (uint32_t& g : pageGen_) ++g;
    stats = Stats{};
    drewSinceRead = false; dispKey_ = 0;
    shownFbp_ = mainFbp_ = ~0u; copying_ = skipFrame_ = lastSkipped_ = false; vblanksSinceCopy_ = sameShown_ = 0;
}

// ---------------------------------------------------------------- addressing

PS2_INLINE uint32_t GS::addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    if (!bw) bw = 1;
    const uint32_t page = (x >> 6) + (y >> 5) * bw;
    return (bp * 64 + page * 2048 + kBlock32[(y >> 3) & 3][(x >> 3) & 7] * 64 + kColumn32[y & 7][x & 7]) & (kVramWords - 1);
}
PS2_INLINE uint32_t GS::addr32Z(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    if (!bw) bw = 1;
    const uint32_t page = (x >> 6) + (y >> 5) * bw;
    return (bp * 64 + page * 2048 + kBlockZ32[(y >> 3) & 3][(x >> 3) & 7] * 64 + kColumn32[y & 7][x & 7]) & (kVramWords - 1);
}
PS2_INLINE uint32_t GS::addr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int variant) {   // halfword index
    if (!bw) bw = 1;
    const uint32_t page = (x >> 6) + (y >> 6) * bw;
    return (bp * 128 + page * 4096 + kBlock16[variant][(y >> 3) & 7][(x >> 4) & 3] * 128 + kColumn16[y & 7][x & 15]) & (kVramWords * 2 - 1);
}
uint32_t GS::addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {    // byte index
    bw = std::max<uint32_t>(1, bw >> 1);
    const uint32_t page = (x >> 7) + (y >> 6) * bw;
    const uint32_t col = kColumn8[y & 7][x & 15] + ((y & 8) ? 128 : 0);
    return (bp * 256 + page * 8192 + kBlock32[(y >> 4) & 3][(x >> 4) & 7] * 256 + col) & (kVramWords * 4 - 1);
}
uint32_t GS::addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {    // nibble index
    bw = std::max<uint32_t>(1, bw >> 1);
    const uint32_t page = (x >> 7) + (y >> 7) * bw;
    const uint32_t col = kColumn4[y & 7][x & 31] + ((y & 8) ? 256 : 0);
    return (bp * 512 + page * 16384 + kBlock16[0][(y >> 4) & 7][(x >> 5) & 3] * 512 + col) & (kVramWords * 8 - 1);
}

PS2_INLINE uint32_t GS::readPixelAt(const uint32_t* v, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    switch (psm) {
    case PSMCT32: return v[addr32(bp, bw, x, y)];
    case PSMCT24: return v[addr32(bp, bw, x, y)] & 0xFFFFFF;
    case PSMZ32: return v[addr32Z(bp, bw, x, y)];
    case PSMZ24: return v[addr32Z(bp, bw, x, y)] & 0xFFFFFF;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: {
        const int var = psm == PSMCT16 ? 0 : psm == PSMCT16S ? 1 : psm == PSMZ16 ? 2 : 3;
        const uint32_t h = addr16(bp, bw, x, y, var);
        return (v[h >> 1] >> ((h & 1) * 16)) & 0xFFFF; }
    case PSMT8: { const uint32_t b = addr8(bp, bw, x, y); return (v[b >> 2] >> ((b & 3) * 8)) & 0xFF; }
    case PSMT4: { const uint32_t n = addr4(bp, bw, x, y); return (v[n >> 3] >> ((n & 7) * 4)) & 0xF; }
    case PSMT8H: return v[addr32(bp, bw, x, y)] >> 24;
    case PSMT4HL: return (v[addr32(bp, bw, x, y)] >> 24) & 0xF;
    case PSMT4HH: return v[addr32(bp, bw, x, y)] >> 28;
    default: return v[addr32(bp, bw, x, y)];
    }
}
PS2_INLINE uint32_t GS::readPixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) const {
    return readPixelAt(vram.data(), psm, bp, bw, x, y);
}

PS2_INLINE void GS::writePixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v) {
    auto merge = [&](uint32_t w, uint32_t mask, uint32_t val) { vram[w] = (vram[w] & ~mask) | (val & mask); };
    switch (psm) {
    case PSMCT32: vram[addr32(bp, bw, x, y)] = v; break;
    case PSMCT24: merge(addr32(bp, bw, x, y), 0xFFFFFF, v); break;
    case PSMZ32: vram[addr32Z(bp, bw, x, y)] = v; break;
    case PSMZ24: merge(addr32Z(bp, bw, x, y), 0xFFFFFF, v); break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: {
        const int var = psm == PSMCT16 ? 0 : psm == PSMCT16S ? 1 : psm == PSMZ16 ? 2 : 3;
        const uint32_t h = addr16(bp, bw, x, y, var);
        const uint32_t sh = (h & 1) * 16;
        merge(h >> 1, 0xFFFFu << sh, (v & 0xFFFF) << sh);
        break; }
    case PSMT8: { const uint32_t b = addr8(bp, bw, x, y); const uint32_t sh = (b & 3) * 8; merge(b >> 2, 0xFFu << sh, (v & 0xFF) << sh); break; }
    case PSMT4: { const uint32_t n = addr4(bp, bw, x, y); const uint32_t sh = (n & 7) * 4; merge(n >> 3, 0xFu << sh, (v & 0xF) << sh); break; }
    case PSMT8H: merge(addr32(bp, bw, x, y), 0xFF000000u, v << 24); break;
    case PSMT4HL: merge(addr32(bp, bw, x, y), 0x0F000000u, v << 24); break;
    case PSMT4HH: merge(addr32(bp, bw, x, y), 0xF0000000u, v << 28); break;
    default: vram[addr32(bp, bw, x, y)] = v; break;
    }
}

// ---------------------------------------------------------------- GIF packets

void GS::gifData(const uint64_t* q, size_t count, int path) {
    curPath_ = path;
    for (size_t i = 0; i < count; ++i) {
        const uint64_t lo = q[i * 2], hi = q[i * 2 + 1];
        if (!inPacket_) {
            tag_[0] = lo; tag_[1] = hi;
            nloop_ = bits(lo, 0, 15);
            eop_ = (lo >> 15) & 1;
            flg_ = bits(lo, 58, 2);
            nreg_ = bits(lo, 60, 4); if (!nreg_) nreg_ = 16;
            regIndex_ = 0;
            ++stats.packets;
            inPacket_ = nloop_ != 0;                               // (otherwise the rest of the tag means nothing)
            if (!inPacket_) continue;
            qPacked_ = 1.0f;
            if (((lo >> 46) & 1) && flg_ == 0) writeReg(0x00, bits(lo, 47, 11));   // PRE: PRIM from the tag
            continue;
        }
        if (flg_ == 0) {                                            // PACKED
            const uint8_t reg = static_cast<uint8_t>((tag_[1] >> (regIndex_ * 4)) & 0xF);
            packedWrite(reg, lo, hi);
            if (++regIndex_ >= nreg_) { regIndex_ = 0; if (--nloop_ == 0) inPacket_ = false; }
        } else if (flg_ == 1) {                                     // REGLIST: two registers per qword
            const uint64_t words[2] = {lo, hi};
            for (int k = 0; k < 2 && inPacket_; ++k) {
                const uint8_t reg = static_cast<uint8_t>((tag_[1] >> (regIndex_ * 4)) & 0xF);
                if (reg != 0xE && reg != 0xF) writeReg(reg, words[k]);
                if (++regIndex_ >= nreg_) {
                    regIndex_ = 0;
                    if (--nloop_ == 0) inPacket_ = false;   // an odd total leaves the 2nd half as padding
                }
            }
        } else {                                                    // IMAGE
            const size_t run = std::min<size_t>(count - i, nloop_);
            transferWords(q + i * 2, run * 2);
            stats.uploadQwords += run;
            i += run - 1;
            if ((nloop_ -= static_cast<uint32_t>(run)) == 0) inPacket_ = false;
        }
    }
}

void GS::packedWrite(uint8_t reg, uint64_t lo, uint64_t hi) {
    switch (reg) {
    case 0x0: writeReg(0x00, lo & 0x7FF); break;
    case 0x1: {                                                     // RGBAQ (Q from the last ST)
        const uint64_t r = lo & 0xFF, g = (lo >> 32) & 0xFF, b = hi & 0xFF, a = (hi >> 32) & 0xFF;
        q_ = qPacked_;
        uint32_t qbits; std::memcpy(&qbits, &q_, 4);
        rgbaq_ = r | (g << 8) | (b << 16) | (a << 24) | (static_cast<uint64_t>(qbits) << 32);
        break; }
    // ST (+Q). The Q waits for the next colour: vertices have the one that was written along with their colour. (Jak
    // and Daxter's shadows send the colour first and garbage as the first corner's Q, which nothing looks at.)
    case 0x2: {
        st_ = lo;
        uint32_t qb = static_cast<uint32_t>(hi);
        std::memcpy(&qPacked_, &qb, 4);
        break; }
    case 0x3: uv_ = (lo & 0x3FFF) | (((lo >> 32) & 0x3FFF) << 16); break;
    case 0x4: {                                                     // XYZF2 / XYZF3
        const uint64_t x = lo & 0xFFFF, y = (lo >> 32) & 0xFFFF;
        const uint64_t z = (hi >> 4) & 0xFFFFFF, f = (hi >> 36) & 0xFF;
        const uint64_t v = x | (y << 16) | (z << 32) | (f << 56);
        writeReg(((hi >> 47) & 1) ? 0x0C : 0x04, v);
        break; }
    case 0x5: {                                                     // XYZ2 / XYZ3
        const uint64_t x = lo & 0xFFFF, y = (lo >> 32) & 0xFFFF, z = hi & 0xFFFFFFFF;
        const uint64_t v = x | (y << 16) | (z << 32);
        writeReg(((hi >> 47) & 1) ? 0x0D : 0x05, v);
        break; }
    case 0xA: fog_ = ((hi >> 36) & 0xFF) << 56; break;
    case 0xC: case 0xD: {                                           // XYZF3 / XYZ3 as packed
        if (reg == 0xC) packedWrite(0x4, lo, hi | (1ull << 47));
        else packedWrite(0x5, lo, hi | (1ull << 47));
        break; }
    case 0xE: writeReg(static_cast<uint8_t>(hi & 0xFF), lo); break;    // A+D
    case 0xF: break;                                                // NOP
    default: writeReg(reg, lo); break;                              // TEX0/CLAMP etc. as is
    }
}

void GS::writeReg(uint8_t reg, uint64_t v) {
    if (reg >= 0x06 && reg < 0x50 && reg != 0x0A && reg != 0x0C && reg != 0x0D) setupKept_ = false;
    switch (reg) {
    case 0x00: prim_ = v & 0x7FF; vcount_ = 0; break;
    case 0x01: rgbaq_ = v; { uint32_t qb = static_cast<uint32_t>(v >> 32); std::memcpy(&q_, &qb, 4); } break;
    case 0x02: st_ = v; break;
    case 0x03: uv_ = v; break;
    case 0x04: vertexKick(v, true, true); break;
    case 0x05: vertexKick(v, false, true); break;
    case 0x0C: vertexKick(v, true, false); break;
    case 0x0D: vertexKick(v, false, false); break;
    case 0x06: case 0x07: {
        Ctx& c = ctx_[reg - 0x06];
        if (bits(v, 51, 4) == PSMCT24) v &= ~(1ull << 51);              // a palette in PSMCT24 is read like PSMCT32 (Kingdom Hearts' title)
        c.tex0 = v;
        if ((c.tex1 >> 9) & 1) mipAuto(reg - 0x06);
        if (isIndexed(bits(v, 20, 6))) loadClut(v);
        break; }
    case 0x08: case 0x09: ctx_[reg - 0x08].clamp = v; break;
    case 0x0A: fog_ = v; break;
    case 0x14: case 0x15: ctx_[reg - 0x14].tex1 = v; if ((v >> 9) & 1) mipAuto(reg - 0x14); break;
    case 0x16: case 0x17: {                                         // TEX2: PSM + CLUT fields only
        Ctx& c = ctx_[reg - 0x16];
        const uint64_t mask = (0x3Full << 20) | (0x7FFFFFFFull << 37);
        if (bits(v, 51, 4) == PSMCT24) v &= ~(1ull << 51);
        c.tex0 = (c.tex0 & ~mask) | (v & mask);
        if (isIndexed(bits(c.tex0, 20, 6))) loadClut(c.tex0);
        break; }
    case 0x18: case 0x19: ctx_[reg - 0x18].xyoffset = v; break;
    case 0x1A: prmodecont_ = v; break;
    case 0x1B: prmode_ = v; break;
    case 0x1C: texclut_ = v; break;
    case 0x34: case 0x35: mip_[reg - 0x34][0] = v; break;
    case 0x36: case 0x37: mip_[reg - 0x36][1] = v; break;
    case 0x3B: texa_ = v; break;
    case 0x3D: fogcol_ = v; break;
    case 0x40: case 0x41: ctx_[reg - 0x40].scissor = v; break;
    case 0x42: case 0x43: ctx_[reg - 0x42].alpha = v; break;
    case 0x44: dimx_ = v; break;
    case 0x45: dthe_ = v; break;
    case 0x46: colclamp_ = v; break;
    case 0x47: case 0x48: ctx_[reg - 0x47].test = v; break;
    case 0x49: pabe_ = v; break;
    case 0x4A: case 0x4B: ctx_[reg - 0x4A].fba = v; break;
    case 0x4C: case 0x4D: ctx_[reg - 0x4C].frame = v; break;
    case 0x4E: case 0x4F: ctx_[reg - 0x4E].zbuf = v; break;
    case 0x50: bitbltbuf_ = v; break;
    case 0x51: trxpos_ = v; break;
    case 0x52: trxreg_ = v; break;
    case 0x53:
        trxdir_ = v & 3;
        if (tracing && traceOut) {
            flushTrace();
            char buf[160];
            std::snprintf(buf, sizeof buf, "[gs] transfer dir=%llu bitbltbuf=%llX trxpos=%llX trxreg=%llX\n",
                          (unsigned long long)(v & 3), (unsigned long long)bitbltbuf_, (unsigned long long)trxpos_,
                          (unsigned long long)trxreg_);
            traceOut(buf);
        }
        if (trxdir_ == 0) startTransfer();
        else if (trxdir_ == 2) localToLocal();
        else trxActive_ = false;
        if (trxdir_ == 1) {
            rd_ = Trx{bitbltbuf_, trxpos_, trxreg_, bits(trxpos_, 0, 11), bits(trxpos_, 16, 11), bits(trxreg_, 0, 12) != 0 && bits(trxreg_, 32, 12) != 0, 0, 0};
            rdFlushed_ = false;
        }
        break;
    case 0x54: transferWords(&v, 1); break;
    case 0x60: {                                                    // SIGNAL: ID bits under mask
        const uint32_t id = static_cast<uint32_t>(v), mask = static_cast<uint32_t>(v >> 32);
        sigLblId_ = (sigLblId_ & ~static_cast<uint64_t>(mask)) | (id & mask);
        signal_ = true;
        break; }
    case 0x61: finish_ = true; break;
    case 0x62: {
        const uint32_t id = static_cast<uint32_t>(v), mask = static_cast<uint32_t>(v >> 32);
        sigLblId_ = (sigLblId_ & ~(static_cast<uint64_t>(mask) << 32)) | (static_cast<uint64_t>(id & mask) << 32);
        break; }
    default: break;
    }
}

// ---------------------------------------------------------------- CLUT

void GS::loadClut(uint64_t tex0) {
    const uint32_t cld = bits(tex0, 61, 3);
    const uint32_t cbp = bits(tex0, 37, 14);
    switch (cld) {
    case 0: return;
    case 1: break;
    case 2: cbp_[0] = cbp; break;
    case 3: cbp_[1] = cbp; break;
    case 4: if (cbp == cbp_[0]) return; cbp_[0] = cbp; break;
    case 5: if (cbp == cbp_[1]) return; cbp_[1] = cbp; break;
    default: return;
    }
    if (decodes_.size() > 8192) boundBatch(true);
    ++clutVersion_;
    const uint32_t psm = bits(tex0, 20, 6);
    const uint32_t cpsm = bits(tex0, 51, 4);
    const bool csm2 = (tex0 >> 55) & 1;
    const uint32_t csa = bits(tex0, 56, 5);
    const bool eight = psm == PSMT8 || psm == PSMT8H;
    const uint32_t n = eight ? 256 : 16;
    {   // only primitives that drew over the palette have to land first
        const uint32_t cp = cpsm == 0 ? PSMCT32 : PSMCT16;
        bool dirty;
        if (csm2) {
            const int x0 = static_cast<int>(bits(texclut_, 6, 6) * 16), y0 = static_cast<int>(bits(texclut_, 12, 10));
            dirty = rectDirty(cp, cbp, std::max<uint32_t>(1, bits(texclut_, 0, 6)), x0, y0, x0 + static_cast<int>(n), y0 + 1);
        } else {
            dirty = rectDirty(cp, cbp, 1, 0, 0, 16, 16);
        }
        if (async_ && (dirty || clutBusy())) {
            // Queue it: the render thread loads the palette in order, after what it reads is drawn.
            Batch::Decode op{};
            op.at = batch_.size(); op.e = nullptr; op.clut = 1; op.tex0 = tex0; op.texclut = texclut_;
            decodes_.push_back(std::move(op));
            ++clutOpsCur_;
            // Its colours must not be overwritten (by a direct upload) before it has read them.
            if (csm2) {
                const int x0 = static_cast<int>(bits(texclut_, 6, 6) * 16), y0 = static_cast<int>(bits(texclut_, 12, 10));
                protectPages(cp, cbp, std::max<uint32_t>(1, bits(texclut_, 0, 6)), x0, y0, x0 + static_cast<int>(n), y0 + 1);
            } else protectPages(cp, cbp, 1, 0, 0, 16, 16);
            return;
        }
        if (dirty) flush(kSyncClut);
    }
    (void)csa; (void)n;
    readClut(tex0, texclut_);
}

void GS::readClut(uint64_t tex0, uint64_t texclut, const uint32_t* from) {
    if (!from) from = vram.data();
    const uint32_t cbp = bits(tex0, 37, 14);
    const uint32_t psm = bits(tex0, 20, 6);
    const uint32_t cpsm = bits(tex0, 51, 4);
    const bool csm2 = (tex0 >> 55) & 1;
    const uint32_t csa = bits(tex0, 56, 5);
    const bool eight = psm == PSMT8 || psm == PSMT8H;
    const uint32_t n = eight ? 256 : 16;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t x, y;
        if (csm2) {                                                 // CSM2: a plain row via TEXCLUT
            x = bits(texclut, 6, 6) * 16 + i; y = bits(texclut, 12, 10);
            const uint32_t cbw = std::max<uint32_t>(1, bits(texclut, 0, 6));
            clut_[eight ? i : ((csa * 16 + i) & 255)] = readPixelAt(from, cpsm == 0 ? PSMCT32 : PSMCT16, cbp, cbw, x, y);
            continue;
        }
        if (eight) { x = (i & 7) | ((i & 0x10) >> 1); y = ((i >> 5) << 1) | ((i >> 3) & 1); }
        else { x = i & 7; y = i >> 3; }
        const uint32_t p = cpsm == 0 ? PSMCT32 : (cpsm == 0xA ? PSMCT16S : PSMCT16);
        clut_[eight ? i : ((csa * 16 + i) & 255)] = readPixelAt(from, p, cbp, 1, x, y);
    }
}

// ---------------------------------------------------------------- transfers

// Where the pixels of a row lie in VRAM: pixel x is at base + (x / pw) * page + off[x % pw]
// (in units of the pixel size). The tables come from the addr* functions.
namespace {
struct RowMap { uint32_t base; const uint16_t* off; uint32_t pw, page, mask; };
struct PageTables {
    uint16_t c32[32][64], z32[32][64], c16[4][64][64], t8[64][128], t4[128][128];
};
}
bool GS::rowMap(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t y, void* out) {
    static const PageTables* const tab = [] {
        auto* t = new PageTables;
        for (uint32_t y = 0; y < 128; ++y) for (uint32_t x = 0; x < 128; ++x) {
            if (y < 32 && x < 64) { t->c32[y][x] = static_cast<uint16_t>(addr32(0, 1, x, y)); t->z32[y][x] = static_cast<uint16_t>(addr32Z(0, 1, x, y)); }
            if (y < 64 && x < 64) for (int v = 0; v < 4; ++v) t->c16[v][y][x] = static_cast<uint16_t>(addr16(0, 1, x, y, v));
            if (y < 64) t->t8[y][x] = static_cast<uint16_t>(addr8(0, 2, x, y));
            t->t4[y][x] = static_cast<uint16_t>(addr4(0, 2, x, y));
        }
        return t;
    }();
    RowMap& r = *static_cast<RowMap*>(out);
    bw = std::max(1u, bw);
    const uint32_t half = std::max(1u, bw >> 1);                 // pages per row of the 128-pixel wide formats
    switch (psm) {
    case PSMCT32: case PSMCT24: case PSMT8H: case PSMT4HL: case PSMT4HH:
        r = {bp * 64 + (y >> 5) * bw * 2048, tab->c32[y & 31], 64, 2048, kVramWords - 1}; return true;
    case PSMZ32: case PSMZ24: r = {bp * 64 + (y >> 5) * bw * 2048, tab->z32[y & 31], 64, 2048, kVramWords - 1}; return true;
    case PSMCT16: r = {bp * 128 + (y >> 6) * bw * 4096, tab->c16[0][y & 63], 64, 4096, kVramWords * 2 - 1}; return true;
    case PSMCT16S: r = {bp * 128 + (y >> 6) * bw * 4096, tab->c16[1][y & 63], 64, 4096, kVramWords * 2 - 1}; return true;
    case PSMZ16: r = {bp * 128 + (y >> 6) * bw * 4096, tab->c16[2][y & 63], 64, 4096, kVramWords * 2 - 1}; return true;
    case PSMZ16S: r = {bp * 128 + (y >> 6) * bw * 4096, tab->c16[3][y & 63], 64, 4096, kVramWords * 2 - 1}; return true;
    case PSMT8: r = {bp * 256 + (y >> 6) * half * 8192, tab->t8[y & 63], 128, 8192, kVramWords * 4 - 1}; return true;
    case PSMT4: r = {bp * 512 + (y >> 7) * half * 16384, tab->t4[y & 127], 128, 16384, kVramWords * 8 - 1}; return true;
    default: return false;
    }
}

// Writes n pixels of an upload at (x, y): src holds them packed, starting at its pixel `at`.
void GS::writeRow(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t n, const uint8_t* src, size_t at, uint32_t* to) {
    RowMap r;
    rowMap(psm, bp, bw, y, &r);
    uint8_t* const v8 = reinterpret_cast<uint8_t*>(to);
    auto each = [&](auto put) {
        for (uint32_t k = 0; k < n;) {                       // page by page
            const uint32_t in = x & (r.pw - 1), run = std::min(n - k, r.pw - in);
            const uint32_t base = r.base + (x / r.pw) * r.page;
            for (uint32_t i = 0; i < run; ++i) put((base + r.off[in + i]) & r.mask, at + k + i);
            k += run; x += run;
        }
    };
    switch (psm) {
    case PSMCT32: case PSMZ32: each([&](uint32_t a, size_t i) { std::memcpy(v8 + a * 4ull, src + i * 4, 4); }); break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: each([&](uint32_t a, size_t i) { std::memcpy(v8 + a * 2ull, src + i * 2, 2); }); break;
    case PSMT8: each([&](uint32_t a, size_t i) { v8[a] = src[i]; }); break;
    case PSMT8H: each([&](uint32_t a, size_t i) { v8[a * 4ull + 3] = src[i]; }); break;
    case PSMT4: each([&](uint32_t a, size_t i) {
        const uint8_t v = (src[i >> 1] >> ((i & 1) * 4)) & 15, sh = (a & 1) * 4;
        uint8_t& d = v8[a >> 1]; d = static_cast<uint8_t>((d & ~(15u << sh)) | (v << sh)); }); break;
    case PSMT4HL: each([&](uint32_t a, size_t i) { uint8_t& d = v8[a * 4ull + 3]; d = static_cast<uint8_t>((d & 0xF0) | ((src[i >> 1] >> ((i & 1) * 4)) & 15)); }); break;
    case PSMT4HH: each([&](uint32_t a, size_t i) { uint8_t& d = v8[a * 4ull + 3]; d = static_cast<uint8_t>((d & 0x0F) | (((src[i >> 1] >> ((i & 1) * 4)) & 15) << 4)); }); break;
    default: break;
    }
}

// Many words of an upload at once: whole rows where the format allows, else word by word.
void GS::trxWords(Trx& t, const uint64_t* d, size_t n, bool write, uint32_t* to) {
    const uint32_t psm = bits(t.bitbltbuf, 56, 6), bp = bits(t.bitbltbuf, 32, 14), bw = bits(t.bitbltbuf, 48, 6);
    const uint32_t x0 = bits(t.trxpos, 32, 11), y0 = bits(t.trxpos, 48, 11), w = bits(t.trxreg, 0, 12), h = bits(t.trxreg, 32, 12);
    uint32_t bpp = 0;
    switch (psm) {
    case PSMCT32: case PSMZ32: bpp = 32; break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: bpp = 16; break;
    case PSMT8: case PSMT8H: bpp = 8; break;
    case PSMT4: case PSMT4HL: case PSMT4HH: bpp = 4; break;
    default: break;                                          // 24-bit pixels straddle words
    }
    if (!bpp || x0 + w > 2048) { for (size_t k = 0; k < n && t.active; ++k) trxWord(t, d[k], write); return; }
    const uint8_t* src = reinterpret_cast<const uint8_t*>(d);
    size_t at = 0;
    const size_t total = n * (64 / bpp);
    while (t.active && at < total) {
        const uint32_t run = static_cast<uint32_t>(std::min<size_t>(total - at, x0 + w - t.x));
        if (write) writeRow(psm, bp, bw, t.x, t.y & 2047, run, src, at, to ? to : vram.data());
        at += run; t.x += run;
        if (t.x >= x0 + w) { t.x = x0; if (++t.y >= y0 + h) t.active = false; }
    }
}

void GS::startTransfer() {
    boundBatch(decodes_.size() > 8192);
    {   // queued primitives only matter if they drew where this transfer goes (or reads from)
        const int w = static_cast<int>(bits(trxreg_, 0, 12)), h = static_cast<int>(bits(trxreg_, 32, 12));
        const int dx = static_cast<int>(bits(trxpos_, 32, 11)), dy = static_cast<int>(bits(trxpos_, 48, 11));
        trxDeferred_ = trxWaitFirst_ = false;
        if ((trxdir_ & 3) != 0) flush(kSyncReadback);
        else if (dx + w > 2048 ? rectDirty(bits(bitbltbuf_, 56, 6), bits(bitbltbuf_, 32, 14), bits(bitbltbuf_, 48, 6), 0, dy, 2048, dy + h)
                               : rectDirty(bits(bitbltbuf_, 56, 6), bits(bitbltbuf_, 32, 14), bits(bitbltbuf_, 48, 6), dx, dy, dx + w, dy + h)) {
            if (async_) trxDeferred_ = true;              // goes into the render queue, in order
            else flush(kSyncUpload);
        }
    }
    trxX_ = bits(trxpos_, 32, 11);
    trxY_ = bits(trxpos_, 48, 11);
    trxActive_ = bits(trxreg_, 0, 12) != 0 && bits(trxreg_, 32, 12) != 0;
    trxPending_ = 0; trxPendingBits_ = 0;
    if (!trxActive_) trxDeferred_ = false;
    if (trxActive_) {
        const int w = static_cast<int>(bits(trxreg_, 0, 12)), h = static_cast<int>(bits(trxreg_, 32, 12));
        const int x0 = static_cast<int>(trxX_);
        // A queued upload counts as drawing: later reads of these pages must come after it.
        if (x0 + w <= 2048)
            markPages(bits(bitbltbuf_, 56, 6), bits(bitbltbuf_, 32, 14), bits(bitbltbuf_, 48, 6), x0, static_cast<int>(trxY_),
                      x0 + w, std::min(2048, static_cast<int>(trxY_) + h), trxDeferred_, true);
        else
            markPages(bits(bitbltbuf_, 56, 6), bits(bitbltbuf_, 32, 14), bits(bitbltbuf_, 48, 6), 0, static_cast<int>(trxY_),
                      2048, std::min(2048, static_cast<int>(trxY_) + h), trxDeferred_, true);
    }
    if (trxDeferred_) {
        Batch::Decode op{};
        op.at = batch_.size(); op.e = nullptr; op.texa = 0; op.upload = true;
        op.trx = {bitbltbuf_, trxpos_, trxreg_, trxX_, trxY_, trxActive_, 0, 0};
        trxOp_ = decodes_.size();
        decodes_.push_back(std::move(op));
    }
    ++stats.uploads;
}

void GS::trxPixel(Trx& t, uint32_t v, bool write) {
    if (!t.active) return;
    if (write) {
        const uint32_t dbp = bits(t.bitbltbuf, 32, 14), dbw = bits(t.bitbltbuf, 48, 6), dpsm = bits(t.bitbltbuf, 56, 6);
        writePixel(dpsm, dbp, dbw, t.x & 2047, t.y & 2047, v);
    }
    const uint32_t x0 = bits(t.trxpos, 32, 11), y0 = bits(t.trxpos, 48, 11);
    const uint32_t w = bits(t.trxreg, 0, 12), h = bits(t.trxreg, 32, 12);
    if (++t.x >= x0 + w) {
        t.x = x0;
        if (++t.y >= y0 + h) t.active = false;
    }
}

void GS::trxWord(Trx& t, uint64_t data, bool write) {
    if (!t.active) return;
    const uint32_t dpsm = bits(t.bitbltbuf, 56, 6);
    int bpp;
    switch (dpsm) {
    case PSMCT32: case PSMZ32: bpp = 32; break;
    case PSMCT24: case PSMZ24: bpp = 24; break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: bpp = 16; break;
    case PSMT8: case PSMT8H: bpp = 8; break;
    default: bpp = 4; break;
    }
    if (bpp == 24) {                                // pixels straddle 64-bit words
        unsigned __int128 acc = (static_cast<unsigned __int128>(data) << t.pendingBits) | t.pending;
        int have = t.pendingBits + 64;
        while (have >= 24 && t.active) {
            trxPixel(t, static_cast<uint32_t>(acc & 0xFFFFFF), write);
            acc >>= 24; have -= 24;
        }
        t.pending = static_cast<uint64_t>(acc);
        t.pendingBits = have;
        return;
    }
    for (int s = 0; s < 64 && t.active; s += bpp)
        trxPixel(t, static_cast<uint32_t>((data >> s) & ((bpp == 32) ? 0xFFFFFFFFull : ((1ull << bpp) - 1))), write);
}

void GS::transferPixel(uint32_t v) {
    Trx t{bitbltbuf_, trxpos_, trxreg_, trxX_, trxY_, trxActive_, trxPending_, trxPendingBits_};
    trxPixel(t, v, true);
    trxX_ = t.x; trxY_ = t.y; trxActive_ = t.active;
}

void GS::transferWords(const uint64_t* data, size_t n) {
    if (!trxActive_) return;
    if (trxWaitFirst_) { waitIdle(kSyncUpload); trxWaitFirst_ = false; }
    Trx t{bitbltbuf_, trxpos_, trxreg_, trxX_, trxY_, trxActive_, trxPending_, trxPendingBits_};
    if (trxDeferred_) {                                      // the render thread writes it, in order
        std::vector<uint64_t>& w = decodes_[trxOp_].words;
        w.insert(w.end(), data, data + n);
        batchHeld_ += n * 8;
    }
    trxWords(t, data, n, !trxDeferred_);
    trxX_ = t.x; trxY_ = t.y; trxActive_ = t.active; trxPending_ = t.pending; trxPendingBits_ = t.pendingBits;
    if (!trxActive_) trxDeferred_ = false;
}

// Local -> host (TRXDIR 1): the next quadwords of the rectangle, packed as the source format has them.
// Quadwords that a local -> host transfer still has to give.
size_t GS::readTransferLeft() const {
    const Trx& t = rd_;
    uint64_t left = static_cast<uint64_t>(t.pendingBits);
    if (t.active) {
        static constexpr uint8_t kBits[8] = {32, 24, 16, 8, 4, 32, 32, 32};      // PSMCT32/24/16, T8, T4
        const uint32_t psm = bits(t.bitbltbuf, 24, 6), w = bits(t.trxreg, 0, 12), h = bits(t.trxreg, 32, 12);
        const uint32_t bpp = psm == PSMT8H ? 8 : psm == PSMT4HL || psm == PSMT4HH ? 4 : kBits[psm == PSMCT16S || psm == PSMZ16S ? 2 : psm & 7];
        const uint64_t done = static_cast<uint64_t>(t.y - bits(t.trxpos, 16, 11)) * w + (t.x - bits(t.trxpos, 0, 11));
        left += (static_cast<uint64_t>(w) * h - done) * bpp;
    }
    return static_cast<size_t>((left + 127) / 128);
}

void GS::readTransfer(uint32_t* out, size_t qwords) {
    std::memset(out, 0, qwords * 16);
    Trx& t = rd_;
    if (!t.active) return;
    if (!rdFlushed_) { flush(kSyncReadback); rdFlushed_ = true; }
    const uint32_t sbp = bits(t.bitbltbuf, 0, 14), sbw = bits(t.bitbltbuf, 16, 6), psm = bits(t.bitbltbuf, 24, 6);
    const uint32_t x0 = bits(t.trxpos, 0, 11), y0 = bits(t.trxpos, 16, 11), w = bits(t.trxreg, 0, 12), h = bits(t.trxreg, 32, 12);
    int bpp;
    switch (psm) {
    case PSMCT32: case PSMZ32: bpp = 32; break;
    case PSMCT24: case PSMZ24: bpp = 24; break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: bpp = 16; break;
    case PSMT8: case PSMT8H: bpp = 8; break;
    default: bpp = 4; break;
    }
    const uint32_t mask = bpp == 32 ? 0xFFFFFFFFu : (1u << bpp) - 1;
    uint64_t acc = t.pending; int have = t.pendingBits;
    for (size_t i = 0; i < qwords * 4; ++i) {
        while (have < 32 && t.active) {
            acc |= static_cast<uint64_t>(readPixel(psm, sbp, sbw, t.x & 2047, t.y & 2047) & mask) << have;
            have += bpp;
            if (++t.x >= x0 + w) { t.x = x0; if (++t.y >= y0 + h) t.active = false; }
        }
        out[i] = static_cast<uint32_t>(acc);
        acc >>= 32; have = std::max(0, have - 32);
    }
    t.pending = acc; t.pendingBits = have;
}

void GS::localToLocal() {
    const uint32_t sbp = bits(bitbltbuf_, 0, 14), sbw = bits(bitbltbuf_, 16, 6), spsm = bits(bitbltbuf_, 24, 6);
    const uint32_t dbp = bits(bitbltbuf_, 32, 14), dbw = bits(bitbltbuf_, 48, 6), dpsm = bits(bitbltbuf_, 56, 6);
    const uint32_t sx = bits(trxpos_, 0, 11), sy = bits(trxpos_, 16, 11);
    const uint32_t dx = bits(trxpos_, 32, 11), dy = bits(trxpos_, 48, 11);
    const uint32_t w = bits(trxreg_, 0, 12), h = bits(trxreg_, 32, 12);
    if (sx + w > 2048 || dx + w > 2048 ||
        rectDirty(spsm, sbp, sbw, static_cast<int>(sx), static_cast<int>(sy), static_cast<int>(sx + w), static_cast<int>(sy + h)) ||
        rectDirty(dpsm, dbp, dbw, static_cast<int>(dx), static_cast<int>(dy), static_cast<int>(dx + w), static_cast<int>(dy + h)))
        flush(kSyncLocalCopy);
    if (dx + w <= 2048) markPages(dpsm, dbp, dbw, static_cast<int>(dx), static_cast<int>(dy), static_cast<int>(dx + w), std::min<int>(2048, static_cast<int>(dy + h)), false);
    else markPages(dpsm, dbp, dbw, 0, static_cast<int>(dy), 2048, std::min<int>(2048, static_cast<int>(dy + h)), false);
    std::vector<uint32_t> tmp(static_cast<size_t>(w) * h);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) tmp[y * w + x] = readPixel(spsm, sbp, sbw, (sx + x) & 2047, (sy + y) & 2047);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) writePixel(dpsm, dbp, dbw, (dx + x) & 2047, (dy + y) & 2047, tmp[y * w + x]);
    trxActive_ = false;
}

// ---------------------------------------------------------------- vertices and primitives

// Does a triangle or sprite have a single pixel? The same test as when it is drawn, on whole numbers: a pixel is taken
// at its top left corner, and there are 16 steps from one to the next.
bool GS::seen(uint32_t type, const Vertex* v, const Ctx& c) {
    const int n = type == 6 ? 2 : 3;
    int mnx = v[0].x, mxx = v[0].x, mny = v[0].y, mxy = v[0].y;
    for (int k = 1; k < n; ++k) { mnx = std::min(mnx, v[k].x); mxx = std::max(mxx, v[k].x); mny = std::min(mny, v[k].y); mxy = std::max(mxy, v[k].y); }
    const int x0 = std::max((mnx + 15) >> 4, static_cast<int>(bits(c.scissor, 0, 11))), x1 = std::min((mxx + 15) >> 4, static_cast<int>(bits(c.scissor, 16, 11)) + 1);
    const int y0 = std::max((mny + 15) >> 4, static_cast<int>(bits(c.scissor, 32, 11))), y1 = std::min((mxy + 15) >> 4, static_cast<int>(bits(c.scissor, 48, 11)) + 1);
    if (x1 <= x0 || y1 <= y0) return false;
    if (n == 2 || (x1 - x0) * (y1 - y0) > 6) return true;
    // Few enough to try them all.
    const int64_t area = static_cast<int64_t>(v[1].x - v[0].x) * (v[2].y - v[0].y) - static_cast<int64_t>(v[2].x - v[0].x) * (v[1].y - v[0].y);
    if (area == 0) return false;
    const int sign = area > 0 ? 1 : -1;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            bool in = true;
            for (int k = 0; k < 3 && in; ++k) {
                const Vertex& a = v[(k + 1) % 3]; const Vertex& b = v[(k + 2) % 3];
                const int64_t dx = static_cast<int64_t>(b.x - a.x) * sign, dy = static_cast<int64_t>(b.y - a.y) * sign;
                const int64_t w = dx * (y * 16 - a.y) - dy * (x * 16 - a.x);
                in = w > 0 || (w == 0 && ((dy == 0 && dx > 0) || dy < 0));
            }
            if (in) return true;
        }
    return false;
}

void GS::vertexKick(uint64_t xyz, bool fogPresent, bool drawing) {
    const uint64_t attr = primAttr();
    const Ctx& c = ctx_[(attr >> 9) & 1];
    Vertex vx;
    vx.x = static_cast<int32_t>(xyz & 0xFFFF) - static_cast<int32_t>(c.xyoffset & 0xFFFF);
    vx.y = static_cast<int32_t>((xyz >> 16) & 0xFFFF) - static_cast<int32_t>((c.xyoffset >> 32) & 0xFFFF);
    vx.z = fogPresent ? static_cast<uint32_t>((xyz >> 32) & 0xFFFFFF) : static_cast<uint32_t>(xyz >> 32);
    vx.f = fogPresent ? static_cast<uint8_t>(xyz >> 56) : static_cast<uint8_t>(fog_ >> 56);
    vx.r = rgbaq_ & 0xFF; vx.g = (rgbaq_ >> 8) & 0xFF; vx.b = (rgbaq_ >> 16) & 0xFF; vx.a = (rgbaq_ >> 24) & 0xFF;
    uint32_t sb = static_cast<uint32_t>(st_), tb = static_cast<uint32_t>(st_ >> 32);
    std::memcpy(&vx.s, &sb, 4); std::memcpy(&vx.t, &tb, 4);
    vx.q = q_;
    vx.u = uv_ & 0x3FFF; vx.v = (uv_ >> 16) & 0x3FFF;

    const uint32_t type = prim_ & 7;
    int needed;
    switch (type) {
    case 0: needed = 1; break;
    case 1: case 2: case 6: needed = 2; break;
    case 3: case 4: case 5: needed = 3; break;
    default: return;
    }
    if (vcount_ >= 3) vcount_ = 0;
    vq_[vcount_++] = vx;
    if (vcount_ < needed) return;

    if (drawing && type >= 3 && !seen(type, vq_, c)) {               // most of a far model's triangles are smaller than a pixel
        ++stats.prims; ++stats.primsByType[type]; ++stats.unseen;
        drewSinceRead = true; ++primAttempts;
    } else if (drawing) {
        if (!setupKept_ || curPrim_ != attr || cur_ != &c || !sameSetup(type)) {
            curPrim_ = attr;
            cur_ = &c;
            setupPixel();
        }
        Vertex scaled[3];
        const Vertex* vs = vq_;
        if (ps_.tme && ps_.fst && mipShift_) {                     // texel positions are given for the full size
            for (int k = 0; k < needed; ++k) { scaled[k] = vq_[k]; scaled[k].u >>= mipShift_; scaled[k].v >>= mipShift_; }
            vs = scaled;
        }
        ++stats.prims; ++stats.primsByType[type];
        drewSinceRead = true;
        if (tracing) traceDraw(type, vs, needed);
        enqueuePrim(type, vs);
    }
    switch (type) {
    case 0: case 1: case 3: case 6: vcount_ = 0; break;
    case 2: vq_[0] = vq_[1]; vcount_ = 1; break;
    case 4: vq_[0] = vq_[1]; vq_[1] = vq_[2]; vcount_ = 2; break;
    case 5: vq_[1] = vq_[2]; vcount_ = 2; break;
    }
}

template <uint32_t K>
uint64_t GS::drawSpriteT(const DrawState& st, const Vertex& a, const Vertex& b, int ya, int yb) {
    constexpr bool S = (K & kMSpec) != 0;
    const PixSetup& ps = st.ps;
    const bool fst = S ? (K & kMFst) != 0 : ps.fst;
    const Vertex& l = a.x <= b.x ? a : b; const Vertex& r = a.x <= b.x ? b : a;
    const Vertex& t = a.y <= b.y ? a : b; const Vertex& d = a.y <= b.y ? b : a;
    int x0 = (l.x + 15) >> 4, x1 = (r.x + 15) >> 4;
    int y0 = (t.y + 15) >> 4, y1 = (d.y + 15) >> 4;
    x0 = std::max(x0, ps.scx0); x1 = std::min(x1, ps.scx1 + 1);
    y0 = std::max({y0, ps.scy0, ya}); y1 = std::min({y1, ps.scy1 + 1, yb});
    if (x1 <= x0 || y1 <= y0) return 0;
    const float spanX = static_cast<float>(r.x - l.x), spanY = static_cast<float>(d.y - t.y);
    const float invX = spanX > 0 ? 1.0f / spanX : 0.0f, invY = spanY > 0 ? 1.0f / spanY : 0.0f;
    uint64_t n = 0;
    for (int y = y0; y < y1; ++y) {
        const float fy = ((y * 16.0f) - t.y) * invY;
        const float vv = (t.v + (static_cast<float>(d.v) - t.v) * fy) / 16.0f;
        const float tt = t.t + (d.t - t.t) * fy;
        if constexpr (S) {
            for (int x = x0; x < x1; x += 4) {
                Quad qd;
                qd.x = x; qd.y = y; qd.live = 0;
                for (int i = 0; i < 4; ++i) {
                    if (x + i >= x1) break;
                    qd.live |= 1u << i;
                    const float fx = (((x + i) * 16.0f) - l.x) * invX;
                    qd.u[i] = qd.v[i] = qd.s[i] = qd.t[i] = 0; qd.q[i] = 1;
                    if (fst) { qd.u[i] = (l.u + (static_cast<float>(r.u) - l.u) * fx) / 16.0f; qd.v[i] = vv; }
                    else { qd.s[i] = l.s + (r.s - l.s) * fx; qd.t[i] = tt; qd.q[i] = b.q; }
                    qd.z[i] = b.z; qd.r[i] = b.r; qd.g[i] = b.g; qd.b[i] = b.b; qd.a[i] = b.a; qd.fog[i] = b.f;
                }
                n += drawQuadT<K>(st, qd);
            }
            continue;
        }
        for (int x = x0; x < x1; ++x) {
            const float fx = ((x * 16.0f) - l.x) * invX;
            float u = 0, v = 0, s = 0, tq = 0, q = 1;
            if (fst) { u = (l.u + (static_cast<float>(r.u) - l.u) * fx) / 16.0f; v = vv; }
            else { s = l.s + (r.s - l.s) * fx; tq = tt; q = b.q; }
            n += drawPixelT<K>(st, x, y, b.z, b.r, b.g, b.b, b.a, s, tq, q, u, v, b.f);
        }
    }
    return n;
}

uint64_t GS::drawLine(const DrawState& st, const Vertex& a, const Vertex& b, int ya, int yb) {
    const int x0 = a.x >> 4, y0 = a.y >> 4, x1 = b.x >> 4, y1 = b.y >> 4;
    const int n = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
    const bool gouraud = st.gouraud;
    uint64_t drawn = 0;
    for (int i = 0; i <= n; ++i) {
        const float f = n ? static_cast<float>(i) / n : 0;
        const int x = x0 + static_cast<int>(std::lround((x1 - x0) * f));
        const int y = y0 + static_cast<int>(std::lround((y1 - y0) * f));
        if (y < ya || y >= yb) continue;
        auto lerp = [&](float p, float q) { return p + (q - p) * f; };
        const Vertex& c = b;
        drawn += drawPixel(st, x, y, static_cast<uint32_t>(lerp(static_cast<float>(a.z), static_cast<float>(b.z))),
                  gouraud ? static_cast<uint8_t>(lerp(a.r, b.r)) : c.r, gouraud ? static_cast<uint8_t>(lerp(a.g, b.g)) : c.g,
                  gouraud ? static_cast<uint8_t>(lerp(a.b, b.b)) : c.b, gouraud ? static_cast<uint8_t>(lerp(a.a, b.a)) : c.a,
                  lerp(a.s, b.s), lerp(a.t, b.t), lerp(a.q, b.q), lerp(a.u / 16.0f, b.u / 16.0f), lerp(a.v / 16.0f, b.v / 16.0f), c.f);
    }
    return drawn;
}

template <uint32_t K>
uint64_t GS::drawTriangleT(const DrawState& st, const Vertex& v0, const Vertex& v1, const Vertex& v2, int ya_, int yb_) {
    constexpr bool S = (K & kMSpec) != 0;
    const PixSetup& psx = st.ps;
    const float x0 = v0.x / 16.0f, y0 = v0.y / 16.0f, x1 = v1.x / 16.0f, y1 = v1.y / 16.0f;
    const float x2 = v2.x / 16.0f, y2 = v2.y / 16.0f;
    const float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (area == 0) return 0;
    int minX = static_cast<int>(std::ceil(std::min({x0, x1, x2})));
    int maxX = static_cast<int>(std::ceil(std::max({x0, x1, x2})));
    int minY = static_cast<int>(std::ceil(std::min({y0, y1, y2})));
    int maxY = static_cast<int>(std::ceil(std::max({y0, y1, y2})));
    minX = std::max(minX, psx.scx0); maxX = std::min(maxX, psx.scx1 + 1);
    minY = std::max({minY, psx.scy0, ya_}); maxY = std::min({maxY, psx.scy1 + 1, yb_});
    if (minX >= maxX || minY >= maxY) return 0;
    const bool gouraud = S ? (K & kMGour) != 0 : st.gouraud;
    const bool fst = S ? (K & kMFst) != 0 : psx.fst, tme = S ? (K & kMTme) != 0 : psx.tme;
    const float inv = 1.0f / area;
    const float sign = area > 0 ? 1.0f : -1.0f;
    // Top-left fill convention: edges exactly on a pixel center belong to the
    // triangle only on its top or left side.
    auto topLeft = [&](float ax, float ay, float bx, float by) {
        const float dy = (by - ay) * sign, dx = (bx - ax) * sign;
        return (dy == 0 && dx > 0) || dy < 0;
    };
    const bool tl0 = topLeft(x1, y1, x2, y2), tl1 = topLeft(x2, y2, x0, y0), tl2 = topLeft(x0, y0, x1, y1);
    // Edge functions: w(px,py) = (bx-ax)*(py-ay) - (by-ay)*(px-ax), times sign.
    struct Edge { float ax, ay, dx, dy; float at(float px, float py) const { return dx * (py - ay) - dy * (px - ax); } };
    const Edge e0{x1, y1, (x2 - x1) * sign, (y2 - y1) * sign};
    const Edge e1{x2, y2, (x0 - x2) * sign, (y0 - y2) * sign};
    const Edge e2{x0, y0, (x1 - x0) * sign, (y1 - y0) * sign};
    // Attribute planes: value(px,py) = base + ddx*px + ddy*py (same result as barycentric weights).
    struct Plane { float base, ddx, ddy; float at(float px, float py) const { return base + ddx * px + ddy * py; } };
    auto plane = [&](float a0, float a1, float a2) {
        const float ddx = ((a1 - a0) * (y2 - y0) - (a2 - a0) * (y1 - y0)) * inv;
        const float ddy = ((a2 - a0) * (x1 - x0) - (a1 - a0) * (x2 - x0)) * inv;
        return Plane{a0 - ddx * x0 - ddy * y0, ddx, ddy};
    };
    // Depth needs more precision than a float: interpolate in double.
    const double dz1 = static_cast<double>(v1.z) - v0.z, dz2 = static_cast<double>(v2.z) - v0.z;
    const double zdx = (dz1 * (y2 - y0) - dz2 * (y1 - y0)) / area, zdy = (dz2 * (x1 - x0) - dz1 * (x2 - x0)) / area;
    const double zbase = v0.z - zdx * x0 - zdy * y0;
    // Depth in 64-bit fixed point (16 fraction bits): exact integer maths per pixel, so a
    // GPU (no doubles) gets the same values.
    auto fix16 = [](double d) { return static_cast<int64_t>(std::llround(std::max(-4.0e18, std::min(4.0e18, d * 65536.0)))); };
    const int64_t zbaseF = fix16(zbase), zdxF = fix16(zdx), zdyF = fix16(zdy);
    auto depthAt = [&](int px, int py) -> uint32_t {
        const int64_t zf = zbaseF + zdxF * px + zdyF * py;
        return zf <= 0 ? 0 : zf >= (static_cast<int64_t>(0xFFFFFFFFu) << 16) ? 0xFFFFFFFFu : static_cast<uint32_t>(zf >> 16);
    };
    Plane pr{}, pg{}, pb{}, pa{}, ps{}, pt{}, pq{}, pu{}, pv{};
    if (gouraud) { pr = plane(v0.r, v1.r, v2.r); pg = plane(v0.g, v1.g, v2.g); pb = plane(v0.b, v1.b, v2.b); pa = plane(v0.a, v1.a, v2.a); }
    if (tme) {
        if (fst) { pu = plane(v0.u / 16.0f, v1.u / 16.0f, v2.u / 16.0f); pv = plane(v0.v / 16.0f, v1.v / 16.0f, v2.v / 16.0f); }
        else { ps = plane(v0.s, v1.s, v2.s); pt = plane(v0.t, v1.t, v2.t); pq = plane(v0.q, v1.q, v2.q); }
    }
    const Plane pf = psx.fge ? plane(v0.f, v1.f, v2.f) : Plane{static_cast<float>(v2.f), 0, 0};
    // Depth only matters when it is tested against or written.
    const bool needZ = S ? (K & (kMZr | kMZw)) != 0 : psx.zte && (psx.ztst >= 2 || !psx.zmsk);
    auto rows = [&](int ya, int yb) {
    uint64_t drawn = 0;
    for (int y = ya; y < yb; ++y) {
        const float py = static_cast<float>(y);
        // The row's span from the three edges (w = A - dy*px), widened by one pixel on
        // each side; the exact inside test below still decides every pixel.
        int xs = minX, xe = maxX;
        {
            float lo = -1e30f, hi = 1e30f;
            bool empty = false;
            for (const Edge* e : {&e0, &e1, &e2}) {
                const float A = e->dx * (py - e->ay) + e->dy * e->ax;
                if (e->dy > 0) hi = std::min(hi, A / e->dy);
                else if (e->dy < 0) lo = std::max(lo, A / e->dy);
                else if (A < 0) empty = true;
            }
            if (empty) continue;
            if (lo > -1e29f) xs = std::max(xs, static_cast<int>(std::floor(lo)) - 1);
            if (hi < 1e29f) xe = std::min(xe, static_cast<int>(std::ceil(hi)) + 2);
        }
        bool entered = false;
        if constexpr (S) {
            // Four pixels at a time; each lane is evaluated exactly as the loop below would.
            for (int x = xs; x < xe; x += 4) {
                Quad qd;
                qd.x = x; qd.y = y; qd.live = 0;
                for (int i = 0; i < 4; ++i) {
                    if (x + i >= xe) break;
                    const float px = static_cast<float>(x + i);
                    const float w0 = e0.at(px, py), w1 = e1.at(px, py), w2 = e2.at(px, py);
                    const bool inside = !(w0 < 0 || w1 < 0 || w2 < 0) &&
                                        !((w0 == 0 && !tl0) || (w1 == 0 && !tl1) || (w2 == 0 && !tl2));
                    if (inside) qd.live |= 1u << i;
                }
                if (!qd.live) {
                    if (entered) break;                 // convex: nothing more on this row
                    continue;
                }
                entered = true;
                for (int i = 0; i < 4; ++i) {
                    const float px = static_cast<float>(x + i);
                    qd.z[i] = 0;
                    if (needZ) {
                        qd.z[i] = depthAt(x + i, y);
                    }
                    if (gouraud) {
                        qd.r[i] = clamp8(static_cast<int>(pr.at(px, py))); qd.g[i] = clamp8(static_cast<int>(pg.at(px, py)));
                        qd.b[i] = clamp8(static_cast<int>(pb.at(px, py))); qd.a[i] = clamp8(static_cast<int>(pa.at(px, py)));
                    } else { qd.r[i] = v2.r; qd.g[i] = v2.g; qd.b[i] = v2.b; qd.a[i] = v2.a; }
                    qd.s[i] = qd.t[i] = 0; qd.q[i] = 1; qd.u[i] = qd.v[i] = 0;
                    if (tme) {
                        if (fst) { qd.u[i] = pu.at(px, py); qd.v[i] = pv.at(px, py); }
                        else { qd.s[i] = ps.at(px, py); qd.t[i] = pt.at(px, py); qd.q[i] = pq.at(px, py); }
                    }
                    qd.fog[i] = psx.fge ? clamp8(static_cast<int>(pf.at(px, py))) : 0;
                }
                drawn += drawQuadT<K>(st, qd);
            }
            continue;
        }
        for (int x = xs; x < xe; ++x) {
            const float px = static_cast<float>(x);
            const float w0 = e0.at(px, py), w1 = e1.at(px, py), w2 = e2.at(px, py);
            const bool inside = !(w0 < 0 || w1 < 0 || w2 < 0) &&
                                !((w0 == 0 && !tl0) || (w1 == 0 && !tl1) || (w2 == 0 && !tl2));
            if (!inside) {
                if (entered) break;                     // convex: nothing more on this row
                continue;
            }
            entered = true;
            uint32_t z = 0;
            if (needZ) {
                z = depthAt(x, y);
            }
            uint8_t r, g, b, a;
            if (gouraud) {
                r = clamp8(static_cast<int>(pr.at(px, py))); g = clamp8(static_cast<int>(pg.at(px, py)));
                b = clamp8(static_cast<int>(pb.at(px, py))); a = clamp8(static_cast<int>(pa.at(px, py)));
            } else { r = v2.r; g = v2.g; b = v2.b; a = v2.a; }
            float s = 0, t = 0, q = 1, u = 0, v = 0;
            if (tme) {
                if (fst) { u = pu.at(px, py); v = pv.at(px, py); }
                else { s = ps.at(px, py); t = pt.at(px, py); q = pq.at(px, py); }
            }
            drawn += drawPixelT<K>(st, x, y, z, r, g, b, a, s, t, q, u, v, psx.fge ? clamp8(static_cast<int>(pf.at(px, py))) : 0);
        }
    }
    return drawn;
    };
    return rows(minY, maxY);
}


// ---------------------------------------------------------------- batched drawing

bool GS::pagesDirtyInBatch(const std::vector<uint16_t>& pages) const {
    if (batch_.empty() && decodes_.empty() && !flyAny()) return false;
    for (uint16_t pg : pages)
        if (((batchDirty_[pg >> 6] | flyDirty_[pg >> 6]) >> (pg & 63)) & 1) return true;
    return false;
}

void GS::noteShown(const uint64_t* priv) {
    const uint32_t fbp = bits(priv[(priv[0] & 2) ? 9 : 7], 0, 9) * 32;
    if (fbp != shownFbp_) { shownFbp_ = fbp; mainFbp_ = ~0u; skipFrame_ = copying_ = false; sameShown_ = 0; }
    else if (sameShown_ < 1000) ++sameShown_;
    if (++vblanksSinceCopy_ > 6) { skipFrame_ = false; mainFbp_ = ~0u; }     // the game stopped working that way
}

bool GS::autoSkipped() {
    // Only for a game that always shows the same buffer and copies each finished picture there. One that shows
    // two in turn draws in the one shown a moment ago: taking that for the copy left out parts of its pictures
    // (Tenkaichi 3's fighters and ground came and went).
    if (sameShown_ < 60) return false;
    const PixSetup& p = ps_;
    if (p.fbp == shownFbp_ && p.tme && p.tbp != shownFbp_) {                  // the copy that ends a frame
        copying_ = true; vblanksSinceCopy_ = 0;
        mainFbp_ = p.tbp;
        return skipFrame_;
    }
    if (copying_) {                                                           // the next frame begins
        copying_ = false;
        lastSkipped_ = skipFrame_;
        skipFrame_ = !lastSkipped_ && behind.load(std::memory_order_relaxed);
        ++framesSeen; framesSkipped += skipFrame_;
        for (size_t i = 0; i < fromMain_.size();) {                          // (not used that way for a while)
            if ((fromMain_[i] += 0x10000u) >> 16 > 8) { fromMain_[i] = fromMain_.back(); fromMain_.pop_back(); } else ++i;
        }
    }
    if (!skipFrame_ && p.fbp == mainFbp_) return false;                       // most of it
    // What is made from the main scene (glow, blur, how bright it is) is known from the frames before. All of it is
    // left out as well, also what is drawn there from elsewhere: Shadow of the Colossus lets its glow fade a little
    // and adds the new picture's every frame. Only the fading was done, and the light went dark and came back
    // whenever the phone fell behind.
    auto made = [&](uint32_t bp) { for (uint32_t& f : fromMain_) if ((f & 0xFFFF) == bp) return &f; return static_cast<uint32_t*>(nullptr); };
    if (mainFbp_ != ~0u && p.fbp != mainFbp_ && p.fbp != shownFbp_ && p.tme && (p.tbp == mainFbp_ || made(p.tbp))) {
        if (uint32_t* f = made(p.fbp)) *f = p.fbp;
        else if (fromMain_.size() < 32) fromMain_.push_back(p.fbp);
    }
    if (!skipFrame_) return false;
    return p.fbp == mainFbp_ || p.fbp == shownFbp_ || made(p.fbp);
}

// Is the texture the frame buffer itself, and every pixel textured with just the one it is drawn to? Games count
// with the alpha of the picture that way: each side of a shadow's volume takes what is there and makes it a little
// more or less (Jak and Daxter, Ratchet & Clank: 400 to 2,000 triangles over each other). They can all be drawn in one
// go then. Taken for a texture like any other, each of them would have to wait for the one before.
bool GS::ownPixels(const PixSetup& p, uint32_t type, const Vertex* v, int x0, int y0, int x1, int y1) {
    if (p.linear || type < 3 || p.tbp != p.fbp || p.tbw != p.fbw || p.tpsm != p.fpsm || p.fpsm > 1) return false;
    const int n = type == 6 ? 2 : 3;
    for (int k = 0; k < n; ++k) {
        float u, w;
        if (p.fst) { u = v[k].u / 16.0f; w = v[k].v / 16.0f; }
        else {
            const float q = v[type == 6 ? 1 : 0].q;
            if (!(q > 1e-20f) || (type != 6 && v[k].q != q)) return false;
            u = v[k].s / q * p.scaleU; w = v[k].t / q * p.scaleV;
        }
        // (Between the corners it is as far from the pixel as at them.)
        u -= v[k].x / 16.0f; w -= v[k].y / 16.0f;
        if (!(u > 0.05f && u < 0.95f && w > 0.05f && w < 0.95f)) return false;
    }
    auto whole = [](int a, int b, uint32_t mode, int size, int mn, int mx) { return mode < 2 ? a >= 0 && b <= size : mode == 2 && a >= mn && b <= mx + 1; };
    return whole(x0, x1, p.wmS, p.tw, p.minU, p.maxU) && whole(y0, y1, p.wmT, p.th, p.minV, p.maxV);
}

void GS::enqueuePrim(uint32_t type, const Vertex* v) {
    ++primAttempts;
    if (skipDraw || autoSkipped()) return;        // frame skip: VRAM keeps the last drawn frame
    const PixSetup& p = ps_;
    // Rows (and columns, for page tracking) the primitive can touch.
    int x0, x1, y0, y1;
    int n = (type >= 3 && type <= 5) ? 3 : (type == 0 ? 1 : 2);
    if (type == 0) n = 1;
    int mnx = v[0].x, mxx = v[0].x, mny = v[0].y, mxy = v[0].y;
    for (int k = 1; k < n; ++k) { mnx = std::min(mnx, v[k].x); mxx = std::max(mxx, v[k].x); mny = std::min(mny, v[k].y); mxy = std::max(mxy, v[k].y); }
    // Triangles and sprites: exactly the pixels between the corners. A row too many below a picture often lies in the
    // buffer behind it, and then the next shape that looks there has to wait for nothing.
    if (type >= 3) { x0 = (mnx + 15) >> 4; x1 = (mxx + 15) >> 4; y0 = (mny + 15) >> 4; y1 = (mxy + 15) >> 4; }
    else { x0 = (mnx >> 4) - 1; x1 = (mxx >> 4) + 2; y0 = (mny >> 4) - 1; y1 = (mxy >> 4) + 2; }
    x0 = std::max({x0, p.scx0, 0}); x1 = std::min({x1, p.scx1 + 1, 2048});
    y0 = std::max({y0, p.scy0, 0}); y1 = std::min({y1, p.scy1 + 1, 2048});
    if (x1 <= x0 || y1 <= y0) return;
    markDrawn(x0, y0, x1, y1);
    if (p.tme && !tex_) {                         // texels read from VRAM when it is drawn
        int u0, v0, u1, v1; texRegion(p, type, v, u0, v0, u1, v1);
        protectPages(p.tpsm, p.tbp, p.tbw, u0, v0, u1, v1);
    }
    // The draw state, shared with the previous primitive when nothing changed.
    const uint32_t* pal = nullptr;
    if (p.tme && (tex_ ? tex_->indexed : isIndexed(p.tpsm))) {
        if (batchPalKey_ != palKey_ || batchPals_.empty()) {
            batchPals_.emplace_back(new uint32_t[256]);
            if (clutBusy()) {                                         // converted in order on the render thread
                Batch::Decode op{};
                op.at = batch_.size(); op.e = nullptr; op.clut = 2; op.pal = batchPals_.back().get();
                op.cpsm = palCpsm_; op.texa = palTexa_;
                decodes_.push_back(std::move(op));
                ++clutOpsCur_;                                        // reads clut_ on the render thread
            } else {
                if (palStale_) {
                    for (int k = 0; k < 256; ++k) pal_[k] = palCpsm_ == 0 ? clut_[k] : expand16(clut_[k], palTexa_, true);
                    palStale_ = false;
                }
                std::memcpy(batchPals_.back().get(), pal_, sizeof pal_);
            }
            batchPalKey_ = palKey_;
        }
        pal = batchPals_.back().get();
    }
    const bool gouraud = (curPrim_ >> 3) & 1;
    if (states_.empty() || states_.back().tex != tex_ || states_.back().pal != pal || states_.back().gouraud != gouraud ||
        states_.back().texa != texa_ || std::memcmp(&states_.back().ps, &p, sizeof p) != 0)
        states_.push_back(DrawState{p, tex_, pal, gouraud, drawMode(p, gouraud), texa_});
    batch_.emplace_back();                                   // (filled where it lies: 150 bytes, tens of thousands of times a picture)
    PrimJob& j = batch_.back();
    j.type = static_cast<uint8_t>(type);
    j.state = static_cast<uint32_t>(states_.size() - 1);
    j.y0 = y0; j.y1 = y1;
    j.area = static_cast<uint64_t>(x1 - x0) * static_cast<uint64_t>(y1 - y0);
    for (int k = 0; k < 3; ++k) j.v[k] = v[std::min(k, n - 1)];
    j.own = p.tme && !tex_ && ownPixels(p, type, v, x0, y0, x1, y1);
    batchLooks_ |= p.tme && !tex_ && !j.own;
    batchArea_ += j.area;
    // (Texels read straight from VRAM need no flush: the state holds everything they
    // depend on, and the pages they read are protected from later uploads.)
    if (batch_.size() >= 8192) submit();
    else if (async_ && batchArea_ >= (useGpu_ ? 400000u : 24000u) && submitted_ - flyDone_.load(std::memory_order_acquire) < static_cast<uint64_t>(kFly)) submit();   // render is idle: keep it busy
}

uint64_t GS::drawJob(const std::vector<DrawState>& states, const PrimJob& j, int ya, int yb) {
    const DrawState& st = states[j.state];
    switch (j.type) {
    case 0: return drawLine(st, j.v[0], j.v[0], ya, yb);
    case 1: case 2: return drawLine(st, j.v[0], j.v[1], ya, yb);
    case 3: case 4: case 5: return drawTriangle(st, j.v[0], j.v[1], j.v[2], ya, yb);
    case 6: return drawSprite(st, j.v[0], j.v[1], ya, yb);
    default: return 0;
    }
}

// GPU drawing: a GPU run costs a fixed amount however small it is, so runs are not cut
// at every texture decode or upload. An operation is done early, before the queued
// primitives ahead of it are drawn, when it can't change what they draw: it doesn't touch
// the pages they draw to, doesn't re-decode a texture they use, and they don't read
// textures straight from VRAM.
namespace {
// Block layout of a format: page and block size in pixels, and which block of the page
// sits at each place.
struct BlockGeom { int pw, ph, bw, bh; const uint8_t* table; int cols; };
BlockGeom blockGeom(uint32_t psm) {
    switch (psm) {
    case PSMCT16: return {64, 64, 16, 8, &kBlock16[0][0][0], 4};
    case PSMCT16S: return {64, 64, 16, 8, &kBlock16[1][0][0], 4};
    case PSMZ16: return {64, 64, 16, 8, &kBlock16[2][0][0], 4};
    case PSMZ16S: return {64, 64, 16, 8, &kBlock16[3][0][0], 4};
    case PSMT8: return {128, 64, 16, 16, &kBlock32[0][0], 8};
    case PSMT4: return {128, 128, 32, 16, &kBlock16[0][0][0], 4};
    case PSMZ32: case PSMZ24: return {64, 32, 8, 8, &kBlockZ32[0][0], 8};
    default: return {64, 32, 8, 8, &kBlock32[0][0], 8};
    }
}
}
// Do two rectangles of VRAM (each in its own format) share a 256-byte block? `small` is
// walked block by block. Says yes when it can't tell.
bool GS::surfOverlap(const Surf& small, const Surf& big) {
    const BlockGeom a = blockGeom(small.psm), g = blockGeom(big.psm);
    int d0, d1, perBw;
    pageGeom(small.psm, d0, d1, perBw); const int aw = std::max<int>(1, static_cast<int>(small.bw) * perBw / 2);
    pageGeom(big.psm, d0, d1, perBw); const int gw = std::max<int>(1, static_cast<int>(big.bw) * perBw / 2);
    if (big.x1 > gw * g.pw || static_cast<int64_t>((big.y1 + g.ph - 1) / g.ph) * gw > 512) return true;    // wraps onto itself
    if (static_cast<int64_t>(small.x1 - small.x0) * (small.y1 - small.y0) > 256 * 256 * 4) return true;    // big: not worth it
    int8_t where[32];                                        // block number in the page -> its place
    const int rows = g.ph / g.bh;
    for (int r = 0; r < rows; ++r) for (int c = 0; c < g.cols; ++c) where[g.table[r * g.cols + c]] = static_cast<int8_t>(r * g.cols + c);
    for (int by = small.y0 / a.bh; by <= (small.y1 - 1) / a.bh; ++by)
        for (int bx = small.x0 / a.bw; bx <= (small.x1 - 1) / a.bw; ++bx) {
            const int x = bx * a.bw, y = by * a.bh;
            const int page = x / a.pw + (y / a.ph) * aw;
            const uint32_t blk = small.bp + page * 32 + a.table[((y % a.ph) / a.bh) * a.cols + (x % a.pw) / a.bw];
            const uint32_t off = (blk - big.bp) & 16383;
            const int pg = static_cast<int>(off >> 5), at = where[off & 31];
            const int gx = (pg % gw) * g.pw + (at % g.cols) * g.bw, gy = (pg / gw) * g.ph + (at / g.cols) * g.bh;
            if (gx < big.x1 && gx + g.bw > big.x0 && gy < big.y1 && gy + g.bh > big.y0) return true;
        }
    return false;
}

// The 256-byte blocks of a rectangle, each with the quarters (columns of 64 bytes) it touches in bits
// 16-19. whole: only if it fills every one of those quarters. (A palette of 16 colours is one quarter.)
bool GS::blocksOf(const Surf& s, std::vector<uint32_t>& out, bool whole) {
    out.clear();
    if (s.x0 < 0 || s.y0 < 0 || s.x1 <= s.x0 || s.y1 <= s.y0 || s.x1 > 2048 || s.y1 > 2048) return false;
    const BlockGeom a = blockGeom(s.psm);
    const int ch = a.bh / 4;                                 // rows of a column
    if (whole && ((s.x0 | s.x1) % a.bw || (s.y0 | s.y1) % ch)) return false;
    const int bx0 = s.x0 / a.bw, bx1 = (s.x1 - 1) / a.bw, by0 = s.y0 / a.bh, by1 = (s.y1 - 1) / a.bh;
    if (static_cast<int64_t>(bx1 - bx0 + 1) * (by1 - by0 + 1) > 2048) return false;      // big: not worth it
    int d0, d1, perBw;
    pageGeom(s.psm, d0, d1, perBw); const int aw = std::max<int>(1, static_cast<int>(s.bw) * perBw / 2);
    for (int by = by0; by <= by1; ++by) {
        const int c0 = by == by0 ? (s.y0 % a.bh) / ch : 0, c1 = by == by1 ? ((s.y1 - 1) % a.bh) / ch : 3;
        const uint32_t quarters = ((2u << c1) - (1u << c0)) << 16;
        for (int bx = bx0; bx <= bx1; ++bx) {
            const int x = bx * a.bw, y = by * a.bh, page = x / a.pw + (y / a.ph) * aw;
            out.push_back(((s.bp + page * 32 + a.table[((y % a.ph) / a.bh) * a.cols + (x % a.pw) / a.bw]) & 16383) | quarters);
        }
    }
    return true;
}

bool GS::uploadOnGpu(const Batch::Decode& d, const Surf& to) {
    uint32_t bpp = 0;
    switch (to.psm) {
    case PSMCT32: case PSMZ32: bpp = 32; break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: bpp = 16; break;
    case PSMT8: bpp = 8; break;
    case PSMT4: bpp = 4; break;
    default: return false;                                   // only some bits of each word
    }
    const uint32_t w = static_cast<uint32_t>(bits(d.trx.trxreg, 0, 12)), h = static_cast<uint32_t>(bits(d.trx.trxreg, 32, 12));
    // All of it, from the first pixel to the last.
    if (!d.trx.active || d.trx.pendingBits || d.trx.x != static_cast<uint32_t>(to.x0) || d.trx.y != static_cast<uint32_t>(to.y0) ||
        to.x1 - to.x0 != static_cast<int>(w) || to.y1 - to.y0 != static_cast<int>(h) ||
        d.words.size() * 64 < static_cast<uint64_t>(w) * h * bpp || !blocksOf(to, blockList_, true)) return false;
    // A block written twice would come out in any order.
    blockSet_.assign(1024, 0);                               // four bits for each block
    auto bitsOf = [](uint32_t k) { return static_cast<uint64_t>(k >> 16) << ((k & 15) * 4); };
    for (uint32_t k : blockList_) { uint64_t& m = blockSet_[(k & 16383) >> 4]; if (m & (15ull << ((k & 15) * 4))) return false; m |= bitsOf(k); }
    if (shadow_.empty()) shadow_.resize(kVramWords);
    Trx t = d.trx;
    trxWords(t, d.words.data(), d.words.size(), true, shadow_.data());
    if (!gpu_->submitBlocks(blockList_.data(), static_cast<uint32_t>(blockList_.size()), shadow_.data())) return false;
    gpuQueued_ = true;
    ++gpuUploads;
    const uint64_t seq = gpu_->lastSeq();
    for (uint32_t k : blockList_) gpuWrSeq_[(k & 16383) >> 5] = seq;
    gpuSurfs_.push_back({seq, {to}, {}, blockList_});
    return true;
}

bool GS::shadowed(const Surf& s) {
    if (shadow_.empty() || !blocksOf(s, blockList_, false)) return false;
    blockSet_.assign(1024, 0);                               // quarters not found yet
    auto bitsOf = [](uint32_t k) { return static_cast<uint64_t>(k >> 16) << ((k & 15) * 4); };
    int left = 0;
    for (uint32_t k : blockList_) { uint64_t& m = blockSet_[(k & 16383) >> 4]; left += __builtin_popcountll(bitsOf(k) & ~m); m |= bitsOf(k); }
    for (size_t k = gpuSurfs_.size(); k-- > 0 && left > 0;) {    // newest first
        const RunSurfs& r = gpuSurfs_[k];
        if (!r.blocks.empty()) {
            for (uint32_t q : r.blocks) { uint64_t& m = blockSet_[(q & 16383) >> 4]; left -= __builtin_popcountll(m & bitsOf(q)); m &= ~bitsOf(q); }
        } else {
            for (const Surf& u : r.drawn) if (surfOverlap(s, u)) return false;       // only the GPU knows these
        }
    }
    // What no queued run touches is in VRAM already.
    for (uint32_t k : blockList_)
        for (uint32_t c = 0; c < 4; ++c)
            if ((blockSet_[(k & 16383) >> 4] >> ((k & 15) * 4 + c)) & 1) { const size_t at = (k & 16383) * 64u + c * 16u; std::memcpy(&shadow_[at], &vram[at], 64); }
    ++gpuShadowReads;
    return true;
}

uint64_t GS::renderBatchGpu(const Batch& b) {
    if (const int want = gpuRaster.load(std::memory_order_relaxed); want != gpuRasterAsked_) {
        GS* self = const_cast<GS*>(this);
        gpuFinish();
        self->gpuRasterAsked_ = want; self->gpuRasterOn_ = gpu_->setRaster(want != 0);
    }
    gpu_->setCalm(calm.load(std::memory_order_relaxed));
    // Pages the pending primitives draw into, and pages they read textures from.
    uint64_t total = 0, pages[8] = {}, reads[8] = {};
    size_t start = 0, seen = 0;
    std::vector<const void*> used;                           // textures and palettes the pending primitives use
    // Pages are a quick first test. What shares a page often doesn't share memory (small
    // palettes sit in the gaps next to pictures), so a hit is checked again against the
    // rectangles themselves, one per surface.
    std::vector<Surf> drawn, read;
    auto note = [](std::vector<Surf>& v, uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
        if (x1 <= x0 || y1 <= y0) return;
        for (size_t k = v.size(); k-- > 0;) {
            Surf& s = v[k];
            if (s.bp == bp && s.bw == bw && s.psm == psm) { s.x0 = std::min(s.x0, x0); s.y0 = std::min(s.y0, y0); s.x1 = std::max(s.x1, x1); s.y1 = std::max(s.y1, y1); return; }
        }
        v.push_back({psm, bp, bw, x0, y0, x1, y1});
    };
    auto hits = [](const Surf& u, const std::vector<Surf>& v) { for (const Surf& s : v) if (surfOverlap(u, s)) return true; return false; };
    auto markRange = [&](uint64_t* m, uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
        if (x1 <= x0 || y1 <= y0) return;
        int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
        const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2);
        const int base = static_cast<int>(bp / 32), extra = (bp & 31) ? 1 : 0;
        for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
            for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
                const int pg = (base + py * bwPages + px) & 511;
                m[pg >> 6] |= 1ull << (pg & 63);
            }
    };
    // The pages and rectangles the last primitive added to: most of the next ones lie within them.
    uint32_t lastState = ~0u; int px0 = 1, py0 = 1, px1 = 0, py1 = 0, rx0 = 1, ry0 = 1, rx1 = 0, ry1 = 0;
    auto addJobs = [&](size_t to) {
        for (; seen < to; ++seen) {
            const PrimJob& j = b.jobs[seen];
            const DrawState& st = b.states[j.state];
            const PixSetup& ps = st.ps;
            const int nv = j.type <= 0 ? 1 : (j.type <= 2 || j.type == 6) ? 2 : 3;
            int x0 = 4096, y0 = 4096, x1 = -1, y1 = -1;
            for (int i = 0; i < nv; ++i) {
                if (j.type >= 3) { x0 = std::min(x0, (j.v[i].x + 15) >> 4); x1 = std::max(x1, (j.v[i].x + 15) >> 4); }
                else { x0 = std::min(x0, j.v[i].x >> 4); x1 = std::max(x1, (j.v[i].x >> 4) + 2); }
                y0 = std::min(y0, j.v[i].y >> 4); y1 = std::max(y1, (j.v[i].y >> 4) + 2);
            }
            x0 = std::max(x0, ps.scx0); x1 = std::min(x1, ps.scx1 + 1);
            y0 = std::max(y0, std::max(ps.scy0, j.y0)); y1 = std::min(y1, std::min(ps.scy1 + 1, j.y1));
            // (32 pixels: half a page or less in every direction, whatever the format)
            if (j.state == lastState && (!ps.tme || st.tex) && (x0 >> 5) >= px0 && ((x1 - 1) >> 5) <= px1 && (y0 >> 5) >= py0 && ((y1 - 1) >> 5) <= py1 &&
                x0 >= rx0 && x1 <= rx1 && y0 >= ry0 && y1 <= ry1) continue;
            if (j.state != lastState || x0 < 0 || y0 < 0 || x1 > 2048 || y1 > 2048) { lastState = x0 < 0 || y0 < 0 || x1 > 2048 || y1 > 2048 ? ~0u : j.state; rx0 = x0; ry0 = y0; rx1 = x1; ry1 = y1; }
            else { rx0 = std::min(rx0, x0); ry0 = std::min(ry0, y0); rx1 = std::max(rx1, x1); ry1 = std::max(ry1, y1); }
            px0 = x0 >> 5; px1 = (x1 - 1) >> 5; py0 = y0 >> 5; py1 = (y1 - 1) >> 5;
            markRange(pages, ps.fpsm, ps.fbp, ps.fbw, x0, y0, x1, y1);
            note(drawn, ps.fpsm, ps.fbp, ps.fbw, x0, y0, x1, y1);
            if (ps.zte) { markRange(pages, ps.zpsm, ps.zbp, ps.fbw, x0, y0, x1, y1); note(drawn, ps.zpsm, ps.zbp, ps.fbw, x0, y0, x1, y1); }
            if (ps.tme && !st.tex) {
                // The texture is read from VRAM when drawn: CPU steps must not change it before.
                int u0, v0, u1, v1; texRegion(ps, j.type, j.v, u0, v0, u1, v1);
                markRange(reads, ps.tpsm, ps.tbp, ps.tbw, u0, v0, u1, v1);
                note(read, ps.tpsm, ps.tbp, ps.tbw, u0, v0, u1, v1);
            }
            if (st.tex && (used.empty() || used.back() != st.tex)) used.push_back(st.tex);
            if (st.pal && (used.empty() || used.back() != st.pal)) used.push_back(st.pal);
        }
    };
    GS* self = const_cast<GS*>(this);
    auto flushTo = [&](size_t to) {
        total += renderJobs(b, start, to);
        if (gpuQueued_) {
            const uint64_t seq = gpu_->lastSeq();
            for (int pg = 0; pg < 512; ++pg) {
                if ((pages[pg >> 6] >> (pg & 63)) & 1) self->gpuWrSeq_[pg] = seq;
                if ((reads[pg >> 6] >> (pg & 63)) & 1) self->gpuRdSeq_[pg] = seq;
            }
            self->gpuSurfs_.push_back({seq, std::move(drawn), std::move(read), {}});
        }
        drawn.clear(); read.clear(); lastState = ~0u;
        start = seen = to; used.clear(); std::memset(pages, 0, sizeof pages); std::memset(reads, 0, sizeof reads);
    };
    auto inMask = [&](const uint64_t* m, uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
        if (x1 <= x0 || y1 <= y0) return false;
        int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
        const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2);
        const int base = static_cast<int>(bp / 32), extra = (bp & 31) ? 1 : 0;
        for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
            for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
                const int pg = (base + py * bwPages + px) & 511;
                if ((m[pg >> 6] >> (pg & 63)) & 1) return true;
            }
        return false;
    };
    auto newest = [&](const uint64_t* seqs, uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        uint64_t m[8] = {}, r = 0;
        markRange(m, psm, bp, bw, x0, y0, x1, y1);
        for (int pg = 0; pg < 512; ++pg) if ((m[pg >> 6] >> (pg & 63)) & 1) r = std::max(r, seqs[pg]);
        return r;
    };
    // The newest queued run at or before `seq` that really touches the rectangle.
    auto exact = [&](uint64_t seq, const Surf& u, bool reads2) -> uint64_t {
        if (!seq) return 0;
        for (size_t k = gpuSurfs_.size(); k-- > 0;) {
            const RunSurfs& r = gpuSurfs_[k];
            if (r.seq <= seq && (hits(u, r.drawn) || (reads2 && hits(u, r.read)))) return r.seq;
        }
        return 0;
    };
    auto clutSurf = [](uint64_t tex0) {
        const uint32_t cpsm = bits(tex0, 51, 4), tpsm = bits(tex0, 20, 6);
        const bool eight = tpsm == PSMT8 || tpsm == PSMT8H;   // as readClut: 256 colours, or a row of 8 and the one below
        return Surf{static_cast<uint32_t>(cpsm == 0 ? PSMCT32 : cpsm == 10 ? PSMCT16S : PSMCT16), bits(tex0, 37, 14), 1, 0, 0, eight ? 16 : 8, eight ? 16 : 2};
    };
    auto uploadSurf = [](const Trx& t) {
        const uint64_t bb = t.bitbltbuf, tp = t.trxpos, tr = t.trxreg;
        const int dx = static_cast<int>(bits(tp, 32, 11)), dy = static_cast<int>(bits(tp, 48, 11));
        return Surf{bits(bb, 56, 6), bits(bb, 32, 14), bits(bb, 48, 6), dx, dy, std::min(2048, dx + static_cast<int>(bits(tr, 0, 12))),
                    std::min(2048, dy + static_cast<int>(bits(tr, 32, 12)))};
    };
    auto texSurf = [](const Batch::Decode& d) { return Surf{d.p.tpsm, d.p.tbp, d.p.tbw, 0, 0, d.e->w, d.e->h}; };
    // The newest queued GPU run whose drawing this CPU step must see (or not overtake); 0: none.
    auto dependsOn = [&](const Batch::Decode& d) -> uint64_t {
        if (!gpuQueued_ || d.clut == 2) return 0;
        if (d.display) return ~0ull;
        if (d.clut == 1) {
            const uint32_t cpsm = bits(d.tex0, 51, 4);
            if (bits(d.tex0, 55, 1) != 0) return ~0ull;
            return exact(newest(gpuWrSeq_, cpsm == 0 ? PSMCT32 : cpsm == 10 ? PSMCT16S : PSMCT16, bits(d.tex0, 37, 14), 1, 0, 0, 16, 16),
                         clutSurf(d.tex0), false);
        }
        if (d.upload) {
            const uint64_t bb = d.trx.bitbltbuf, tp = d.trx.trxpos, tr = d.trx.trxreg;
            const int dx = static_cast<int>(bits(tp, 32, 11)), dy = static_cast<int>(bits(tp, 48, 11));
            const int ex = dx + static_cast<int>(bits(tr, 0, 12)), ey = dy + static_cast<int>(bits(tr, 32, 12));
            return exact(std::max(newest(gpuWrSeq_, bits(bb, 56, 6), bits(bb, 32, 14), bits(bb, 48, 6), dx, dy, ex, ey),
                                  newest(gpuRdSeq_, bits(bb, 56, 6), bits(bb, 32, 14), bits(bb, 48, 6), dx, dy, ex, ey)), uploadSurf(d.trx), true);
        }
        uint64_t r = 0;
        for (uint16_t pg : d.e->pages) r = std::max(r, gpuWrSeq_[pg]);
        return exact(r, texSurf(d), false);
    };
    for (const Batch::Decode& d : b.decodes) {
        addJobs(d.at);
        if (start < d.at) {
            bool conflict = d.display;
            if (!conflict && d.clut == 1) {
                // CLUT load: reads 16x16 (8-bit) or 8x2 (4-bit) colours at CBP.
                const uint32_t cpsm = bits(d.tex0, 51, 4), csm2 = bits(d.tex0, 55, 1);
                conflict = csm2 || (inMask(pages, cpsm == 0 ? PSMCT32 : cpsm == 10 ? PSMCT16S : PSMCT16, bits(d.tex0, 37, 14), 1, 0, 0, 16, 16) &&
                                    hits(clutSurf(d.tex0), drawn));
            } else if (!conflict && d.upload) {
                const uint64_t bb = d.trx.bitbltbuf, tp = d.trx.trxpos, tr = d.trx.trxreg;
                const int dx = static_cast<int>(bits(tp, 32, 11)), dy = static_cast<int>(bits(tp, 48, 11));
                const int ex = dx + static_cast<int>(bits(tr, 0, 12)), ey = dy + static_cast<int>(bits(tr, 32, 12));
                conflict = inMask(pages, bits(bb, 56, 6), bits(bb, 32, 14), bits(bb, 48, 6), dx, dy, ex, ey) ||
                           inMask(reads, bits(bb, 56, 6), bits(bb, 32, 14), bits(bb, 48, 6), dx, dy, ex, ey);
                if (conflict) { const Surf u = uploadSurf(d.trx); conflict = hits(u, drawn) || hits(u, read); }
            } else if (!conflict && d.clut == 2) {
                conflict = std::find(used.begin(), used.end(), static_cast<const void*>(d.pal)) != used.end();
            } else if (!conflict) {
                conflict = std::find(used.begin(), used.end(), static_cast<const void*>(d.e)) != used.end();
                bool near = false;
                for (uint16_t pg : d.e->pages) if ((pages[pg >> 6] >> (pg & 63)) & 1) near = true;
                if (!conflict && near) conflict = hits(texSurf(d), drawn);
            }
            if (conflict) flushTo(d.at);
        }
        const uint32_t* from = nullptr;                      // read VRAM itself
        if (const uint64_t dep = dependsOn(d)) {
            if (gpuShadow_ && !d.display) {
                if (d.upload) { if (self->uploadOnGpu(d, uploadSurf(d.trx))) continue; }
                else if (d.clut == 1 ? bits(d.tex0, 55, 1) == 0 && self->shadowed(clutSurf(d.tex0))
                                     : d.p.wmS < 2 && d.p.wmT < 2 && self->shadowed(texSurf(d))) from = shadow_.data();
            }
        if (!from) {
            const double w0 = gpuWaitSecs; const uint64_t n0 = gpuFinishes;
            gpuFinish(dep);
            const int why = d.display ? 0 : d.clut ? 1 : d.upload ? 2 : 3;
            self->gpuWaitFor[why] += gpuWaitSecs - w0; self->gpuWaitCount[why] += gpuFinishes - n0;
        }
        }
        if (d.upload) {
            Trx t = d.trx;
            trxWords(t, d.words.data(), d.words.size(), true);
        } else if (d.display) {
            self->dispOk_ = readDisplay(d.words.data(), self->dispBuf_, self->dispW_, self->dispH_);
            self->dispReady_.store(true, std::memory_order_release);
        } else if (d.clut == 1) {
            const_cast<GS*>(this)->readClut(d.tex0, d.texclut, from);
        } else if (d.clut == 2) {
            for (int k = 0; k < 256; ++k) d.pal[k] = d.cpsm == 0 ? clut_[k] : expand16(clut_[k], d.texa, true);
        } else {
            applyDecode(d, from);
        }
    }
    // The GPU may still be drawing: whoever runs this waits (gpuFinish) before the batch
    // counts as done. Its pages stay busy for the batches after it until then.
    addJobs(b.jobs.size());
    flushTo(b.jobs.size());
    return total;
}

void GS::gpuFinish(uint64_t seq) const {
    if (!gpuQueued_) return;
    GS* self = const_cast<GS*>(this);
    const auto t0 = std::chrono::steady_clock::now();
    const bool waited = gpu_->finish(seq);
    self->gpuWaitSecs += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (waited) ++self->gpuFinishes;
    if (seq != ~0ull) {                                      // older runs only: the rest is still queued
        while (!gpuSurfs_.empty() && gpuSurfs_.front().seq <= seq) self->gpuSurfs_.pop_front();
        return;
    }
    self->gpuQueued_ = false;
    self->gpuSurfs_.clear();
    std::memset(self->gpuWrSeq_, 0, sizeof gpuWrSeq_); std::memset(self->gpuRdSeq_, 0, sizeof gpuRdSeq_);
}

uint64_t GS::renderBatch(const Batch& b) {
    static const bool gpuCheck = std::getenv("PS2_GPU_CHECK") != nullptr;
    if (useGpu_ && !gpuCheck) return renderBatchGpu(b);
    uint64_t total = 0;
    size_t start = 0;
    for (const Batch::Decode& d : b.decodes) {               // draw up to each decode, then decode
        total += renderJobs(b, start, d.at);
        if (d.upload) {
            Trx t = d.trx;
            trxWords(t, d.words.data(), d.words.size(), true);
        } else if (d.display) {
            GS* self = const_cast<GS*>(this);
            self->dispOk_ = readDisplay(d.words.data(), self->dispBuf_, self->dispW_, self->dispH_);
            self->dispReady_.store(true, std::memory_order_release);
        } else if (d.clut == 1) {
            const_cast<GS*>(this)->readClut(d.tex0, d.texclut);
        } else if (d.clut == 2) {
            for (int k = 0; k < 256; ++k) d.pal[k] = d.cpsm == 0 ? clut_[k] : expand16(clut_[k], d.texa, true);
        } else {
            applyDecode(d);
        }
        start = d.at;
    }
    return total + renderJobs(b, start, b.jobs.size());
}

// First primitive in [from, to) that samples VRAM pages drawn by an earlier one in the
// range (render to texture, then draw with it). Both renderers draw a range in parallel
// (bands, GPU threads), so such a range is drawn in two parts, in order.
// Drawing over what an earlier one still samples is a hazard too. The CPU splits there as
// well; for the GPU (`snap` given) the pages sampled are listed instead: every sample in
// the range is of VRAM as it was before the range, so the GPU copies those pages first
// and samples the copy. (MC3 shifts a picture sideways strip by strip that way.)
size_t GS::vramTexHazard(const Batch& b, size_t from, size_t to, std::vector<uint16_t>* snap) const {
    if (snap) snap->clear();
    if (!b.looks) return to;
    bool any = false;
    for (size_t k = from; k < to && !any; ++k) { const DrawState& st = b.states[b.jobs[k].state]; any = st.ps.tme && !st.tex && !b.jobs[k].own; }
    if (!any) return to;
    // For each of the four bytes of a word by itself. (Hulk: Ultimate Destruction makes the red and blue of its picture
    // into the green of the same one, in 500 strips a picture: what is read isn't what is written.)
    using Marks = uint64_t[4][8];
    Marks drawn = {}, read = {};
    bool over = false;
    auto writes = [](uint32_t psm, uint32_t mask) -> uint32_t {
        if (psm != PSMCT32 && psm != PSMCT24) return 15;
        uint32_t l = 0;
        for (int i = 0; i < 4; ++i) if (~(mask >> (8 * i)) & 255) l |= 1u << i;
        return psm == PSMCT24 ? l & 7 : l;
    };
    auto reads = [](const PixSetup& ps, int u0, int v0, int u1, int v1) -> uint32_t {
        switch (ps.tpsm) {
        case PSMCT24: case PSMZ24: return 7;
        case PSMT8H: case PSMT4HL: case PSMT4HH: return 8;
        case PSMT8: {
            static const std::array<uint8_t, 256> at = [] { std::array<uint8_t, 256> t{}; for (uint32_t i = 0; i < 256; ++i) t[i] = static_cast<uint8_t>(1u << (addr8(0, 2, i & 15, i >> 4) & 3)); return t; }();
            uint32_t l = 0;
            for (int v = v0; v < v1 && v < v0 + 16 && l != 15; ++v) for (int u = u0; u < u1 && u < u0 + 16; ++u) l |= at[static_cast<size_t>((v & 15) * 16 + (u & 15))];
            return l; }
        default: return 15;
        }
    };
    auto pages = [&](Marks& m, bool test, uint32_t bytes, uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
        if (x1 <= x0 || y1 <= y0) return false;
        int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
        const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2);
        const int base = static_cast<int>(bp / 32), extra = (bp & 31) ? 1 : 0;
        for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
            for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
                const int pg = (base + py * bwPages + px) & 511;
                for (int l = 0; l < 4; ++l) {
                    if (!(bytes >> l & 1)) continue;
                    if (test) { if ((m[l][pg >> 6] >> (pg & 63)) & 1) return true; }
                    else m[l][pg >> 6] |= 1ull << (pg & 63);
                }
            }
        return false;
    };
    auto done = [&](size_t k) {
        if (snap && over)
            for (int pg = 0; pg < 512; ++pg) if (((read[0][pg >> 6] | read[1][pg >> 6] | read[2][pg >> 6] | read[3][pg >> 6]) >> (pg & 63)) & 1) snap->push_back(static_cast<uint16_t>(pg));
        return k;
    };
    // One rectangle around all that is drawn into each buffer.
    Surf areas[8]; int nAreas = 0; bool fits = true;
    auto put = [&](uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
        if (x1 <= x0 || y1 <= y0) return;
        for (int i = nAreas; i-- > 0;) {
            Surf& a = areas[i];
            if (a.bp == bp && a.bw == bw && a.psm == psm) { a.x0 = std::min(a.x0, x0); a.y0 = std::min(a.y0, y0); a.x1 = std::max(a.x1, x1); a.y1 = std::max(a.y1, y1); return; }
        }
        if (nAreas == 8) { fits = false; return; }
        areas[nAreas++] = {psm, bp, bw, x0, y0, x1, y1};
    };
    auto alike = [](uint32_t a, uint32_t c) {                // pixels in the same places
        auto wide = [](uint32_t f) { return f == PSMCT32 || f == PSMCT24 || f == PSMT8H || f == PSMT4HL || f == PSMT4HH; };
        return a == c || (wide(a) && wide(c)) || ((a == PSMZ32 || a == PSMZ24) && (c == PSMZ32 || c == PSMZ24));
    };
    auto meets = [&](const Surf& u) {
        if (u.x1 <= u.x0 || u.y1 <= u.y0) return false;
        for (int i = 0; i < nAreas; ++i) {
            const Surf& a = areas[i];
            // (Within the buffer's width, and not so far down that it comes round again.)
            const int wide = static_cast<int>(std::max(1u, u.bw)) * 64;
            if (u.bp == a.bp && u.bw == a.bw && alike(u.psm, a.psm) && u.x1 <= wide && a.x1 <= wide && a.y1 <= 512 && u.y1 <= 512) {
                if (u.x0 < a.x1 && u.x1 > a.x0 && u.y0 < a.y1 && u.y1 > a.y0) return true;
            } else if (surfOverlap(u, a)) return true;
        }
        return false;
    };
    for (size_t k = from; k < to; ++k) {
        const PrimJob& j = b.jobs[k];
        const PixSetup& ps = b.states[j.state].ps;
        const bool vt = ps.tme && !b.states[j.state].tex && !j.own;
        int u0 = 0, v0 = 0, u1 = 0, v1 = 0;
        if (vt) texRegion(ps, j.type, j.v, u0, v0, u1, v1);
        const uint32_t looks = vt ? reads(ps, u0, v0, u1, v1) : 0, puts = writes(ps.fpsm, ps.fbmsk);
        // The same page isn't the same pixels: the rectangles decide. (Ratchet & Clank moves its picture a little, in strips
        // half a page wide: each of them waited for the one before.)
        if (k > from && vt && pages(drawn, true, looks, ps.tpsm, ps.tbp, ps.tbw, u0, v0, u1, v1) &&
            (!fits || meets({ps.tpsm, ps.tbp, ps.tbw, std::max(0, u0), std::max(0, v0), std::min(2048, u1), std::min(2048, v1)}))) return done(k);
        const int nv = j.type <= 0 ? 1 : (j.type <= 2 || j.type == 6) ? 2 : 3;
        int x0 = 4096, x1 = -1;
        if (j.type >= 3) for (int i = 0; i < nv; ++i) { x0 = std::min(x0, (j.v[i].x + 15) >> 4); x1 = std::max(x1, (j.v[i].x + 15) >> 4); }
        else for (int i = 0; i < nv; ++i) { x0 = std::min(x0, (j.v[i].x >> 4) - 1); x1 = std::max(x1, (j.v[i].x >> 4) + 2); }
        x0 = std::max(x0, ps.scx0); x1 = std::min(x1, ps.scx1 + 1);
        const bool wz = ps.zte && !ps.zmsk;
        // (24-bit depths leave the upper byte of a word alone. Jak and Daxter keeps its letters there: each one drawn
        // was a run of its own, a hundred for a page of text.)
        const uint32_t zputs = ps.zpsm == PSMZ24 ? 7 : 15;
        if (!over && vt && snap) pages(read, false, looks, ps.tpsm, ps.tbp, ps.tbw, u0, v0, u1, v1);   // GPU: its own pixels count as well
        // ... or that draws over pages an earlier one still samples.
        if ((k > from || snap) && !over && (pages(read, true, puts, ps.fpsm, ps.fbp, ps.fbw, x0, j.y0, x1, j.y1) ||
                         (wz && pages(read, true, zputs, ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1)))) {
            if (!snap) return k;
            over = true;
        }
        put(ps.fpsm, ps.fbp, ps.fbw, x0, j.y0, x1, j.y1);
        if (wz) put(ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1);
        pages(drawn, false, puts, ps.fpsm, ps.fbp, ps.fbw, x0, j.y0, x1, j.y1);
        if (wz) pages(drawn, false, zputs, ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1);
        if (vt) pages(read, false, looks, ps.tpsm, ps.tbp, ps.tbw, u0, v0, u1, v1);
    }
    return done(to);
}

// First primitive in [from, to) that draws into memory an earlier one in the range drew
// into with another layout (format, width or start). A pixel of one is then not a pixel of
// the other, so the GPU, which draws many 8x8 squares at a time, couldn't keep the order.
size_t GS::layoutHazard(const Batch& b, size_t from, size_t to) const {
    auto swiz = [](uint32_t psm) -> uint32_t {               // formats that place pixels alike
        switch (psm) {
        case PSMCT16: return 1; case PSMCT16S: return 2; case PSMZ16: return 3; case PSMZ16S: return 4;
        case PSMZ32: case PSMZ24: return 5; default: return 0;
        }
    };
    auto keyOf = [&](uint32_t bp, uint32_t bw, uint32_t psm) { return (bp << 9) | (bw << 3) | swiz(psm); };
    auto usesZ = [](const PixSetup& ps) { return ps.zte && (ps.ztst >= 2 || !ps.zmsk); };
    // Only the alpha byte is written and a 24-bit depth is only read: other bits, whatever the layout.
    // (Tenkaichi 3 marks the far parts of its pictures that way, frame and depth buffer in one place.)
    auto apart = [](const PixSetup& ps) {
        return (ps.fpsm == PSMCT32 || ps.fpsm == PSMZ32) && (ps.zpsm == PSMZ24 || ps.zpsm == PSMCT24) && ps.zmsk && (ps.fbmsk & 0xFFFFFF) == 0xFFFFFF;
    };
    // First what each buffer is drawn to as a whole. Mostly these don't meet, and that is that.
    struct Area { uint32_t key, psm, bp, bw; int x0, y0, x1, y1; } areas[12]; int nAreas = 0; bool fits = true;
    auto grow = [&](uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        const uint32_t key = keyOf(bp, bw, psm);
        for (int i = 0; i < nAreas; ++i) {
            Area& a = areas[i];
            if (a.key == key) { a.x0 = std::min(a.x0, x0); a.y0 = std::min(a.y0, y0); a.x1 = std::max(a.x1, x1); a.y1 = std::max(a.y1, y1); return; }
        }
        if (nAreas == 12) { fits = false; return; }
        areas[nAreas++] = {key, psm, bp, bw, x0, y0, x1, y1};
    };
    auto columns = [](const PrimJob& j, const PixSetup& ps, int& x0, int& x1) {
        const int nv = j.type <= 0 ? 1 : (j.type <= 2 || j.type == 6) ? 2 : 3;
        x0 = 4096; x1 = -1;
        if (j.type >= 3) for (int i = 0; i < nv; ++i) { x0 = std::min(x0, (j.v[i].x + 15) >> 4); x1 = std::max(x1, (j.v[i].x + 15) >> 4); }
        else for (int i = 0; i < nv; ++i) { x0 = std::min(x0, (j.v[i].x >> 4) - 1); x1 = std::max(x1, (j.v[i].x >> 4) + 2); }
        x0 = std::max(x0, ps.scx0); x1 = std::min(x1, ps.scx1 + 1);
    };
    bool same = true; uint32_t firstF = 0, firstZ = 0, last = ~0u; bool haveZ = false;
    for (size_t k = from; k < to && same; ++k) {
        if (b.jobs[k].state == last) continue;
        last = b.jobs[k].state;
        const PixSetup& ps = b.states[last].ps;
        const uint32_t f = keyOf(ps.fbp, ps.fbw, ps.fpsm);
        if (k == from) firstF = f; else if (f != firstF) same = false;
        if (usesZ(ps)) {
            const uint32_t z = keyOf(ps.zbp, ps.fbw, ps.zpsm);
            if (!haveZ) { firstZ = z; haveZ = true; } else if (z != firstZ) same = false;
        }
    }
    if (same) return to;
    for (size_t k = from; k < to && fits;) {
        const uint32_t state = b.jobs[k].state;
        const PixSetup& ps = b.states[state].ps;
        int x0 = 4096, y0 = 4096, x1 = -1, y1 = -1;
        for (; k < to && b.jobs[k].state == state; ++k) {
            const PrimJob& j = b.jobs[k];
            int a0, a1; columns(j, ps, a0, a1);
            if (a1 <= a0 || j.y1 <= j.y0) continue;
            x0 = std::min(x0, a0); x1 = std::max(x1, a1); y0 = std::min(y0, j.y0); y1 = std::max(y1, j.y1);
        }
        if (x1 <= x0 || y1 <= y0) continue;
        grow(ps.fpsm, ps.fbp, ps.fbw, x0, y0, x1, y1);
        if (usesZ(ps)) grow(ps.zpsm, ps.zbp, ps.fbw, x0, y0, x1, y1);
    }
    if (fits) {
        uint64_t taken[8] = {}; bool meet = false;
        for (int i = 0; i < nAreas && !meet; ++i) {
            const Area& a = areas[i];
            uint64_t m[8] = {};
            const int ax0 = std::max(0, a.x0), ay0 = std::max(0, a.y0), ax1 = std::min(2048, a.x1), ay1 = std::min(2048, a.y1);
            if (ax1 <= ax0 || ay1 <= ay0) continue;
            int pw, ph, perBw; pageGeom(a.psm, pw, ph, perBw);
            const int bwPages = std::max<int>(1, static_cast<int>(a.bw) * perBw / 2), base = static_cast<int>(a.bp / 32), extra = (a.bp & 31) ? 1 : 0;
            for (int py = ay0 / ph; py <= (ay1 - 1) / ph; ++py)
                for (int px = ax0 / pw; px <= (ax1 - 1) / pw + extra; ++px) { const int pg = (base + py * bwPages + px) & 511; m[pg >> 6] |= 1ull << (pg & 63); }
            for (int w = 0; w < 8; ++w) { meet |= (taken[w] & m[w]) != 0; taken[w] |= m[w]; }
        }
        if (!meet) return to;
    }
    uint32_t owner[512]; std::memset(owner, 0xFF, sizeof owner);
    uint64_t looked[8] = {}, coloured[8] = {};               // pages read as depth by an "apart" primitive; with colour (not just alpha) or depth written
    auto pagesOf = [&](uint64_t* m, bool set, uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
        if (x1 <= x0 || y1 <= y0) return false;
        int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
        const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2), base = static_cast<int>(bp / 32), extra = (bp & 31) ? 1 : 0;
        for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
            for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
                const int pg = (base + py * bwPages + px) & 511;
                if (set) m[pg >> 6] |= 1ull << (pg & 63);
                else if ((m[pg >> 6] >> (pg & 63)) & 1) return true;
            }
        return false;
    };
    auto claim = [&](uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {   // false: taken by another layout
        x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
        if (x1 <= x0 || y1 <= y0) return true;
        const uint32_t key = keyOf(bp, bw, psm);
        int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
        const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2), base = static_cast<int>(bp / 32), extra = (bp & 31) ? 1 : 0;
        for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
            for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
                uint32_t& o = owner[(base + py * bwPages + px) & 511];
                if (o != ~0u && o != key) return false;
                o = key;
            }
        return true;
    };
    for (size_t k = from; k < to; ++k) {
        const PrimJob& j = b.jobs[k];
        const PixSetup& ps = b.states[j.state].ps;
        int x0, x1; columns(j, ps, x0, x1);
        if (usesZ(ps) && apart(ps)) {
            if ((!claim(ps.fpsm, ps.fbp, ps.fbw, x0, j.y0, x1, j.y1) || pagesOf(coloured, false, ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1)) && k > from) return k;
            pagesOf(looked, true, ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1);
            continue;
        }
        if ((!claim(ps.fpsm, ps.fbp, ps.fbw, x0, j.y0, x1, j.y1) || pagesOf(looked, false, ps.fpsm, ps.fbp, ps.fbw, x0, j.y0, x1, j.y1) ||
             (usesZ(ps) && (!claim(ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1) || pagesOf(looked, false, ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1)))) && k > from) return k;
        pagesOf(coloured, true, ps.fpsm, ps.fbp, ps.fbw, x0, j.y0, x1, j.y1);
        if (usesZ(ps) && !ps.zmsk) pagesOf(coloured, true, ps.zpsm, ps.zbp, ps.fbw, x0, j.y0, x1, j.y1);
    }
    return to;
}

uint64_t GS::renderJobs(const Batch& b, size_t from, size_t to) {
    if (from >= to) return 0;
    std::vector<uint16_t>* snap = useGpu_ ? &gpuSnap_ : nullptr;
    uint64_t n = 0;
    size_t alike = from;                                     // up to here the buffers keep out of each other's way
    for (size_t at = from; at < to;) {
        if (at >= alike) alike = layoutHazard(b, at, to);
        size_t end = vramTexHazard(b, at, alike, snap);      // the GPU keeps the order
        if (end == alike && alike < to && at > from) {       // it may be further from here than from where it was looked for
            if (const size_t further = layoutHazard(b, at, to); further > alike) { alike = further; end = vramTexHazard(b, at, alike, snap); }
        }
        n += renderRange(b, at, end);
        at = end;
    }
    return n;
}

uint64_t GS::renderRange(const Batch& b, size_t from, size_t to) {
    static const bool check = std::getenv("PS2_GPU_CHECK") != nullptr;
    if (useGpu_ && check) {
        // Debug: draw the run both ways and report where the GPU path differs.
        std::vector<uint32_t> before(vram.begin(), vram.end());
        if (drawOnGpu(b, from, to)) {
            std::vector<uint32_t> gpuOut(vram.begin(), vram.end());
            std::copy(before.begin(), before.end(), vram.begin());
            useGpu_ = false; const uint64_t n = renderJobs(b, from, to); useGpu_ = true;
            size_t diff = 0, first = ~size_t(0);
            for (size_t i = 0; i < vram.size(); ++i) if (vram[i] != gpuOut[i]) { ++diff; if (first == ~size_t(0)) first = i; }
            static int reports = 0;
            if (diff && reports++ < 6) {
                std::fprintf(stderr, "[gpu-check] run %zu..%zu: %zu words differ, first word %zu cpu %08x gpu %08x before %08x\n", from, to, diff, first,
                             vram[first], gpuOut[first], before[first]);
                for (size_t k = from; k < to && k < from + 4; ++k) {
                    const PrimJob& j = b.jobs[k]; const PixSetup& ps = b.states[j.state].ps;
                    std::fprintf(stderr, "   prim type %d fpsm %x fbp %x fbw %u zte %d ztst %u zpsm %x zbp %x tme %d tpsm %x abe %d ate %d fst %d gour %d\n",
                                 j.type, ps.fpsm, ps.fbp, ps.fbw, ps.zte, ps.ztst, ps.zpsm, ps.zbp, ps.tme, ps.tpsm, ps.abe, ps.ate, ps.fst, b.states[j.state].gouraud);
                }
            }
            ++gpuRuns;
            return n;
        }
        ++cpuRuns;
        useGpu_ = false; const uint64_t n = renderJobs(b, from, to); useGpu_ = true;
        return n;
    }
    if (useGpu_) {
        if (drawOnGpu(b, from, to)) { ++gpuRuns; return 0; }
        ++cpuRuns;
        gpuFinish();                                         // the CPU draws into VRAM below
        uint64_t n = 0;                                      // and splits at more places than the GPU
        for (size_t at = from; at < to;) { const size_t end = vramTexHazard(b, at, to, nullptr); n += renderRangeCpu(b, at, end); at = end; }
        return n;
    }
    return renderRangeCpu(b, from, to);
}

uint64_t GS::renderRangeCpu(const Batch& b, size_t from, size_t to) {
    gpuFinish();
    WorkPool& pool = WorkPool::get();
    uint64_t area = 0;
    if (b.decodes.empty()) area = b.area;
    else for (size_t k = from; k < to; ++k) area += b.jobs[k].area;
    if (pool.threads() < 2 || area < 16000) {
        uint64_t n = 0;
        for (size_t k = from; k < to; ++k) n += drawJob(b.states, b.jobs[k], b.jobs[k].y0, b.jobs[k].y1);
        return n;
    }
    int top = 2048, bottom = 0;
    for (size_t k = from; k < to; ++k) { top = std::min(top, b.jobs[k].y0); bottom = std::max(bottom, b.jobs[k].y1); }
    // Bands follow the GS's 8-row block grid, so pixels that share a memory word
    // (16-bit and smaller formats) always land in the same band.
    constexpr int kBand = 8;
    const int first = top & ~(kBand - 1);
    const int bands = (bottom - first + kBand - 1) / kBand;
    std::atomic<uint64_t> total{0};
    pool.run(bands, [&](int i) {
        const int ya = first + i * kBand, yb = ya + kBand;
        uint64_t n = 0;
        for (size_t k = from; k < to; ++k) {
            const PrimJob& j = b.jobs[k];
            if (j.y1 > ya && j.y0 < yb) n += drawJob(b.states, j, std::max(j.y0, ya), std::min(j.y1, yb));
        }
        total.fetch_add(n, std::memory_order_relaxed);
    });
    return total.load();
}

void GS::renderLoop() {
    promoteThread(kGsRenderThread);
    // Batches go to the GPU as soon as they arrive, and each is reported done as soon as the
    // GPU has finished with it, so that the GS thread fills the next one while the GPU still
    // draws. (Reporting them all together made the two take turns: one slept while the
    // other worked.) Until it is reported, a batch's pages count as being drawn.
    uint64_t sent = 0;                                       // batches handed to the GPU so far
    uint64_t seqs[kFly] = {};                                // the last GPU run of each
    bool waited = false;                                     // for more, since the last batch
    std::unique_lock<std::mutex> lk(rm_);
    sent = flyDone_.load(std::memory_order_relaxed);
    for (;;) {
        const uint64_t done = flyDone_.load(std::memory_order_relaxed);
        if (done == sent) rcv_.wait(lk, [&] { return quit_ || sent < submitted_; });
        if (quit_) return;
        // Nobody waits, and there is time: see whether more comes before the GPU is sent off. Every time it is, it
        // wakes up, puts what it holds in its tile memory back and fetches it again for the next batch.
        if (sent == submitted_ && calm.load(std::memory_order_relaxed) && !waiters_ && !waited && gpuQueued_) {
            waited = !rcv_.wait_for(lk, std::chrono::milliseconds(2), [&] { return quit_ || sent < submitted_ || waiters_ > 0; });
            continue;
        }
        if (sent < submitted_) {
            waited = false;
            lk.unlock();
            const int slot = static_cast<int>(sent % kFly);
            flyPixelsSlot_[slot] = renderBatch(fly_[slot]);
            seqs[slot] = gpuQueued_ ? gpu_->lastSeq() : 0;
            lk.lock();
            ++sent;
            continue;
        }
        lk.unlock();
        if (done + 1 == sent) gpuFinish();                   // the last one: nothing stays queued
        else if (seqs[done % kFly]) gpuFinish(seqs[done % kFly]);
        lk.lock();
        flyDone_.store(done + 1, std::memory_order_release);
        rdone_.notify_all();
    }
}

void GS::reclaim() {
    const uint64_t done = flyDone_.load(std::memory_order_acquire);
    if (reclaimed_ == done) return;
    while (reclaimed_ < done) {
        Batch& b = fly_[reclaimed_ % kFly];
        stats.pixels += flyPixelsSlot_[reclaimed_ % kFly];
        b.jobs.clear(); b.states.clear(); b.pals.clear(); b.retired.clear(); b.decodes.clear();
        b.clutOps = 0; b.area = 0;
        std::memset(b.dirty, 0, sizeof b.dirty);
        ++reclaimed_;
    }
    // What is still in flight.
    std::memset(flyDirty_, 0, sizeof flyDirty_);
    flyClutOps_ = 0;
    for (uint64_t i = reclaimed_; i < submitted_; ++i) {
        const Batch& b = fly_[i % kFly];
        for (int k = 0; k < 8; ++k) flyDirty_[k] |= b.dirty[k];
        flyClutOps_ += b.clutOps;
    }
}

void GS::waitIdle(int reason) {
    if (!async_) return;
    if (flyDone_.load(std::memory_order_acquire) < submitted_) {
        const auto t0 = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> lk(rm_);
        if (calm.load(std::memory_order_relaxed)) rcv_.notify_one();
        ++waiters_;
        rdone_.wait(lk, [&] { return flyDone_.load(std::memory_order_acquire) >= submitted_; });
        --waiters_;
        ++stats.syncs[reason & 7];
        stats.syncWait[reason & 7] += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    reclaim();
}

void GS::submit() {
    if (batch_.empty() && decodes_.empty()) return;
    if (trxDeferred_) { trxDeferred_ = false; trxWaitFirst_ = true; }   // an upload part-way: the rest waits for this batch
    if (!async_) {
        Batch& b = fly_[0];
        b.jobs.swap(batch_); b.states.swap(states_); b.pals.swap(batchPals_); b.retired.swap(retired_); b.decodes.swap(decodes_);
        b.area = batchArea_; b.looks = batchLooks_;
        stats.pixels += renderBatch(b);
        gpuFinish();
        b.jobs.clear(); b.states.clear(); b.pals.clear(); b.retired.clear(); b.decodes.clear();
        b.area = 0;
    } else {
        reclaim();
        if (submitted_ - reclaimed_ >= static_cast<uint64_t>(kFly)) {   // all slots busy: wait for the oldest
            const auto t0 = std::chrono::steady_clock::now();
            std::unique_lock<std::mutex> lk(rm_);
            if (calm.load(std::memory_order_relaxed)) rcv_.notify_one();
            ++waiters_;
            rdone_.wait(lk, [&] { return flyDone_.load(std::memory_order_acquire) > reclaimed_; });
            --waiters_;
            lk.unlock();
            ++stats.syncs[kSyncOther];
            stats.syncWait[kSyncOther] += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            reclaim();
        }
        Batch& b = fly_[submitted_ % kFly];
        b.jobs.swap(batch_); b.states.swap(states_); b.pals.swap(batchPals_); b.retired.swap(retired_); b.decodes.swap(decodes_);
        b.clutOps = clutOpsCur_;
        b.area = batchArea_; b.looks = batchLooks_;
        std::memcpy(b.dirty, batchDirty_, sizeof batchDirty_);
        for (int k = 0; k < 8; ++k) flyDirty_[k] |= batchDirty_[k];
        flyClutOps_ += clutOpsCur_;
        { std::lock_guard<std::mutex> lk(rm_); ++submitted_; }
        rcv_.notify_one();
    }
    clutOpsCur_ = 0;
    batch_.clear(); states_.clear(); batchPals_.clear(); retired_.clear(); decodes_.clear();
    batchPalKey_ = ~0ull;
    batchArea_ = 0; batchHeld_ = 0; batchLooks_ = false;
    std::memset(batchDirty_, 0, sizeof batchDirty_);
}

bool GS::displayChanged(const uint64_t* priv) {
    const int c = (priv[0] & 2) ? 1 : 0;
    uint64_t dispfb = priv[c ? 9 : 7]; const uint64_t display = priv[c ? 10 : 8];
    const uint32_t fbw = std::max<uint32_t>(1, bits(dispfb, 9, 6)), psm = bits(dispfb, 15, 5), dbx = bits(dispfb, 32, 11), dby = bits(dispfb, 43, 11);
    const uint32_t w = (bits(display, 32, 12) + 1) / (bits(display, 23, 4) + 1), h = (bits(display, 44, 11) + 1) / (bits(display, 27, 2) + 1);
    if (priv[2] & 1) dispfb &= ~(1ull << 43);            // interlaced: the other field starts a line further down
    uint64_t key = 0x9E3779B97F4A7C15ull;
    auto mix = [&](uint64_t v) { key = (key ^ v) * 0x100000001B3ull; key ^= key >> 29; };
    mix(priv[0]); mix(priv[2]); mix(dispfb); mix(display);
    int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
    const int bwPages = std::max<int>(1, static_cast<int>(fbw) * perBw / 2), base = static_cast<int>(bits(dispfb, 0, 9));
    if (w && h && w <= 2048 && h <= 2048)
        for (uint32_t py = dby / ph; py <= (dby + h) / ph; ++py)
            for (uint32_t px = dbx / pw; px <= (dbx + w - 1) / pw; ++px) mix(pageGen_[(base + py * bwPages + px) & 511]);
    key |= 1;
    if (key == dispKey_) return false;
    dispKey_ = key;
    return true;
}

void GS::queueDisplay(const uint64_t* priv) {
    if (dispPending_) {                                  // the previous picture was never collected: drop it
        if (!dispReady_.load(std::memory_order_acquire)) flush(kSyncDisplay);
        dispPending_ = false; dispReady_.store(false);
    }
    dispPending_ = true;
    if (!async_) {
        flush(kSyncDisplay);
        dispOk_ = readDisplay(priv, dispBuf_, dispW_, dispH_);
        dispReady_.store(true);
        return;
    }
    Batch::Decode op{};
    op.at = batch_.size(); op.e = nullptr; op.display = true;
    op.words.assign(priv, priv + 0x80);
    decodes_.push_back(std::move(op));
    // Nothing may write VRAM directly before it is read out.
    std::memset(batchDirty_, 0xFF, sizeof batchDirty_);
    submit();                                            // start drawing now; don't wait
}

bool GS::takeDisplay(std::vector<uint32_t>& out, uint32_t& w, uint32_t& h, bool wait) {
    if (!dispPending_) return false;
    if (!dispReady_.load(std::memory_order_acquire)) {
        if (!wait) return false;
        flush(kSyncDisplay);
    }
    dispPending_ = false;
    dispReady_.store(false);
    if (!dispOk_) return false;
    out.swap(dispBuf_);
    w = dispW_; h = dispH_;
    return true;
}

void GS::flush(int reason) {
    submit();
    waitIdle(reason);
}

uint32_t GS::texel(const Ctx& c, int u, int v) const {
    const uint64_t t0 = c.tex0;
    const uint32_t tbp = bits(t0, 0, 14), tbw = bits(t0, 14, 6), psm = bits(t0, 20, 6);
    const int tw = 1 << std::min<uint32_t>(bits(t0, 26, 4), 10), th = 1 << std::min<uint32_t>(bits(t0, 30, 4), 10);
    auto wrap = [](int x, int size, uint32_t mode, int mn, int mx) {
        switch (mode) {
        case 0: return x & (size - 1);
        case 1: return x < 0 ? 0 : x >= size ? size - 1 : x;
        case 2: return x < mn ? mn : x > mx ? mx : x;
        default: return (x & mn) | mx;
        }
    };
    u = wrap(u, tw, bits(c.clamp, 0, 2), bits(c.clamp, 4, 10), bits(c.clamp, 14, 10));
    v = wrap(v, th, bits(c.clamp, 2, 2), bits(c.clamp, 24, 10), bits(c.clamp, 34, 10));
    const uint32_t raw = readPixel(psm, tbp, tbw, static_cast<uint32_t>(u) & 2047, static_cast<uint32_t>(v) & 2047);
    const bool aem = (texa_ >> 15) & 1;
    switch (psm) {
    case PSMCT32: case PSMZ32: return raw;
    case PSMCT24: case PSMZ24: return raw | ((aem && !raw) ? 0 : bits(texa_, 0, 8) << 24);
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return expand16(raw, texa_, true);
    default: {
        const uint32_t cpsm = bits(t0, 51, 4);
        uint32_t idx = raw;
        if (psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH) idx = (bits(t0, 56, 5) * 16 + raw) & 255;
        const uint32_t e = clut_[idx];
        return cpsm == 0 ? e : expand16(e, texa_, true);
    }
    }
}

uint32_t GS::sampleTexture(const Ctx& c, float u, float v) const {
    const bool linear = (c.tex1 >> 5) & 1;   // MMAG (good enough: no mipmapping yet)
    if (!linear) return texel(c, static_cast<int>(std::floor(u)), static_cast<int>(std::floor(v)));
    u -= 0.5f; v -= 0.5f;
    const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
    const float fu = u - iu, fv = v - iv;
    const uint32_t t00 = texel(c, iu, iv), t10 = texel(c, iu + 1, iv), t01 = texel(c, iu, iv + 1), t11 = texel(c, iu + 1, iv + 1);
    uint32_t out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const float a = ((t00 >> sh) & 255) * (1 - fu) + ((t10 >> sh) & 255) * fu;
        const float b = ((t01 >> sh) & 255) * (1 - fu) + ((t11 >> sh) & 255) * fu;
        out |= static_cast<uint32_t>(clamp8(static_cast<int>(a * (1 - fv) + b * fv + 0.5f))) << sh;
    }
    return out;
}

namespace {
// Page size in pixels and pages per buffer-width unit, by pixel format.
void pageGeom(uint32_t psm, int& pw, int& ph, int& perBw) {
    switch (psm) {
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: pw = 64; ph = 64; perBw = 2; break;
    case PSMT8: pw = 128; ph = 64; perBw = 1; break;
    case PSMT4: pw = 128; ph = 128; perBw = 1; break;
    default: pw = 64; ph = 32; perBw = 2; break;   // 32-bit layouts (also T8H / T4HL / T4HH)
    }
}
}

// Texels [x0,x1) x [y0,y1) a primitive can sample (after wrapping/clamping). MC3's speed
// blur draws 8x8 sprites from "1024x1024" textures: taking the whole texture would make
// every sprite look like it reads all of VRAM.
void GS::texRegion(const PixSetup& p, uint32_t type, const Vertex* v, int& x0, int& y0, int& x1, int& y1) {
    x0 = 0; y0 = 0; x1 = std::max(p.tw, p.maxU + 1); y1 = std::max(p.th, p.maxV + 1);
    const int n = type == 0 ? 1 : (type >= 3 && type <= 5) ? 3 : 2;
    float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
    for (int k = 0; k < n; ++k) {
        float u, w;
        if (p.fst) { u = v[k].u / 16.0f; w = v[k].v / 16.0f; }
        else {
            const float q = type == 6 ? v[1].q : v[k].q;
            if (!(q > 1e-20f)) return;                        // perspective bounds need one sign of Q
            u = v[k].s / q * p.scaleU; w = v[k].t / q * p.scaleV;
        }
        if (!(std::fabs(u) < 1e6f) || !(std::fabs(w) < 1e6f)) return;
        u0 = std::min(u0, u); u1 = std::max(u1, u); v0 = std::min(v0, w); v1 = std::max(v1, w);
    }
    // A sprite's texels: those of the first and the last pixel it draws (drawSpriteT's sums) and what lies
    // between. Screens are copied in strips from one buffer to the one right behind it in memory: a row or
    // column too many here, and each strip seems to read what the one before it drew.
    if (type == 6) {
        const Vertex& l = v[0].x <= v[1].x ? v[0] : v[1]; const Vertex& r = v[0].x <= v[1].x ? v[1] : v[0];
        const Vertex& t = v[0].y <= v[1].y ? v[0] : v[1]; const Vertex& d = v[0].y <= v[1].y ? v[1] : v[0];
        const int px0 = std::max((l.x + 15) >> 4, p.scx0), px1 = std::min((r.x + 15) >> 4, p.scx1 + 1);
        const int py0 = std::max((t.y + 15) >> 4, p.scy0), py1 = std::min((d.y + 15) >> 4, p.scy1 + 1);
        const float q = p.fst ? 1.0f : v[1].q;
        if (px1 <= px0 || py1 <= py0) { x1 = y1 = 1; return; }     // draws nothing
        auto span = [&](float lo, float hi, int from, int to, int a0, int a1, float scale, uint32_t mode, int size, int mn, int mx, int& a, int& b) {
            const float inv = to > from ? 1.0f / static_cast<float>(to - from) : 0.0f;
            int first = 0, last = 0;
            for (int e = 0; e < 2; ++e) {
                float c = lo + (hi - lo) * (((e ? a1 - 1 : a0) * 16.0f - static_cast<float>(from)) * inv);
                c = p.fst ? c / 16.0f : c / q * scale;
                if (p.linear) c -= 0.5f;
                // (The GPU's sums are the same ones. A second texel that would count for less than 1/256 isn't mixed in.)
                const int i0 = static_cast<int>(std::floor(c)), i1 = i0 + (p.linear && (c - static_cast<float>(i0)) * 256.0f >= 1.0f ? 1 : 0);
                first = e ? std::min(first, i0) : i0; last = e ? std::max(last, i1) : i1;
            }
            int l2 = first, h2 = last + 1;
            if (mode == 0) { if (l2 < 0 || h2 > size) return; }      // wraps: all of it
            else if (mode == 1) { l2 = std::clamp(l2, 0, size - 1); h2 = std::clamp(h2, 1, size); }
            else if (mode == 2) { mx = std::max(mn, mx); l2 = std::clamp(l2, mn, mx); h2 = std::clamp(h2, mn + 1, mx + 1); }
            else return;
            a = l2; b = std::max(l2 + 1, h2);
        };
        if (p.fst) {
            span(l.u, r.u, l.x, r.x, px0, px1, 1, p.wmS, p.tw, p.minU, p.maxU, x0, x1);
            span(t.v, d.v, t.y, d.y, py0, py1, 1, p.wmT, p.th, p.minV, p.maxV, y0, y1);
        } else {
            span(l.s, r.s, l.x, r.x, px0, px1, p.scaleU, p.wmS, p.tw, p.minU, p.maxU, x0, x1);
            span(t.t, d.t, t.y, d.y, py0, py1, p.scaleV, p.wmT, p.th, p.minV, p.maxV, y0, y1);
        }
        return;
    }
    const float half = p.linear ? 0.5f : 0.0f; const int extra = p.linear ? 2 : 1;
    auto axis = [&](float lo, float hi, uint32_t mode, int size, int mn, int mx, int& a, int& b) {
        int l = static_cast<int>(std::floor(lo - half)), h = static_cast<int>(std::floor(hi - half)) + extra;
        const int m = 1;
        if (mode == 0) { if (l < 0 || h > size) return; l = std::max(l - m, 0); h = std::min(h + m, size); }   // wraps: all of it
        else if (mode == 1) { l = std::clamp(l - m, 0, size - 1); h = std::clamp(h + m, 1, size); }
        else if (mode == 2) { mx = std::max(mn, mx); l = std::clamp(l - m, mn, mx); h = std::clamp(h + m, mn + 1, mx + 1); }
        else return;
        a = l; b = std::max(l + 1, h);
    };
    axis(u0, u1, p.wmS, p.tw, p.minU, p.maxU, x0, x1);
    axis(v0, v1, p.wmT, p.th, p.minV, p.maxV, y0, y1);
}

void GS::protectPages(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) {
    x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
    if (x1 <= x0 || y1 <= y0) return;
    int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
    const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2);
    const int base = static_cast<int>(bp / 32);
    const int extra = (bp & 31) ? 1 : 0;
    for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
        for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
            const int pg = (base + py * bwPages + px) & 511;
            batchDirty_[pg >> 6] |= 1ull << (pg & 63);
        }
}

void GS::markPages(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1, bool drawn, bool byUpload) {
    if (x1 <= x0 || y1 <= y0) return;
    int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
    const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2);
    const int base = static_cast<int>(bp / 32);
    const int extra = (bp & 31) ? 1 : 0;                 // a buffer not starting on a page spills into the next
    for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
        for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
            const int pg = (base + py * bwPages + px) & 511;
            ++pageGen_[pg];
            pageDrawn_[pg] = !byUpload;
            if (drawn) batchDirty_[pg >> 6] |= 1ull << (pg & 63);
        }
}

bool GS::rectDirty(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) const {
    if (batch_.empty() && decodes_.empty() && !flyAny()) return false;
    x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(2048, x1); y1 = std::min(2048, y1);
    if (x1 <= x0 || y1 <= y0) return false;
    int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
    const int bwPages = std::max<int>(1, static_cast<int>(bw) * perBw / 2);
    const int base = static_cast<int>(bp / 32);
    const int extra = (bp & 31) ? 1 : 0;
    for (int py = y0 / ph; py <= (y1 - 1) / ph; ++py)
        for (int px = x0 / pw; px <= (x1 - 1) / pw + extra; ++px) {
            const int pg = (base + py * bwPages + px) & 511;
            if (((batchDirty_[pg >> 6] | flyDirty_[pg >> 6]) >> (pg & 63)) & 1) return true;
        }
    return false;
}

void GS::markDrawn(int x0, int y0, int x1, int y1) {
    const PixSetup& p = ps_;
    markPages(p.fpsm, p.fbp, p.fbw, x0, y0, x1, y1);
    if (p.zte && !p.zmsk) markPages(p.zpsm, p.zbp, p.fbw, x0, y0, x1, y1);
}

// What a batch keeps for its primitives (replaced versions of textures, uploads) can add up to far more
// than the primitives themselves: a game that writes small pieces into a big texture and draws after each
// makes a new version every time, 4 MB each. A phone closes the app for that, so such a batch goes early;
// at most kFly more are under way.
void GS::boundBatch(bool now) {
    if (!now && batchHeld_ < (32u << 20)) return;
    if (batch_.empty() && decodes_.empty()) {                // nothing queued uses them, only batches under way may
        if (async_) waitIdle(kSyncOther);
        retired_.clear(); batchHeld_ = 0;
        return;
    }
    submit();
}

void GS::retireTexture(std::unique_ptr<TexEntry> e) {
    batchHeld_ += e->rgba.size() * 4 + e->idx.size();
    retired_.push_back(std::move(e));
}

const GS::TexEntry* GS::cachedTexture() {
    boundBatch(false);
    const PixSetup& p = ps_;
    // Clamp regions reaching past the texture size need texels outside the cached area.
    if ((p.wmS >= 2 && p.maxU >= p.tw) || (p.wmT >= 2 && p.maxV >= p.th)) return nullptr;
    if (p.wmS == 3 && (p.minU | p.maxU) >= p.tw) return nullptr;
    if (p.wmT == 3 && (p.minV | p.maxV) >= p.th) return nullptr;
    const uint32_t psm = p.tpsm;
    const bool indexed = psm == PSMT8 || psm == PSMT4 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH;
    const bool texaDep = !indexed && psm != PSMCT32 && psm != PSMZ32;
    // The alpha byte of a picture used as a huge texture is a screen effect copying it in
    // small pieces: decoding all of it would cost far more than the few texels used.
    if ((psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH) && p.tw * p.th >= (1 << 18) && !rtOff_) { ++stats.texVram; return nullptr; }
    uint64_t key = p.tbp | (static_cast<uint64_t>(p.tbw) << 14) | (static_cast<uint64_t>(psm) << 20) |
                   (static_cast<uint64_t>(__builtin_ctz(p.tw)) << 26) | (static_cast<uint64_t>(__builtin_ctz(p.th)) << 30);
    if (texaDep) key |= (texa_ & 0x1FFFFull) << 34 | ((texa_ >> 32) & 0xFFull) << 51;
    auto it = texCache_.find(key);
    TexEntry* e = it == texCache_.end() ? nullptr : it->second.get();
    const TexEntry* prev = nullptr;                          // the version being replaced
    std::unique_ptr<TexEntry> prevOwned;
    // Queued primitives may still use the old version: it is kept until the next flush
    // (pushed after any flush below, so it also outlives this function's own use of it).
    struct Retire { GS* gs; std::unique_ptr<TexEntry>& p; ~Retire() { if (p) gs->retireTexture(std::move(p)); } } retire{this, prevOwned};
    if (e) {
        bool valid = true;
        for (size_t k = 0; k < e->pages.size(); ++k) if (pageGen_[e->pages[k]] != e->gens[k]) { valid = false; break; }
        if (valid) { e->lastUse = ++texUse_; ++stats.texHits; return e; }
        // A texture the game keeps drawing into and then sampling (MC3 redraws one in
        // strips ~40 times a frame) is read straight from VRAM instead of decoded each
        // time: then the GPU can draw it all without waiting on the CPU in between.
        bool redrawn = false;                                 // changed by drawing, not uploads
        for (size_t k = 0; k < e->pages.size(); ++k) if (pageGen_[e->pages[k]] != e->gens[k] && pageDrawn_[e->pages[k]]) redrawn = true;
        if (redrawn && pagesDirtyInBatch(e->pages)) {
            if (++rtCount_[key] >= 3 && !rtOff_) { ++stats.texVram; return nullptr; }
        } else rtCount_.erase(key);
        auto bytesOf = [](const TexEntry& t) { return t.rgba.size() * 4 + t.idx.size(); };
        if (e->content && !pagesDirtyInBatch(e->pages)) {
            // Its pages were written: if they hold what they held when it was decoded (the
            // same texture uploaded again), or a version decoded earlier, reuse that.
            const uint64_t h = contentOf(e->pages);
            if (h == e->content) {
                for (size_t k = 0; k < e->pages.size(); ++k) e->gens[k] = pageGen_[e->pages[k]];
                e->lastUse = ++texUse_; ++stats.texHits; ++stats.texReuses; return e;
            }
            auto sit = texStore_.find(key ^ (h * 0x9E3779B97F4A7C15ull));
            std::unique_ptr<TexEntry> found;
            if (sit != texStore_.end() && sit->second->key == key && sit->second->content == h) {
                found = std::move(sit->second); texStore_.erase(sit);
                texStoreBytes_ -= bytesOf(*found);
            }
            texCacheBytes_ -= bytesOf(*e);
            std::unique_ptr<TexEntry> fresh;
            if (!found) { fresh = std::make_unique<TexEntry>(*e); }   // copy before it moves
            storeTexture(key, std::move(it->second));        // the old version, for later
            if (found) {
                it->second = std::move(found); e = it->second.get();
                texCacheBytes_ += bytesOf(*e);
                for (size_t k = 0; k < e->pages.size(); ++k) e->gens[k] = pageGen_[e->pages[k]];
                e->lastUse = ++texUse_; ++stats.texHits; ++stats.texReuses; return e;
            }
            // Not seen before: copy the old version and decode again only the parts of it
            // whose pages changed (MC3 redraws a small part of a big texture many times a
            // frame; decoding all of it every time cost most of the GS time in the city).
            fresh->content = 0;
            TexEntry* ne = fresh.get();
            std::vector<int> rects; size_t done = 0;
            changedRects(p, ne->pages, ne->gens, rects, done);
            for (size_t r = 0; r + 3 < rects.size(); r += 4) decodeRect(*ne, p, texa_, rects[r], rects[r + 1], rects[r + 2], rects[r + 3], vram.data());
            for (size_t k = 0; k < ne->pages.size(); ++k) ne->gens[k] = pageGen_[ne->pages[k]];
            ne->content = h;
            it->second = std::move(fresh); e = ne;
            texCacheBytes_ += bytesOf(*e);
            ++stats.texBuilds; ++stats.texPatches; stats.texelsDecoded += done;
            e->lastUse = ++texUse_;
            return e;
        } else {
            // Queued primitives may still use the old contents: keep them until the next flush.
            texCacheBytes_ -= bytesOf(*e);
            prev = e;
            prevOwned = std::move(it->second);               // goes to retired_ on the way out
            it->second = std::make_unique<TexEntry>();
            e = it->second.get();
        }
    } else {
        if (texCacheBytes_ > (96u << 20)) {                  // drop the least recently used half
            flush(kSyncOther);
            std::vector<std::pair<uint64_t, uint64_t>> uses;
            for (auto& kv : texCache_) uses.emplace_back(kv.second->lastUse, kv.first);
            std::sort(uses.begin(), uses.end());
            for (size_t k = 0; k < uses.size() / 2; ++k) {
                auto f = texCache_.find(uses[k].second);
                texCacheBytes_ -= f->second->rgba.size() * 4 + f->second->idx.size();
                texCache_.erase(f);
            }
        }
        auto fresh = std::make_unique<TexEntry>();
        e = fresh.get();
        texCache_[key] = std::move(fresh);
    }
    texCacheBytes_ -= e->rgba.size() * 4 + e->idx.size();
    e->w = p.tw; e->h = p.th; e->indexed = indexed; e->key = key; e->content = 0;
    e->pages.clear(); e->gens.clear();
    {
        int pw, ph, perBw; pageGeom(psm, pw, ph, perBw);
        const int bwPages = std::max<int>(1, static_cast<int>(p.tbw) * perBw / 2);
        const int base = static_cast<int>(p.tbp / 32);
        const int extra = (p.tbp & 31) ? 1 : 0;
        for (int py = 0; py <= (p.th - 1) / ph + extra; ++py)
            for (int px = 0; px <= (p.tw - 1) / pw + extra; ++px) {
                const uint16_t pg = static_cast<uint16_t>((base + py * bwPages + px) & 511);
                if (std::find(e->pages.begin(), e->pages.end(), pg) == e->pages.end()) { e->pages.push_back(pg); e->gens.push_back(pageGen_[pg]); }
            }
    }
    const size_t n = static_cast<size_t>(p.tw) * p.th;
    if (pagesDirtyInBatch(e->pages)) {                      // drawn by queued primitives
        for (size_t k = 0; k < e->pages.size(); ++k) e->gens[k] = pageGen_[e->pages[k]];
        if (async_) {
            // Decode it on the render thread, right after the primitives queued so far.
            if (indexed) { e->rgba.clear(); e->rgba.shrink_to_fit(); e->idx.assign(n, 0); }
            else { e->idx.clear(); e->idx.shrink_to_fit(); e->rgba.assign(n, 0); }
            Batch::Decode d{batch_.size(), e, p, texa_};
            // Usually only a little of it was drawn since the last version: start from that
            // and decode only the pages that changed (it is kept alive in retired_).
            if (prev && prev->pages == e->pages && prev->w == e->w && prev->h == e->h && prev->indexed == indexed) {
                d.src = prev;
                size_t done = 0;
                changedRects(p, prev->pages, prev->gens, d.rects, done);
                stats.texelsDecoded += done; ++stats.texPatches;
                stats.texelsDecoded -= n;                    // added back below as a full build
            }
            decodes_.push_back(std::move(d));
            // Its pages must not be overwritten before then: treat them as drawn.
            for (uint16_t pg : e->pages) batchDirty_[pg >> 6] |= 1ull << (pg & 63);
            texCacheBytes_ += e->rgba.size() * 4 + e->idx.size();
            ++stats.texBuilds; stats.texelsDecoded += n;
            e->lastUse = ++texUse_;
            return e;
        }
        flush(kSyncTexture);
    }
    size_t decoded = n;
    if (prev && prev->pages == e->pages && prev->w == e->w && prev->h == e->h && prev->indexed == indexed) {
        // Start from the version it replaces; decode only the pages that changed since.
        std::vector<int> rects; decoded = 0;
        changedRects(p, prev->pages, prev->gens, rects, decoded);
        if (indexed) { e->rgba.clear(); e->idx = prev->idx; } else { e->idx.clear(); e->rgba = prev->rgba; }
        e->renew();
        for (size_t r = 0; r + 3 < rects.size(); r += 4) decodeRect(*e, p, texa_, rects[r], rects[r + 1], rects[r + 2], rects[r + 3], vram.data());
        ++stats.texPatches;
    } else {
        decodeTexture(*e, p, texa_);
    }
    e->content = contentOf(e->pages);                       // VRAM is final here
    texCacheBytes_ += e->rgba.size() * 4 + e->idx.size();
    ++stats.texBuilds; stats.texelsDecoded += decoded;
    e->lastUse = ++texUse_;
    return e;
}

// 64 bits that stand for the 8 KB of a page. Games that send their textures anew for every picture
// (Tenkaichi 3) have a few hundred pages looked at each time, so it goes 64 bytes at a step, in vector
// registers: each half of a word times the other, with a key that depends on the place.
static uint64_t hashPage(const uint32_t* w) {
    typedef uint64_t v2 __attribute__((vector_size(16)));
    v2 acc[4] = {{0x9E3779B185EBCA87ull, 0xC2B2AE3D27D4EB4Full}, {0x165667B19E3779F9ull, 0x85EBCA77C2B2AE63ull},
                 {0x27D4EB2F165667C5ull, 0x9FB21C651E98DF25ull}, {0xD6E8FEB86659FD93ull, 0xA0761D6478BD642Full}};
    v2 key[4] = {{0xE7037ED1A0B428DBull, 0x8EBC6AF09C88C6E3ull}, {0x589965CC75374CC3ull, 0x1D8E4E27C47D124Full},
                 {0xEB44ACCAB455D165ull, 0x2D358DCCAA6C78A5ull}, {0x8BB84B93962EACC9ull, 0x4B33A62ED433D4A3ull}};
    const v2 step = {0x9E3779B97F4A7C15ull, 0xD1B54A32D192ED03ull}, mul = {0x9E3779B1ull, 0x9E3779B1ull}, low = {0xFFFFFFFFull, 0xFFFFFFFFull};
    for (int i = 0; i < 2048; i += 16) {
        for (int k = 0; k < 4; ++k) {
            v2 x; std::memcpy(&x, w + i + k * 4, 16);
            const v2 y = x ^ key[k];
            key[k] += step;
            acc[k] += (y & low) * (y >> 32) + __builtin_shufflevector(x, x, 1, 0);
        }
        if ((i & 255) == 240) for (v2& a : acc) { a ^= a >> 47; a = (a & low) * mul + (((a >> 32) * mul) << 32); }
    }
    uint64_t h = 0xFF51AFD7ED558CCDull;
    for (const v2& a : acc) for (int k = 0; k < 2; ++k) { h = (h ^ a[k]) * 0x94D049BB133111EBull; h ^= h >> 29; }
    return h;
}

uint64_t GS::contentOf(const std::vector<uint16_t>& pages) {
    uint64_t h = 0x243F6A8885A308D3ull;
    for (uint16_t pg : pages) {
        if (!pageHashOk_[pg] || pageHashGen_[pg] != pageGen_[pg]) {
            pageHash_[pg] = hashPage(&vram[static_cast<size_t>(pg) * 2048]) ^ pg;
            pageHashGen_[pg] = pageGen_[pg]; pageHashOk_[pg] = true;
        }
        h = (h ^ pageHash_[pg]) * 0x100000001B3ull; h ^= h >> 32;
    }
    return h ? h : 1;
}

void GS::storeTexture(uint64_t key, std::unique_ptr<TexEntry> e) {
    if (!e) return;
    if (!e->content) { retireTexture(std::move(e)); return; }
    const size_t bytes = e->rgba.size() * 4 + e->idx.size();
    const uint64_t k = key ^ (e->content * 0x9E3779B97F4A7C15ull);
    auto it = texStore_.find(k);
    if (it != texStore_.end()) {                              // same version kept already
        texStoreBytes_ -= it->second->rgba.size() * 4 + it->second->idx.size();
        retireTexture(std::move(it->second));
        texStore_.erase(it);
    }
    texStoreBytes_ += bytes;
    texStore_[k] = std::move(e);
    if (texStoreBytes_ > (64u << 20)) {                       // drop the least recently used half
        std::vector<std::pair<uint64_t, uint64_t>> uses;
        for (auto& kv : texStore_) uses.emplace_back(kv.second->lastUse, kv.first);
        std::sort(uses.begin(), uses.end());
        for (size_t i = 0; i < uses.size() / 2; ++i) {
            auto f = texStore_.find(uses[i].second);
            texStoreBytes_ -= f->second->rgba.size() * 4 + f->second->idx.size();
            retireTexture(std::move(f->second));              // queued primitives may still use it
            texStore_.erase(f);
        }
    }
}

// Rectangles of a texture (one per texture page) whose VRAM pages changed since `gens`.
void GS::changedRects(const PixSetup& p, const std::vector<uint16_t>& pages, const std::vector<uint32_t>& gens,
                      std::vector<int>& rects, size_t& texels) const {
    int pw, ph, perBw; pageGeom(p.tpsm, pw, ph, perBw);
    const int bwPages = std::max<int>(1, static_cast<int>(p.tbw) * perBw / 2);
    const int base = static_cast<int>(p.tbp / 32);
    const int extra = (p.tbp & 31) ? 1 : 0;
    auto changed = [&](int pg) {
        for (size_t k = 0; k < pages.size(); ++k) if (pages[k] == pg) return pageGen_[pg] != gens[k];
        return true;
    };
    for (int ty = 0; ty * ph < p.th; ++ty)
        for (int tx = 0; tx * pw < p.tw; ++tx) {
            const int vp = (base + ty * bwPages + tx) & 511;
            if (!changed(vp) && !(extra && changed((vp + 1) & 511))) continue;
            const int u0 = tx * pw, v0 = ty * ph, u1 = std::min(p.tw, u0 + pw), v1 = std::min(p.th, v0 + ph);
            rects.insert(rects.end(), {u0, v0, u1, v1});
            texels += static_cast<size_t>(u1 - u0) * (v1 - v0);
        }
}

void GS::applyDecode(const Batch::Decode& d, const uint32_t* from) const {
    if (!from) from = vram.data();
    d.e->renew();
    if (!d.src) { decodeTexture(*d.e, d.p, d.texa, from); return; }
    // (Into the storage it has: the GS thread may look at its size meanwhile.)
    if (d.e->indexed) std::copy_n(d.src->idx.data(), std::min(d.e->idx.size(), d.src->idx.size()), d.e->idx.data());
    else std::copy_n(d.src->rgba.data(), std::min(d.e->rgba.size(), d.src->rgba.size()), d.e->rgba.data());
    for (size_t r = 0; r + 3 < d.rects.size(); r += 4) decodeRect(*d.e, d.p, d.texa, d.rects[r], d.rects[r + 1], d.rects[r + 2], d.rects[r + 3], from);
}

// Texels as they lie in VRAM, a row at a time (sampling does the wrapping). Every texture a game uses goes
// through here at least once, and those it sends anew for each picture each time: on the phone that was the
// busiest thread of all when it went pixel by pixel.
void GS::decodeRect(TexEntry& e, const PixSetup& p, uint64_t texa, int u0, int v0, int u1, int v1, const uint32_t* from) const {
    const uint8_t* const v8 = reinterpret_cast<const uint8_t*>(from);
    e.renew();
    for (int v = v0; v < v1; ++v) {
        RowMap r;
        if (!rowMap(p.tpsm, p.tbp, p.tbw, static_cast<uint32_t>(v) & 2047, &r)) {       // a format that doesn't exist
            for (int u = u0; u < u1; ++u) {
                const uint32_t w = readPixelAt(from, p.tpsm, p.tbp, p.tbw, u & 2047, v & 2047);
                if (e.indexed) e.idx[static_cast<size_t>(v) * p.tw + u] = static_cast<uint8_t>(w); else e.rgba[static_cast<size_t>(v) * p.tw + u] = w;
            }
            continue;
        }
        auto each = [&](auto* out, auto get) {
            for (int u = u0; u < u1;) {                      // page by page
                const uint32_t x = static_cast<uint32_t>(u), in = x & (r.pw - 1), run = std::min(static_cast<uint32_t>(u1 - u), r.pw - in);
                const uint32_t base = r.base + (x / r.pw) * r.page;
                const uint16_t* const off = r.off + in;
                // (A page only wraps around the end of VRAM if the texture starts between two pages.)
                if (((base & r.mask) & (r.page - 1)) == 0) { const uint32_t at = base & r.mask; for (uint32_t i = 0; i < run; ++i) out[i] = get(at + off[i]); }
                else for (uint32_t i = 0; i < run; ++i) out[i] = get((base + off[i]) & r.mask);
                out += run; u += static_cast<int>(run);
            }
        };
        const uint32_t ta0 = p.ta0 << 24; const bool aem = p.aem;
        if (e.indexed) {
            uint8_t* const out = &e.idx[static_cast<size_t>(v) * p.tw + u0];
            switch (p.tpsm) {
            case PSMT8: each(out, [&](uint32_t a) { return v8[a]; }); break;
            case PSMT4: each(out, [&](uint32_t a) { return static_cast<uint8_t>((v8[a >> 1] >> ((a & 1) * 4)) & 15); }); break;
            case PSMT8H: each(out, [&](uint32_t a) { return v8[a * 4ull + 3]; }); break;
            case PSMT4HL: each(out, [&](uint32_t a) { return static_cast<uint8_t>(v8[a * 4ull + 3] & 15); }); break;
            default: each(out, [&](uint32_t a) { return static_cast<uint8_t>(v8[a * 4ull + 3] >> 4); }); break;     // PSMT4HH
            }
        } else {
            uint32_t* const out = &e.rgba[static_cast<size_t>(v) * p.tw + u0];
            switch (p.tpsm) {
            case PSMCT32: case PSMZ32: each(out, [&](uint32_t a) { return from[a]; }); break;
            case PSMCT24: case PSMZ24: each(out, [&](uint32_t a) { const uint32_t c = from[a] & 0xFFFFFF; return c | (aem && !c ? 0u : ta0); }); break;
            default: each(out, [&](uint32_t a) { uint16_t c; std::memcpy(&c, v8 + a * 2ull, 2); return expand16(c, texa, true); }); break;
            }
        }
    }
}

void GS::decodeTexture(TexEntry& e, const PixSetup& p, uint64_t texa, const uint32_t* from) const {
    const size_t n = static_cast<size_t>(p.tw) * p.th;
    if (e.indexed) { e.rgba.clear(); e.rgba.shrink_to_fit(); e.idx.resize(n); }
    else { e.idx.clear(); e.idx.shrink_to_fit(); e.rgba.resize(n); }
    decodeRect(e, p, texa, 0, 0, p.tw, p.th, from ? from : vram.data());
}

// TEX1.MTBA: the GS works out itself where levels 1 to 3 are, one right behind the other.
void GS::mipAuto(int ctx) {
    const uint64_t t0 = ctx_[ctx].tex0;
    uint32_t bpp;
    switch (bits(t0, 20, 6)) {
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: bpp = 16; break;
    case PSMT8: bpp = 8; break;
    case PSMT4: bpp = 4; break;
    default: bpp = 32; break;
    }
    uint32_t bp = bits(t0, 0, 14), bw = bits(t0, 14, 6), w = 1u << std::min<uint32_t>(bits(t0, 26, 4), 10);
    uint64_t m = 0;
    for (int k = 0; k < 3; ++k) {                          // (taken for square, as wide as they are; a block at least)
        bp += (w * w * bpp / 8 + 255) / 256;
        bw = std::max(1u, bw >> 1); w = std::max(1u, w >> 1);
        m |= (static_cast<uint64_t>(bp & 0x3FFF) | static_cast<uint64_t>(bw) << 14) << (k * 20);
    }
    mip_[ctx][0] = m;
}

// Which of a texture's sizes a primitive is drawn with. The console decides for each pixel, by its distance
// (Q); here the nearest point that is in the picture decides for all of it. Games send only the sizes they are
// going to need: Ratchet, Hulk and Jak leave out the full size of whatever is far away, and its place in
// memory holds something else by then. `smaller`: the texture is shrunk, so MMIN says how it is filtered.
int GS::mipLevel(uint32_t type, const Vertex* v, int n, bool& smaller) const {
    const uint64_t t1 = cur_->tex1;
    const uint32_t mmin = bits(t1, 6, 3);
    const int mxl = std::min<int>(static_cast<int>(bits(t1, 2, 3)), 6);
    const float k = static_cast<float>(static_cast<int32_t>(bits(t1, 32, 12) << 20) >> 20) / 16.0f;
    float lod = k;
    if (!(t1 & 1)) {
        if (ps_.fst) return 0;                               // no Q to go by
        float q = 0;
        if (type == 6) q = std::fabs(v[1].q);
        else for (int i = 0; i < n; ++i) q = std::max(q, std::fabs(v[i].q));
        if (type >= 3 && type <= 5) {
            // A corner outside of the picture can be much nearer than anything that is seen.
            const float ax = v[0].x / 16.0f, ay = v[0].y / 16.0f, bx = v[1].x / 16.0f - ax, by = v[1].y / 16.0f - ay, cx = v[2].x / 16.0f - ax, cy = v[2].y / 16.0f - ay;
            const float area = bx * cy - cx * by;
            const float x0 = static_cast<float>(ps_.scx0), x1 = static_cast<float>(ps_.scx1), y0 = static_cast<float>(ps_.scy0), y1 = static_cast<float>(ps_.scy1);
            const float mnx = ax + std::min({0.0f, bx, cx}), mxx = ax + std::max({0.0f, bx, cx}), mny = ay + std::min({0.0f, by, cy}), mxy = ay + std::max({0.0f, by, cy});
            if (std::fabs(area) > 1e-3f && (mnx < x0 || mxx > x1 || mny < y0 || mxy > y1)) {
                const float d1 = v[1].q - v[0].q, d2 = v[2].q - v[0].q;
                const float dx = (d1 * cy - d2 * by) / area, dy = (d2 * bx - d1 * cx) / area;
                float seen = 0;
                for (float x : {std::max(mnx, x0), std::min(mxx, x1)})
                    for (float y : {std::max(mny, y0), std::min(mxy, y1)}) seen = std::max(seen, std::fabs(v[0].q + dx * (x - ax) + dy * (y - ay)));
                if (seen > 0) q = std::min(q, seen);
            }
        }
        if (!(q > 1e-30f)) return 0;
        lod += -std::log2(q) * static_cast<float>(1u << bits(t1, 19, 2));
    }
    smaller = lod > 0;
    if (!smaller || mmin < 2 || mmin > 5 || !mxl) return 0;
    return std::clamp(static_cast<int>(mmin & 1 ? lod : lod + 0.5f), 0, mxl);
}

// Is everything as it was for the last primitive (nothing written but vertices)? Most of them are: a model is
// thousands of triangles after one set of registers.
bool GS::sameSetup(uint32_t type) {
    boundBatch(false);
    if (!ps_.tme) return true;
    if (mipmaps) {
        bool smaller = false;
        const int lv = mipLevel(type, vq_, type == 0 ? 1 : type >= 3 && type <= 5 ? 3 : 2, smaller);
        if (lv != mipShift_ || smaller != mipSmaller_) return false;
        if (lv) ++stats.mipPrims;
    }
    for (size_t k = 0; k < tex_->pages.size(); ++k) if (pageGen_[tex_->pages[k]] != tex_->gens[k]) return false;
    ++stats.texHits;
    return true;
}

void GS::setupPixel() {
    const Ctx& c = *cur_;
    PixSetup& p = ps_;
    const uint64_t attr = curPrim_;
    p.scx0 = static_cast<int>(bits(c.scissor, 0, 11)); p.scx1 = static_cast<int>(bits(c.scissor, 16, 11));
    p.scy0 = static_cast<int>(bits(c.scissor, 32, 11)); p.scy1 = static_cast<int>(bits(c.scissor, 48, 11));
    p.tme = (attr >> 4) & 1; p.fge = (attr >> 5) & 1; p.abe = (attr >> 6) & 1; p.fst = (attr >> 8) & 1;
    const uint64_t t0 = c.tex0;
    p.tbp = bits(t0, 0, 14); p.tbw = bits(t0, 14, 6); p.tpsm = bits(t0, 20, 6);
    p.tw = 1 << std::min<uint32_t>(bits(t0, 26, 4), 10); p.th = 1 << std::min<uint32_t>(bits(t0, 30, 4), 10);
    p.scaleU = static_cast<float>(p.tw); p.scaleV = static_cast<float>(p.th);
    p.tcc = (t0 >> 34) & 1; p.tfx = bits(t0, 35, 2); p.cpsm = bits(t0, 51, 4); p.csa = bits(t0, 56, 5);
    p.linear = (c.tex1 >> 5) & 1;
    mipShift_ = 0; mipSmaller_ = false;
    p.wmS = bits(c.clamp, 0, 2); p.wmT = bits(c.clamp, 2, 2);
    p.minU = static_cast<int>(bits(c.clamp, 4, 10)); p.maxU = static_cast<int>(bits(c.clamp, 14, 10));
    p.minV = static_cast<int>(bits(c.clamp, 24, 10)); p.maxV = static_cast<int>(bits(c.clamp, 34, 10));
    p.aem = (texa_ >> 15) & 1; p.ta0 = bits(texa_, 0, 8);
    if (p.tme && mipmaps) {
        const uint32_t mmin = bits(c.tex1, 6, 3);
        bool smaller = false;
        const uint32_t type = prim_ & 7;
        int lv = mipLevel(type, vq_, type == 0 ? 1 : type >= 3 && type <= 5 ? 3 : 2, smaller);
        mipSmaller_ = smaller;
        if (smaller) p.linear = mmin == 1 || mmin >= 4;
        if (lv > 0) {
            ++stats.mipPrims;
            const uint64_t m = mip_[&c - ctx_][lv > 3];
            const int at = ((lv - 1) % 3) * 20;
            p.tbp = bits(m, at, 14); p.tbw = bits(m, at + 14, 6);
            p.tw = std::max(1, p.tw >> lv); p.th = std::max(1, p.th >> lv);
            p.scaleU = static_cast<float>(p.tw); p.scaleV = static_cast<float>(p.th);
            p.minU >>= lv; p.maxU >>= lv; p.minV >>= lv; p.maxV >>= lv;
            mipShift_ = lv;
        }
    }
    const uint64_t test = c.test;
    p.ate = test & 1; p.atst = bits(test, 1, 3); p.aref = static_cast<int>(bits(test, 4, 8)); p.afail = bits(test, 12, 2);
    p.date = (test >> 14) & 1; p.datm = (test >> 15) & 1; p.zte = (test >> 16) & 1; p.ztst = bits(test, 17, 2);
    p.fbp = bits(c.frame, 0, 9) * 32; p.fbw = bits(c.frame, 16, 6); p.fpsm = bits(c.frame, 24, 6);
    p.fbmsk = static_cast<uint32_t>(c.frame >> 32);
    p.fb16 = p.fpsm == PSMCT16 || p.fpsm == PSMCT16S;
    // The mask always speaks of a 32-bit colour. Of a 16-bit pixel, the bits count that are left of each part of it.
    // (Hulk: Ultimate Destruction writes 0x3FFF there to replace just the upper byte.)
    if (p.fb16) p.fbmsk = ((p.fbmsk >> 3) & 0x1F) | ((p.fbmsk >> 6) & 0x3E0) | ((p.fbmsk >> 9) & 0x7C00) | ((p.fbmsk >> 16) & 0x8000);
    p.zbp = bits(c.zbuf, 0, 9) * 32; p.zpsm = bits(c.zbuf, 24, 4) | 0x30; p.zmsk = (c.zbuf >> 32) & 1;
    p.A = bits(c.alpha, 0, 2); p.B = bits(c.alpha, 2, 2); p.C = bits(c.alpha, 4, 2); p.D = bits(c.alpha, 6, 2);
    p.fix = static_cast<int>(bits(c.alpha, 32, 8));
    p.pabe = pabe_ & 1; p.fba = c.fba & 1; p.colclamp = colclamp_ & 1;
    p.fogR = fogcol_ & 255; p.fogG = (fogcol_ >> 8) & 255; p.fogB = (fogcol_ >> 16) & 255;
    tex_ = p.tme ? cachedTexture() : nullptr;
    if (p.tme && (tex_ ? tex_->indexed : isIndexed(p.tpsm))) {
        const uint64_t pk = clutVersion_ | (static_cast<uint64_t>(p.cpsm) << 32) | ((texa_ & 0x1FFFFull) << 36) | (((texa_ >> 32) & 0xFFull) << 53);
        if (pk != palKey_) {
            palKey_ = pk;
            palCpsm_ = p.cpsm; palTexa_ = texa_;
            palStale_ = clutBusy();                                   // the render thread works it out later
            if (!palStale_) for (int k = 0; k < 256; ++k) pal_[k] = p.cpsm == 0 ? clut_[k] : expand16(clut_[k], texa_, true);
        }
    }
    setupKept_ = !p.tme || tex_;
}

PS2_INLINE uint32_t GS::texelFast(const DrawState& st, int u, int v) const {
    const TexEntry* e = st.tex;
    if (!e) return texelVram(st.ps, st.texa, st.pal, u, v);
    const PixSetup& p = st.ps;
    switch (p.wmS) {
    case 0: u &= p.tw - 1; break;
    case 1: u = u < 0 ? 0 : u >= p.tw ? p.tw - 1 : u; break;
    case 2: u = u < p.minU ? p.minU : u > p.maxU ? p.maxU : u; break;
    default: u = (u & p.minU) | p.maxU; break;
    }
    switch (p.wmT) {
    case 0: v &= p.th - 1; break;
    case 1: v = v < 0 ? 0 : v >= p.th ? p.th - 1 : v; break;
    case 2: v = v < p.minV ? p.minV : v > p.maxV ? p.maxV : v; break;
    default: v = (v & p.minV) | p.maxV; break;
    }
    // A region clamp can reach past the texture: stay inside the decoded copy.
    u = std::min(u, p.tw - 1); v = std::min(v, p.th - 1);
    const size_t at = static_cast<size_t>(v) * e->w + static_cast<size_t>(u);
    if (!e->indexed) return e->rgba[at];
    uint32_t idx = e->idx[at];
    if (p.tpsm == PSMT4 || p.tpsm == PSMT4HL || p.tpsm == PSMT4HH) idx = (p.csa * 16 + idx) & 255;
    return st.pal[idx];
}

uint32_t GS::texelVram(const PixSetup& p, uint64_t texa, const uint32_t* pal, int u, int v, const uint32_t* from) const {
    if (!from) from = vram.data();
    auto wrap = [](int x, int size, uint32_t mode, int mn, int mx) {
        switch (mode) {
        case 0: return x & (size - 1);
        case 1: return x < 0 ? 0 : x >= size ? size - 1 : x;
        case 2: return x < mn ? mn : x > mx ? mx : x;
        default: return (x & mn) | mx;
        }
    };
    u = wrap(u, p.tw, p.wmS, p.minU, p.maxU);
    v = wrap(v, p.th, p.wmT, p.minV, p.maxV);
    const uint32_t ux = static_cast<uint32_t>(u) & 2047, vy = static_cast<uint32_t>(v) & 2047;
    switch (p.tpsm) {
    case PSMCT32: return from[addr32(p.tbp, p.tbw, ux, vy)];
    case PSMZ32: return from[addr32Z(p.tbp, p.tbw, ux, vy)];
    case PSMCT24: case PSMZ24: {
        const uint32_t raw = readPixelAt(from, p.tpsm, p.tbp, p.tbw, ux, vy);
        return raw | ((p.aem && !raw) ? 0 : p.ta0 << 24); }
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S:
        return expand16(readPixelAt(from, p.tpsm, p.tbp, p.tbw, ux, vy), texa, true);
    default: {
        uint32_t idx = readPixelAt(from, p.tpsm, p.tbp, p.tbw, ux, vy);
        if (p.tpsm == PSMT4 || p.tpsm == PSMT4HL || p.tpsm == PSMT4HH) idx += p.csa * 16;
        idx &= 255;                                      // (a format that doesn't exist gives whole words)
        if (pal) return pal[idx];                        // converted when the primitive was queued
        const uint32_t e = clut_[idx];
        return p.cpsm == 0 ? e : expand16(e, texa, true);
    }
    }
}

namespace {
PS2_INLINE int wrapCoord(int c, uint32_t mode, int size, int mn, int mx) {
    switch (mode) {
    case 0: return c & (size - 1);
    case 1: return c < 0 ? 0 : c >= size ? size - 1 : c;
    case 2: return c < mn ? mn : c > mx ? mx : c;
    default: return (c & mn) | mx;
    }
}
}

PS2_INLINE uint32_t GS::sampleFast(const DrawState& st, float u, float v) const {
    if (!st.ps.linear) return texelFast(st, static_cast<int>(std::floor(u)), static_cast<int>(std::floor(v)));
    u -= 0.5f; v -= 0.5f;
    const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
    const int fu = static_cast<int>((u - iu) * 256.0f), fv = static_cast<int>((v - iv) * 256.0f);
    uint32_t t00, t10, t01, t11;
    if (const TexEntry* e = st.tex) {
        // Cached texture: wrap the two columns and two rows once, then read directly.
        const PixSetup& p = st.ps;
        const int u0 = std::min(wrapCoord(iu, p.wmS, p.tw, p.minU, p.maxU), p.tw - 1), u1 = std::min(wrapCoord(iu + 1, p.wmS, p.tw, p.minU, p.maxU), p.tw - 1);
        const int v0 = std::min(wrapCoord(iv, p.wmT, p.th, p.minV, p.maxV), p.th - 1), v1 = std::min(wrapCoord(iv + 1, p.wmT, p.th, p.minV, p.maxV), p.th - 1);
        const size_t r0 = static_cast<size_t>(v0) * e->w, r1 = static_cast<size_t>(v1) * e->w;
        if (!e->indexed) {
            const uint32_t* d = e->rgba.data();
            t00 = d[r0 + u0]; t10 = d[r0 + u1]; t01 = d[r1 + u0]; t11 = d[r1 + u1];
        } else {
            const uint8_t* d = e->idx.data();
            const bool t4 = p.tpsm == PSMT4 || p.tpsm == PSMT4HL || p.tpsm == PSMT4HH;
            const uint32_t off = t4 ? p.csa * 16 : 0;
            t00 = st.pal[(off + d[r0 + u0]) & 255]; t10 = st.pal[(off + d[r0 + u1]) & 255];
            t01 = st.pal[(off + d[r1 + u0]) & 255]; t11 = st.pal[(off + d[r1 + u1]) & 255];
        }
    } else {
        t00 = texelFast(st, iu, iv); t10 = texelFast(st, iu + 1, iv); t01 = texelFast(st, iu, iv + 1); t11 = texelFast(st, iu + 1, iv + 1);
    }
    // All four channels at once (NEON/SSE lanes): per channel
    // ((c00*wu0 + c10*wu1)*wv0 + (c01*wu0 + c11*wu1)*wv1 + 32768) >> 16, as before.
    typedef uint32_t v4u32 __attribute__((vector_size(16)));
    typedef uint8_t v4u8 __attribute__((vector_size(4)));
    auto lanes = [](uint32_t t) { v4u8 b; std::memcpy(&b, &t, 4); return __builtin_convertvector(b, v4u32); };
    const uint32_t wu0 = static_cast<uint32_t>(256 - fu), wu1 = static_cast<uint32_t>(fu);
    const uint32_t wv0 = static_cast<uint32_t>(256 - fv), wv1 = static_cast<uint32_t>(fv);
    const v4u32 A = lanes(t00) * wu0 + lanes(t10) * wu1, B = lanes(t01) * wu0 + lanes(t11) * wu1;
    const v4u32 c = (A * wv0 + B * wv1 + 32768u) >> 16;
    const v4u8 out = __builtin_convertvector(c, v4u8);    // each lane is 0..255 already
    uint32_t r; std::memcpy(&r, &out, 4);
    return r;
}

template <uint32_t K>
PS2_INLINE bool GS::drawPixelT(const DrawState& st, int x, int y, uint32_t z, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                   float s, float t, float q, float u, float v, uint8_t fog) {
    const PixSetup& p = st.ps;
    constexpr bool S = (K & kMSpec) != 0;                  // specialised: 32-bit frame buffer, modes from K
    const bool mTme = S ? (K & kMTme) != 0 : p.tme;
    const bool mFst = S ? (K & kMFst) != 0 : p.fst;
    const bool mAbe = S ? (K & kMAbe) != 0 : p.abe;
    const bool mFb16 = S ? false : p.fb16;
    if (x < p.scx0 || x > p.scx1 || y < p.scy0 || y > p.scy1) return false;
    if (x < 0 || y < 0 || x >= 2048 || y >= 2048) return false;

    // Tests that don't need the source colour come first: a pixel failing them
    // writes nothing whatever the texture and alpha test say.
    const uint32_t dst = S ? vram[addr32(p.fbp, p.fbw, static_cast<uint32_t>(x), static_cast<uint32_t>(y))] : readPixel(p.fpsm, p.fbp, p.fbw, x, y);
    if (p.date) {
        const bool bit = mFb16 ? (dst >> 15) & 1 : (dst >> 31) & 1;
        if (bit != p.datm) return false;
    }
    uint32_t zz = z;
    if (S ? (K & kMZr) != 0 || (K & kMZw) != 0 : p.zte) {
        if (p.zpsm == PSMZ24) zz = std::min<uint32_t>(z, 0xFFFFFF);
        else if (p.zpsm == PSMZ16 || p.zpsm == PSMZ16S) zz = std::min<uint32_t>(z, 0xFFFF);
        switch (p.ztst) {
        case 0: return false;
        case 1: break;
        case 2: if (zz < readPixel(p.zpsm, p.zbp, p.fbw, x, y)) return false; break;
        default: if (zz <= readPixel(p.zpsm, p.zbp, p.fbw, x, y)) return false; break;
        }
    }

    int cr = r, cg = g, cb = b, ca = a;
    if (mTme) {
        if (!mFst) {
            const float iq = q != 0 ? 1.0f / q : 0.0f;
            u = s * iq * p.scaleU;
            v = t * iq * p.scaleV;
        }
        const uint32_t tx = sampleFast(st, u, v);
        const int tr = tx & 255, tg = (tx >> 8) & 255, tb = (tx >> 16) & 255, ta = tx >> 24;
        switch (p.tfx) {
        case 0: cr = (cr * tr) >> 7; cg = (cg * tg) >> 7; cb = (cb * tb) >> 7; if (p.tcc) ca = (ca * ta) >> 7; break;
        case 1: cr = tr; cg = tg; cb = tb; if (p.tcc) ca = ta; break;
        case 2: cr = ((cr * tr) >> 7) + ca; cg = ((cg * tg) >> 7) + ca; cb = ((cb * tb) >> 7) + ca; if (p.tcc) ca = ta + ca; break;
        default: cr = ((cr * tr) >> 7) + ca; cg = ((cg * tg) >> 7) + ca; cb = ((cb * tb) >> 7) + ca; if (p.tcc) ca = ta; break;
        }
        cr = clamp8(cr); cg = clamp8(cg); cb = clamp8(cb); ca = clamp8(ca);
    }
    if (p.fge) {
        cr = (fog * cr + (255 - fog) * p.fogR) >> 8; cg = (fog * cg + (255 - fog) * p.fogG) >> 8; cb = (fog * cb + (255 - fog) * p.fogB) >> 8;
    }

    // Alpha test
    bool writeFb = true, writeZ = true, writeAlpha = true;
    if (p.ate) {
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
            case 0: return false;
            case 1: writeZ = false; break;
            case 2: writeFb = false; break;
            default: writeZ = false; writeAlpha = false; break;
            }
        }
    }
    if ((S ? (K & kMZw) != 0 : (p.zte && !p.zmsk)) && writeZ) writePixel(p.zpsm, p.zbp, p.fbw, x, y, zz);
    if (!writeFb) return false;

    uint32_t d = mFb16 ? expand16(dst, 0, false) : dst;
    if (!S && p.fpsm == PSMCT24) d |= 0x80u << 24;
    // Alpha blending
    if (mAbe && (!p.pabe || (ca & 0x80))) {
        const int dr = d & 255, dg = (d >> 8) & 255, db = (d >> 16) & 255, da = d >> 24;
        const int cc = p.C == 0 ? ca : p.C == 1 ? da : p.fix;
        const int A = static_cast<int>(p.A), B = static_cast<int>(p.B), D = static_cast<int>(p.D);
        const int vr[4] = {cr, dr, 0, 0}, vg[4] = {cg, dg, 0, 0}, vb[4] = {cb, db, 0, 0};
        cr = (((vr[A & 3] - vr[B & 3]) * cc) >> 7) + vr[D & 3];
        cg = (((vg[A & 3] - vg[B & 3]) * cc) >> 7) + vg[D & 3];
        cb = (((vb[A & 3] - vb[B & 3]) * cc) >> 7) + vb[D & 3];
    }
    if (p.colclamp) { cr = clamp8(cr); cg = clamp8(cg); cb = clamp8(cb); }
    else { cr &= 255; cg &= 255; cb &= 255; }
    if (p.fba) ca |= 0x80;
    uint32_t out = static_cast<uint32_t>(cr) | (static_cast<uint32_t>(cg) << 8) | (static_cast<uint32_t>(cb) << 16) |
                   (static_cast<uint32_t>(ca & 255) << 24);
    if (!writeAlpha) out = (out & 0xFFFFFF) | (d & 0xFF000000u);
    if (mFb16) {
        out = pack16(out);
        out = (out & ~p.fbmsk) | (dst & p.fbmsk);
    } else {
        out = (out & ~p.fbmsk) | (dst & p.fbmsk);
    }
    if (S) vram[addr32(p.fbp, p.fbw, static_cast<uint32_t>(x), static_cast<uint32_t>(y))] = out;
    else writePixel(p.fpsm, p.fbp, p.fbw, x, y, out);
    return true;
}

template <uint32_t K>
uint32_t GS::drawQuadT(const DrawState& st, const Quad& qd) {
    static_assert((K & kMSpec) != 0, "quads are for the specialised modes");
    const PixSetup& p = st.ps;
    const uint32_t y = static_cast<uint32_t>(qd.y);
    uint32_t live = qd.live;
    uint32_t fa[4] = {}, dst[4] = {}, zz[4] = {};
    for (int i = 0; i < 4; ++i)
        if (live >> i & 1) { fa[i] = addr32(p.fbp, p.fbw, static_cast<uint32_t>(qd.x + i), y); dst[i] = vram[fa[i]]; }
    if (p.date)
        for (int i = 0; i < 4; ++i) if ((live >> i & 1) && ((dst[i] >> 31) & 1) != static_cast<uint32_t>(p.datm)) live &= ~(1u << i);
    if (K & (kMZr | kMZw)) {
        for (int i = 0; i < 4; ++i) {
            if (!(live >> i & 1)) continue;
            uint32_t z = qd.z[i];
            if (p.zpsm == PSMZ24) z = std::min<uint32_t>(z, 0xFFFFFF);
            else if (p.zpsm == PSMZ16 || p.zpsm == PSMZ16S) z = std::min<uint32_t>(z, 0xFFFF);
            zz[i] = z;
            if (K & kMZr) {
                const uint32_t zb = readPixel(p.zpsm, p.zbp, p.fbw, static_cast<uint32_t>(qd.x + i), y);
                if (p.ztst == 2 ? z < zb : z <= zb) live &= ~(1u << i);
            }
        }
    }
    if (!live) return 0;
    gv4i cr = ldv(qd.r), cg = ldv(qd.g), cb = ldv(qd.b), ca = ldv(qd.a);
    if (K & kMTme) {
        float u[4], v[4];
        for (int i = 0; i < 4; ++i) {
            if (K & kMFst) { u[i] = qd.u[i]; v[i] = qd.v[i]; }
            else {
                const float iq = qd.q[i] != 0 ? 1.0f / qd.q[i] : 0.0f;
                u[i] = qd.s[i] * iq * p.scaleU;
                v[i] = qd.t[i] * iq * p.scaleV;
            }
        }
        int32_t tx[4] = {};
        for (int i = 0; i < 4; ++i) if (live >> i & 1) tx[i] = static_cast<int32_t>(sampleFast(st, u[i], v[i]));
        const gv4i t = ldv(tx);
        const gv4i tr = t & 255, tg = (t >> 8) & 255, tb = (t >> 16) & 255, ta = (gv4i)((gv4u)t >> 24);
        switch (p.tfx) {
        case 0: cr = (cr * tr) >> 7; cg = (cg * tg) >> 7; cb = (cb * tb) >> 7; if (p.tcc) ca = (ca * ta) >> 7; break;
        case 1: cr = tr; cg = tg; cb = tb; if (p.tcc) ca = ta; break;
        case 2: cr = ((cr * tr) >> 7) + ca; cg = ((cg * tg) >> 7) + ca; cb = ((cb * tb) >> 7) + ca; if (p.tcc) ca = ta + ca; break;
        default: cr = ((cr * tr) >> 7) + ca; cg = ((cg * tg) >> 7) + ca; cb = ((cb * tb) >> 7) + ca; if (p.tcc) ca = ta; break;
        }
        cr = clamp8v(cr); cg = clamp8v(cg); cb = clamp8v(cb); ca = clamp8v(ca);
    }
    if (p.fge) {
        const gv4i f = ldv(qd.fog);
        cr = (f * cr + (255 - f) * p.fogR) >> 8; cg = (f * cg + (255 - f) * p.fogG) >> 8; cb = (f * cb + (255 - f) * p.fogB) >> 8;
    }
    // Alpha test: which lanes write colour, depth, alpha.
    uint32_t wFb = live, wZ = live, wA = live;
    if (p.ate) {
        gv4i pass;
        const gv4i ref = gv4i{0, 0, 0, 0} + p.aref;
        switch (p.atst) {
        case 0: pass = gv4i{0, 0, 0, 0}; break;
        case 1: pass = gv4i{-1, -1, -1, -1}; break;
        case 2: pass = ca < ref; break;
        case 3: pass = ca <= ref; break;
        case 4: pass = ca == ref; break;
        case 5: pass = ca >= ref; break;
        case 6: pass = ca > ref; break;
        default: pass = ca != ref; break;
        }
        uint32_t fail = 0;
        for (int i = 0; i < 4; ++i) if (!pass[i]) fail |= 1u << i;
        fail &= live;
        switch (p.afail) {
        case 0: wFb &= ~fail; wZ &= ~fail; wA &= ~fail; break;
        case 1: wZ &= ~fail; break;
        case 2: wFb &= ~fail; break;
        default: wZ &= ~fail; wA &= ~fail; break;
        }
    }
    if (K & kMZw)
        for (int i = 0; i < 4; ++i) if (wZ >> i & 1) writePixel(p.zpsm, p.zbp, p.fbw, static_cast<uint32_t>(qd.x + i), y, zz[i]);
    if (!wFb) return 0;
    const gv4i d = ldv(reinterpret_cast<const int32_t*>(dst));
    if (K & kMAbe) {
        const gv4i dr = d & 255, dg = (d >> 8) & 255, db = (d >> 16) & 255, da = (gv4i)((gv4u)d >> 24);
        const gv4i cc = p.C == 0 ? ca : p.C == 1 ? da : gv4i{0, 0, 0, 0} + p.fix;
        auto pick = [&](uint32_t sel3, gv4i c, gv4i dd) { return sel3 == 0 ? c : sel3 == 1 ? dd : gv4i{0, 0, 0, 0}; };
        const gv4i br = (((pick(p.A & 3, cr, dr) - pick(p.B & 3, cr, dr)) * cc) >> 7) + pick(p.D & 3, cr, dr);
        const gv4i bg = (((pick(p.A & 3, cg, dg) - pick(p.B & 3, cg, dg)) * cc) >> 7) + pick(p.D & 3, cg, dg);
        const gv4i bb = (((pick(p.A & 3, cb, db) - pick(p.B & 3, cb, db)) * cc) >> 7) + pick(p.D & 3, cb, db);
        const gv4i m = p.pabe ? ((ca & 0x80) != 0) : gv4i{-1, -1, -1, -1};
        cr = sel(m, br, cr); cg = sel(m, bg, cg); cb = sel(m, bb, cb);
    }
    if (p.colclamp) { cr = clamp8v(cr); cg = clamp8v(cg); cb = clamp8v(cb); }
    else { cr &= 255; cg &= 255; cb &= 255; }
    if (p.fba) ca |= 0x80;
    gv4u out = (gv4u)cr | ((gv4u)cg << 8) | ((gv4u)cb << 16) | ((gv4u)(ca & 255) << 24);
    uint32_t written = 0;
    for (int i = 0; i < 4; ++i) {
        if (!(wFb >> i & 1)) continue;
        uint32_t o = out[i];
        if (!(wA >> i & 1)) o = (o & 0xFFFFFF) | (dst[i] & 0xFF000000u);
        o = (o & ~p.fbmsk) | (dst[i] & p.fbmsk);
        vram[fa[i]] = o;
        ++written;
    }
    return written;
}

bool GS::drawPixel(const DrawState& st, int x, int y, uint32_t z, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                   float s, float t, float q, float u, float v, uint8_t fog) {
    return drawPixelT<0>(st, x, y, z, r, g, b, a, s, t, q, u, v, fog);
}

uint32_t GS::drawMode(const PixSetup& p, bool gouraud) {
    if (p.fpsm != PSMCT32) return 0;
    uint32_t k = kMSpec;
    if (p.tme) { k |= kMTme; if (p.linear) k |= kMLin; if (p.fst) k |= kMFst; }
    if (gouraud) k |= kMGour;
    if (p.zte && p.ztst >= 2) k |= kMZr;
    if (p.zte && !p.zmsk) k |= kMZw;
    if (p.zte && p.ztst == 0) return 0;                 // "never": rare, general path
    if (p.abe) k |= kMAbe;
    return k;
}

void GS::traceDraw(uint32_t type, const Vertex* v, int n) {
    const Ctx& c = *cur_;
    const uint64_t key[8] = {curPrim_ | (static_cast<uint64_t>(type) << 32), c.frame, c.tex0, c.alpha, c.test, c.zbuf, c.clamp, c.tex1};
    int x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
    for (int i = 0; i < n; ++i) {
        x0 = std::min(x0, v[i].x >> 4); x1 = std::max(x1, v[i].x >> 4);
        y0 = std::min(y0, v[i].y >> 4); y1 = std::max(y1, v[i].y >> 4);
    }
    if (tb_.active && std::equal(key, key + 8, tb_.key)) {
        ++tb_.count;
        tb_.x0 = std::min(tb_.x0, x0); tb_.y0 = std::min(tb_.y0, y0);
        tb_.x1 = std::max(tb_.x1, x1); tb_.y1 = std::max(tb_.y1, y1);
        return;
    }
    flushTrace();
    tb_.active = true;
    std::copy(key, key + 8, tb_.key);
    tb_.count = 1; tb_.x0 = x0; tb_.y0 = y0; tb_.x1 = x1; tb_.y1 = y1;
    tb_.pixels = stats.pixels;
    // Show the first vertex too: colour, UV/STQ, so texture coordinate problems are visible.
    pendingVertexLine_.clear();
    for (int i = 0; i < n; ++i) {
        char buf[200];
        std::snprintf(buf, sizeof buf, "    v%d path%d rgba=%02X%02X%02X%02X uv=%u,%u stq=%g,%g,%g z=%08X f=%u\n", i, curPath_,
                      v[i].r, v[i].g, v[i].b, v[i].a, v[i].u >> 4, v[i].v >> 4, v[i].s, v[i].t, v[i].q, v[i].z, v[i].f);
        pendingVertexLine_ += buf;
    }
    // For textured draws, what the texture returns (after the palette) at a few spots,
    // and the palette's first entries: shows missing/stale textures or palettes.
    if (curPrim_ & 0x10) {
        const uint32_t tw = 1u << bits(c.tex0, 26, 4), th = 1u << bits(c.tex0, 30, 4);
        char buf[300];
        std::snprintf(buf, sizeof buf, "    texels %08X %08X %08X %08X clut %08X %08X %08X %08X\n",
                      texel(c, static_cast<int>(tw / 4), static_cast<int>(th / 4)), texel(c, static_cast<int>(tw / 2), static_cast<int>(th / 2)),
                      texel(c, static_cast<int>(3 * tw / 4), static_cast<int>(th / 3)), texel(c, static_cast<int>(tw / 3), static_cast<int>(3 * th / 4)),
                      clut_[1], clut_[64], clut_[128], clut_[200]);
        pendingVertexLine_ += buf;
    }
}

void GS::flushTrace() {
    if (!tb_.active || !traceOut) { tb_.active = false; return; }
    static const char* kTypes[8] = {"point", "line", "lstrip", "tri", "tstrip", "tfan", "sprite", "?"};
    char buf[400];
    std::snprintf(buf, sizeof buf,
        "[gs] %ux %s prim=%03llX bbox=(%d,%d)-(%d,%d) frame=%llX tex0=%llX alpha=%llX test=%llX zbuf=%llX clamp=%llX tex1=%llX px=%llu\n",
        tb_.count, kTypes[(tb_.key[0] >> 32) & 7], (unsigned long long)(tb_.key[0] & 0x7FF), tb_.x0, tb_.y0, tb_.x1, tb_.y1,
        (unsigned long long)tb_.key[1], (unsigned long long)tb_.key[2], (unsigned long long)tb_.key[3],
        (unsigned long long)tb_.key[4], (unsigned long long)tb_.key[5], (unsigned long long)tb_.key[6],
        (unsigned long long)tb_.key[7], (unsigned long long)(stats.pixels - tb_.pixels));
    traceOut(buf);
    traceOut(pendingVertexLine_);
    tb_.active = false;
}

std::string GS::describe() const {
    char buf[400];
    std::snprintf(buf, sizeof buf,
        "\ngs regs: frame1=%llX zbuf1=%llX test1=%llX tex0_1=%llX xyoffset1=%llX scissor1=%llX frame2=%llX prim=%llX last_upload=%llX/%llX",
        (unsigned long long)ctx_[0].frame, (unsigned long long)ctx_[0].zbuf, (unsigned long long)ctx_[0].test,
        (unsigned long long)ctx_[0].tex0, (unsigned long long)ctx_[0].xyoffset, (unsigned long long)ctx_[0].scissor,
        (unsigned long long)ctx_[1].frame, (unsigned long long)prim_, (unsigned long long)bitbltbuf_, (unsigned long long)trxreg_);
    return buf;
}

// ---------------------------------------------------------------- display

bool GS::readDisplay(const uint64_t* priv, std::vector<uint32_t>& out, uint32_t& w, uint32_t& h) const {
    const uint64_t pmode = priv[0];
    int circuit;
    if (pmode & 2) circuit = 1;          // EN2 (read circuit 2) - most games use it
    else if (pmode & 1) circuit = 0;
    else return false;
    const uint64_t dispfb = priv[circuit ? 9 : 7], display = priv[circuit ? 10 : 8];
    const uint32_t fbp = bits(dispfb, 0, 9) * 32, fbw = bits(dispfb, 9, 6), psm = bits(dispfb, 15, 5);
    const uint32_t dbx = bits(dispfb, 32, 11), dby = bits(dispfb, 43, 11);
    const uint32_t magh = bits(display, 23, 4) + 1, magv = bits(display, 27, 2) + 1;
    w = (bits(display, 32, 12) + 1) / magh;
    h = (bits(display, 44, 11) + 1) / magv;
    const uint64_t smode2 = priv[2];
    if ((smode2 & 1) && (smode2 & 2)) h /= 2;   // interlaced, frame mode: one field's worth of lines
    if (!w || !h || w > 1024 || h > 1024) return false;
    out.resize(static_cast<size_t>(w) * h);
    const bool wide = psm == PSMCT32 || psm == PSMCT24, narrow = psm == PSMCT16 || psm == PSMCT16S;
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t* o = &out[static_cast<size_t>(y) * w];
        RowMap r;
        if ((wide || narrow) && rowMap(psm, fbp, fbw, dby + y, &r)) {
            for (uint32_t k = 0, x = dbx; k < w;) {              // page by page
                const uint32_t in = x & 63, run = std::min(w - k, 64 - in), base = r.base + (x >> 6) * r.page;
                if (wide) for (uint32_t i = 0; i < run; ++i) o[k + i] = vram[(base + r.off[in + i]) & r.mask] | 0xFF000000u;
                else for (uint32_t i = 0; i < run; ++i) {
                    const uint32_t a = (base + r.off[in + i]) & r.mask;
                    o[k + i] = expand16((vram[a >> 1] >> ((a & 1) * 16)) & 0xFFFF, 0, false) | 0xFF000000u;
                }
                k += run; x += run;
            }
            continue;
        }
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t p = readPixel(psm, fbp, fbw, dbx + x, dby + y);
            if (narrow) p = expand16(p, 0, false);
            o[x] = p | 0xFF000000u;
        }
    }
    return true;
}

} // namespace ps2

namespace ps2 {
namespace {
template <typename T> void putRaw(std::string& o, const T& v) { o.append(reinterpret_cast<const char*>(&v), sizeof v); }
template <typename T> bool getRaw(const char*& p, const char* end, T& v) {
    if (end - p < static_cast<std::ptrdiff_t>(sizeof v)) return false;
    std::memcpy(&v, p, sizeof v); p += sizeof v; return true;
}
}

void GS::saveState(std::string& o) const {
    o.append(reinterpret_cast<const char*>(vram.data()), vram.size() * 4);
    putRaw(o, tag_); putRaw(o, nloop_); putRaw(o, nreg_); putRaw(o, regIndex_); putRaw(o, flg_);
    putRaw(o, inPacket_); putRaw(o, eop_);
    putRaw(o, prim_); putRaw(o, prmodecont_); putRaw(o, prmode_); putRaw(o, rgbaq_); putRaw(o, st_); putRaw(o, uv_); putRaw(o, fog_);
    putRaw(o, q_); putRaw(o, ctx_);
    putRaw(o, texclut_); putRaw(o, texa_); putRaw(o, fogcol_); putRaw(o, dimx_); putRaw(o, dthe_); putRaw(o, colclamp_); putRaw(o, pabe_);
    putRaw(o, bitbltbuf_); putRaw(o, trxpos_); putRaw(o, trxreg_); putRaw(o, trxdir_);
    putRaw(o, vq_); putRaw(o, vcount_);
    putRaw(o, trxX_); putRaw(o, trxY_); putRaw(o, trxActive_); putRaw(o, trxPending_); putRaw(o, trxPendingBits_);
    putRaw(o, clut_); putRaw(o, curPath_); putRaw(o, curPrim_);
    const int ctxIndex = cur_ ? static_cast<int>(cur_ - ctx_) : -1;
    putRaw(o, ctxIndex); putRaw(o, ps_);
}

bool GS::loadState(const char*& p, const char* end) {
    waitIdle(kSyncOther);                                // nothing may be drawing while state is replaced
    setupKept_ = false;
    const size_t vb = vram.size() * 4;
    if (static_cast<size_t>(end - p) < vb) return false;
    std::memcpy(vram.data(), p, vb); p += vb;
    int ctxIndex = -1;
    const bool ok = getRaw(p, end, tag_) && getRaw(p, end, nloop_) && getRaw(p, end, nreg_) && getRaw(p, end, regIndex_) && getRaw(p, end, flg_) &&
        getRaw(p, end, inPacket_) && getRaw(p, end, eop_) &&
        getRaw(p, end, prim_) && getRaw(p, end, prmodecont_) && getRaw(p, end, prmode_) && getRaw(p, end, rgbaq_) && getRaw(p, end, st_) &&
        getRaw(p, end, uv_) && getRaw(p, end, fog_) && getRaw(p, end, q_) && getRaw(p, end, ctx_) &&
        getRaw(p, end, texclut_) && getRaw(p, end, texa_) && getRaw(p, end, fogcol_) && getRaw(p, end, dimx_) && getRaw(p, end, dthe_) &&
        getRaw(p, end, colclamp_) && getRaw(p, end, pabe_) &&
        getRaw(p, end, bitbltbuf_) && getRaw(p, end, trxpos_) && getRaw(p, end, trxreg_) && getRaw(p, end, trxdir_) &&
        getRaw(p, end, vq_) && getRaw(p, end, vcount_) &&
        getRaw(p, end, trxX_) && getRaw(p, end, trxY_) && getRaw(p, end, trxActive_) && getRaw(p, end, trxPending_) && getRaw(p, end, trxPendingBits_) &&
        getRaw(p, end, clut_) && getRaw(p, end, curPath_) && getRaw(p, end, curPrim_) && getRaw(p, end, ctxIndex) && getRaw(p, end, ps_);
    cur_ = ctxIndex >= 0 && ctxIndex < 2 ? &ctx_[ctxIndex] : nullptr;
    batch_.clear(); states_.clear(); batchPals_.clear(); batchArea_ = 0; std::memset(batchDirty_, 0, sizeof batchDirty_);
    decodes_.clear(); retired_.clear(); batchHeld_ = 0; clutOpsCur_ = 0; batchPalKey_ = ~0ull;
    texCache_.clear(); texCacheBytes_ = 0; texStore_.clear(); texStoreBytes_ = 0; rtCount_.clear(); std::fill(std::begin(pageHashOk_), std::end(pageHashOk_), false); tex_ = nullptr; palKey_ = ~0ull; ++clutVersion_;
    if (ok && cur_ && ps_.tme) tex_ = cachedTexture();
    return ok;
}

// ---------------------------------------------------------------- specialised loops

namespace {
template <typename Fn, uint32_t... I> constexpr auto makeTable(Fn f, std::integer_sequence<uint32_t, I...>) {
    return std::array<decltype(f(std::integral_constant<uint32_t, 0>{})), sizeof...(I)>{f(std::integral_constant<uint32_t, I>{})...};
}
}

uint64_t GS::drawTriangle(const DrawState& st, const Vertex& a, const Vertex& b, const Vertex& c, int ya, int yb) {
    using Fn = uint64_t (GS::*)(const DrawState&, const Vertex&, const Vertex&, const Vertex&, int, int);
    // Index = mode >> 1 for specialised modes (bit 0 set), slot 0 for the general path.
    static constexpr auto table = makeTable([](auto i) -> Fn { return &GS::drawTriangleT<(decltype(i)::value << 1) | 1>; },
                                            std::make_integer_sequence<uint32_t, 128>{});
    if (!(st.mode & kMSpec)) return drawTriangleT<0>(st, a, b, c, ya, yb);
    return (this->*table[st.mode >> 1])(st, a, b, c, ya, yb);
}

uint64_t GS::drawSprite(const DrawState& st, const Vertex& a, const Vertex& b, int ya, int yb) {
    using Fn = uint64_t (GS::*)(const DrawState&, const Vertex&, const Vertex&, int, int);
    // Sprites are flat: the gouraud bit is dropped (half as many copies).
    static constexpr auto table = makeTable([](auto i) -> Fn {
        constexpr uint32_t k = ((decltype(i)::value << 1) | 1);
        return &GS::drawSpriteT<(k & ~uint32_t(16)) | ((k & 16) ? 0 : 0)>; }, std::make_integer_sequence<uint32_t, 128>{});
    if (!(st.mode & kMSpec)) return drawSpriteT<0>(st, a, b, ya, yb);
    return (this->*table[st.mode >> 1])(st, a, b, ya, yb);
}


// ---------------------------------------------------------------- GPU drawing

GpuFactory gpuFactoryOverride = nullptr;


bool GS::setGpu(bool on, std::string* why) {
    flush();
    if (!on) { useGpu_ = false; return true; }
    if (!gpu_ && gpuFactoryOverride) gpu_ = gpuFactoryOverride(vram.data(), vram.size() * sizeof(uint32_t), why);
    if (!gpu_) gpu_ = GpuRenderer::create(vram.data(), vram.size() * sizeof(uint32_t), why);
    useGpu_ = gpu_ != nullptr;
    return useGpu_;
}

// Sets up a run of queued primitives for the GPU, with the CPU path's exact maths.
// False (draw on the CPU instead) for what the GPU path doesn't handle: lines, textures
// read straight from VRAM (not in the texture cache) and frame/depth formats other than
// 32/24/16-bit. Textures are the decoded ones the CPU path samples.
bool GS::drawOnGpu(const Batch& b, size_t from, size_t to) {
    const auto gpuT0 = std::chrono::steady_clock::now();
    gpuStates_.clear();
    std::vector<int> stateMap(b.states.size() * 2, -1);      // (two of each: see PrimJob::own)
    std::vector<const uint32_t*>& palPtrs = gpuPalPtrs_; palPtrs.clear();
    std::vector<const TexEntry*> texPtrs; std::vector<uint32_t> texOffs;
    gpuTexels_.clear();
    // Straight into the GPU's own memory where it has some: a picture's shapes are several megabytes, and its
    // textures were copied there twice for every run that used them.
    auto wait = [&](uint64_t seq) { gpu_->finish(seq); };
    GpuRing* const texRing = gpu_->textures(); GpuRing* const primRing = gpu_->primitives();
    if (texRing) texRing->sent(0);                           // (whatever was put together last has been sent or given up)
    if (primRing) primRing->sent(0);
    size_t most = 0, count = 0;
    for (size_t k = from; k < to; ++k) {
        const PrimJob& j = b.jobs[k];
        most += j.type > 2 ? 1 : j.type == 0 ? 1 : static_cast<size_t>(std::max(std::abs((j.v[1].x >> 4) - (j.v[0].x >> 4)), std::abs((j.v[1].y >> 4) - (j.v[0].y >> 4)))) + 1;
    }
    constexpr uint32_t kPrimWords = sizeof(GpuPrim) / 4;
    uint32_t primAt = 0;
    GpuPrim* out = primRing ? reinterpret_cast<GpuPrim*>(primRing->take(static_cast<uint32_t>(std::min<size_t>(most * kPrimWords, 1u << 30)), primAt, wait)) : nullptr;
    const bool inRing = out != nullptr;
    if (!out) { gpuPrims_.resize(most); out = gpuPrims_.data(); }
    std::vector<std::array<uint32_t, 5>> targets;
    int left = 2048, top = 2048, right = 0, bottom = 0;
    // Each run carries copies of the textures it samples. A run that uses many big
    // textures (MC3's open world) used to copy gigabytes; past this budget the run is
    // drawn and the rest goes in another one.
    static const size_t kTexelBudget = std::getenv("PS2_GPU_TEXELS") ? std::strtoull(std::getenv("PS2_GPU_TEXELS"), nullptr, 10)
                                                                     : (6u << 20);   // 6M texels (24 MB) per run
    size_t splitAt = to;
    for (size_t k = from; k < to; ++k) {
        const PrimJob& j = b.jobs[k];
        if (j.type > 6) return false;
        const DrawState& st = b.states[j.state];
        const PixSetup& ps = st.ps;
        auto fmtOk = [](uint32_t f) { return f == PSMCT32 || f == PSMCT24 || f == PSMCT16 || f == PSMCT16S ||
                                              f == PSMZ32 || f == PSMZ24 || f == PSMZ16 || f == PSMZ16S; };
        if (!fmtOk(ps.fpsm) || (ps.zte && !fmtOk(ps.zpsm))) return false;
        const bool own = j.own && ps.tme && !st.tex;
        const bool vramTex = ps.tme && !st.tex && !own;       // texels straight from VRAM
        if (vramTex && isIndexed(ps.tpsm) && !st.pal) return false;
        int& known = stateMap[j.state * 2 + (own ? 1 : 0)];
        int si = known;
        if (si < 0) {
            GpuState g{};
            g.flags = (ps.tme ? uint32_t(kGsTme) : 0u) | (ps.fst ? uint32_t(kGsFst) : 0u) | (ps.fge ? uint32_t(kGsFge) : 0u) | (ps.abe ? uint32_t(kGsAbe) : 0u) |
                      (ps.linear ? uint32_t(kGsLinear) : 0u) | (ps.tcc ? uint32_t(kGsTcc) : 0u) | (ps.aem ? uint32_t(kGsAem) : 0u) | (ps.pabe ? uint32_t(kGsPabe) : 0u) |
                      (ps.fba ? uint32_t(kGsFba) : 0u) | (ps.colclamp ? uint32_t(kGsColclamp) : 0u) | (ps.ate ? uint32_t(kGsAte) : 0u) | (ps.date ? uint32_t(kGsDate) : 0u) |
                      (ps.datm ? uint32_t(kGsDatm) : 0u) | (ps.zte ? uint32_t(kGsZte) : 0u) | (ps.zmsk ? uint32_t(kGsZmsk) : 0u) | (ps.fb16 ? uint32_t(kGsFb16) : 0u) |
                      (st.gouraud ? uint32_t(kGsGouraud) : 0u) | (own ? uint32_t(kGsTexSelf) : 0u) | (vramTex ? uint32_t(kGsTexVram) | (gpuSnap_.empty() ? 0u : uint32_t(kGsTexSnap)) : 0u);
            g.mode = ps.atst | (ps.afail << 3) | (ps.ztst << 5) | (ps.tfx << 7) | (ps.A << 9) | (ps.B << 11) | (ps.C << 13) | (ps.D << 15) |
                     (ps.wmS << 17) | (ps.wmT << 19);
            g.fbp = ps.fbp; g.fbw = ps.fbw; g.zbp = ps.zbp; g.fbmsk = ps.fbmsk;
            g.tw = ps.tw; g.th = ps.th; g.minU = ps.minU; g.maxU = ps.maxU; g.minV = ps.minV; g.maxV = ps.maxV;
            g.scaleU = ps.scaleU; g.scaleV = ps.scaleV;
            g.fmt = ps.fpsm | (ps.zpsm << 8) | (ps.tpsm << 16) | (static_cast<uint32_t>(ps.csa) << 24);
            g.misc = (static_cast<uint32_t>(ps.aref) & 255u) | ((static_cast<uint32_t>(ps.fix) & 255u) << 8) | ((ps.ta0 & 255u) << 16);
            g.fog = (static_cast<uint32_t>(ps.fogR) & 255u) | ((static_cast<uint32_t>(ps.fogG) & 255u) << 8) | ((static_cast<uint32_t>(ps.fogB) & 255u) << 16);
            g.tbp = ps.tbp; g.tbw = ps.tbw;
            g.texaLo = static_cast<uint32_t>(st.texa); g.texaHi = static_cast<uint32_t>(st.texa >> 32);
            // Primitives drawing into the same buffers share a number, so a pixel can hold on
            // to its values from one to the next.
            const std::array<uint32_t, 5> buf{ps.fbp, ps.fbw, ps.zbp, ps.fpsm, ps.zpsm};
            const auto bt = std::find(targets.begin(), targets.end(), buf);
            g.target = static_cast<uint32_t>(bt - targets.begin());
            if (bt == targets.end()) targets.push_back(buf);
            if (ps.atst == 1) g.flags &= ~uint32_t(kGsAte);            // "always": no test
            // (Cs - 0) * 128/128 + 0 is no blending at all.
            if (ps.A == 0 && ps.B >= 2 && ps.C >= 2 && (ps.fix & 255) == 128 && ps.D >= 2) g.flags &= ~uint32_t(kGsAbe);
            if (ps.zte && ps.fbp == ps.zbp && (ps.ztst >= 2 || !ps.zmsk)) g.flags |= kGsAlias;
            if (st.tex) {
                auto it = std::find(texPtrs.begin(), texPtrs.end(), st.tex);
                if (it == texPtrs.end()) {
                    const size_t n = st.tex->indexed ? (st.tex->idx.size() + 3) / 4 : st.tex->rgba.size();
                    uint32_t place = static_cast<uint32_t>(gpuTexels_.size());
                    bool fresh = true;
                    if (texRing) {
                        if (!texRing->keep(st.tex->serial, static_cast<uint32_t>(n), place, fresh, wait)) { splitAt = k; break; }   // only if there are primitives already: a texture fits
                        if (fresh) std::memcpy(texRing->memory() + place, st.tex->indexed ? static_cast<const void*>(st.tex->idx.data()) : st.tex->rgba.data(),
                                               st.tex->indexed ? st.tex->idx.size() : n * 4);
                        gpuTexelsCopied += fresh ? n : 0;
                    } else if (count && gpuTexels_.size() + n > kTexelBudget) { splitAt = k; break; }
                    texPtrs.push_back(st.tex); texOffs.push_back(place);
                    if (texRing) {
                    } else if (st.tex->indexed) {                       // four indices to a word
                        const size_t at = gpuTexels_.size();
                        gpuTexels_.resize(at + n);
                        std::memcpy(&gpuTexels_[at], st.tex->idx.data(), st.tex->idx.size());
                    } else gpuTexels_.insert(gpuTexels_.end(), st.tex->rgba.begin(), st.tex->rgba.end());
                    it = texPtrs.end() - 1;
                }
                g.texOff = texOffs[it - texPtrs.begin()]; g.texW = static_cast<uint32_t>(st.tex->w);
                if (st.tex->indexed) g.flags |= kGsTexIndexed;
            }
            g.pal = 0;
            if (st.pal) {
                auto it = std::find(palPtrs.begin(), palPtrs.end(), st.pal);
                g.pal = static_cast<uint32_t>(it - palPtrs.begin());
                if (it == palPtrs.end()) palPtrs.push_back(st.pal);
            }
            si = known = static_cast<int>(gpuStates_.size());
            gpuStates_.push_back(g);
        }
        GpuPrim g{};
        g.state = static_cast<uint32_t>(si);
        const Vertex& v0 = j.v[0];
        if (j.type <= 2) {
            // Points and lines: one small sprite per pixel, with drawLine's values.
            const Vertex& a = v0; const Vertex& c = j.type == 0 ? v0 : j.v[1];
            const int x0 = a.x >> 4, y0 = a.y >> 4, dx = (c.x >> 4) - x0, dy = (c.y >> 4) - y0;
            const int n = std::max(std::abs(dx), std::abs(dy));
            g.type = 1; g.flatFog = c.f;
            for (int i = 0; i <= n; ++i) {
                const float f = n ? static_cast<float>(i) / n : 0;
                const int x = x0 + static_cast<int>(std::lround(dx * f)), y = y0 + static_cast<int>(std::lround(dy * f));
                if (y < j.y0 || y >= j.y1 || x < ps.scx0 || x > ps.scx1 || y < ps.scy0 || y > ps.scy1) continue;
                auto lerp = [&](float p, float q) { return p + (q - p) * f; };
                auto col = [&](uint8_t p, uint8_t q) { return static_cast<uint32_t>(st.gouraud ? static_cast<uint8_t>(lerp(p, q)) : q); };
                g.x0 = x; g.x1 = x + 1; g.y0 = y; g.y1 = y + 1;
                g.sZ = static_cast<uint32_t>(lerp(static_cast<float>(a.z), static_cast<float>(c.z)));
                g.flatRgba = col(a.r, c.r) | (col(a.g, c.g) << 8) | (col(a.b, c.b) << 16) | (col(a.a, c.a) << 24);
                const float s = ps.fst ? lerp(a.u / 16.0f, c.u / 16.0f) * 16.0f : lerp(a.s, c.s);
                const float t = ps.fst ? lerp(a.v / 16.0f, c.v / 16.0f) * 16.0f : lerp(a.t, c.t);
                g.e[1][0] = g.e[1][1] = s; g.e[1][2] = g.e[1][3] = t; g.e[2][0] = lerp(a.q, c.q);
                left = std::min(left, x); top = std::min(top, y); right = std::max(right, x + 1); bottom = std::max(bottom, y + 1);
                out[count++] = g;
            }
            continue;
        }
        if (j.type == 6) {
            // drawSpriteT's set-up.
            const Vertex& a = j.v[0]; const Vertex& bb = j.v[1];
            const Vertex& l = a.x <= bb.x ? a : bb; const Vertex& r = a.x <= bb.x ? bb : a;
            const Vertex& t = a.y <= bb.y ? a : bb; const Vertex& d = a.y <= bb.y ? bb : a;
            int x0 = (l.x + 15) >> 4, x1 = (r.x + 15) >> 4, y0 = (t.y + 15) >> 4, y1 = (d.y + 15) >> 4;
            x0 = std::max(x0, ps.scx0); x1 = std::min(x1, ps.scx1 + 1);
            y0 = std::max({y0, ps.scy0, j.y0}); y1 = std::min({y1, ps.scy1 + 1, j.y1});
            if (x1 <= x0 || y1 <= y0) continue;
            const float spanX = static_cast<float>(r.x - l.x), spanY = static_cast<float>(d.y - t.y);
            g.type = 1; g.x0 = x0; g.x1 = x1; g.y0 = y0; g.y1 = y1;
            const float ep[4] = {static_cast<float>(l.x), static_cast<float>(t.y), spanX > 0 ? 1.0f / spanX : 0.0f, spanY > 0 ? 1.0f / spanY : 0.0f};
            const float uv[4] = {static_cast<float>(l.u), static_cast<float>(r.u), static_cast<float>(t.v), static_cast<float>(d.v)};
            const float stc[4] = {l.s, r.s, t.t, d.t};
            std::memcpy(g.e[0], ep, 16); std::memcpy(g.e[1], ps.fst ? uv : stc, 16);
            g.e[2][0] = bb.q; g.sZ = bb.z;
            g.flatRgba = bb.r | (bb.g << 8) | (bb.b << 16) | (static_cast<uint32_t>(bb.a) << 24); g.flatFog = bb.f;
        } else {
            // drawTriangleT's set-up.
            const Vertex& v1 = j.v[1]; const Vertex& v2 = j.v[2];
            const float x0 = v0.x / 16.0f, y0 = v0.y / 16.0f, x1 = v1.x / 16.0f, y1 = v1.y / 16.0f;
            const float x2 = v2.x / 16.0f, y2 = v2.y / 16.0f;
            const float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
            if (area == 0) continue;
            int minX = static_cast<int>(std::ceil(std::min({x0, x1, x2})));
            int maxX = static_cast<int>(std::ceil(std::max({x0, x1, x2})));
            int minY = static_cast<int>(std::ceil(std::min({y0, y1, y2})));
            int maxY = static_cast<int>(std::ceil(std::max({y0, y1, y2})));
            minX = std::max(minX, ps.scx0); maxX = std::min(maxX, ps.scx1 + 1);
            minY = std::max({minY, ps.scy0, j.y0}); maxY = std::min({maxY, ps.scy1 + 1, j.y1});
            if (minX >= maxX || minY >= maxY) continue;
            const float inv = 1.0f / area;
            const float sign = area > 0 ? 1.0f : -1.0f;
            auto topLeft = [&](float ax, float ay, float bx, float by) {
                const float dy = (by - ay) * sign, dx = (bx - ax) * sign;
                return (dy == 0 && dx > 0) || dy < 0;
            };
            g.tl = (topLeft(x1, y1, x2, y2) ? 1u : 0u) | (topLeft(x2, y2, x0, y0) ? 2u : 0u) | (topLeft(x0, y0, x1, y1) ? 4u : 0u);
            const float e0[4] = {x1, y1, (x2 - x1) * sign, (y2 - y1) * sign};
            const float e1[4] = {x2, y2, (x0 - x2) * sign, (y0 - y2) * sign};
            const float e2[4] = {x0, y0, (x1 - x0) * sign, (y1 - y0) * sign};
            std::memcpy(g.e[0], e0, 16); std::memcpy(g.e[1], e1, 16); std::memcpy(g.e[2], e2, 16);
            auto plane = [&](float* out, float a0, float a1, float a2) {
                const float ddx = ((a1 - a0) * (y2 - y0) - (a2 - a0) * (y1 - y0)) * inv;
                const float ddy = ((a2 - a0) * (x1 - x0) - (a1 - a0) * (x2 - x0)) * inv;
                out[0] = a0 - ddx * x0 - ddy * y0; out[1] = ddx; out[2] = ddy;
            };
            const double dz1 = static_cast<double>(v1.z) - v0.z, dz2 = static_cast<double>(v2.z) - v0.z;
            const double zdx = (dz1 * (y2 - y0) - dz2 * (y1 - y0)) / area, zdy = (dz2 * (x1 - x0) - dz1 * (x2 - x0)) / area;
            const double zbase = v0.z - zdx * x0 - zdy * y0;
            auto fix16 = [](double dd) { return static_cast<int64_t>(std::llround(std::max(-4.0e18, std::min(4.0e18, dd * 65536.0)))); };
            const uint64_t zb = static_cast<uint64_t>(fix16(zbase)), zx = static_cast<uint64_t>(fix16(zdx)), zy = static_cast<uint64_t>(fix16(zdy));
            g.zbLo = static_cast<uint32_t>(zb); g.zbHi = static_cast<uint32_t>(zb >> 32);
            g.zxLo = static_cast<uint32_t>(zx); g.zxHi = static_cast<uint32_t>(zx >> 32);
            g.zyLo = static_cast<uint32_t>(zy); g.zyHi = static_cast<uint32_t>(zy >> 32);
            if (st.gouraud) { plane(g.pr, v0.r, v1.r, v2.r); plane(g.pg, v0.g, v1.g, v2.g); plane(g.pb, v0.b, v1.b, v2.b); plane(g.pa, v0.a, v1.a, v2.a); }
            if (ps.tme) {
                if (ps.fst) { plane(g.ps, v0.u / 16.0f, v1.u / 16.0f, v2.u / 16.0f); plane(g.pt, v0.v / 16.0f, v1.v / 16.0f, v2.v / 16.0f); }
                else { plane(g.ps, v0.s, v1.s, v2.s); plane(g.pt, v0.t, v1.t, v2.t); plane(g.pq, v0.q, v1.q, v2.q); }
            }
            if (ps.fge) plane(g.pf, v0.f, v1.f, v2.f);
            g.flatRgba = v2.r | (v2.g << 8) | (v2.b << 16) | (static_cast<uint32_t>(v2.a) << 24);
            g.type = 0; g.x0 = minX; g.x1 = maxX; g.y0 = minY; g.y1 = maxY;
        }
        left = std::min(left, g.x0); top = std::min(top, g.y0); right = std::max(right, g.x1); bottom = std::max(bottom, g.y1);
        out[count++] = g;
    }
    if (inRing) primRing->giveBack(primAt, static_cast<uint32_t>(count) * kPrimWords);
    if (!count && splitAt == to) return true;
    if (splitAt < to) ++gpuSplits;
    static const uint32_t noColours[256] = {};
    if (palPtrs.empty()) palPtrs.push_back(noColours);
    GpuRun run{gpuStates_.data(), static_cast<uint32_t>(gpuStates_.size()), out, static_cast<uint32_t>(count),
               palPtrs.data(), static_cast<uint32_t>(palPtrs.size()),
               texRing ? texRing->memory() : gpuTexels_.empty() ? noColours : gpuTexels_.data(), static_cast<uint32_t>(gpuTexels_.size()), left, top, right, bottom};
    const auto gpuT1 = std::chrono::steady_clock::now();
    // Queued without waiting: the GPU draws while the render thread goes on, and only
    // CPU work on VRAM the GPU is busy with waits for it (gpuFinish). The debug check
    // compares at once, so it draws and waits.
    static const bool gpuCheck = std::getenv("PS2_GPU_CHECK") != nullptr;
    run.snapPages = gpuSnap_.data(); run.nSnap = static_cast<uint32_t>(gpuSnap_.size());
    const bool drawn = gpuCheck ? gpu_->draw(run) : gpu_->submit(run);
    if (drawn && !gpuCheck) gpuQueued_ = true;
    gpuSetupSecs += std::chrono::duration<double>(gpuT1 - gpuT0).count();
    gpuWaitSecs += std::chrono::duration<double>(std::chrono::steady_clock::now() - gpuT1).count();
    gpuPrims += splitAt - from;
    if (drawn && splitAt < to) renderJobs(b, splitAt, to);    // the rest: GPU again, or CPU
    return drawn;
}

} // namespace ps2
