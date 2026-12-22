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
    const uint32_t* pals; uint32_t nPals;         // nPals x 256 colours
    const uint32_t* texels; uint32_t nTexels;     // decoded textures (colours, or palette indices)
    int32_t left, top, right, bottom;             // pixels covered by the run
    // 8 KB VRAM pages the run samples while it also draws over them: copied before the run
    // starts, and states with kGsTexSnap sample the copy.
    const uint16_t* snapPages = nullptr; uint32_t nSnap = 0;
};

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
    // Runs are numbered 1, 2, 3... as they are queued. lastSeq() is the newest one's number;
    // finish(seq) waits until that run and all before it are in VRAM (~0: every run) and
    // returns false if there was nothing to wait for.
    virtual uint64_t lastSeq() const { return 0; }
    virtual bool finish(uint64_t seq = ~0ull) { (void)seq; return false; }
    // Seconds the GPU itself has spent drawing (0 where it can't be told).
    virtual double busySeconds() const { return 0; }
    virtual const char* name() const = 0;
    // vram must stay valid and page aligned, bytes a multiple of the page size.
    static std::unique_ptr<GpuRenderer> create(uint32_t* vram, size_t bytes, std::string* why);
};

// Test hook: when set, used instead of the platform renderer.
using GpuFactory = std::unique_ptr<GpuRenderer> (*)(uint32_t* vram, size_t bytes, std::string* why);
extern GpuFactory gpuFactoryOverride;

} // namespace ps2
