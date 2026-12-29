// VU1 microprograms translated into chains of specialised handlers.
//
// iOS can't run code generated at run time, so this is not a JIT: each instruction pair
// is decoded once into one or two small records ("ops"), each holding a pointer to a
// ready-compiled handler for exactly that kind of operation. The handlers jump straight
// from one to the next. Everything the interpreter in vu.cpp works out over and over -
// which flags are ever looked at, when Q and P land, which integer value a branch sees,
// whether the lower half reads what the upper half writes - is settled at translation.
//
// Translations are kept per microcode image (the 16 KB of micro memory), so games that
// swap programs in and out all the time translate each of them once.
//
// Anything unusual (a branch in a delay slot, sticky status flags) goes to the
// interpreter, which picks up from any block boundary.
#include "ps2core/vu.h"
#include "ps2core/ps2float.h"
#include "ps2core/flushzero.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <memory>
#include <unordered_map>
#include <vector>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <immintrin.h>
#endif

// This file is compiled twice: as it is for VU1, and by vu0_fast.cpp for VU0, whose handlers have its smaller data
// memory and its adder built in.
#ifndef VU_UNIT
#define VU_UNIT 1
#endif
#if VU_UNIT == 0
#define VuFast VuFast0
#define VuFastAccess VuFast0Access
#define fast_ fast0_
#define runFast runFast0
#define fStopPc fStopPc0
#define fHandOver fHandOver0
#endif

// Handlers pass the accumulator and two constants along in vector registers and end in a
// tail call. Clang guarantees that with musttail, GCC does it whenever it optimises. On
// Windows (other calling convention) and in debug builds a plain loop calls them instead.
#if defined(VU_NO_THREADS)
#define VU_THREADED 0
#elif defined(__clang__) && !defined(_WIN32)
#define VU_THREADED 1
#define VU_TAIL [[clang::musttail]]
#elif defined(__GNUC__) && defined(__OPTIMIZE__) && !defined(_WIN32)
#define VU_THREADED 1
#define VU_TAIL
#else
#define VU_THREADED 0
#endif
#define VU_INLINE __attribute__((always_inline)) static inline

namespace ps2 {

typedef uint32_t v4u __attribute__((vector_size(16)));
typedef int32_t v4i __attribute__((vector_size(16)));
typedef float v4f __attribute__((vector_size(16)));

struct VuFast {
    struct Op;
#if VU_THREADED
    using Fn = void (*)(const Op*, VU*, uint8_t*, uint64_t, v4f, v4i, v4u);
#else
    using Fn = const Op* (*)(const Op*, VU*, uint8_t*, uint64_t&, v4f&, v4i, v4u);
#endif
    // d/s/t/m are byte offsets from the VU object (registers, Q, I, field masks).
    struct Op {
        Fn fn;
        union {
            struct { uint16_t d, s, t, m; int32_t imm; uint32_t raw; };
            struct { const Op* a; const Op* b; };              // block ends: where to go next
        };
        uint32_t n, link;
    };

    // What is still in flight between two blocks. Blocks are translated per state, so
    // none of it has to be tracked while running.
    struct Shape {
        uint8_t q = 0, p = 0;                                  // cycles until Q / P land
        uint8_t clip = 0, mac = 0;                             // bit a-1: a CLIP / flag-setting op was issued a cycles ago (1..3)
        uint8_t viReg = 0;                                     // integer register whose previous value a branch would see (0: none)
        bool kick = false;                                     // an XGKICK was the last thing: it goes out after the first pair
        uint16_t late = 0;                                     // results under way that this code has to wait for (index into `lates`)
        uint64_t key(uint32_t pc) const {
            return pc | (uint64_t(q) << 16) | (uint64_t(p) << 24) | (uint64_t(clip) << 32) | (uint64_t(mac) << 36) | (uint64_t(viReg) << 40) | (uint64_t(late) << 44) | (uint64_t(kick) << 60);
        }
    };
    struct Link { uint32_t pc; Shape shape; };
    // Registers written `age` cycles before a block starts (1..3), only those it reads too soon.
    struct Late { uint8_t age; VuUses::Reg w; uint8_t vi; bool operator==(const Late& o) const { return age == o.age && w.reg == o.w.reg && w.mask == o.w.mask && vi == o.vi; } };
    std::vector<std::vector<Late>> lates{{}};
    uint16_t lateIndex(const std::vector<Late>& l) {
        for (size_t k = 0; k < lates.size(); ++k) if (lates[k] == l) return static_cast<uint16_t>(k);
        if (lates.size() > 0xFFF0) return 0;
        lates.push_back(l);
        return static_cast<uint16_t>(lates.size() - 1);
    }
    struct Image {
        std::vector<uint8_t> code;
        std::unordered_map<uint64_t, const Op*> blocks;
        std::deque<std::vector<Op>> store;
        std::deque<Link> links;
        bool usable = true;
        uint64_t lastUse = 0;
    };
    std::unordered_map<uint64_t, std::unique_ptr<Image>> images;
    Image* cur = nullptr;
    uint64_t useClock = 0;
    // Where the last run stopped: normally, or at a block for the interpreter.
    bool toSlow = false;
    Link slowAt;
    int64_t left = 0;

