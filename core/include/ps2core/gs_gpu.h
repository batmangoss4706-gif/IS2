// GPU drawing for the GS (Metal on Apple devices). VRAM stays the one 4 MB array the
// CPU side uses (shared memory on Apple chips); a compute kernel draws a run of queued
// primitives into it, each GPU thread one pixel, walking the primitives that touch its
// tile in order. The per-pixel rules are those of GS::drawPixelT, so the picture is
// the same as the CPU renderer's.
//
// Textures come already decoded from the CPU texture cache (as the CPU path samples
// them), so later uploads over their VRAM don't matter.
// Everything a primitive needs is worked out on the CPU first (edge functions, the
// attribute planes, fixed-point depth) with the exact float maths the CPU path uses.
#pragma once
#include "ps2core/gpu_memory.h"
#include <cstdint>
#include <memory>
#include <string>

namespace ps2 {

// Drawing state, one per DrawState in the run. 4-byte fields only (shared with Metal).
struct GpuState {
    uint32_t flags;                               // kGs* bits below
    uint32_t mode;                                // atst | afail<<3 | ztst<<5 | tfx<<7 | A<<9 | B<<11 | C<<13 | D<<15 | wmS<<17 | wmT<<19
    uint32_t target;                              // numbers the frame/depth buffer pair (and formats) within the run
    uint32_t pal;                                 // index of this state's 256-entry palette
    uint32_t fbp, fbw, zbp, fbmsk;
    uint32_t texOff, texW;                        // the decoded texture (CPU texture cache) in GpuRun::texels
    int32_t tw, th;
    int32_t minU, maxU, minV, maxV;
    float scaleU, scaleV;
    uint32_t fmt;                                 // fpsm | zpsm<<8 | tpsm<<16 | csa<<24
    uint32_t misc;                                // aref | fix<<8 | ta0<<16
    uint32_t fog, tbp, tbw;                       // fog colour; texture in VRAM
    uint32_t texaLo, texaHi;                      // TEXA, for 16-bit texels
    uint32_t pad[3];
};
enum : uint32_t {
    kGsTme = 1u << 0, kGsFst = 1u << 1, kGsFge = 1u << 2, kGsAbe = 1u << 3, kGsLinear = 1u << 4,
    kGsTcc = 1u << 5, kGsAem = 1u << 6, kGsPabe = 1u << 7, kGsFba = 1u << 8, kGsColclamp = 1u << 9,
    kGsAte = 1u << 10, kGsDate = 1u << 11, kGsDatm = 1u << 12, kGsZte = 1u << 13, kGsZmsk = 1u << 14,
    kGsFb16 = 1u << 15, kGsGouraud = 1u << 16,
    kGsTexVram = 1u << 17,                        // sample the texture straight from VRAM (no decoded copy)
    kGsTexSnap = 1u << 18,                        // ... from the copy of the run's snapPages made before it
    kGsTexIndexed = 1u << 19,                     // decoded texels are palette indices
    kGsAlias = 1u << 20,                          // frame and depth buffer are the same memory
    kGsTexSelf = 1u << 21,                        // the texel is the pixel drawn to, as it is by then (GS::ownPixels)
};

// One primitive (triangle or sprite), set up on the CPU.
struct GpuPrim {
    int32_t x0, y0, x1, y1;                       // pixels [x0,x1) x [y0,y1) it may touch (scissored)
    uint32_t type;                                // 0 triangle, 1 sprite
    uint32_t state;
    uint32_t tl;                                  // triangle: which edges are top/left
    uint32_t flatRgba;                            // flat colour (non-gouraud) / sprite colour
    // Triangle: edge functions w = dx*(py-ay) - dy*(px-ax), as {ax, ay, dx, dy}.
    // Sprite: {left, top, 1/width, 1/height}, {S or U left, right, T or V top, bottom}, {Q}.
    float e[3][4];
    // Depth: (zb + zx*px + zy*py) >> 16 in 64-bit fixed point (as lo/hi words).
    uint32_t zbLo, zbHi, zxLo, zxHi, zyLo, zyHi;
    uint32_t flatFog, sZ;
    // Attribute planes: base + ddx*px + ddy*py. ps/pt hold U/V when the state uses those.
    float pr[3], pg[3], pb[3], pa[3], ps[3], pt[3], pq[3], pf[3];
};

struct GpuRun {
    const GpuState* states; uint32_t nStates;
    const GpuPrim* prims; uint32_t nPrims;
    const uint32_t* const* pals; uint32_t nPals;  // 256 colours each
    // Decoded textures (colours, or palette indices, four to a word): nTexels words, or textures()->memory().
    const uint32_t* texels; uint32_t nTexels;
    int32_t left, top, right, bottom;             // pixels covered by the run
    // 8 KB VRAM pages the run samples while it also draws over them: copied before the run
    // starts, and states with kGsTexSnap sample the copy.
    const uint16_t* snapPages = nullptr; uint32_t nSnap = 0;
};

// What a run needs from the kernel: the kGs* flags any of its states has, and the bits
// below. The kernel is built in slimmed-down versions that leave the rest out.
enum : uint32_t {
    kGsHasTri = 1u << 24, kGsHasSprite = 1u << 25,
    kGsOddFormat = 1u << 26,                      // buffers or VRAM textures that aren't 32/24-bit
    kGsRegionWrap = 1u << 27,                     // region clamp/repeat
    kGsSwitches = 1u << 28,                       // pixels move between buffers within a run (the compute kernel only)
    kGsAllFeatures = ~0u,
};
inline uint32_t gpuFeatures(const GpuRun& run) {
    uint32_t f = 0, vramFmt = 0;
    for (uint32_t i = 0; i < run.nStates; ++i) {
        const GpuState& s = run.states[i];
        f |= s.flags;
        const uint32_t fpsm = s.fmt & 255, zpsm = (s.fmt >> 8) & 255, tpsm = (s.fmt >> 16) & 255;
        auto wide = [](uint32_t psm) { return psm == 0x00 || psm == 0x01 || psm == 0x30 || psm == 0x31; };
        if (!wide(fpsm) || ((s.flags & kGsZte) && !wide(zpsm)) || ((s.flags & kGsTexVram) && !wide(tpsm))) vramFmt = kGsOddFormat;
        if ((s.flags & kGsTme) && (((s.mode >> 17) & 3) > 1 || ((s.mode >> 19) & 3) > 1)) f |= kGsRegionWrap;
    }
    for (uint32_t i = 0; i < run.nPrims; ++i) f |= run.prims[i].type == 0 ? kGsHasTri : kGsHasSprite;
    // Only the costly parts are told apart, so that a handful of versions covers a game.
    const uint32_t rare = kGsPabe | kGsFba | kGsAem | kGsDate | kGsDatm | kGsAlias | kGsFb16 | kGsRegionWrap | kGsOddFormat;
    const uint32_t cheap = kGsFst | kGsAbe | kGsLinear | kGsTcc | kGsColclamp | kGsZmsk | kGsGouraud;
    f |= vramFmt | cheap | kGsSwitches;
    if (f & rare) f |= rare;
    if (f & kGsTexSnap) f |= kGsTexVram;
    return f;
}

// A stretch of a run's primitives that all draw into the same buffers: what the hardware
// rasterizer can do in one go, with the pixels in tile memory.
struct RasterPart {
    uint32_t first, count;                        // primitives
    uint32_t fbp, fbw, fpsm, zbp, zpsm;
    bool useZ;
    int32_t left, top, right, bottom;
    uint32_t want;                                // what must be known of a pixel before it is drawn: 1 its colour, 2 its depth
    bool sameBuffers(const RasterPart& o) const {
        return fbp == o.fbp && fbw == o.fbw && fpsm == o.fpsm && useZ == o.useZ && (!useZ || (zbp == o.zbp && zpsm == o.zpsm));
    }
};
// Cuts a run into parts. False: leave it to the compute kernel (frame and depth buffer in
// the same place, or buffers changing all the time).
template <class Parts> inline bool rasterParts(const GpuRun& run, Parts& out) {
    out.clear();
    uint32_t last = ~0u;
    for (uint32_t i = 0; i < run.nPrims; ++i) {
        const GpuPrim& p = run.prims[i];
        const GpuState& s = run.states[p.state];
        if (p.state != last) {
            last = p.state;
            if (s.flags & kGsAlias) return false;
            const bool z = (s.flags & kGsZte) && (((s.mode >> 5) & 3) >= 2 || !(s.flags & kGsZmsk));
            const uint32_t fpsm = s.fmt & 255, zpsm = (s.fmt >> 8) & 255;
            // A pixel that is simply replaced needn't be fetched first.
            const uint32_t A = (s.mode >> 9) & 3, B = (s.mode >> 11) & 3, C = (s.mode >> 13) & 3, D = (s.mode >> 15) & 3;
            const uint32_t want = ((s.flags & (kGsDate | kGsTexSelf)) || ((s.flags & kGsAbe) && (A == 1 || B == 1 || C == 1 || D == 1)) ||
                                   (fpsm == 1 ? s.fbmsk & 0xFFFFFFu : s.fbmsk) || ((s.flags & kGsAte) && ((s.mode >> 3) & 3) == 3) ? 1u : 0u) |
                                  ((s.flags & kGsZte) && ((s.mode >> 5) & 3) >= 2 ? 2u : 0u);
            bool joins = false;
            if (!out.empty()) {
                RasterPart& r = out.back();
                joins = r.fbp == s.fbp && r.fbw == s.fbw && r.fpsm == fpsm && (!z || !r.useZ || (r.zbp == s.zbp && r.zpsm == zpsm));
                if (joins && z && !r.useZ) { r.useZ = true; r.zbp = s.zbp; r.zpsm = zpsm; }
                if (joins) r.want |= want;
            }
            if (!joins) {
                if (out.size() >= 24) return false;
                out.push_back({i, 0, s.fbp, s.fbw, fpsm, s.zbp, zpsm, z, p.x0, p.y0, p.x1, p.y1, want});
            }
        }
        RasterPart& r = out.back();
        ++r.count;
        if (p.x0 < r.left) r.left = p.x0;
        if (p.y0 < r.top) r.top = p.y0;
        if (p.x1 > r.right) r.right = p.x1;
        if (p.y1 > r.bottom) r.bottom = p.y1;
    }
    // A pass costs something to begin and end. Small jobs (copies in strips, a pixel read back
    // for a lens flare) are done quicker by the compute kernel, in one go.
    // So are steps of a blur: a few sprites that sample what was just drawn (the pass before them has to
    // end anyway, and the next step reads their result), each a pass of its own otherwise.
    uint64_t area = 0;
    bool readsVram = run.nSnap != 0;
    for (uint32_t i = 0; i < run.nStates && !readsVram; ++i) readsVram = (run.states[i].flags & kGsTexVram) != 0;
    if (readsVram && run.nPrims <= 64 && static_cast<int64_t>(run.right - run.left) * (run.bottom - run.top) <= 256 * 256) return false;
    for (const RasterPart& r : out) area += static_cast<uint64_t>(r.right - r.left) * static_cast<uint64_t>(r.bottom - r.top);
    return area >= 4096 * out.size() && !(out.size() >= 4 && area < 32768 * out.size());
}

class GpuRenderer {
public:
    virtual ~GpuRenderer() = default;
    // Draws the run into VRAM and waits for it. False if the GPU couldn't (the caller
    // then draws on the CPU).
    virtual bool draw(const GpuRun& run) = 0;
    // Queues the run and returns without waiting (runs are drawn in the order queued).
    // The run's data is copied, so the caller may reuse it at once. VRAM may only be
    // touched again by the CPU after finish(). By default the same as draw().
    virtual bool submit(const GpuRun& run) { return draw(run); }
    // Queues a copy of 256-byte blocks into VRAM, in order with the runs (and numbered like
    // one): block k comes from image + k * 64 words, which is copied at once. No block twice. Bits 16-19
    // of an entry say which quarters (64 bytes) of the block are written; the rest stays as it is.
    // False if this renderer can't; nothing is queued then.
    virtual bool submitBlocks(const uint32_t* blocks, uint32_t n, const uint32_t* image) { (void)blocks; (void)n; (void)image; return false; }
    // Memory the GPU reads, for a run's textures and primitives (nullptr: it copies them itself). What a run's
    // primitives and texels point into is kept as it is until that run is done.
    virtual GpuRing* textures() { return nullptr; }
    virtual GpuRing* primitives() { return nullptr; }
    // Runs are numbered 1, 2, 3... as they are queued. lastSeq() is the newest one's number;
    // finish(seq) waits until that run and all before it are in VRAM (~0: every run) and
    // returns false if there was nothing to wait for.
    virtual uint64_t lastSeq() const { return 0; }
    virtual bool finish(uint64_t seq = ~0ull) { (void)seq; return false; }
    // There is time to spare: send the GPU off seldom, with much to do, instead of whenever it is idle.
    virtual void setCalm(bool on) { (void)on; }
    // Seconds the GPU itself has spent drawing (0 where it can't be told).
    virtual double busySeconds() const { return 0; }
    // How many versions of the kernel are in use (see gpuFeatures).
    virtual int kernels() const { return 0; }
    // Use the GPU's own rasterizer where possible (true), or the compute kernel for everything.
    // Returns whether the rasterizer is used from now on. passes(): how many times pixels went into tile memory.
    virtual bool setRaster(bool on) { (void)on; return false; }
    virtual uint64_t starts() const { return 0; }            // how many times the GPU was sent off
    virtual uint64_t rasterRuns() const { return 0; }
    virtual uint64_t rasterPasses() const { return 0; }
    // The size of the picture a pass needs for a part.
    static void rasterSize(const RasterPart& p, int& w, int& h) {
        // A whole screen's buffer: the next runs probably draw elsewhere in it.
        const bool screen = p.fbw * 64 >= 448 && p.right <= static_cast<int>(p.fbw) * 64 && p.right - p.left >= 64;
        w = ((screen ? static_cast<int>(p.fbw) * 64 : p.right) + 63) & ~63;
        h = ((screen && p.bottom < 448 ? 448 : p.bottom) + 63) & ~63;
        if (w > 2048) w = 2048;
        if (h > 2048) h = 2048;
    }
    virtual const char* name() const = 0;
    // vram must stay valid and page aligned, bytes a multiple of the page size.
    static std::unique_ptr<GpuRenderer> create(uint32_t* vram, size_t bytes, std::string* why);
};

// Test hook: when set, used instead of the platform renderer.
using GpuFactory = std::unique_ptr<GpuRenderer> (*)(uint32_t* vram, size_t bytes, std::string* why);
extern GpuFactory gpuFactoryOverride;

} // namespace ps2
