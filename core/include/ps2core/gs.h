// PS2 Graphics Synthesizer: 4 MB of local memory, the drawing registers, image
// transfers, a software rasterizer and the display read-out.
//
// Data arrives as GIF packets (from GIF DMA, VIF1 DIRECT, or VU1 XGKICK). The GS
// local memory uses the real block/column "swizzled" layouts for every pixel
// format, so textures uploaded in one format and read in another come out right.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <deque>
#include <vector>
#include <unordered_map>
#include <memory>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cstdlib>
#include <new>
#ifdef _WIN32
#include <malloc.h>
#endif
#include "ps2core/gs_gpu.h"

namespace ps2 {

class Snap;

// VRAM is page aligned so a GPU can use the same memory (Metal shared buffers).
template <typename T> struct PageAligned {
    using value_type = T;
    PageAligned() = default;
    template <typename U> PageAligned(const PageAligned<U>&) {}
    T* allocate(size_t n) {
        const size_t bytes = ((n * sizeof(T) + 16383) / 16384) * 16384;
#ifdef _WIN32
        void* p = _aligned_malloc(bytes, 16384);
        if (!p) throw std::bad_alloc();
#else
        void* p = nullptr;
        if (posix_memalign(&p, 16384, bytes) != 0) throw std::bad_alloc();
#endif
        return static_cast<T*>(p);
    }
#ifdef _WIN32
    void deallocate(T* p, size_t) { _aligned_free(p); }
#else
    void deallocate(T* p, size_t) { std::free(p); }
#endif
    template <typename U> bool operator==(const PageAligned<U>&) const { return true; }
    template <typename U> bool operator!=(const PageAligned<U>&) const { return false; }
};

class GS {
public:
    GS();
    ~GS();
    GS(const GS&) = delete;
    GS& operator=(const GS&) = delete;
    void reset();

    // Feed 128-bit quadwords of GIF data (path 1, 2 or 3). Keeps state between calls,
    // so a packet may be split over several transfers.
    void gifData(const uint64_t* qwords, size_t count, int path);
    void readTransfer(uint32_t* out, size_t qwords);     // local -> host, for VIF1 in the other direction

    void gifReset() { inPacket_ = false; }
    std::string describe() const;

    // Write one GS drawing register (also used for A+D).
    void writeReg(uint8_t reg, uint64_t value);

    // Events raised by SIGNAL / FINISH; the system turns them into GS_CSR bits.
    bool takeSignal() { bool s = signal_; signal_ = false; return s; }
    bool takeFinish() { bool f = finish_; finish_ = false; return f; }
    uint64_t signalId() const { return sigLblId_; }
    void setSignalId(uint64_t v) { sigLblId_ = v; }

    // Read out the visible picture from local memory using the privileged display
    // registers (PMODE, DISPFB1/2, DISPLAY1/2). Returns false if nothing is enabled.
    bool readDisplay(const uint64_t* priv, std::vector<uint32_t>& out, uint32_t& w, uint32_t& h) const;
    // Display readout through the render queue: queueDisplay() reads the picture out after
    // everything drawn so far; takeDisplay() hands it over (waiting for it if `wait`).
    // Without a render thread the readout happens at once.
    void queueDisplay(const uint64_t* priv);
    // Is there a picture to read out: another buffer or mode than last time, or something
    // written into the one shown? Most games draw one picture per two vblanks; reading it
    // (which waits for the GPU) and showing it once is enough.
    bool displayChanged(const uint64_t* priv);
    void forgetDisplay() { dispKey_ = 0; }
    // Bytes of textures and queued work held: the cache, versions kept for reuse, the batch being made.
    size_t held(int what) const { return what == 0 ? texCacheBytes_ : what == 1 ? texStoreBytes_ : batchHeld_; }
    bool displayPending() const { return dispPending_; }
    bool takeDisplay(std::vector<uint32_t>& out, uint32_t& w, uint32_t& h, bool wait);