    void selectImage(VU& v);
    const Op* block(VU& v, uint32_t pc, const Shape& sh);
    const Op* translate(VU& v, uint32_t pc, const Shape& sh);
    void enter(VU& v, const Op* op);
};

// ---- offsets ----
#define VU_OFF(field) static_cast<uint16_t>(offsetof(VU, field))
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
#endif
struct VuFastAccess {                                          // the only code that touches VU's private parts
    static constexpr uint16_t q = offsetof(VU, q), i = offsetof(VU, i), p = offsetof(VU, p), r = offsetof(VU, r);
    static constexpr uint16_t vf = offsetof(VU, vf), vi = offsetof(VU, vi), tmp = offsetof(VU, fTmp_), sink = offsetof(VU, fSink_);
    static constexpr uint16_t qp = offsetof(VU, qPending_), pp = offsetof(VU, pPending_), mask = offsetof(VU, fMask_);
    static constexpr uint16_t flags = offsetof(VU, fFlags_), viOld = offsetof(VU, viBackupOld_);
    static uint64_t& clipHist(VU* c) { return c->fClip_; }
    static uint32_t& jump(VU* c) { return c->fJump_; }
    static VuFast& fast(VU* c) { return *c->fast_; }
    static uint32_t codeMask(VU* c) { return c->codeSize_ - 8; }
    static const uint8_t* code(const VU& c) { return c.code_; }
    static uint32_t codeSize(const VU& c) { return c.codeSize_; }
    static uint8_t* data(VU& c) { return c.data_; }
    static void lowerSlow(VU* c, uint32_t op) { c->lowerSlow(op); }
    static float& qPending(VU* c) { return c->qPending_; }
    static float& pPending(VU* c) { return c->pPending_; }
};
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
using X = VuFastAccess;
using Op = VuFast::Op;

namespace {

// ---- small helpers ----
VU_INLINE uint8_t* at(VU* c, uint32_t off) { return reinterpret_cast<uint8_t*>(c) + off; }
VU_INLINE v4f ldv(const void* p) { v4f v; std::memcpy(&v, p, 16); return v; }
VU_INLINE void stv(void* p, v4f v) { std::memcpy(p, &v, 16); }
VU_INLINE v4f splatAt(const void* p) {
#if defined(__ARM_NEON)
    return vld1q_dup_f32(static_cast<const float*>(p));
#else
    float f; std::memcpy(&f, p, 4); return v4f{f, f, f, f};
#endif
}
VU_INLINE uint32_t rd32(const void* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
VU_INLINE void wr32(void* p, uint32_t v) { std::memcpy(p, &v, 4); }
VU_INLINE float rdf(const void* p) { float v; std::memcpy(&v, p, 4); return v; }
VU_INLINE uint16_t& viAt(VU* c, uint32_t off) { return *reinterpret_cast<uint16_t*>(at(c, off)); }
// Exponent 255 is an ordinary huge number on the PS2; here it is held at +-FLT_MAX.
// (Denormals are flushed to zero by the CPU mode set while microcode runs.)
VU_INLINE v4f huge(v4f v, v4i kp, v4u kn) {
#if defined(__ARM_NEON)
    return vreinterpretq_f32_u32(vminq_u32(vreinterpretq_u32_s32(vminq_s32(vreinterpretq_s32_f32(v), (int32x4_t)kp)), (uint32x4_t)kn));
#elif defined(__SSE4_1__)
    return (v4f)_mm_min_epu32(_mm_min_epi32((__m128i)v, (__m128i)kp), (__m128i)kn);
#else
    v4i a = (v4i)v; v4i m = a > kp; a = (a & ~m) | (kp & m);
    v4u b = (v4u)a; v4u n = (v4u)(b > kn); b = (b & ~n) | (kn & n);
    return (v4f)b;
#endif
}
VU_INLINE float huge1(float f) {
    uint32_t u; std::memcpy(&u, &f, 4);
    if ((u & 0x7F800000u) == 0x7F800000u) u = (u & 0x80000000u) | 0x7F7FFFFFu;
    else if (!(u & 0x7F800000u)) u &= 0x80000000u;
    std::memcpy(&f, &u, 4);
    return f;
}
VU_INLINE v4f sel(v4u m, v4f a, v4f b) {                       // m ? a : b
#if defined(__ARM_NEON)
    return vbslq_f32((uint32x4_t)m, a, b);
#else
    return (v4f)(((v4u)a & m) | ((v4u)b & ~m));
#endif
}
VU_INLINE v4f maxMin(v4f a, v4f b, bool wantMax) {             // sign-magnitude compare of the raw bits
    const v4i ia = (v4i)a, ib = (v4i)b;
    const v4i sa = ia >> 31, sb = ib >> 31;
    const v4i ka = (ia ^ (v4i)((v4u)sa & 0x7FFFFFFFu)) - sa, kb = (ib ^ (v4i)((v4u)sb & 0x7FFFFFFFu)) - sb;
    return wantMax ? sel((v4u)(ka >= kb), a, b) : sel((v4u)(ka <= kb), a, b);
}
VU_INLINE uint8_t* qwAt(VU* c, uint8_t* data, const Op* op) {  // data memory at vi[s] * 16 + imm (bytes)
    return data + (((static_cast<uint32_t>(viAt(c, op->s)) << 4) + static_cast<uint32_t>(op->imm)) & (VU_UNIT ? 0x3FF0u : 0xFF0u));
}
VU_INLINE uint32_t orLanes(v4u v) {
#if defined(__ARM_NEON)
    return vaddvq_u32((uint32x4_t)v);                          // the callers' lanes never share a bit
#else
    return v[0] | v[1] | v[2] | v[3];
#endif
}

#define BODY VU_INLINE void run([[maybe_unused]] const Op* op, [[maybe_unused]] VU* c, [[maybe_unused]] uint8_t* data, \
                                [[maybe_unused]] uint64_t& cond, [[maybe_unused]] v4f& acc, [[maybe_unused]] v4i kp, [[maybe_unused]] v4u kn)

// ---- upper half ----
enum { kAdd, kSub, kMul, kMadd, kMsub, kMax, kMin };
// Splat: the second operand is one field (or Q / I) copied to all lanes. Acc: result goes
// to ACC. Full: all four fields. Raw: an operand may hold exponent 255.
#if VU_UNIT == 0
// The adder keeps one bit below the larger number's last (fpu::add, four at a time). The lost bits matter: tri-Ace's
// games decode their data with them.
VU_INLINE v4f addExact(v4f a, v4f b) {
    const v4u ea = ((v4u)a >> 23) & 255u, eb = ((v4u)b >> 23) & 255u;
    const v4u larger = (v4u)((v4i)ea > (v4i)eb);               // a is: b loses bits, else a (none if they are alike)
    // How many bits go: as many as the exponents are apart, less one; all of them from 24 on.
#if defined(__ARM_NEON)
    v4i n = (v4i)vqsubq_u32(vabdq_u32((uint32x4_t)ea, (uint32x4_t)eb), vdupq_n_u32(1));
#else
    const v4i d = (v4i)(ea - eb), sign = d >> 31;
    v4i n = ((d ^ sign) - sign) - 1;
    n &= ~(n >> 31);
#endif
    n = (n | (n > 23)) & 31;
    const v4u keep = (v4u)v4i{-1, -1, -1, -1} << (v4u)n;
    return (v4f)((v4u)a & (keep | larger)) + (v4f)((v4u)b & (keep | ~larger));
}
#endif
template <int Kind, bool Splat, bool Acc, bool Full, bool Raw> struct Fmac {
    BODY {
        v4f s = ldv(at(c, op->s)), t = Splat ? splatAt(at(c, op->t)) : ldv(at(c, op->t));
        v4f v;
        if (Kind >= kMax) v = maxMin(s, t, Kind == kMax);
        else {
            if (Raw) { s = huge(s, kp, kn); t = huge(t, kp, kn); }
#if VU_UNIT == 0
            if (Kind == kMul) v = s * t;
            else if (Kind == kAdd) v = addExact(s, t);
            else if (Kind == kSub) v = addExact(s, -t);
            else {
                const v4f a = huge(acc, kp, kn);
                v4f p = s * t;
                if (Kind == kMsub) p = -p;
                v = addExact(a, p);
                if (__builtin_expect(orLanes((v4u)(((v4u)p & 0x7FFFFFFFu) >= 0x7F7FFFFFu)) != 0, 0))      // a product that is too big: one by one
                    for (int k = 0; k < 4; ++k) v[k] = fpu::held(fpu::madd(fpu::asBits(a[k]), fpu::asBits(s[k]), fpu::asBits(t[k]), Kind == kMsub ? fpu::kSign : 0));
            }
#else
            if (Kind == kAdd) v = s + t;
            else if (Kind == kSub) v = s - t;
            else if (Kind == kMul) v = s * t;
            else if (Kind == kMadd) v = acc + s * t;
            else v = acc - s * t;
#endif
            v = huge(v, kp, kn);
        }
        if (Acc) acc = Full ? v : sel((v4u)ldv(at(c, op->m)), v, acc);
        else stv(at(c, op->d), Full ? v : sel((v4u)ldv(at(c, op->m)), v, ldv(at(c, op->d))));
    }
};
template <int Shift, bool Full> struct Itof {
    BODY {
        static constexpr float sc[4] = {1.0f, 1.0f / 16, 1.0f / 4096, 1.0f / 32768};
        const v4f v = __builtin_convertvector((v4i)ldv(at(c, op->s)), v4f) * sc[Shift];
        stv(at(c, op->d), Full ? v : sel((v4u)ldv(at(c, op->m)), v, ldv(at(c, op->d))));
    }
};
template <int Shift, bool Full> struct Ftoi {
    BODY {
        static constexpr float sc[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
        const v4f s = huge(ldv(at(c, op->s)), kp, kn) * sc[Shift];
#if defined(__ARM_NEON)
        const v4f v = vreinterpretq_f32_s32(vcvtq_s32_f32(s));                       // saturates
#elif defined(__SSE2__)
        v4i i = (v4i)_mm_cvttps_epi32((__m128)s);                                    // 0x80000000 when out of range
        const v4f v = (v4f)(i ^ (v4i)(s >= 2147483648.0f));
#endif
        stv(at(c, op->d), Full ? v : sel((v4u)ldv(at(c, op->m)), v, ldv(at(c, op->d))));
    }
};
struct Abs { BODY { stv(at(c, op->d), sel((v4u)ldv(at(c, op->m)), (v4f)((v4u)ldv(at(c, op->s)) & 0x7FFFFFFFu), ldv(at(c, op->d)))); } };
struct Clip {
    BODY {
        v4f s = ldv(at(c, op->s));
        float w = std::fabs(rdf(at(c, op->t)));
        // (exponent 255 would compare as "not a number")
        if (__builtin_expect(orLanes((v4u)(((v4u)s & 0x7F800000u) == 0x7F800000u)) != 0, 0)) for (int k = 0; k < 4; ++k) s[k] = huge1(s[k]);
        w = huge1(w);
        const v4f hi = {w, w, w, w}, lo = -hi;
        const v4u bh = {1, 4, 16, 0}, bl = {2, 8, 32, 0};
        const uint32_t f = orLanes(((v4u)(s > hi) & bh) | ((v4u)(s < lo) & bl));
        X::clipHist(c) = (X::clipHist(c) << 6) | f;
    }
};
template <bool Sub> struct Opm {                               // OPMULA / OPMSUB
    BODY {
        const v4f s = huge(ldv(at(c, op->s)), kp, kn), t = huge(ldv(at(c, op->t)), kp, kn);
        const v4f a = {s[1], s[2], s[0], 0}, b = {t[2], t[0], t[1], 0};
        if (Sub) stv(at(c, op->d), sel((v4u)ldv(at(c, op->m)), huge(acc - a * b, kp, kn), ldv(at(c, op->d))));
        else acc = sel((v4u)ldv(at(c, op->m)), huge(a * b, kp, kn), acc);
    }
};
// Keeps an FMAC result (its written fields) for a later flag read.
template <bool Acc> struct SaveFlags {
    BODY { stv(at(c, op->d), Acc ? acc : ldv(at(c, op->s))); wr32(at(c, op->d) + 16, op->raw); }
};
struct CopyFlags { BODY { std::memcpy(at(c, op->d), at(c, op->s), 32); } };
struct CopyVec { BODY { stv(at(c, op->d), ldv(at(c, op->s))); } };

// ---- lower half ----
template <bool Full> struct Lq { BODY {
    const v4f v = ldv(qwAt(c, data, op));
    stv(at(c, op->d), Full ? v : sel((v4u)ldv(at(c, op->m)), v, ldv(at(c, op->d)))); } };
template <bool Full> struct Sq { BODY {
    uint8_t* p = qwAt(c, data, op);
    const v4f v = ldv(at(c, op->t));
    stv(p, Full ? v : sel((v4u)ldv(at(c, op->m)), v, ldv(p))); } };
template <bool Full> struct Lqi { BODY { Lq<Full>::run(op, c, data, cond, acc, kp, kn); ++viAt(c, op->s); } };
template <bool Full> struct Sqi { BODY { Sq<Full>::run(op, c, data, cond, acc, kp, kn); ++viAt(c, op->s); } };
template <bool Full> struct Lqd { BODY { --viAt(c, op->s); Lq<Full>::run(op, c, data, cond, acc, kp, kn); } };
template <bool Full> struct Sqd { BODY { --viAt(c, op->s); Sq<Full>::run(op, c, data, cond, acc, kp, kn); } };
struct AddImm { BODY { viAt(c, op->d) = static_cast<uint16_t>(viAt(c, op->s) + op->imm); } };
struct SetImm { BODY { viAt(c, op->d) = static_cast<uint16_t>(op->imm); } };
struct Iadd { BODY { viAt(c, op->d) = static_cast<uint16_t>(viAt(c, op->s) + viAt(c, op->t)); } };
struct Isub { BODY { viAt(c, op->d) = static_cast<uint16_t>(viAt(c, op->s) - viAt(c, op->t)); } };
struct Iand { BODY { viAt(c, op->d) = viAt(c, op->s) & viAt(c, op->t); } };
struct Ior { BODY { viAt(c, op->d) = viAt(c, op->s) | viAt(c, op->t); } };
struct Ilw { BODY { viAt(c, op->d) = static_cast<uint16_t>(rd32(qwAt(c, data, op) + op->raw)); } };
struct Isw { BODY { wr32(qwAt(c, data, op) + op->raw, viAt(c, op->t)); } };                   // one field
struct IswN { BODY { uint8_t* p = qwAt(c, data, op); const uint32_t v = viAt(c, op->t);
                     stv(p, sel((v4u)ldv(at(c, op->m)), (v4f)v4u{v, v, v, v}, ldv(p))); } };
template <bool Full> struct Move { BODY {
    const v4f v = ldv(at(c, op->s));
    stv(at(c, op->d), Full ? v : sel((v4u)ldv(at(c, op->m)), v, ldv(at(c, op->d)))); } };
struct Mr32 { BODY {
#if defined(__ARM_NEON)
    const float32x4_t s = ldv(at(c, op->s)); const v4f v = vextq_f32(s, s, 1);
#else
    const v4f s = ldv(at(c, op->s)); const v4f v = {s[1], s[2], s[3], s[0]};
#endif
    stv(at(c, op->d), sel((v4u)ldv(at(c, op->m)), v, ldv(at(c, op->d)))); } };
struct Splat { BODY { stv(at(c, op->d), sel((v4u)ldv(at(c, op->m)), splatAt(at(c, op->s)), ldv(at(c, op->d)))); } };   // MFP, RGET
struct Mtir { BODY { viAt(c, op->d) = static_cast<uint16_t>(rd32(at(c, op->s))); } };
struct Mfir { BODY { const int32_t v = static_cast<int16_t>(viAt(c, op->s));
                     stv(at(c, op->d), sel((v4u)ldv(at(c, op->m)), (v4f)v4i{v, v, v, v}, ldv(at(c, op->d)))); } };
struct Loi { BODY { wr32(at(c, X::i), op->raw); } };
// The divider writes `d`: Q itself when nothing looks at the old Q meanwhile, else the
// pending value that Land copies when it is due.
VU_INLINE void putQ(const Op* op, VU* c, float v) { std::memcpy(at(c, op->d), &v, 4); }
struct Div { BODY { putQ(op, c, fpu::vuDiv(rdf(at(c, op->s)), rdf(at(c, op->t)), c->status)); } };
struct Sqrt { BODY { putQ(op, c, fpu::vuRoot(rdf(at(c, op->t)), c->status)); } };
struct Rsqrt { BODY { putQ(op, c, fpu::vuDivRoot(rdf(at(c, op->s)), rdf(at(c, op->t)), c->status)); } };
struct Land { BODY { wr32(at(c, op->d), rd32(at(c, op->s))); } };                               // Q / P arrive
struct SaveVi { BODY { viAt(c, X::viOld) = viAt(c, op->s); } };
struct Slow { BODY { X::lowerSlow(c, op->raw); } };                                             // rare ops, as in the interpreter
struct Top { BODY { viAt(c, op->d) = static_cast<uint16_t>(c->readTop ? c->readTop() : 0); } };
struct Itop { BODY { viAt(c, op->d) = static_cast<uint16_t>(c->readItop ? c->readItop() : 0); } };

// Flag reads. op->t: the saved result; op->imm: how far the clip history is ahead.
VU_INLINE uint32_t macBits(const uint8_t* f) {
    const v4u u = (v4u)ldv(f), ab = u & 0x7FFFFFFFu;
    const v4u w = {8, 4, 2, 1};
    const v4u bits = ((v4u)(ab == 0u) & w) | (((v4u)((v4i)u >> 31)) & (w << 4)) | ((v4u)(ab == 0x7F7FFFFFu) & (w << 12));
    const uint32_t m = rd32(f + 16);
    return orLanes(bits) & (m | (m << 4) | (m << 12));
}
VU_INLINE uint32_t statusOf(VU* c, uint32_t mac) {
    return (c->status & 0xFF0) | ((mac & 0x000F) ? 1 : 0) | ((mac & 0x00F0) ? 2 : 0) | ((mac & 0x0F00) ? 4 : 0) | ((mac & 0xF000) ? 8 : 0);
}
struct Fsand { BODY { viAt(c, op->d) = static_cast<uint16_t>(statusOf(c, macBits(at(c, op->t))) & op->raw); } };
struct Fsset { BODY { c->status = (c->status & 0x3F) | op->raw; } };
struct Fmand { BODY { viAt(c, op->d) = static_cast<uint16_t>(macBits(at(c, op->t)) & viAt(c, op->s)); } };
struct Fmeq { BODY { viAt(c, op->d) = (macBits(at(c, op->t)) & 0xFFFF) == viAt(c, op->s); } };
struct Fmor { BODY { viAt(c, op->d) = static_cast<uint16_t>(macBits(at(c, op->t)) | viAt(c, op->s)); } };
VU_INLINE uint32_t clipNow(const Op* op, VU* c) { return static_cast<uint32_t>(X::clipHist(c) >> op->imm) & 0xFFFFFFu; }
struct Fcget { BODY { viAt(c, op->d) = clipNow(op, c) & 0xFFF; } };
struct Fcand { BODY { viAt(c, op->d) = (clipNow(op, c) & op->raw) != 0; } };
struct Fceq { BODY { viAt(c, op->d) = clipNow(op, c) == op->raw; } };
struct Fcor { BODY { viAt(c, op->d) = (clipNow(op, c) | op->raw) == 0xFFFFFFu; } };
struct Fcset { BODY { X::clipHist(c) = op->raw; } };

// Branches: the condition is worked out here and used at the end of the block (after the
// delay slot).
struct TestEq { BODY { cond = viAt(c, op->s) == viAt(c, op->t); } };
struct TestNe { BODY { cond = viAt(c, op->s) != viAt(c, op->t); } };
struct TestLt { BODY { cond = static_cast<int16_t>(viAt(c, op->s)) < 0; } };
struct TestGt { BODY { cond = static_cast<int16_t>(viAt(c, op->s)) > 0; } };
struct TestLe { BODY { cond = static_cast<int16_t>(viAt(c, op->s)) <= 0; } };
struct TestGe { BODY { cond = static_cast<int16_t>(viAt(c, op->s)) >= 0; } };
struct JumpReg { BODY { X::jump(c) = (static_cast<uint32_t>(viAt(c, op->s)) * 8) & X::codeMask(c); } };

// ---- dispatch ----
#if VU_THREADED
#define HANDLER(name) void name(const Op* op, VU* c, [[maybe_unused]] uint8_t* data, [[maybe_unused]] uint64_t cond, v4f acc, \
                                [[maybe_unused]] v4i kp, [[maybe_unused]] v4u kn)
#define GO(next) { const Op* go_ = (next); VU_TAIL return go_->fn(go_, c, data, cond, acc, kp, kn); }
#define STOP { stv(c->acc, acc); return; }
#else
#define HANDLER(name) const Op* name(const Op* op, VU* c, [[maybe_unused]] uint8_t* data, [[maybe_unused]] uint64_t& cond, v4f& acc, \
                                     [[maybe_unused]] v4i kp, [[maybe_unused]] v4u kn)
#define GO(next) { return (next); }
#define STOP { stv(c->acc, acc); return nullptr; }
#endif
template <class A> HANDLER(h1) { A::run(op, c, data, cond, acc, kp, kn); GO(op + 1) }
template <class A, class B> HANDLER(h2) { A::run(op, c, data, cond, acc, kp, kn); B::run(op + 1, c, data, cond, acc, kp, kn); GO(op + 2) }

__attribute__((noinline)) const Op* resolve(VU* c, const Op* op, bool second) {
    VuFast& f = X::fast(c);
    const VuFast::Link l = f.cur->links[op->link + (second ? 1 : 0)];
    const Op* t = f.block(*c, l.pc, l.shape);
    (second ? const_cast<Op*>(op)->b : const_cast<Op*>(op)->a) = t;
    return t;
}
__attribute__((noinline)) const Op* resolveJump(VU* c, const Op* op) {
    VuFast& f = X::fast(c);
    const Op* t = f.block(*c, X::jump(c), f.cur->links[op->link].shape);
    return t;
}
#if VU_THREADED
#define GIVE_TO(handler) { VU_TAIL return handler(op, c, data, cond, acc, kp, kn); }
#else
#define GIVE_TO(handler) { return handler(op, c, data, cond, acc, kp, kn); }
#endif
// Rare cases in handlers of their own, so the usual ones need no stack frame.
__attribute__((noinline)) HANDLER(hLinkA) { GO(resolve(c, op, false)) }
__attribute__((noinline)) HANDLER(hLinkB) { GO(resolve(c, op, true)) }
__attribute__((noinline)) HANDLER(hLimit) {
    VuFast& f = X::fast(c);
    f.slowAt = f.cur->links[op->link + (cond ? 1 : 0)];        // (VU0 goes on from there)
    c->fStopPc(op->link + (cond ? 1 : 0));
    STOP
}
HANDLER(hGoto) {
    if (__builtin_expect((X::fast(c).left -= op->n) <= 0, 0)) { cond = 0; GIVE_TO(hLimit) }
    const Op* t = op->a;
    if (__builtin_expect(!t, 0)) GIVE_TO(hLinkA)
    GO(t)
}
HANDLER(hCond) {
    if (__builtin_expect((X::fast(c).left -= op->n) <= 0, 0)) GIVE_TO(hLimit)
    if (cond) {
        const Op* t = op->b;
        if (__builtin_expect(!t, 0)) GIVE_TO(hLinkB)
        GO(t)
    }
    const Op* t = op->a;
    if (__builtin_expect(!t, 0)) GIVE_TO(hLinkA)
    GO(t)
}
HANDLER(hJump) {
    X::fast(c).left -= op->n;
    if (__builtin_expect(X::fast(c).left <= 0, 0)) {
        VuFast& f = X::fast(c);
        f.slowAt = f.cur->links[op->link]; f.slowAt.pc = X::jump(c);
        c->fStopPc(~0u);
        STOP
    }
    const Op* t = resolveJump(c, op);
    GO(t)
}
HANDLER(hEnd) { X::fast(c).left -= op->n; c->fEndPc(op->raw); STOP }
HANDLER(hSlowExit) { VuFast& f = X::fast(c); f.toSlow = true; f.slowAt = f.cur->links[op->link]; STOP }
HANDLER(hHoldKick) { c->holdKick(static_cast<uint32_t>(viAt(c, op->s)) * 16); GO(op + 1) }
HANDLER(hSendKick) { c->sendKick(); GO(op + 1) }


// ---- handler tables ----
using Fn = VuFast::Fn;
template <size_t I> constexpr Fn fmacAt() { return h1<Fmac<static_cast<int>(I >> 4), ((I >> 3) & 1) != 0, ((I >> 2) & 1) != 0, ((I >> 1) & 1) != 0, (I & 1) != 0>>; }
template <size_t... I> Fn fmacPick(size_t k, std::index_sequence<I...>) { static const Fn t[] = {fmacAt<I>()...}; return t[k]; }
Fn fmacFn(int kind, bool splat, bool acc, bool full, bool raw) {
    if (kind >= kMax) raw = false;
    return fmacPick(static_cast<size_t>(kind) << 4 | size_t(splat) << 3 | size_t(acc) << 2 | size_t(full) << 1 | size_t(raw), std::make_index_sequence<7 * 16>{});
}
template <template <int, bool> class T> Fn cvtFn(int shift, bool full) {
    static const Fn t[] = {h1<T<0, false>>, h1<T<0, true>>, h1<T<1, false>>, h1<T<1, true>>, h1<T<2, false>>, h1<T<2, true>>, h1<T<3, false>>, h1<T<3, true>>};
    return t[shift * 2 + (full ? 1 : 0)];
}
template <template <bool> class T> Fn maskFn(uint32_t m) { return m == 15 ? h1<T<true>> : h1<T<false>>; }

// Frequent neighbours share one handler, which saves the jump between them.
struct FnPair { Fn a, b; bool operator==(const FnPair& o) const { return a == o.a && b == o.b; } };
struct FnHash { size_t operator()(const FnPair& p) const { return reinterpret_cast<size_t>(p.a) * 31 + reinterpret_cast<size_t>(p.b); } };
using FuseMap = std::unordered_map<FnPair, Fn, FnHash>;
template <class A, class B> void fuse(FuseMap& m) { m[{h1<A>, h1<B>}] = h2<A, B>; }
const FuseMap& fusions() {
    static const FuseMap map = [] {
        FuseMap m;
        return m;
    }();
    return map;
}

// ---- decoding for the translator ----
enum UpperType : uint8_t { uNop, uFmac, uItof, uFtoi, uAbs, uClip, uOpmula, uOpmsub };
struct Dec {
    uint32_t hi = 0, lo = 0;
    UpperType u = uNop;
    uint8_t kind = 0, shift = 0, um = 0;                       // um: written fields
    bool splat = false, uAcc = false, flags = false, readsQ = false, tIsReg = false, tClean = false;
    int us = 0, ut = 0, ubc = 0, uDst = -1;
    uint16_t tFixed = 0;                                       // Q / I
    bool loi = false, ebit = false, unusual = false;
    int lDst = -1, lr1 = -1, lr2 = -1;                         // vector registers of the lower half
    int viWrite = 0;                                           // integer register written with a delayed view for branches
    enum { none, jump, cond, reg } branch = none;
    bool readsMac = false, readsClip = false, setsClip = false, waitQ = false, waitP = false;
    int divWait = 0, efuWait = 0;
    VuUses uses;
};

Dec decode(const VU& v, uint32_t pc) {
    Dec d;
    const uint8_t* code = X::code(v);
    d.lo = rd32(code + pc); d.hi = rd32(code + pc + 4);
    const uint32_t hi = d.hi, lo = d.lo;
    d.uses = vuUses(hi, lo);
    d.ebit = (hi >> 30) & 1;
    // Upper half
    d.um = (hi >> 21) & 15;
    const int ft = (hi >> 16) & 31, fs = (hi >> 11) & 31, fd = (hi >> 6) & 31;
    d.us = fs; d.ut = ft;
    uint32_t f = hi & 0x3F;
    const bool special = f >= 0x3C;
    if (special) f = (hi & 3) | ((hi >> 4) & 0x7C);
    auto fmac = [&](int kind, char opnd, int bc) {
        d.u = uFmac; d.kind = static_cast<uint8_t>(kind); d.flags = kind < kMax;
        d.uAcc = special; d.uDst = special ? -1 : fd;
        d.splat = opnd != 'v'; d.ubc = bc; d.tIsReg = opnd == 'v' || opnd == 'b';
        d.readsQ = opnd == 'q'; d.tClean = !d.tIsReg;
        d.tFixed = opnd == 'q' ? X::q : X::i;
    };
    static const int byRow[8] = {kAdd, kSub, kMadd, kMsub, kMax, kMin, kMul, -1};
    if (special && f >= 0x10 && f <= 0x17) { d.u = f < 0x14 ? uItof : uFtoi; d.shift = f & 3; d.uDst = ft; }
    else if (special && f == 0x1D) { d.u = uAbs; d.uDst = ft; }
    else if (special && f == 0x1F) d.u = uClip;
    else if (f == 0x2E) { d.u = special ? uOpmula : uOpmsub; d.um &= 0xE; d.flags = true; d.uAcc = special; d.uDst = special ? -1 : fd; d.tIsReg = true; }
    else if (f < 0x1C) fmac(byRow[f >> 2], 'b', f & 3);
    else switch (f) {
        case 0x1C: fmac(kMul, 'q', 0); break;
        case 0x1D: fmac(kMax, 'i', 0); break;
        case 0x1E: fmac(kMul, 'i', 0); break;
        case 0x1F: fmac(kMin, 'i', 0); break;
        case 0x20: fmac(kAdd, 'q', 0); break;
        case 0x21: fmac(kMadd, 'q', 0); break;
        case 0x22: fmac(kAdd, 'i', 0); break;
        case 0x23: fmac(kMadd, 'i', 0); break;
        case 0x24: fmac(kSub, 'q', 0); break;
        case 0x25: fmac(kMsub, 'q', 0); break;
        case 0x26: fmac(kSub, 'i', 0); break;
        case 0x27: fmac(kMsub, 'i', 0); break;
        case 0x28: fmac(kAdd, 'v', 0); break;
        case 0x29: fmac(kMadd, 'v', 0); break;
        case 0x2A: fmac(kMul, 'v', 0); break;
        case 0x2B:
            if (!special) fmac(kMax, 'v', 0);
            break;
        case 0x2C: fmac(kSub, 'v', 0); break;
        case 0x2D: fmac(kMsub, 'v', 0); break;
        case 0x2F:
            if (!special) fmac(kMin, 'v', 0);
            break;
        default: break;
    }
    // Lower half
    if (hi & 0x80000000u) { d.loi = true; return d; }
    if (lo == 0x8000033Cu) return d;
    const int it = (lo >> 16) & 31, is = (lo >> 11) & 31, id = (lo >> 6) & 31;
    const uint32_t op7 = lo >> 25;
    auto wr = [&](int r) { d.lDst = r ? r : -1; };
    if (op7 == 0x40) {
        const uint32_t fn = lo & 0x3F;
        if (fn < 0x3C) {
            if (fn == 0x30 || fn == 0x31 || fn == 0x34 || fn == 0x35) d.viWrite = id & 15;
            else if (fn == 0x32) d.viWrite = it & 15;
            return d;
        }
        const uint32_t f2 = (lo & 3) | ((lo >> 4) & 0x7C);
        switch (f2) {
        case 0x30: case 0x31: wr(it); d.lr1 = is; break;
        case 0x34: case 0x36: wr(it); d.viWrite = is & 15; break;
        case 0x35: case 0x37: d.lr1 = is; d.viWrite = it & 15; break;
        case 0x38: d.lr1 = is; d.lr2 = it; d.divWait = 7; break;
        case 0x39: d.lr1 = it; d.divWait = 7; break;
        case 0x3A: d.lr1 = is; d.lr2 = it; d.divWait = 13; break;
        case 0x3B: d.waitQ = true; break;
        case 0x3C: d.lr1 = is; d.viWrite = it & 15; break;
        case 0x3D: case 0x40: case 0x41: case 0x64: wr(it); break;
        case 0x42: case 0x43: d.lr1 = is; break;
        case 0x70: d.efuWait = 11; d.lr1 = is; break;
        case 0x71: case 0x72: case 0x79: d.efuWait = 18; d.lr1 = is; break;
        case 0x73: d.efuWait = 24; d.lr1 = is; break;
        case 0x74: case 0x75: case 0x7D: d.efuWait = 54; d.lr1 = is; break;
        case 0x76: case 0x78: case 0x7A: d.efuWait = 12; d.lr1 = is; break;
        case 0x7B: d.waitP = true; break;
        case 0x7C: d.efuWait = 29; d.lr1 = is; break;
        case 0x7E: d.efuWait = 44; d.lr1 = is; break;
        default: break;
        }
        return d;
    }
    const uint32_t imm12 = ((lo >> 10) & 0x800) | (lo & 0x7FF);
    switch (op7) {
    case 0x00: wr(it); break;
    case 0x01: d.lr1 = is; break;
    case 0x08: case 0x09: d.viWrite = it & 15; break;
    case 0x10: case 0x12: case 0x13: case 0x1C: d.readsClip = true; break;
    case 0x11: d.setsClip = true; break;
    case 0x16: d.readsMac = true; if (imm12 & 0xFC0) d.unusual = true; break;
    case 0x14: case 0x17: d.readsMac = true; d.unusual = true; break;        // look at the sticky bits
    case 0x18: case 0x1A: case 0x1B: d.readsMac = true; break;
    case 0x20: case 0x21: d.branch = Dec::jump; break;
    case 0x24: case 0x25: d.branch = Dec::reg; break;
    case 0x28: case 0x29: case 0x2C: case 0x2D: case 0x2E: case 0x2F: d.branch = Dec::cond; break;
    default: break;
    }
    return d;
}
uint32_t branchTarget(const VU& v, const Dec& d, uint32_t pc) {
    const int32_t off = static_cast<int32_t>(d.lo << 21) >> 21;
    return static_cast<uint32_t>(static_cast<int32_t>(pc) + 8 + off * 8) & (X::codeSize(v) - 8);
}
uint32_t nextPc(const VU& v, uint32_t pc, uint32_t pairs = 1) { return (pc + pairs * 8) & (X::codeSize(v) - 8); }

// Can code reached from `pc` read a MAC/status result issued before it? A flag-setting op
// hides older results once its own has landed, 4 cycles later.
bool macLive(const VU& v, uint32_t pc, int sinceNew, int depth) {
    int delay = -1; Dec br; uint32_t brPc = 0;
    for (int t = 0; t < 48; ++t) {
        if (sinceNew >= 4) return false;
        const Dec d = decode(v, pc);
        if (d.readsMac || d.unusual) return true;
        if (d.ebit) return true;
        if (sinceNew >= 0) ++sinceNew;
        else if (d.flags) sinceNew = 1;
        if (d.branch != Dec::none) {
            if (delay >= 0 || d.branch == Dec::reg) return true;
            delay = 1; br = d; brPc = pc;
        } else if (delay == 1) {
            if (depth <= 0) return true;
            if (macLive(v, branchTarget(v, br, brPc), sinceNew, depth - 1)) return true;
            if (br.branch == Dec::jump) return false;
            return macLive(v, nextPc(v, pc), sinceNew, depth - 1);
        }
        pc = nextPc(v, pc);
    }
    return true;
}
// Would the first instruction at `pc` care about the previous value of integer register r?
bool viOldLive(const VU& v, uint32_t pc, int r) {
    const Dec d = decode(v, pc);
    return d.viWrite == r || (d.branch == Dec::cond && !d.loi && (((d.lo >> 16) & 15) == static_cast<uint32_t>(r) || ((d.lo >> 11) & 15) == static_cast<uint32_t>(r)));
}

constexpr int kMaxPairs = 64;
uint16_t vfOff(int r) { return static_cast<uint16_t>(X::vf + r * 16); }
uint16_t viOff(int r) { return static_cast<uint16_t>(X::vi + (r & 15) * 2); }
uint16_t flagOff(int slot) { return static_cast<uint16_t>(X::flags + slot * 32); }
uint16_t maskOff(uint32_t m) { return static_cast<uint16_t>(X::mask + (m & 15) * 16); }
int firstField(uint32_t m) { return m & 8 ? 0 : m & 4 ? 1 : m & 2 ? 2 : 3; }
bool oneField(uint32_t m) { return m && !(m & (m - 1)); }

} // namespace