    // Statistics for diagnostics.
    struct Stats {
        uint64_t packets = 0, prims = 0, pixels = 0, uploads = 0, uploadQwords = 0;
        uint64_t primsByType[8] = {};
        uint64_t unseen = 0;                      // of them: without a single pixel
        uint64_t mipPrims = 0;                    // drawn with a smaller version of their texture
        uint64_t texHits = 0, texBuilds = 0, texelsDecoded = 0, texReuses = 0, texPatches = 0, texVram = 0;
        // Times the emulator thread had to wait for drawing, by reason, and seconds waited.
        uint64_t syncs[8] = {};
        double syncWait[8] = {};
    };
    enum SyncReason { kSyncOther, kSyncClut, kSyncReadback, kSyncUpload, kSyncVramTexel, kSyncLocalCopy, kSyncTexture, kSyncDisplay };
    Stats stats;

    // Draw trace: when enabled, consecutive primitives with the same state are
    // summarised as one line (count, bounding box, frame/texture/blend settings).
    bool tracing = false;
    bool mipmaps = true;                          // off: always the full size (to compare)
    std::function<void(const std::string&)> traceOut;
    void flushTrace();
    uint64_t dispKey_ = 0;                        // what the last picture read out was made of
    bool drewSinceRead = false;

    // Address helpers (word / halfword / byte / nibble index into local memory).
    static uint32_t addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
    static uint32_t addr32Z(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
    static uint32_t addr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int variant);
    static uint32_t addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
    static uint32_t addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);

    static uint32_t readPixelAt(const uint32_t* v, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
    uint32_t readPixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) const;
    void writePixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v);

    std::vector<uint32_t, PageAligned<uint32_t>> vram;   // 1M words
    // GPU drawing (Metal on Apple devices): false if there is no GPU renderer here.
    bool setGpu(bool on, std::string* why = nullptr);
    void finishDrawing() { flush(); }             // draw everything queued and wait for it
    bool gpuOn() const { return useGpu_; }
    uint64_t gpuRuns = 0, cpuRuns = 0;            // runs drawn on each
    // GPU runs: primitives sent, host seconds setting them up, seconds waiting for the GPU.
    uint64_t gpuPrims = 0, gpuSplits = 0, gpuFinishes = 0, gpuTexelsCopied = 0;
    double gpuSetupSecs = 0, gpuWaitSecs = 0;
    // Waits inside a batch: for the readout of the picture, a palette, an upload, a texture decode.
    double gpuWaitFor[4] = {}; uint64_t gpuWaitCount[4] = {};
    double gpuBusySeconds() const { return gpu_ ? gpu_->busySeconds() : 0; }
    int gpuKernels() const { return gpu_ ? gpu_->kernels() : 0; }

    // Complete drawing state, for graphics recordings (ps2run --record-gfx / --replay).
    void saveState(std::string& out) const;
    bool loadState(const char*& p, const char* end);
    uint64_t (&mipTables())[2][2] { return mip_; }
    float& packedQ() { return qPacked_; }
    void snapshot(Snap& s);                       // the same for save states; only while nothing feeds the GS