const Op* VuFast::translate(VU& v, uint32_t start, const Shape& sh) {
    std::vector<Op> out;
    auto finish = [&]() -> const Op* {
        // Join frequent neighbours, then settle the ops at their final address.
        const FuseMap& fm = fusions();
        for (size_t k = 0; k + 1 < out.size(); ++k) {
            const auto it = fm.find({out[k].fn, out[k + 1].fn});
            if (it != fm.end()) { out[k].fn = it->second; ++k; }
        }
        cur->store.push_back(std::move(out));
        return cur->store.back().data();
    };
    auto add = [&](Fn fn, uint16_t d = 0, uint16_t s = 0, uint16_t t = 0, uint16_t m = 0, int32_t imm = 0, uint32_t raw = 0) {
        Op o{}; o.fn = fn; o.d = d; o.s = s; o.t = t; o.m = m; o.imm = imm; o.raw = raw; out.push_back(o);
    };
    auto addLink = [&](uint32_t pc, const Shape& s) { cur->links.push_back({pc, s}); return static_cast<uint32_t>(cur->links.size() - 1); };
    auto slow = [&]() { out.clear(); add(hSlowExit); out.back().link = addLink(start, sh); return finish(); };

    // ---- the pairs of this block ----
    std::vector<Dec> p;
    std::vector<uint32_t> pcs;
    int branchAt = -1;
    bool ends = false;
    int64_t leaveTo = -1;
    for (uint32_t pc = start;; pc = nextPc(v, pc)) {
        const Dec d = decode(v, pc);
        const bool slot = branchAt >= 0 && branchAt == static_cast<int>(p.size()) - 1;    // delay slot
        if (d.unusual) {
            if (p.empty() || slot || ends) return slow();
            break;                                            // the next block starts here and goes to the interpreter
        }
        if ((slot || ends) && d.branch != Dec::none) return slow();
        // An end that is a jump as well (Hulk): the pair after it is the last, and the next start is at the target.
        const bool leaves = d.ebit && d.branch == Dec::jump && (d.lo >> 25) == 0x20 && !slot;
        if (leaves) leaveTo = branchTarget(v, d, pc);
        if ((slot || d.branch != Dec::none) && d.ebit && !leaves) return slow();
        p.push_back(d); pcs.push_back(pc);
        if (slot || ends) break;
        if (d.ebit) { ends = true; continue; }
        if (d.branch != Dec::none) { branchAt = static_cast<int>(p.size()) - 1; continue; }
        if (static_cast<int>(p.size()) >= kMaxPairs - 2) break;
    }
    const int n = static_cast<int>(p.size());
    const uint32_t after = leaveTo >= 0 ? static_cast<uint32_t>(leaveTo) : nextPc(v, pcs.back());
    const Dec* br = branchAt >= 0 ? &p[branchAt] : nullptr;
    const uint32_t target = br && br->branch != Dec::reg ? branchTarget(v, *br, pcs[branchAt]) : 0;

    // ---- when each pair runs, in cycles from the start of the block ----
    // (one a cycle, but a pair waits for registers that aren't there yet, and WAITQ or a second division for the first)
    std::vector<int> T(n, 0);
    int qLand = sh.q ? sh.q : -1, pLand = sh.p ? sh.p : -1;    // the cycle from which the new Q / P is seen
    {
        int at = 0, qDue = qLand, pDue = pLand;
        for (int k = 0; k < n; ++k, ++at) {
            const Dec& d = p[k];
            auto waitFor = [&](int issued, VuUses::Reg w, int vi) {
                if (issued + 4 > at && ((w.reg && vuNeeds(d.uses, w)) || (vi && ((d.uses.viRead >> vi) & 1)))) at = issued + 4;
            };
            for (int j = k - 1; j >= 0 && j >= k - 3; --j) { const VuUses& u = p[j].uses; waitFor(T[j], u.write[0], u.viLoad); waitFor(T[j], u.write[1], 0); }
            for (const Late& l : lates[sh.late]) waitFor(-l.age, l.w, l.vi);
            if ((d.waitQ || d.divWait) && qDue > at) at = qDue;
            if ((d.waitP || d.efuWait) && pDue > at) at = pDue;
            T[k] = at;
            if (d.divWait) qDue = at + d.divWait;
            if (d.efuWait) pDue = at + d.efuWait;
        }
    }
    const int Tend = T[n - 1] + 1;                             // when the next block starts (at the earliest)
    auto pairAt = [&](int cycle) { for (int k = n - 1; k >= 0 && T[k] >= cycle; --k) if (T[k] == cycle) return k; return -1; };
    // What the code at `pc` still has to wait for; -1: not known where it goes on.
    auto lateFor = [&](int64_t pc) {
        std::vector<Late> l;
        auto matters = [&](int age, VuUses::Reg w, int vi) {
            if (pc < 0) return true;
            uint32_t at = static_cast<uint32_t>(pc);
            for (int k = 0; age + k < 4; ++k, at = nextPc(v, at)) {
                const Dec d = decode(v, at);
                if ((w.reg && vuNeeds(d.uses, w)) || (vi && ((d.uses.viRead >> vi) & 1))) return true;
                if (d.branch != Dec::none) return true;
            }
            return false;
        };
        auto put = [&](int age, VuUses::Reg w, int vi) {
            if (age < 1 || age > 3 || (!w.reg && !vi) || !matters(age, w, vi)) return;
            l.push_back({static_cast<uint8_t>(age), w, static_cast<uint8_t>(vi)});
        };
        for (int k = n - 1; k >= 0 && k >= n - 3; --k) { const VuUses& u = p[k].uses; put(Tend - T[k], u.write[0], 0); put(Tend - T[k], u.write[1], u.viLoad); }
        for (const Late& o : lates[sh.late]) put(o.age + Tend, o.w, o.vi);
        return lateIndex(l);
    };

    // ---- which results have to be kept for flag reads ----
    std::vector<int> slotOf(n, 0);                             // flag slot of each FMAC (0: not kept)
    int nextSlot = 4;
    auto lastFmac = [&](int upTo) { for (int k = std::min(upTo, n - 1); k >= 0; --k) if (p[k].flags) return k; return -1; };
    // The slot holding what a read at pair t sees.
    auto macSlotAt = [&](int t) {
        const int now = t < n ? T[t] : Tend;
        int k = std::min(t, n) - 1;
        while (k >= 0 && !(p[k].flags && T[k] <= now - 4)) --k;
        if (k >= 0) { if (!slotOf[k]) slotOf[k] = nextSlot++; return slotOf[k]; }
        for (int a = 1; a <= 3; ++a) if (((sh.mac >> (a - 1)) & 1) && -a <= now - 4) return a;
        return 0;
    };
    std::vector<int> readSlot(n, 0);
    for (int k = 0; k < n; ++k) if (p[k].readsMac) readSlot[k] = macSlotAt(k);
    bool live = false;
    if (ends) live = true;
    else if (!br) live = macLive(v, after, -1, 3);
    else if (br->branch == Dec::reg) live = true;
    else live = macLive(v, target, -1, 3) || (br->branch == Dec::cond && macLive(v, after, -1, 3));
    Shape ex;
    struct FlagMove { int to, from; };
    std::vector<FlagMove> flagMoves;                               // done at the end of the block, oldest first
    if (ends) {
        const int k = lastFmac(n - 1);
        if (k >= 0) { slotOf[k] = slotOf[k] ? slotOf[k] : nextSlot++; flagMoves.push_back({0, slotOf[k]}); }
        else for (int a = 1; a <= 3; ++a) if ((sh.mac >> (a - 1)) & 1) { flagMoves.push_back({0, a}); break; }
    } else if (live) {
        const int s0 = macSlotAt(n);
        if (s0) flagMoves.push_back({0, s0});
        for (int a = 3; a >= 1; --a) {
            const int c = Tend - a, k = pairAt(c);
            int from = 0;
            if (k >= 0) { if (p[k].flags) from = slotOf[k] = slotOf[k] ? slotOf[k] : nextSlot++; }
            else if (c < 0 && ((sh.mac >> (-c - 1)) & 1)) from = -c;
            if (from) { ex.mac |= static_cast<uint8_t>(1 << (a - 1)); if (from != a) flagMoves.push_back({a, from}); }
        }
    }

    // ---- previous integer values seen by branches ----
    std::vector<int> saveVi(n, 0);
    auto keepOld = [&](int lastWrite, int r) {                 // pairs ..lastWrite write r back to back
        int c = lastWrite;
        while (c > 0 && p[c - 1].viWrite == r) --c;
        if (c == 0 && sh.viReg == r) return;                   // already saved by the block before
        saveVi[c] = r;
    };
    auto oldVi = [&](int t, int r) {                           // offset of the value the branch at t compares
        r &= 15;
        if (r && t > 0 && p[t - 1].viWrite == r) { keepOld(t - 1, r); return X::viOld; }
        if (r && t == 0 && sh.viReg == r) return X::viOld;
        return viOff(r);
    };
    uint16_t condS = 0, condT = 0;
    if (br && br->branch == Dec::cond) { condT = oldVi(branchAt, (br->lo >> 16) & 15); condS = oldVi(branchAt, (br->lo >> 11) & 15); }
    if (!ends && p[n - 1].viWrite) {
        const int r = p[n - 1].viWrite;
        const bool need = !br ? viOldLive(v, after, r) : br->branch == Dec::reg ? true
                        : viOldLive(v, target, r) || (br->branch == Dec::cond && viOldLive(v, after, r));
        if (need) { keepOld(n - 1, r); ex.viReg = static_cast<uint8_t>(r); }
    }

    // ---- clip history ----
    auto clipAhead = [&](int t) {                              // CLIP results issued but not visible at pair t
        int count = 0;
        for (int k = t - 1; k >= 0 && T[t] - T[k] <= 3; --k) { if (p[k].u == uClip) ++count; if (p[k].setsClip) return count; }
        for (int a = 1; T[t] + a <= 3; ++a) if ((sh.clip >> (a - 1)) & 1) ++count;
        return count;
    };
    for (int a = 1; a <= 3; ++a) {
        const int c = Tend - a, k = pairAt(c);
        if (k >= 0) { if (p[k].u == uClip) ex.clip |= static_cast<uint8_t>(1 << (a - 1)); if (p[k].setsClip) break; }
        else if (c < 0 && ((sh.clip >> (-c - 1)) & 1)) ex.clip |= static_cast<uint8_t>(1 << (a - 1));
    }

    // ---- code ----
    // Fields known not to hold exponent 255 (results of arithmetic).
    uint8_t clean[33] = {15};
#ifdef VU_FAST_STATS
    add(statCount); out.back().raw = 0;
#endif
    bool kick = sh.kick;                                       // an XGKICK in the pair before this one
    for (int k = 0; k < n; ++k) {
        const Dec& d = p[k];
        // The new Q or P is there by now. (WAITQ, or a second division, holds up the whole pair: the upper half
        // already reads the new Q. MC3: MULq | WAITQ for the last vertex of every strip.)
        if (qLand >= 0 && T[k] >= qLand) { add(h1<Land>, X::q, X::qp); qLand = -1; }
        if (pLand >= 0 && T[k] >= pLand) { add(h1<Land>, X::p, X::pp); pLand = -1; }
        // -- upper half --
        auto upperOp = [&](int remap) {                        // remap: register read from the scratch copy instead
            auto src = [&](int r) { return r == remap ? X::tmp : vfOff(r); };
            const uint8_t m = d.um;
            const bool full = m == 15;
            const uint16_t dst = d.uDst > 0 ? vfOff(d.uDst) : X::sink;
            const bool keep = slotOf[k] != 0;
            uint8_t res = 0;                                   // clean fields of the result
            if (d.uDst == 0 && !d.uAcc && !keep) return;       // writes to vf0 are dropped
            if (d.uAcc && !m && !keep) return;
            const uint8_t cs = clean[remap >= 0 && d.us == remap ? 32 : d.us], ct = clean[remap >= 0 && d.ut == remap ? 32 : d.ut];
            switch (d.u) {
            case uFmac: {
                const uint16_t t = d.tIsReg ? static_cast<uint16_t>(src(d.ut) + (d.splat ? d.ubc * 4 : 0)) : d.tFixed;
                const bool tc = d.tClean || (d.splat ? ((ct >> (3 - d.ubc)) & 1) != 0 : (ct & m) == m);
                const bool raw = (cs & m) != m || !tc;
                add(fmacFn(d.kind, d.splat, d.uAcc, full, raw), dst, src(d.us), t, maskOff(m));
                res = d.kind < kMax || !raw ? m : 0;
                break; }
            case uItof: add(cvtFn<Itof>(d.shift, full), dst, src(d.us), 0, maskOff(m)); res = m; break;
            case uFtoi: add(cvtFn<Ftoi>(d.shift, full), dst, src(d.us), 0, maskOff(m)); break;
            case uAbs: add(h1<Abs>, dst, src(d.us), 0, maskOff(m)); res = m & cs; break;
            case uClip: add(h1<Clip>, 0, src(d.us), static_cast<uint16_t>(src(d.ut) + 12)); return;
            case uOpmula: add(h1<Opm<false>>, 0, src(d.us), src(d.ut), maskOff(m)); break;
            case uOpmsub: add(h1<Opm<true>>, dst, src(d.us), src(d.ut), maskOff(m)); res = m; break;
            default: return;
            }
            if (d.uDst > 0) clean[d.uDst] = static_cast<uint8_t>((clean[d.uDst] & ~m) | res);
            if (keep) add(d.uAcc ? h1<SaveFlags<true>> : h1<SaveFlags<false>>, flagOff(slotOf[k]), dst, 0, 0, 0, m);
        };
        // -- lower half --
        auto lowerOp = [&]() {
            if (saveVi[k]) add(h1<SaveVi>, 0, viOff(saveVi[k]));
            if (d.loi) { float f; std::memcpy(&f, &d.lo, 4); f = huge1(f); add(h1<Loi>, 0, 0, 0, 0, 0, rd32(&f)); return; }
            const uint32_t lo = d.lo;
            if (lo == 0x8000033Cu) return;
            const uint32_t m = (lo >> 21) & 15;
            const int it = (lo >> 16) & 31, is = (lo >> 11) & 31, id = (lo >> 6) & 31;
            const int fsf = (lo >> 21) & 3, ftf = (lo >> 23) & 3;
            const uint32_t op7 = lo >> 25;
            const uint16_t mo = maskOff(m);
            const int32_t imm11 = static_cast<int32_t>(lo << 21) >> 21;
            auto newVec = [&](uint8_t cl) { if (it) clean[it] = static_cast<uint8_t>((clean[it] & ~m) | (cl & m)); };
            auto addImm = [&](int rd, int rs, int32_t im) {
                if (!(rd & 15)) return;
                if (!(rs & 15)) add(h1<SetImm>, viOff(rd), 0, 0, 0, im); else add(h1<AddImm>, viOff(rd), viOff(rs), 0, 0, im);
            };
            auto divTo = [&]() {                               // where the divider's result goes
                const int due = T[k] + d.divWait;
                bool direct = !d.readsQ;
                for (int j = k + 1; direct; ++j) {
                    if (j >= n) { direct = ends || Tend >= due; break; }
                    if (T[j] >= due) break;
                    if (p[j].readsQ) direct = false;
                }
                qLand = direct ? -1 : due;
                return direct ? X::q : X::qp;
            };
            if (op7 == 0x40) {
                const uint32_t fn = lo & 0x3F;
                if (fn < 0x3C) {
                    switch (fn) {
                    case 0x30: if (id & 15) add(h1<Iadd>, viOff(id), viOff(is), viOff(it)); break;
                    case 0x31: if (id & 15) add(h1<Isub>, viOff(id), viOff(is), viOff(it)); break;
                    case 0x32: addImm(it, is, static_cast<int32_t>(lo << 21) >> 27); break;
                    case 0x34: if (id & 15) add(h1<Iand>, viOff(id), viOff(is), viOff(it)); break;
                    case 0x35: if (id & 15) add(h1<Ior>, viOff(id), viOff(is), viOff(it)); break;
                    default: break;
                    }
                    return;
                }
                const uint32_t f2 = (lo & 3) | ((lo >> 4) & 0x7C);
                switch (f2) {
                case 0x30: if (it && m) { add(maskFn<Move>(m), vfOff(it), vfOff(is), 0, mo); newVec(clean[is]); } break;
                case 0x31: if (it && m) { const uint8_t c = clean[is]; add(h1<Mr32>, vfOff(it), vfOff(is), 0, mo); newVec(static_cast<uint8_t>((c << 1) | (c >> 3)) & 15); } break;
                case 0x34:
                    if (!(is & 15)) { if (it) { add(maskFn<Lq>(m), vfOff(it), viOff(0), 0, mo); newVec(0); } break; }
                    if (it) { add(maskFn<Lqi>(m), vfOff(it), viOff(is), 0, mo); newVec(0); } else addImm(is, is, 1);
                    break;
                case 0x35:
                    if (!(it & 15)) { if (m) add(maskFn<Sq>(m), 0, viOff(0), vfOff(is), mo); break; }
                    add(maskFn<Sqi>(m), 0, viOff(it), vfOff(is), mo); break;
                case 0x36:
                    if (!(is & 15)) { if (it) { add(maskFn<Lq>(m), vfOff(it), viOff(0), 0, mo); newVec(0); } break; }
                    if (it) { add(maskFn<Lqd>(m), vfOff(it), viOff(is), 0, mo); newVec(0); } else addImm(is, is, -1);
                    break;
                case 0x37:
                    if (!(it & 15)) { if (m) add(maskFn<Sq>(m), 0, viOff(0), vfOff(is), mo); break; }
                    add(maskFn<Sqd>(m), 0, viOff(it), vfOff(is), mo); break;
                case 0x38: { const uint16_t to = divTo(); add(h1<Div>, to, static_cast<uint16_t>(vfOff(is) + fsf * 4), static_cast<uint16_t>(vfOff(it) + ftf * 4)); break; }
                case 0x39: { const uint16_t to = divTo(); add(h1<Sqrt>, to, 0, static_cast<uint16_t>(vfOff(it) + ftf * 4)); break; }
                case 0x3A: { const uint16_t to = divTo(); add(h1<Rsqrt>, to, static_cast<uint16_t>(vfOff(is) + fsf * 4), static_cast<uint16_t>(vfOff(it) + ftf * 4)); break; }
                case 0x3B: break;                              // WAITQ: done above
                case 0x3C: if (it & 15) add(h1<Mtir>, viOff(it), static_cast<uint16_t>(vfOff(is) + fsf * 4)); break;
                case 0x3D: if (it && m) { add(h1<Mfir>, vfOff(it), viOff(is), 0, mo); newVec(0); } break;
                case 0x3E: if ((it & 15) && m) add(h1<Ilw>, viOff(it), viOff(is), 0, 0, 0, static_cast<uint32_t>(firstField(m) * 4)); break;
                case 0x3F: if (oneField(m)) add(h1<Isw>, 0, viOff(is), viOff(it), 0, 0, static_cast<uint32_t>(firstField(m) * 4));
                           else if (m) add(h1<IswN>, 0, viOff(is), viOff(it), mo);
                           break;
                case 0x41: if (it && m) { add(h1<Splat>, vfOff(it), X::r, 0, mo); newVec(15); } break;
                case 0x64: if (it && m) { add(h1<Splat>, vfOff(it), X::p, 0, mo); newVec(0); } break;
                case 0x68: if (it & 15) add(h1<Top>, viOff(it)); break;
                case 0x69: if (it & 15) add(h1<Itop>, viOff(it)); break;
                case 0x6C: add(hHoldKick, 0, viOff(is)); break;
                case 0x7B: break;                              // WAITP: done above
                case 0x40: add(h1<Slow>, 0, 0, 0, 0, 0, lo); newVec(15); break;
                case 0x42: case 0x43: add(h1<Slow>, 0, 0, 0, 0, 0, lo); break;
                default: if (d.efuWait) { add(h1<Slow>, 0, 0, 0, 0, 0, lo); pLand = T[k] + d.efuWait; } break;
                }
                return;
            }
            const uint32_t imm12 = ((lo >> 10) & 0x800) | (lo & 0x7FF), imm15 = ((lo >> 10) & 0x7800) | (lo & 0x7FF);
            const uint32_t linkVal = ((pcs[k] + 16) / 8) & 0xFFFF;
            switch (op7) {
            case 0x00: if (it && m) { add(maskFn<Lq>(m), vfOff(it), viOff(is), 0, mo, imm11 * 16); newVec(0); } break;
            case 0x01: if (m) add(maskFn<Sq>(m), 0, viOff(it), vfOff(is), mo, imm11 * 16); break;
            case 0x04: if ((it & 15) && m) add(h1<Ilw>, viOff(it), viOff(is), 0, 0, imm11 * 16, static_cast<uint32_t>(firstField(m) * 4)); break;
            case 0x05: if (oneField(m)) add(h1<Isw>, 0, viOff(is), viOff(it), 0, imm11 * 16, static_cast<uint32_t>(firstField(m) * 4));
                       else if (m) add(h1<IswN>, 0, viOff(is), viOff(it), mo, imm11 * 16);
                       break;
            case 0x08: addImm(it, is, static_cast<int32_t>(imm15)); break;
            case 0x09: addImm(it, is, -static_cast<int32_t>(imm15)); break;
            case 0x10: add(h1<Fceq>, viOff(1), 0, 0, 0, clipAhead(k) * 6, lo & 0xFFFFFF); break;
            case 0x11: add(h1<Fcset>, 0, 0, 0, 0, 0, lo & 0xFFFFFF); break;
            case 0x12: add(h1<Fcand>, viOff(1), 0, 0, 0, clipAhead(k) * 6, lo & 0xFFFFFF); break;
            case 0x13: add(h1<Fcor>, viOff(1), 0, 0, 0, clipAhead(k) * 6, lo & 0xFFFFFF); break;
            case 0x15: add(h1<Fsset>, 0, 0, 0, 0, 0, imm12 & 0xFC0); break;
            case 0x16: if (it & 15) add(h1<Fsand>, viOff(it), 0, flagOff(readSlot[k]), 0, 0, imm12); break;
            case 0x18: if (it & 15) add(h1<Fmeq>, viOff(it), viOff(is), flagOff(readSlot[k])); break;
            case 0x1A: if (it & 15) add(h1<Fmand>, viOff(it), viOff(is), flagOff(readSlot[k])); break;
            case 0x1B: if (it & 15) add(h1<Fmor>, viOff(it), viOff(is), flagOff(readSlot[k])); break;
            case 0x1C: if (it & 15) add(h1<Fcget>, viOff(it), 0, 0, 0, clipAhead(k) * 6); break;
            case 0x21: addImm(it, 0, static_cast<int32_t>(linkVal)); break;
            case 0x24: add(h1<JumpReg>, 0, viOff(is)); break;
            case 0x25: add(h1<JumpReg>, 0, viOff(is)); addImm(it, 0, static_cast<int32_t>(linkVal)); break;
            case 0x28: add(h1<TestEq>, 0, condS, condT); break;
            case 0x29: add(h1<TestNe>, 0, condS, condT); break;
            case 0x2C: add(h1<TestLt>, 0, condS); break;
            case 0x2D: add(h1<TestGt>, 0, condS); break;
            case 0x2E: add(h1<TestLe>, 0, condS); break;
            case 0x2F: add(h1<TestGe>, 0, condS); break;
            default: break;
            }
        };
        // Both halves read their operands first and the upper half's write comes last.
        const bool clash = d.uDst > 0 && (d.lr1 == d.uDst || d.lr2 == d.uDst || d.lDst == d.uDst);
        if (!clash && !(d.u == uClip && (d.readsClip || d.setsClip))) { upperOp(-1); lowerOp(); }
        else {
            const bool upperReads = d.lDst > 0 && (d.us == d.lDst || ((d.tIsReg || d.u == uClip) && d.ut == d.lDst));
            if (upperReads) { add(h1<CopyVec>, X::tmp, vfOff(d.lDst)); clean[32] = clean[d.lDst]; }
            lowerOp();
            upperOp(upperReads ? d.lDst : -1);
        }
        clean[0] = 15;
        // (Two in a row: issuing the second sends the first.)
        const bool kicks = !d.loi && (d.lo >> 25) == 0x40 && (d.lo & 0x7FF) == 0x6FC;
        if (kick && !kicks) add(hSendKick);
        kick = kicks;
    }
    ex.kick = kick && !ends;
    if (kick && ends) add(hSendKick);
    if (ends) {
        if (qLand >= 0) add(h1<Land>, X::q, X::qp);
        if (pLand >= 0) add(h1<Land>, X::p, X::pp);
    } else {
        if (qLand >= 0 && qLand <= Tend) { add(h1<Land>, X::q, X::qp); qLand = -1; }
        if (pLand >= 0 && pLand <= Tend) { add(h1<Land>, X::p, X::pp); pLand = -1; }
        ex.q = static_cast<uint8_t>(qLand >= 0 ? qLand - Tend : 0);
        ex.p = static_cast<uint8_t>(pLand >= 0 ? pLand - Tend : 0);
    }
    for (const FlagMove& mv : flagMoves) add(h1<CopyFlags>, flagOff(mv.to), flagOff(mv.from));
    if (ends) add(hEnd, 0, 0, 0, 0, 0, after);
    else {
        auto to = [&](int64_t pc) { Shape e = ex; e.late = lateFor(pc); return addLink(pc < 0 ? 0 : static_cast<uint32_t>(pc), e); };
        if (!br) { add(hGoto); out.back().a = nullptr; out.back().link = to(after); }
        else if (br->branch == Dec::jump) { add(hGoto); out.back().a = nullptr; out.back().link = to(target); }
        else if (br->branch == Dec::cond) { add(hCond); out.back().a = out.back().b = nullptr; out.back().link = to(after); to(target); }
        else { add(hJump); out.back().link = to(-1); }
    }
    out.back().n = static_cast<uint32_t>(n);
    return finish();
}

const Op* VuFast::block(VU& v, uint32_t pc, const Shape& sh) {
    const uint64_t key = sh.key(pc);
    const auto it = cur->blocks.find(key);
    if (it != cur->blocks.end()) return it->second;
    const Op* op = translate(v, pc, sh);
    cur->blocks[key] = op;
    return op;
}

void VuFast::selectImage(VU& v) {
    const uint8_t* code = X::code(v);
    const uint32_t size = X::codeSize(v);
    uint64_t h[4] = {0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x27D4EB2F165667C5ull};
    for (uint32_t a = 0; a < size; a += 32)
        for (int k = 0; k < 4; ++k) {
            uint64_t w; std::memcpy(&w, code + a + k * 8, 8);
            h[k] = (h[k] ^ w) * 0x100000001B3ull; h[k] ^= h[k] >> 29;
        }
    uint64_t key = ((h[0] * 3 + h[1]) * 5 + h[2]) * 7 + h[3];
    for (;; ++key) {
        std::unique_ptr<Image>& im = images[key];
        if (!im) {
            if (images.size() > 64) {                          // a game that keeps patching its code: drop the oldest
                uint64_t oldest = 0, when = ~0ull;
                for (const auto& kv : images) if (kv.second && kv.second->lastUse < when) { when = kv.second->lastUse; oldest = kv.first; }
                images.erase(oldest);
            }
            std::unique_ptr<Image> fresh = std::make_unique<Image>();
            fresh->code.assign(code, code + size);
            images[key] = std::move(fresh);
        }
        Image* i = images[key].get();
        if (std::memcmp(i->code.data(), code, size) != 0) continue;
        cur = i;
        cur->lastUse = ++useClock;
        return;
    }
}