private:
    struct Vertex {
        int32_t x, y;        // 12.4 fixed, offset already removed
        uint32_t z;
        uint8_t r, g, b, a;
        float s, t, q;
        uint32_t u, v;       // 10.4 fixed
        uint8_t f;
    };
    struct Ctx {
        uint64_t tex0 = 0, tex1 = 0, clamp = 0, xyoffset = 0, scissor = 0, alpha = 0;
        uint64_t test = 0, fba = 0, frame = 0, zbuf = 0;
    };
    uint64_t mip_[2][2] = {};                     // MIPTBP1/2 of each context: where the smaller versions of a texture are
    void mipAuto(int ctx);
    int mipShift_ = 0;                            // the level of the current primitive's texture
    bool mipSmaller_ = false, setupKept_ = false;
    bool sameSetup(uint32_t type);
    int mipLevel(uint32_t type, const Vertex* v, int n, bool& smaller) const;

    // GIF packet state
    uint64_t tag_[2] = {};
    uint32_t nloop_ = 0, nreg_ = 0, regIndex_ = 0, flg_ = 0;
    bool inPacket_ = false, eop_ = false;
    void packedWrite(uint8_t reg, uint64_t lo, uint64_t hi);

    // Registers
    uint64_t prim_ = 0, prmodecont_ = 1, prmode_ = 0, rgbaq_ = 0, st_ = 0, uv_ = 0, fog_ = 0;
    float q_ = 1.0f, qPacked_ = 1.0f;
    Ctx ctx_[2];
    uint64_t texclut_ = 0, texa_ = 0, fogcol_ = 0, dimx_ = 0, dthe_ = 0, colclamp_ = 1, pabe_ = 0;
    uint64_t bitbltbuf_ = 0, trxpos_ = 0, trxreg_ = 0, trxdir_ = 3;
    uint64_t sigLblId_ = 0;
    bool signal_ = false, finish_ = false;

    // Vertex queue
    Vertex vq_[3];
    int vcount_ = 0;
    void vertexKick(uint64_t xyz, bool fogPresent, bool drawing);

    // Image transfer (host -> local)
    uint32_t trxX_ = 0, trxY_ = 0;
    bool trxActive_ = false;
    uint64_t trxPending_ = 0; int trxPendingBits_ = 0;
    // A host->local transfer as a self-contained state, so it can also run later on the render thread.
    struct Trx { uint64_t bitbltbuf, trxpos, trxreg; uint32_t x, y; bool active; uint64_t pending; int pendingBits; };
    void trxWord(Trx& t, uint64_t data, bool write);
    void trxWords(Trx& t, const uint64_t* d, size_t n, bool write, uint32_t* to = nullptr);
    void writeRow(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t n, const uint8_t* src, size_t at, uint32_t* to);
    static bool rowMap(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t y, void* out);
    void trxPixel(Trx& t, uint32_t v, bool write);
    bool trxDeferred_ = false;                    // the transfer in progress is queued for the render thread
    bool trxWaitFirst_ = false;                   // ...was handed over part-way: wait before writing the rest
    size_t trxOp_ = 0;
    void startTransfer();
    void transferWords(const uint64_t* data, size_t n);
    void transferPixel(uint32_t v);
    Trx rd_{}; public: size_t readTransferLeft() const; private: bool rdFlushed_ = false;           // local -> host transfer being read
    void localToLocal();

    // CLUT cache
    uint32_t clut_[256] = {};
    void loadClut(uint64_t tex0);
    uint32_t cbp_[2] = {~0u, ~0u};                // CBP0 / CBP1: where the palettes last loaded came from

    // Drawing
    uint64_t primAttr() const { return (prmodecont_ & 1) ? prim_ : prmode_; }
    // Each draws rows [ya, yb) of a primitive and returns the pixels written.
    struct DrawState;
    uint64_t drawSprite(const DrawState& st, const Vertex& a, const Vertex& b, int ya, int yb);
    uint64_t drawTriangle(const DrawState& st, const Vertex& a, const Vertex& b, const Vertex& c, int ya, int yb);
    // Specialised drawing: K holds the mode bits below (kM*); K = 0 is the general path
    // that reads every setting at run time. The common combinations (32-bit frame buffer)
    // get their own compiled loops with the unused work left out.
    enum : uint32_t { kMSpec = 1, kMTme = 2, kMLin = 4, kMFst = 8, kMGour = 16, kMZr = 32, kMZw = 64, kMAbe = 128 };
    template <uint32_t K> uint64_t drawSpriteT(const DrawState& st, const Vertex& a, const Vertex& b, int ya, int yb);
    template <uint32_t K> uint64_t drawTriangleT(const DrawState& st, const Vertex& a, const Vertex& b, const Vertex& c, int ya, int yb);
    template <uint32_t K> bool drawPixelT(const DrawState& st, int x, int y, uint32_t z, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                                          float s, float t, float q, float u, float v, uint8_t fog);
    uint64_t drawLine(const DrawState& st, const Vertex& a, const Vertex& b, int ya, int yb);
    // Returns true if the pixel was written. Safe to call from several threads for
    // different pixels.
    bool drawPixel(const DrawState& st, int x, int y, uint32_t z, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                   float s, float t, float q, float u, float v, uint8_t fog);
    uint32_t sampleTexture(const Ctx& c, float u, float v) const;
    uint32_t texel(const Ctx& c, int u, int v) const;

    struct TraceBatch { bool active = false; uint64_t key[8] = {}; uint32_t count = 0; int x0 = 0, y0 = 0, x1 = 0, y1 = 0; uint64_t pixels = 0; };
    TraceBatch tb_;
    std::string pendingVertexLine_;
    int curPath_ = 3;
    void traceDraw(uint32_t type, const Vertex* v, int n);
    // Per-primitive cached state
    const Ctx* cur_ = nullptr;
    uint64_t curPrim_ = 0;
    // Everything drawPixel needs, decoded once per primitive instead of per pixel.
    struct PixSetup {
        int scx0, scx1, scy0, scy1;
        bool tme, fst, fge, abe, linear, tcc, aem, pabe, fba, colclamp;
        uint32_t tbp, tbw, tpsm, cpsm, csa, tfx;
        int tw, th;
        uint32_t wmS, wmT; int minU, maxU, minV, maxV;
        float scaleU, scaleV;
        uint32_t ta0, ta1;
        bool ate; uint32_t atst, afail; int aref;
        bool date, datm, zte; uint32_t ztst;
        uint32_t fbp, fbw, fpsm, fbmsk, zbp, zpsm; bool fb16, zmsk;
        uint32_t A, B, C, D; int fix;
        int fogR, fogG, fogB;
    } ps_{};
    void setupPixel();

    // Texture cache: textures decoded once into a plain row-major array (colours, or
    // palette indices for 4/8-bit textures), kept while the VRAM pages they come from
    // are unchanged. Each 8 KB page has a generation that drawing and uploads bump.
    struct TexEntry {
        int w = 0, h = 0;
        bool indexed = false;
        std::vector<uint32_t> rgba;
        std::vector<uint8_t> idx;
        std::vector<uint16_t> pages;
        std::vector<uint32_t> gens;
        uint64_t lastUse = 0;
        uint64_t content = 0;                     // hash of the source pages when decoded (0: unknown)
        uint64_t key = 0;
        uint64_t serial = 0;                      // another one whenever texels change: what the GPU keeps its copy under
        void renew() { static std::atomic<uint64_t> next{0}; serial = next.fetch_add(1, std::memory_order_relaxed) + 1; }
    };
    std::unordered_map<uint64_t, std::unique_ptr<TexEntry>> texCache_;
    uint32_t pageGen_[512] = {};
    bool pageDrawn_[512] = {};                    // last change to the page was drawing (not an upload)
    uint64_t texUse_ = 0;
    size_t texCacheBytes_ = 0;
    const TexEntry* tex_ = nullptr;               // texture of the current primitive, if cached
    uint32_t pal_[256] = {};                      // its palette, already converted to 32-bit
    uint64_t palKey_ = ~0ull;
    uint32_t clutVersion_ = 0;
    void markPages(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1, bool drawn = true, bool byUpload = false);   // [x0,x1) x [y0,y1)
    static void texRegion(const PixSetup& p, uint32_t type, const Vertex* v, int& x0, int& y0, int& x1, int& y1);
    void protectPages(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1);   // read by queued drawing: not to be overwritten yet
    bool rectDirty(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1) const;   // drawn by queued prims?
    std::vector<std::unique_ptr<TexEntry>> retired_;
    size_t batchHeld_ = 0;                        // bytes kept for the batch being queued: retired textures and uploads
    void retireTexture(std::unique_ptr<TexEntry> e);
    void boundBatch(bool now);
    // Decoded textures kept by content: games re-upload the same textures every frame
    // (MC3 streams hundreds per frame through a small area of VRAM), so a texture whose
    // pages hold exactly what they held when it was decoded is reused, not decoded again.
    std::unordered_map<uint64_t, std::unique_ptr<TexEntry>> texStore_;   // key mixed with content
    size_t texStoreBytes_ = 0;
    std::unordered_map<uint64_t, uint32_t> rtCount_;   // textures rebuilt because drawn into
    bool rtOff_ = std::getenv("PS2_NO_VRAM_TEX") != nullptr;
    uint64_t pageHash_[512] = {}; uint32_t pageHashGen_[512] = {}; bool pageHashOk_[512] = {};
    uint64_t contentOf(const std::vector<uint16_t>& pages);
    void storeTexture(uint64_t key, std::unique_ptr<TexEntry> e);   // replaced textures queued primitives may still use
    void markDrawn(int x0, int y0, int x1, int y1);
    const TexEntry* cachedTexture();
    uint32_t texelVram(const PixSetup& p, int u, int v) const { return texelVram(p, texa_, nullptr, u, v); }
    uint32_t texelVram(const PixSetup& p, uint64_t texa, const uint32_t* pal, int u, int v, const uint32_t* from = nullptr) const;   // from: VRAM or a copy of it
    // Fills a cache entry from VRAM (texels, or palette indices for 4/8-bit textures).
    void decodeTexture(TexEntry& e, const PixSetup& p, uint64_t texa, const uint32_t* from = nullptr) const;
    void changedRects(const PixSetup& p, const std::vector<uint16_t>& pages, const std::vector<uint32_t>& gens, std::vector<int>& rects, size_t& texels) const;
    void decodeRect(TexEntry& e, const PixSetup& p, uint64_t texa, int u0, int v0, int u1, int v1, const uint32_t* from) const;

    // Primitives are queued and drawn in batches: the screen is cut into 8-row bands
    // and each band runs every queued primitive in order, so bands can be drawn on
    // different cores with exactly the serial result. Anything that reads or writes
    // VRAM another way (uploads, CLUT loads, texture decoding, display) flushes first.
    struct DrawState {
        PixSetup ps;
        const TexEntry* tex;
        const uint32_t* pal;
        bool gouraud;
        uint32_t mode;                             // drawMode(ps, gouraud)
        uint64_t texa;                             // TEXA when queued (16-bit texels, palettes)
    };
    static uint32_t drawMode(const PixSetup& p, bool gouraud);
    // Four neighbouring pixels of one row at once (specialised modes only): the same
    // per-pixel rules as drawPixelT, with the arithmetic done in vector lanes.
    struct Quad {
        int x, y; uint32_t live;                  // lanes x..x+3; bit i set = pixel x+i is inside
        uint32_t z[4]; int32_t r[4], g[4], b[4], a[4], fog[4];
        float s[4], t[4], q[4], u[4], v[4];
    };
    template <uint32_t K> uint32_t drawQuadT(const DrawState& st, const Quad& qd);
    // own: textured with the very pixels it draws over, each with itself (ownPixels)
    struct PrimJob { uint8_t type; bool own = false; uint32_t state; int y0, y1; uint64_t area; Vertex v[3]; };
    std::vector<DrawState> states_;
    std::vector<PrimJob> batch_;
    std::vector<std::unique_ptr<uint32_t[]>> batchPals_;
    uint64_t batchPalKey_ = ~0ull;
    uint64_t batchArea_ = 0;
    bool batchLooks_ = false;
    uint64_t batchDirty_[8] = {};                 // pages drawn by queued primitives
    bool pagesDirtyInBatch(const std::vector<uint16_t>& pages) const;
    static bool ownPixels(const PixSetup& p, uint32_t type, const Vertex* v, int x0, int y0, int x1, int y1);
    void enqueuePrim(uint32_t type, const Vertex* v);
    static bool seen(uint32_t type, const Vertex* v, const Ctx& c);
    uint64_t drawJob(const std::vector<DrawState>& states, const PrimJob& j, int ya, int yb);
    // A submitted batch is drawn on a render thread while emulation carries on
    // (VU1 builds the next batch meanwhile). Only one batch is in flight; it keeps
    // everything it uses (states, palettes, replaced textures) until it is done.
    struct Batch {
        std::vector<DrawState> states;
        std::vector<PrimJob> jobs;
        std::vector<std::unique_ptr<uint32_t[]>> pals;
        std::vector<std::unique_ptr<TexEntry>> retired;
        uint64_t area = 0;
        bool looks = false;                       // some of its textures are read straight from VRAM
        uint64_t dirty[8] = {};
        // Textures read from VRAM that queued primitives draw: decoded in order by the
        // render thread once every job before `at` is drawn, instead of stopping here.
        struct Decode {
            size_t at; TexEntry* e; PixSetup p; uint64_t texa;
            bool upload = false; Trx trx{}; std::vector<uint64_t> words;   // or: an upload into VRAM
            int clut = 0;                      // or: 1 = CLUT load (tex0, texclut), 2 = palette conversion into pal
            uint64_t tex0 = 0, texclut = 0; uint32_t* pal = nullptr; uint32_t cpsm = 0;
            bool display = false;              // or: read the displayed picture out (registers in words)
            const TexEntry* src = nullptr;     // texture decode: start from this older version and
            std::vector<int> rects;            // decode only these rectangles (u0 v0 u1 v1 ...)
        };
        int clutOps = 0;
        std::vector<Decode> decodes;
    };
    void applyDecode(const Batch::Decode& d, const uint32_t* from = nullptr) const;
    std::vector<Batch::Decode> decodes_;           // for the batch being queued
    std::vector<uint32_t> dispBuf_; uint32_t dispW_ = 0, dispH_ = 0; bool dispOk_ = false, dispPending_ = false;
    std::atomic<bool> dispReady_{false};
    int clutOpsCur_ = 0;                           // CLUT loads queued in the batch being built
    bool clutBusy() const { return clutOpsCur_ > 0 || flyClutOps_ > 0; }   // clut_ belongs to the render thread
    bool palStale_ = false; uint32_t palCpsm_ = 0; uint64_t palTexa_ = 0;   // pal_ not worked out yet (CLUT was busy)
    void readClut(uint64_t tex0, uint64_t texclut, const uint32_t* from = nullptr);
    // Up to kFly submitted batches, drawn in order by the render thread. Slots
    // [reclaimed_, submitted_) are in flight or done but not yet cleaned up here.
    static constexpr int kFly = 6;
    Batch fly_[kFly];
    uint64_t flyPixelsSlot_[kFly] = {};
    uint64_t submitted_ = 0, reclaimed_ = 0;
    int waiters_ = 0;                             // threads that wait for the render thread (rm_)
    std::atomic<uint64_t> flyDone_{0};
    uint64_t flyDirty_[8] = {};                   // pages drawn by batches in flight
    int flyClutOps_ = 0;
    bool flyAny() const { return reclaimed_ != submitted_; }
    void reclaim();                               // clean up batches the render thread finished
    bool async_ = false;
    bool quit_ = false;
    std::mutex rm_;
    std::condition_variable rcv_, rdone_;
    std::thread render_;
    void renderLoop();
    uint64_t renderBatch(const Batch& b);
    uint64_t renderJobs(const Batch& b, size_t from, size_t to);
    uint64_t renderRange(const Batch& b, size_t from, size_t to);   // no render-to-texture hazard inside
    size_t layoutHazard(const Batch& b, size_t from, size_t to) const;
    size_t vramTexHazard(const Batch& b, size_t from, size_t to, std::vector<uint16_t>* snap) const;
    std::vector<uint16_t> gpuSnap_;               // pages the next GPU run samples from a copy
    uint64_t renderRangeCpu(const Batch& b, size_t from, size_t to);
    std::unique_ptr<GpuRenderer> gpu_;
    bool useGpu_ = false;
    std::vector<GpuState> gpuStates_; std::vector<GpuPrim> gpuPrims_; std::vector<uint32_t> gpuTexels_; std::vector<const uint32_t*> gpuPalPtrs_;
    void gpuFinish(uint64_t seq = ~0ull) const;                          // wait for queued GPU runs
    bool gpuQueued_ = false;                         // GPU runs queued and not waited for
    struct Surf { uint32_t psm, bp, bw; int x0, y0, x1, y1; };   // a rectangle of VRAM
    // blocks: this one is an upload the GPU puts into VRAM (whole 256-byte blocks).
    struct RunSurfs { uint64_t seq; std::vector<Surf> drawn, read; std::vector<uint32_t> blocks; };
    // Uploads into VRAM the GPU is still using. Games change small palettes all the time, and
    // waiting for the GPU each time left it and the CPU taking turns. The GPU copies them in
    // itself, in order, while the CPU reads its own copy: shadow_ is laid out like VRAM and
    // holds the newest uploads still on their way.
    std::vector<uint32_t> shadow_;
    std::vector<uint32_t> blockList_; std::vector<uint64_t> blockSet_;
    static bool blocksOf(const Surf& s, std::vector<uint32_t>& out, bool whole);
    bool uploadOnGpu(const Batch::Decode& d, const Surf& to);
    bool shadowed(const Surf& s);                 // true: read s from shadow_ instead of waiting
    bool gpuShadow_ = !(std::getenv("PS2_GPU_SHADOW") && *std::getenv("PS2_GPU_SHADOW") == '0');   // for comparisons