void VuFast::enter(VU& v, const Op* op) {
    uint64_t cond = 0;
    v4f acc = ldv(v.acc);
    const v4i kp = {0x7F7FFFFF, 0x7F7FFFFF, 0x7F7FFFFF, 0x7F7FFFFF};
    const v4u kn = {0xFF7FFFFFu, 0xFF7FFFFFu, 0xFF7FFFFFu, 0xFF7FFFFFu};
    acc = huge(acc, kp, kn);
#if VU_THREADED
    op->fn(op, &v, X::data(v), cond, acc, kp, kn);
#else
    uint8_t* data = X::data(v);
    while (op) op = op->fn(op, &v, data, cond, acc, kp, kn);
#endif
}

// ---- the parts that belong to VU ----
#if VU_UNIT
void VU::fKick(uint32_t addr) {
    if (!onXgkick) return;
    const uint64_t mode = FlushToZero::get();
    FlushToZero::set(FlushToZero::normal(mode));
    onXgkick(addr);
    FlushToZero::set(mode);
}

void VU::fEndPc(uint32_t pc) { pc_ = pc; }
#endif
void VU::fStopPc(uint32_t link) { hitLimit_ = true; pc_ = link == ~0u ? fJump_ : fast_->cur->links[link].pc; }

#if VU_UNIT
void VU::lowerSlow(uint32_t op) {
    const uint64_t mode = FlushToZero::get();
    FlushToZero::set(FlushToZero::normal(mode));
    uint32_t target = 0; bool br = false;
    lowerOnce(op, target, br);
    FlushToZero::set(mode);
}

#endif

// The state between two translated blocks (`slowAt`), as the interpreter keeps it. Returns where it carries on.
uint32_t VU::fHandOver() {
    VuFast& f = *fast_;
    const VuFast::Shape sh = f.slowAt.shape;
    const bool flagsKept = VU_UNIT || macUsed_;                // VU0: as in the interpreter, not if no program looks at them
    qWait_ = sh.q; pWait_ = sh.p;
    int ahead = 0;
    for (int a = 1; a <= 3; ++a) {
        FlagSlot& sl = ring_[(cyc_ - static_cast<uint32_t>(a)) & 3];
        sl = FlagSlot{};
        const bool cl = (sh.clip >> (a - 1)) & 1, mc = (sh.mac >> (a - 1)) & 1;
        if (!cl && !mc) continue;
        sl.used = true;
        if (cl) { sl.clip = true; sl.clipValue = static_cast<uint32_t>(fClip_ >> (6 * ahead)) & 0xFFFFFF; ++ahead; }
        if (mc && flagsKept) { sl.mac = true; float v[4]; std::memcpy(v, fFlags_[a], 16); macOf(v, fFlags_[a][4], sl.macValue, sl.statusBits); }
        ++pendingFlags_;
    }
    clip = static_cast<uint32_t>(fClip_ >> (6 * ahead)) & 0xFFFFFF;
    if (flagsKept) { std::memcpy(lastV_, fFlags_[0], 16); lastM_ = fFlags_[0][4]; resolveFlags(); }
    viBackupAge_ = 0; viBackupReg_ = -1;
    if (sh.viReg) { viBackupReg_ = sh.viReg; viBackupAge_ = 2; }
    for (InFlight& fl : flight_) fl = InFlight{};
    for (const VuFast::Late& l : f.lates[sh.late]) {
        InFlight& fl = flight_[(cyc_ - l.age) & 3];
        if (l.w.reg) fl.w[fl.w[0].reg ? 1 : 0] = l.w;
        if (l.vi) fl.vi = l.vi;
    }
    fFlagsValid_ = false;
    return f.slowAt.pc;
}