public:
    uint64_t gpuUploads = 0, gpuShadowReads = 0;
private:
    std::deque<RunSurfs> gpuSurfs_;               // what each queued run draws into / samples
    static bool surfOverlap(const Surf& small, const Surf& big);
    uint64_t gpuWrSeq_[512] = {}, gpuRdSeq_[512] = {};   // newest queued run drawing into / sampling each page
    bool drawOnGpu(const Batch& b, size_t from, size_t to);
    uint64_t renderBatchGpu(const Batch& b);
    void submit();                                // hand the queue to the render thread
    void waitIdle(int reason = kSyncOther);       // wait for the batch in flight
public:
    void flush(int reason = kSyncOther);          // draw everything queued, and wait for it
    // Frame skip: while set, primitives are dropped (everything else still runs).
    bool skipDraw = false;
    uint64_t primAttempts = 0;                    // primitives seen (drawn or skipped) since the last vblank
    // Automatic frame skip, for games that draw into one buffer and then copy it into the
    // one on screen (Midnight Club 3). While `behind` is set, every second game frame isn't
    // drawn: the main scene, what is made from it, and the copy. The last picture stays up.
    // Mirrors, maps, damage and other textures a game renders are still drawn, as it may do
    // that only once.
    std::atomic<bool> behind{false};
    std::atomic<bool> calm{false};                // there is time to spare: the GPU gets its work in few big portions
    std::atomic<bool> gpuRaster{!(std::getenv("PS2_GPU_RASTER") && *std::getenv("PS2_GPU_RASTER") == '0')};   // the GPU's own rasterizer; any thread
    bool gpuRasterOn() const { return gpuRasterOn_; }
    uint64_t gpuRasterRuns() const { return gpu_ ? gpu_->rasterRuns() : 0; }
    uint64_t gpuStarts() const { return gpu_ ? gpu_->starts() : 0; }
    uint64_t gpuRasterPasses() const { return gpu_ ? gpu_->rasterPasses() : 0; }
private:
    int gpuRasterAsked_ = -1; bool gpuRasterOn_ = false;
public:
    uint64_t framesSkipped = 0, framesSeen = 0;
    void noteShown(const uint64_t* priv);         // at each vblank, in drawing order
private:
    bool autoSkipped();                           // is the current primitive part of a frame being skipped?
    uint32_t sameShown_ = 0;                       // vblanks since the buffer on screen last changed
    uint32_t shownFbp_ = ~0u, mainFbp_ = ~0u;     // buffer on screen; buffer the game copies into it
    bool copying_ = false, skipFrame_ = false, lastSkipped_ = false;
    int vblanksSinceCopy_ = 0;
    std::vector<uint32_t> fromMain_;              // buffers filled from the main one (and, from bit 16 on, how many frames ago)
    uint32_t texelFast(const DrawState& st, int u, int v) const;
    uint32_t sampleFast(const DrawState& st, float u, float v) const;
};

} // namespace ps2