// VU0 (`start` ~0): goes on with a program where it stopped.
uint64_t VU::runFast(uint32_t start, uint64_t maxInstr) {
    if (!fast_) {
        fast_ = std::make_shared<VuFast>();
        for (uint32_t m = 0; m < 16; ++m) for (uint32_t c = 0; c < 4; ++c) fMask_[m][c] = (m >> (3 - c)) & 1 ? 0xFFFFFFFFu : 0;
        fCodeSeen_ = false;
    }
    VuFast& f = *fast_;
    if (!fCodeSeen_) { f.selectImage(*this); fCodeSeen_ = true; }
    vf[0][0] = vf[0][1] = vf[0][2] = 0; vf[0][3] = 1.0f; vi[0] = 0;
    hitLimit_ = false;
    const bool fresh = VU_UNIT || start != ~0u;
    if (fresh) {
        fClip_ = clip;
        if (!fFlagsValid_) {                                   // MAC came from elsewhere: a result that has these flags
            for (int c = 0; c < 4; ++c) {
                const uint32_t z = (mac >> (3 - c)) & 1, s = (mac >> (7 - c)) & 1, o = (mac >> (15 - c)) & 1;
                fFlags_[0][c] = (s << 31) | (z ? 0u : o ? 0x7F7FFFFFu : 0x3F800000u);
            }
            fFlags_[0][4] = 15;
            fFlagsValid_ = true;
        }
    }
    f.left = static_cast<int64_t>(maxInstr);
    f.toSlow = false;
    {
        FlushToZero ftz;
        f.enter(*this, fresh ? f.block(*this, start & (codeSize_ - 8), VuFast::Shape{}) : f.block(*this, f.slowAt.pc, f.slowAt.shape));
    }
    if (kickHeld_) { if (f.toSlow) kickHeld_ = 1; else sendKick(); }
    uint64_t count = maxInstr - static_cast<uint64_t>(std::max<int64_t>(f.left, 0));
#if VU_UNIT == 0
    midway_ = hitLimit_ && !f.toSlow;
    if (midway_) { totalInstr += count; return count; }
#endif
    qWait_ = pWait_ = 0; viBackupAge_ = 0; viBackupReg_ = -1;
    if (f.toSlow) {
        const uint32_t pc = fHandOver();
        totalInstr += count;
        return count + runSlow(pc, maxInstr - std::min(count, maxInstr - 1));
    }
    clip = static_cast<uint32_t>(fClip_) & 0xFFFFFF;
    if (VU_UNIT || macUsed_) {
        float last[4]; std::memcpy(last, fFlags_[0], 16);
        uint32_t st; macOf(last, fFlags_[0][4], mac, st);
        status = (status & 0xFF0) | st | (st << 6);
    }
    totalInstr += count;
    return count;
}

} // namespace ps2
