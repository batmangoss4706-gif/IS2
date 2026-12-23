// The EE's block engine: game code translated into chains of specialised handlers.
//
// Like vu_fast.cpp for VU1, and for the same reason: iOS can't run code generated at run
// time. A block is straight-line code up to a branch (with its delay slot), decoded once
// into records that each point to a ready-compiled handler; handlers jump straight from
// one to the next, and from block to block. The results are those of the interpreter in
// ee.cpp, instruction for instruction (tests/ee_block_unit.cpp runs both in lockstep);
// only the budget and interrupts are looked at between blocks instead of instructions.
//
// Whatever is rare or special (system calls, COP0, MMI, VU0, traps, native library hooks)
// goes through the interpreter's code. Stores into a RAM page that blocks were made from
// drop those blocks: their first record then leads to a fresh translation, so links from
// other blocks stay valid.
#include "ps2core/ee.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <limits>
#include <type_traits>

#if defined(EE_NO_THREADS) || defined(_WIN32)
#define EE_THREADED 0                                  // a plain loop calls the handlers
#elif defined(__clang__)
#define EE_THREADED 1
#define EE_TAIL [[clang::musttail]]
#elif defined(__GNUC__) && defined(__OPTIMIZE__)
#define EE_THREADED 1
#define EE_TAIL
#else
#define EE_THREADED 0
#endif
#define EE_INLINE __attribute__((always_inline)) static inline

namespace ps2 {

struct EeFast {
    struct Op;
#if EE_THREADED
    using Fn = void (*)(const Op*, EE*, uint8_t*, uint8_t*, uint64_t);
#else
    using Fn = const Op* (*)(const Op*, EE*, uint8_t*, uint8_t*, uint64_t&);
#endif
    // d/s/t: byte offsets from the EE object (registers). x: instructions of the block up
    // to and including this one (0 in a delay slot). For block ends: where to go next.
    struct Op {
        Fn fn;
        union {
            struct { uint16_t d, s, t, x; int32_t imm; uint32_t pc; };
            struct { const Op* a; const Op* b; };
        };
    };
    struct Loop {                                              // a block that branches back to its own start
        uint32_t pc = 0, len = 0;
        uint8_t br = 0, rs = 0, rt = 0;
        bool linear = false, pure = false;
        uint8_t fails = 0;
        struct Counter { uint8_t reg; int32_t pre, post; };
        std::vector<Counter> counters;
        struct Load { uint8_t rs, size; int32_t imm; };
        std::vector<Load> loads;
        bool saved = false;
        uint64_t savedAt = 0;
        u128 gpr[32], hi, lo; float fpr[32];
    };
    struct Block {
        uint32_t pc = 0;
        std::vector<Op> ops;
        std::unique_ptr<Loop> loop;
    };
    static constexpr uint32_t kCache = 4096;
    struct CacheEntry { uint32_t pc = ~0u; const Op* op = nullptr; } cache[kCache];
    std::vector<Block*>* table[3][Bus::kCodePages] = {};   // [segment][RAM page] -> 1024 entries
    std::vector<Block*> pageBlocks[Bus::kCodePages];
    std::vector<std::unique_ptr<Block>> all;                   // dropped ones too: links may still point at them
    size_t dropped = 0;
    std::unordered_map<const Op*, uint32_t> droppedAt;         // where dropped blocks started
    Op exitOp{};

    EeFast();
    ~EeFast();
    static int segmentOf(uint32_t pc) {
        if (pc < Bus::kRamSize) return 0;                      // KUSEG
        if ((pc & 0xFE000000u) == 0x80000000u) return 1;       // KSEG0
        if ((pc & 0xFE000000u) == 0xA0000000u) return 2;       // KSEG1
        return -1;
    }
    const Op* find(EE& e, uint32_t pc);                        // nullptr: not in RAM
    Block* compile(EE& e, uint32_t pc);
    void invalidate(EE& e, uint32_t page);
    void clear(EE& e);
};

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
#endif
struct EeFastAccess {
    static constexpr uint32_t gpr = offsetof(EE, gpr), fpr = offsetof(EE, fpr), acc = offsetof(EE, acc), vf = offsetof(EE, vu0);
    static constexpr uint32_t vacc = offsetof(EE, vu0.acc), vi = offsetof(EE, vu0.vi), clip = offsetof(EE, vu0.clip);
    static constexpr uint32_t hi = offsetof(EE, hi), lo = offsetof(EE, lo), sink = offsetof(EE, fSink_);
    static int64_t& left(EE* e) { return e->left_; }
    static uint32_t& jump(EE* e) { return e->fJump_; }
    static EeFast& fast(EE* e) { return *e->fast_; }
    static bool stopped(EE* e) { return e->stop_ != StopReason::None; }
    static void generic(EE* e, uint32_t op, uint32_t pc) { e->curPc_ = pc; e->pc = pc + 4; e->nextPc = pc + 8; e->execGeneric(op); endSoon(e); }
    // Something asked the CPU to stop: the block running is the last one, wherever in it
    // that happened. (Taking the rest of the budget away from both counters keeps the
    // cycle count right.)
    static void endSoon(EE* e) {
        if (e->stop_ == StopReason::None || e->left_ <= 1) return;
        const int64_t d = e->left_ - 1;
        e->left_ -= d; e->counted_ -= d; e->ranTo_ -= d;
    }
    static void step(EE* e) { e->stepOnce(); }
    static void sync(EE* e) { e->syncCount(); }
};
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
using X = EeFastAccess;
using Op = EeFast::Op;

namespace {

EE_INLINE uint8_t* at(EE* e, uint32_t off) { return reinterpret_cast<uint8_t*>(e) + off; }
template <class T> EE_INLINE T rd(EE* e, uint32_t off) { T v; std::memcpy(&v, at(e, off), sizeof v); return v; }
template <class T> EE_INLINE void wr(EE* e, uint32_t off, T v) { std::memcpy(at(e, off), &v, sizeof v); }
EE_INLINE uint64_t sext(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }

#define BODY EE_INLINE void run([[maybe_unused]] const Op* op, [[maybe_unused]] EE* e, [[maybe_unused]] uint8_t* ram, \
                                [[maybe_unused]] uint8_t* pages, [[maybe_unused]] uint64_t& cond)
#define S64 rd<uint64_t>(e, op->s)
#define T64 rd<uint64_t>(e, op->t)
#define S32 rd<uint32_t>(e, op->s)
#define T32 rd<uint32_t>(e, op->t)
#define ALU(name, expr) struct name { BODY { wr<uint64_t>(e, op->d, (expr)); } }
ALU(Li, static_cast<uint64_t>(static_cast<int64_t>(op->imm)));
ALU(Mov, S64);
ALU(MovW, sext(S32));
ALU(Addiu, sext(S32 + static_cast<uint32_t>(op->imm)));
ALU(Daddiu, S64 + static_cast<uint64_t>(static_cast<int64_t>(op->imm)));
ALU(Slti, static_cast<uint64_t>(static_cast<int64_t>(S64) < static_cast<int64_t>(op->imm)));
ALU(Sltiu, static_cast<uint64_t>(S64 < static_cast<uint64_t>(static_cast<int64_t>(op->imm))));
ALU(Andi, S64 & static_cast<uint32_t>(op->imm));
ALU(Ori, S64 | static_cast<uint32_t>(op->imm));
ALU(Xori, S64 ^ static_cast<uint32_t>(op->imm));
ALU(Sll, sext(T32 << op->imm));
ALU(Srl, sext(T32 >> op->imm));
ALU(Sra, sext(static_cast<uint32_t>(static_cast<int32_t>(T32) >> op->imm)));
ALU(Sllv, sext(T32 << (S32 & 31)));
ALU(Srlv, sext(T32 >> (S32 & 31)));
ALU(Srav, sext(static_cast<uint32_t>(static_cast<int32_t>(T32) >> (S32 & 31))));
ALU(Addu, sext(S32 + T32));
ALU(Subu, sext(S32 - T32));
ALU(And, S64 & T64);
ALU(Or, S64 | T64);
ALU(Xor, S64 ^ T64);
ALU(Nor, ~(S64 | T64));
ALU(Slt, static_cast<uint64_t>(static_cast<int64_t>(S64) < static_cast<int64_t>(T64)));
ALU(Sltu, static_cast<uint64_t>(S64 < T64));
ALU(Daddu, S64 + T64);
ALU(Dsubu, S64 - T64);
ALU(Dsll, T64 << op->imm);
ALU(Dsrl, T64 >> op->imm);
ALU(Dsra, static_cast<uint64_t>(static_cast<int64_t>(T64) >> op->imm));
ALU(Dsllv, T64 << (S32 & 63));
ALU(Dsrlv, T64 >> (S32 & 63));
ALU(Dsrav, static_cast<uint64_t>(static_cast<int64_t>(T64) >> (S32 & 63)));
struct Movz { BODY { const uint64_t v = S64; if (T64 == 0) wr<uint64_t>(e, op->d, v); } };
struct Movn { BODY { const uint64_t v = S64; if (T64 != 0) wr<uint64_t>(e, op->d, v); } };
struct Mult { BODY {
    const int64_t r = static_cast<int64_t>(static_cast<int32_t>(S32)) * static_cast<int32_t>(T32);
    const uint64_t l = sext(static_cast<uint32_t>(r));
    wr<uint64_t>(e, X::lo, l); wr<uint64_t>(e, X::hi, sext(static_cast<uint32_t>(static_cast<uint64_t>(r) >> 32))); wr<uint64_t>(e, op->d, l); } };
struct Multu { BODY {
    const uint64_t r = static_cast<uint64_t>(S32) * T32, l = sext(static_cast<uint32_t>(r));
    wr<uint64_t>(e, X::lo, l); wr<uint64_t>(e, X::hi, sext(static_cast<uint32_t>(r >> 32))); wr<uint64_t>(e, op->d, l); } };
struct Div { BODY {
    const int32_t a = static_cast<int32_t>(S32), b = static_cast<int32_t>(T32);
    uint32_t q, r;
    if (b == 0) { q = a < 0 ? 1u : 0xFFFFFFFFu; r = static_cast<uint32_t>(a); }
    else if (a == std::numeric_limits<int32_t>::min() && b == -1) { q = static_cast<uint32_t>(a); r = 0; }
    else { q = static_cast<uint32_t>(a / b); r = static_cast<uint32_t>(a % b); }
    wr<uint64_t>(e, X::lo, sext(q)); wr<uint64_t>(e, X::hi, sext(r)); } };
struct Divu { BODY {
    const uint32_t a = S32, b = T32, q = b ? a / b : 0xFFFFFFFFu, r = b ? a % b : a;
    wr<uint64_t>(e, X::lo, sext(q)); wr<uint64_t>(e, X::hi, sext(r)); } };

// ---- FPU ----
// No infinities, NaNs or denormals: exponent 255 is held at +-FLT_MAX, exponent 0 is zero.
EE_INLINE bool oddExp(uint32_t u) { return ((u + 0x00800000u) & 0x7F800000u) <= 0x00800000u; }
EE_INLINE float operand(uint32_t u) {
    if (__builtin_expect(oddExp(u), 0)) u = (u & 0x7F800000u) ? ((u & 0x80000000u) | 0x7F7FFFFFu) : (u & 0x80000000u);
    float f; std::memcpy(&f, &u, 4); return f;
}
EE_INLINE void result(EE* e, uint32_t off, float f) {
    uint32_t u; std::memcpy(&u, &f, 4);
    if (__builtin_expect((u & 0x7F800000u) == 0x7F800000u, 0)) u = (u & 0x80000000u) | 0x7F7FFFFFu;
    wr<uint32_t>(e, off, u);
}
#define FS operand(S32)
#define FT operand(T32)
#define FA operand(rd<uint32_t>(e, X::acc))
#define FPU(name, expr) struct name { BODY { result(e, op->d, (expr)); } }
FPU(AddS, FS + FT);
FPU(SubS, FS - FT);
FPU(MulS, FS * FT);
FPU(MaddS, FA + FS * FT);
FPU(MsubS, FA - FS * FT);
struct DivS { BODY { const float a = FS, b = FT;
                     result(e, op->d, b == 0.f ? (std::signbit(a) != std::signbit(b) ? -FLT_MAX : FLT_MAX) : a / b); } };
struct SqrtS { BODY { wr<float>(e, op->d, std::sqrt(std::fabs(FT))); } };
struct AbsS { BODY { wr<float>(e, op->d, std::fabs(FS)); } };
struct MovS { BODY { wr<float>(e, op->d, FS); } };
struct NegS { BODY { wr<float>(e, op->d, -FS); } };
struct MaxS { BODY { const float a = FS, b = FT; wr<float>(e, op->d, a > b ? a : b); } };
struct MinS { BODY { const float a = FS, b = FT; wr<float>(e, op->d, a < b ? a : b); } };
struct CvtW { BODY { const float a = FS;
                     wr<int32_t>(e, op->d, a >= 2147483648.0f ? std::numeric_limits<int32_t>::max()
                                         : a <= -2147483648.0f ? std::numeric_limits<int32_t>::min() : static_cast<int32_t>(a)); } };
struct CvtS { BODY { wr<float>(e, op->d, static_cast<float>(rd<int32_t>(e, op->s))); } };
struct Mfc1 { BODY { wr<uint64_t>(e, op->d, sext(S32)); } };
struct Mtc1 { BODY { wr<uint32_t>(e, op->d, S32); } };
EE_INLINE void setCond(EE* e, bool c) { e->fcr31 = (e->fcr31 & ~(1u << 23)) | (static_cast<uint32_t>(c) << 23); }
struct CLt { BODY { setCond(e, FS < FT); } };
struct CLe { BODY { setCond(e, FS <= FT); } };
struct CEq { BODY { setCond(e, FS == FT); } };

// ---- memory ----
// RAM through any of its mirrors is handled here, the rest (scratchpad, hardware) by the bus.
EE_INLINE bool inRam(uint32_t a, uint32_t size) { return (a & 0x5E000000u) == 0 && (a & (Bus::kRamSize - 1)) <= Bus::kRamSize - size; }
EE_INLINE uint32_t addrOf(const Op* op, EE* e) { return S32 + static_cast<uint32_t>(op->imm); }
template <class T> __attribute__((noinline)) T slowRead(EE* e, uint32_t a) {
    X::sync(e);
    T v;
    if constexpr (sizeof(T) == 1) v = static_cast<T>(e->bus.read8(a));
    else if constexpr (sizeof(T) == 2) v = static_cast<T>(e->bus.read16(a));
    else if constexpr (sizeof(T) == 4) v = static_cast<T>(e->bus.read32(a));
    else v = static_cast<T>(e->bus.read64(a));
    X::endSoon(e);
    return v;
}
template <class T> __attribute__((noinline)) void slowWrite(EE* e, uint32_t a, T v) {
    X::sync(e);
    if constexpr (sizeof(T) == 1) e->bus.write8(a, v);
    else if constexpr (sizeof(T) == 2) e->bus.write16(a, v);
    else if constexpr (sizeof(T) == 4) e->bus.write32(a, v);
    else e->bus.write64(a, v);
    X::endSoon(e);
}
// Memory instructions come in two forms: `fast` handles RAM and scratchpad without calling
// anything, or does nothing and returns false; `run` handles everything. The handlers try
// the first and leave the rest to a handler of its own, so that they need no stack frame.
template <bool Slow, class T> EE_INLINE bool load(EE* e, uint8_t* ram, uint32_t a, T& v) {
    if (__builtin_expect(inRam(a, sizeof(T)), 1)) { std::memcpy(&v, ram + (a & (Bus::kRamSize - 1)), sizeof v); return true; }
    if ((a & 0xFFFFC000u) == 0x70000000u && (a & 0x3FFF) <= 0x4000 - sizeof(T)) { std::memcpy(&v, e->bus.scratch.data() + (a & 0x3FFF), sizeof v); return true; }
    if constexpr (Slow) { v = slowRead<T>(e, a); return true; }
    return false;
}
template <bool Slow, class T> EE_INLINE bool store(EE* e, uint8_t* ram, uint8_t* pages, uint32_t a, T v) {
    const uint32_t off = a & (Bus::kRamSize - 1);
    if (__builtin_expect(inRam(a, sizeof(T)) && !(pages[off >> 12] | pages[(off + sizeof(T) - 1) >> 12]), 1)) { std::memcpy(ram + off, &v, sizeof v); return true; }
    if constexpr (Slow) { slowWrite<T>(e, a, v); return true; }
    return false;
}
#define MEMORY static constexpr bool kMemory = true; \
    EE_INLINE bool fast(const Op* op, EE* e, uint8_t* ram, uint8_t* pages) { return go<false>(op, e, ram, pages); } \
    BODY { go<true>(op, e, ram, pages); } \
    template <bool Slow> EE_INLINE bool go(const Op* op, EE* e, uint8_t* ram, [[maybe_unused]] uint8_t* pages)
// T: the type in memory; W: how it is widened into the register.
template <class T, class W> struct Load { MEMORY { T v; if (!load<Slow>(e, ram, addrOf(op, e), v)) return false;
    wr<uint64_t>(e, op->d, static_cast<uint64_t>(static_cast<W>(v))); return true; } };
struct Quad { uint64_t l, h; };
template <bool Slow> EE_INLINE bool loadQuad(EE* e, uint8_t* ram, uint32_t a, Quad& q) {
    if (__builtin_expect(inRam(a, 16), 1)) { std::memcpy(&q, ram + (a & (Bus::kRamSize - 1)), 16); return true; }
    if ((a & 0xFFFFC000u) == 0x70000000u) { std::memcpy(&q, e->bus.scratch.data() + (a & 0x3FFF), 16); return true; }
    if constexpr (Slow) { q.l = slowRead<uint64_t>(e, a); q.h = slowRead<uint64_t>(e, a + 8); return true; }
    return false;
}
struct Lq { MEMORY { Quad q; if (!loadQuad<Slow>(e, ram, addrOf(op, e) & ~15u, q)) return false; wr<Quad>(e, op->d, q); return true; } };   // also LQC2
struct Lwc1 { MEMORY { uint32_t v; if (!load<Slow>(e, ram, addrOf(op, e), v)) return false; wr<uint32_t>(e, op->d, v); return true; } };
struct Ldl { MEMORY { const uint32_t a = addrOf(op, e), s = a & 7; uint64_t m; if (!load<Slow>(e, ram, a & ~7u, m)) return false;
    const uint64_t mask = s == 7 ? 0 : (~0ull >> (8 * (s + 1)));
    wr<uint64_t>(e, op->d, (T64 & mask) | (m << (56 - 8 * s))); return true; } };
struct Ldr { MEMORY { const uint32_t a = addrOf(op, e), s = a & 7; uint64_t m; if (!load<Slow>(e, ram, a & ~7u, m)) return false;
    const uint64_t mask = s == 0 ? 0 : (~0ull << (8 * (8 - s)));
    wr<uint64_t>(e, op->d, (T64 & mask) | (m >> (8 * s))); return true; } };
template <class T> struct Store { MEMORY { return store<Slow>(e, ram, pages, addrOf(op, e), rd<T>(e, op->t)); } };
struct Sq { MEMORY {      // also SQC2
    const uint32_t a = addrOf(op, e) & ~15u, off = a & (Bus::kRamSize - 1);
    if (__builtin_expect(inRam(a, 16) && !pages[off >> 12], 1)) { const Quad q = rd<Quad>(e, op->t); std::memcpy(ram + off, &q, 16); return true; }
    if constexpr (Slow) { store<true>(e, ram, pages, a, T64); store<true>(e, ram, pages, a + 8, rd<uint64_t>(e, op->t + 8u)); return true; }
    return false; } };
struct Sdl { MEMORY { const uint32_t a = addrOf(op, e), s = a & 7; uint64_t m; if (!load<Slow>(e, ram, a & ~7u, m)) return false;
    const uint64_t mask = s == 7 ? 0 : (~0ull << (8 * (s + 1)));
    return store<Slow, uint64_t>(e, ram, pages, a & ~7u, (T64 >> (56 - 8 * s)) | (m & mask)); } };
struct Sdr { MEMORY { const uint32_t a = addrOf(op, e), s = a & 7; uint64_t m; if (!load<Slow>(e, ram, a & ~7u, m)) return false;
    const uint64_t mask = s == 0 ? 0 : (~0ull >> (8 * (8 - s)));
    return store<Slow, uint64_t>(e, ram, pages, a & ~7u, (T64 << (8 * s)) | (m & mask)); } };
template <class A, class = void> struct IsMemory : std::false_type {};
template <class A> struct IsMemory<A, std::void_t<decltype(A::kMemory)>> : std::true_type {};
struct Lwl { MEMORY { const uint32_t a = addrOf(op, e), s = 8 * (a & 3); uint32_t m; if (!load<Slow>(e, ram, a & ~3u, m)) return false;
    wr<uint64_t>(e, op->d, sext((T32 & (0x00FFFFFFu >> s)) | (m << (24 - s)))); return true; } };
struct Lwr { MEMORY { const uint32_t a = addrOf(op, e), s = 8 * (a & 3); uint32_t m; if (!load<Slow>(e, ram, a & ~3u, m)) return false;
    if (s == 0) wr<uint64_t>(e, op->d, sext(m)); else wr<uint32_t>(e, op->d, (T32 & ~(0xFFFFFFFFu >> s)) | (m >> s));
    return true; } };
struct Swl { MEMORY { const uint32_t a = addrOf(op, e), s = 8 * (a & 3); uint32_t m; if (!load<Slow>(e, ram, a & ~3u, m)) return false;
    return store<Slow, uint32_t>(e, ram, pages, a & ~3u, (T32 >> (24 - s)) | (m & ~(0xFFFFFFFFu >> (24 - s)))); } };
struct Swr { MEMORY { const uint32_t a = addrOf(op, e), s = 8 * (a & 3); uint32_t m; if (!load<Slow>(e, ram, a & ~3u, m)) return false;
    return store<Slow, uint32_t>(e, ram, pages, a & ~3u, (T32 << s) | (m & ((1u << s) - 1))); } };

// ---- VU0 in macro mode (COP2) and 128-bit integer operations ----
// Four fields at a time. d/s/t: registers (t: the broadcast field itself); imm: field mask.
// The MAC/status flags aren't worked out: see EE::vu0FlagsRead.
typedef float V4 __attribute__((vector_size(16)));
typedef uint32_t U4 __attribute__((vector_size(16)));
alignas(16) constexpr uint32_t kFields[16][4] = {
    {0, 0, 0, 0}, {0, 0, 0, ~0u}, {0, 0, ~0u, 0}, {0, 0, ~0u, ~0u}, {0, ~0u, 0, 0}, {0, ~0u, 0, ~0u}, {0, ~0u, ~0u, 0}, {0, ~0u, ~0u, ~0u},
    {~0u, 0, 0, 0}, {~0u, 0, 0, ~0u}, {~0u, 0, ~0u, 0}, {~0u, 0, ~0u, ~0u}, {~0u, ~0u, 0, 0}, {~0u, ~0u, 0, ~0u}, {~0u, ~0u, ~0u, 0}, {~0u, ~0u, ~0u, ~0u}};
EE_INLINE U4 all4(uint32_t v) { return U4{v, v, v, v}; }
EE_INLINE V4 operand4(U4 u) {                                    // as operand(): no infinities, NaNs or denormals
    const U4 ex = u & 0x7F800000u;
    const U4 big = (U4)(ex == all4(0x7F800000u)), zero = (U4)(ex == all4(0));
    return (V4)((u & (~(big | zero) | 0x80000000u)) | (big & 0x7F7FFFFFu));
}
EE_INLINE U4 result4(V4 f) {
    const U4 u = (U4)f, inf = (U4)((u & 0x7F800000u) == all4(0x7F800000u));
    return (u & (~inf | 0x80000000u)) | (inf & 0x7F7FFFFFu);
}
template <bool Full> EE_INLINE void put4(EE* e, const Op* op, U4 v) {
    if constexpr (!Full) {
        U4 m; std::memcpy(&m, kFields[op->imm], 16);
        v = (v & m) | (rd<U4>(e, op->d) & ~m);
    }
    wr<U4>(e, op->d, v);
}
enum VOp { vAdd, vSub, vMul, vMadd, vMsub };
template <VOp K, bool Bc, bool Full> struct VArith { BODY {
    const V4 a = operand4(rd<U4>(e, op->s));
    V4 b;
    if constexpr (Bc) { const float f = operand(T32); b = V4{f, f, f, f}; } else b = operand4(rd<U4>(e, op->t));
    V4 r;
    if constexpr (K == vAdd) r = a + b;
    else if constexpr (K == vSub) r = a - b;
    else if constexpr (K == vMul) r = a * b;
    else {
        const V4 acc = operand4(rd<U4>(e, X::vacc)), p = a * b;
        if constexpr (K == vMadd) r = acc + p; else r = acc - p;
    }
    put4<Full>(e, op, result4(r)); } };
template <bool Full> struct VMove { BODY { put4<Full>(e, op, rd<U4>(e, op->s)); } };
template <bool Full> struct VMr32 { BODY { const U4 v = rd<U4>(e, op->s); put4<Full>(e, op, U4{v[1], v[2], v[3], v[0]}); } };
// The outer product's halves: ACC = s.yzx * t.zxy; d = ACC - s.yzx * t.zxy. Only xyz.
template <bool Sub> struct VOuter { BODY {
    const V4 a = operand4(rd<U4>(e, op->s)), b = operand4(rd<U4>(e, op->t));
    V4 r = V4{a[1], a[2], a[0], 0.f} * V4{b[2], b[0], b[1], 0.f};
    if constexpr (Sub) r = operand4(rd<U4>(e, X::vacc)) - r;
    const uint32_t keep = rd<uint32_t>(e, op->d + 12u);
    wr<U4>(e, op->d, result4(r)); wr<uint32_t>(e, op->d + 12u, keep); } };
struct VClip { BODY {
    const V4 a = operand4(rd<U4>(e, op->s));
    const float w = std::fabs(FT);
    const uint32_t c = static_cast<uint32_t>(a[0] > w) | static_cast<uint32_t>(a[0] < -w) << 1 | static_cast<uint32_t>(a[1] > w) << 2 |
                       static_cast<uint32_t>(a[1] < -w) << 3 | static_cast<uint32_t>(a[2] > w) << 4 | static_cast<uint32_t>(a[2] < -w) << 5;
    wr<uint32_t>(e, X::clip, ((rd<uint32_t>(e, X::clip) << 6) | c) & 0xFFFFFFu); } };
struct Mov128 { BODY { wr<U4>(e, op->d, rd<U4>(e, op->s)); } };   // QMFC2, QMTC2
struct ToClip { BODY { wr<uint32_t>(e, X::clip, S32 & 0xFFFFFFu); } };
struct Pcpyld { BODY { const Quad q{T64, S64}; wr<Quad>(e, op->d, q); } };
struct Pcpyud { BODY { const Quad q{rd<uint64_t>(e, op->s + 8u), rd<uint64_t>(e, op->t + 8u)}; wr<Quad>(e, op->d, q); } };
struct Pand { BODY { wr<U4>(e, op->d, rd<U4>(e, op->s) & rd<U4>(e, op->t)); } };
struct Por { BODY { wr<U4>(e, op->d, rd<U4>(e, op->s) | rd<U4>(e, op->t)); } };
struct Pnor { BODY { wr<U4>(e, op->d, ~(rd<U4>(e, op->s) | rd<U4>(e, op->t))); } };
struct Pextlw { BODY { const U4 s = rd<U4>(e, op->s), t = rd<U4>(e, op->t); wr<U4>(e, op->d, U4{t[0], s[0], t[1], s[1]}); } };
struct Pextuw { BODY { const U4 s = rd<U4>(e, op->s), t = rd<U4>(e, op->t); wr<U4>(e, op->d, U4{t[2], s[2], t[3], s[3]}); } };
struct Generic { BODY { X::generic(e, static_cast<uint32_t>(op->imm), op->pc); } };
struct SaveJump { BODY { X::jump(e) = S32; } };

enum Cond { kEq, kNe, kLez, kGtz, kLtz, kGez, kFalse1, kTrue1 };
template <int C> EE_INLINE bool test([[maybe_unused]] EE* e, [[maybe_unused]] const Op* op) {
    if (C == kEq) return S64 == T64;
    if (C == kNe) return S64 != T64;
    if (C == kLez) return static_cast<int64_t>(S64) <= 0;
    if (C == kGtz) return static_cast<int64_t>(S64) > 0;
    if (C == kLtz) return static_cast<int64_t>(S64) < 0;
    if (C == kGez) return static_cast<int64_t>(S64) >= 0;
    return ((e->fcr31 >> 23) & 1) == (C == kTrue1 ? 1u : 0u);
}
template <int C> struct Test { BODY { cond = test<C>(e, op); } };

// ---- dispatch ----
#if EE_THREADED
#define HANDLER(name) void name([[maybe_unused]] const Op* op, [[maybe_unused]] EE* e, [[maybe_unused]] uint8_t* ram, [[maybe_unused]] uint8_t* pages, [[maybe_unused]] uint64_t cond)
#define GO(next) { const Op* go_ = (next); EE_TAIL return go_->fn(go_, e, ram, pages, cond); }
#define GIVE_TO(handler, at) { EE_TAIL return handler((at), e, ram, pages, cond); }
#define STOP return
#else
#define HANDLER(name) const Op* name([[maybe_unused]] const Op* op, [[maybe_unused]] EE* e, [[maybe_unused]] uint8_t* ram, [[maybe_unused]] uint8_t* pages, [[maybe_unused]] uint64_t& cond)
#define GO(next) { return (next); }
#define GIVE_TO(handler, at) { return handler((at), e, ram, pages, cond); }
#define STOP return nullptr
#endif
// Did the instruction at op stop the CPU or drop the block it is in?
EE_INLINE bool mustLeave(const Op* op, EE* e, const uint8_t* pages) { return op->x && (X::stopped(e) || !pages[(op->pc & (Bus::kRamSize - 1)) >> 12]); }
// The complete form of an instruction. A store may have hit this very code or stopped the
// CPU; the block is left right after it then.
template <class A> __attribute__((noinline)) HANDLER(hFull) {
    A::run(op, e, ram, pages, cond);
    if (__builtin_expect(mustLeave(op, e, pages), 0)) { X::left(e) -= op->x; e->pc = op->pc + 4; e->nextPc = op->pc + 8; STOP; }
    GO(op + 1)
}
template <class A> HANDLER(h1) {
    if constexpr (IsMemory<A>::value) { if (__builtin_expect(!A::fast(op, e, ram, pages), 0)) GIVE_TO(hFull<A>, op) }
    else A::run(op, e, ram, pages, cond);
    GO(op + 1)
}
template <class A, class B> HANDLER(h2) {
    if constexpr (IsMemory<A>::value) { if (__builtin_expect(!A::fast(op, e, ram, pages), 0)) GIVE_TO(hFull<A>, op) }
    else A::run(op, e, ram, pages, cond);
    if constexpr (IsMemory<B>::value) { if (__builtin_expect(!B::fast(op + 1, e, ram, pages), 0)) GIVE_TO(hFull<B>, op + 1) }
    else B::run(op + 1, e, ram, pages, cond);
    GO(op + 2)
}

HANDLER(hExit) { STOP; }
// Carries on at e->pc, whatever is there.
__attribute__((noinline)) const Op* dispatch(EE* e) {
    EeFast& f = X::fast(e);
    for (;;) {
        if (X::left(e) <= 0 || X::stopped(e)) return &f.exitOp;
        if (e->nextPc == e->pc + 4)
            if (const Op* t = f.find(*e, e->pc)) return t;
        X::step(e);                                            // a pending delay slot, or code outside RAM
    }
}
// Ends. op[0]: links; op[1]: {pc: target, imm: instructions if taken, raw fall-through}.
#define LEAVE_TO(to) { e->pc = (to); e->nextPc = e->pc + 4; STOP; }
__attribute__((noinline)) const Op* linkTo(EE* e, const Op** slot, uint32_t pc) {
    e->pc = pc; e->nextPc = pc + 4;
    const Op* t = X::fast(e).find(*e, pc);
    if (!t) return dispatch(e);
    *slot = t;
    return t;
}
__attribute__((noinline)) HANDLER(hLinkGoto) { GO(linkTo(e, &const_cast<Op*>(op)->a, op[1].pc)) }
HANDLER(hGoto) {
    if (__builtin_expect((X::left(e) -= op[1].imm) <= 0, 0)) LEAVE_TO(op[1].pc)
    const Op* t = op->a;
    if (__builtin_expect(!t, 0)) GIVE_TO(hLinkGoto, op)
    GO(t)
}
// op[1].pc: taken target, op[2].pc: fall-through; imm: instruction counts; op[3]: links.
__attribute__((noinline)) HANDLER(hLinkTaken) { GO(linkTo(e, &const_cast<Op*>(op)[3].a, op[1].pc)) }
__attribute__((noinline)) HANDLER(hLinkNot) { GO(linkTo(e, &const_cast<Op*>(op)[3].b, op[2].pc)) }
#define COND_END(c) \
    if (c) { \
        if (__builtin_expect((X::left(e) -= op[1].imm) <= 0, 0)) LEAVE_TO(op[1].pc) \
        const Op* t = op[3].a; \
        if (__builtin_expect(!t, 0)) GIVE_TO(hLinkTaken, op) \
        GO(t) \
    } \
    if (__builtin_expect((X::left(e) -= op[2].imm) <= 0, 0)) LEAVE_TO(op[2].pc) \
    const Op* t = op[3].b; \
    if (__builtin_expect(!t, 0)) GIVE_TO(hLinkNot, op) \
    GO(t)
HANDLER(hCond) { COND_END(cond) }
template <int C> HANDLER(hBranch) { COND_END(test<C>(e, op)) }
// Likely branch not taken: the delay slot is skipped (imm: records to skip).
template <int C> HANDLER(hLikely) { if (test<C>(e, op)) GO(op + 1) GO(op + op->imm) }
__attribute__((noinline)) HANDLER(hFind) { GO(dispatch(e)) }
#define JUMP_TO(to) { \
    const EeFast::CacheEntry& c = X::fast(e).cache[((to) >> 2) & (EeFast::kCache - 1)]; \
    if (__builtin_expect(c.pc == (to), 1)) GO(c.op) \
    e->pc = (to); e->nextPc = (to) + 4; \
    GIVE_TO(hFind, op) }
HANDLER(hJumpReg) {
    const uint32_t to = S32;
    if (__builtin_expect((X::left(e) -= op->imm) <= 0, 0)) LEAVE_TO(to)
    JUMP_TO(to)
}
HANDLER(hJumpSaved) {
    const uint32_t to = X::jump(e);
    if (__builtin_expect((X::left(e) -= op->imm) <= 0, 0)) LEAVE_TO(to)
    JUMP_TO(to)
}
// One instruction through the interpreter, then on from wherever that leads.
HANDLER(hStep) {
    e->pc = op->pc; e->nextPc = op->pc + 4;
    X::step(e);
    GO(dispatch(e))
}
// The first record of a block that was dropped: go to its new translation.
HANDLER(hDropped) {
    e->pc = X::fast(e).droppedAt.find(op)->second; e->nextPc = e->pc + 4;
    GO(dispatch(e))
}
void loopEntry(EE* e, EeFast::Loop& l);
HANDLER(hLoop) { loopEntry(e, *const_cast<EeFast::Loop*>(reinterpret_cast<const EeFast::Loop*>(op->a))); GO(op + 1) }

// ---- loops ----
inline uint32_t ctz32(uint32_t v) { return v ? static_cast<uint32_t>(__builtin_ctz(v)) : 32; }
inline uint32_t inverseOdd(uint32_t a) { uint32_t x = a; for (int i = 0; i < 5; ++i) x *= 2 - a * x; return x; }

// Counting loops (only NOPs and `addiu r,r,imm`) are advanced by as many iterations as
// certainly loop again and the budget allows, with exactly the results of running them.
void countingLoop(EE* e, EeFast::Loop& l, uint64_t budget) {
    const uint64_t affordable = budget / l.len;
    if (affordable < 4) return;
    // The counter is tested after its "pre" increments; iteration i (from 0) tests
    // x0 + pre + i*(pre+post). Find how many iterations still loop.
    int32_t pre = 0, step = 0;
    for (auto& c : l.counters) if (c.reg == l.rs) { pre = c.pre; step = c.pre + c.post; }
    const uint64_t x0 = e->gpr[l.rs].lo;
    const uint32_t first = static_cast<uint32_t>(x0) + static_cast<uint32_t>(pre);
    if (step == 0) return;
    if (pre == 0 && x0 != sext(static_cast<uint32_t>(x0))) return;    // the first test may see x0 itself
    uint64_t loops = 0;
    if (l.br == kNe) {
        const uint64_t y = e->gpr[l.rt].lo;
        if (y != sext(static_cast<uint32_t>(y))) return;              // never equal: leave it to the normal path
        const uint32_t rhs = static_cast<uint32_t>(y) - first, s = static_cast<uint32_t>(step), tz = ctz32(s);
        if (tz && (rhs & ((1u << tz) - 1))) return;                    // never reaches y
        loops = tz >= 32 ? 0 : ((rhs >> tz) * inverseOdd(s >> tz)) & (tz ? (0xFFFFFFFFu >> tz) : 0xFFFFFFFFu);
    } else if (l.br >= kLez && l.br <= kGez) {
        const int64_t v = static_cast<int32_t>(first), d = step;
        auto cond = [&](int64_t x) { return l.br == kLez ? x <= 0 : l.br == kGtz ? x > 0 : l.br == kLtz ? x < 0 : x >= 0; };
        if (!cond(v)) return;
        int64_t lo = 0, hi = static_cast<int64_t>(affordable) + 1;    // monotone towards the exit, without wrapping
        while (lo < hi) {
            const int64_t mid = (lo + hi + 1) / 2, xv = v + mid * d;
            if (xv < INT32_MIN || xv > INT32_MAX) { hi = mid - 1; continue; }
            if (cond(xv)) lo = mid; else hi = mid - 1;
        }
        loops = static_cast<uint64_t>(lo) + 1;
    } else return;
    const uint64_t k = std::min<uint64_t>(loops, affordable);
    if (k < 2) return;
    for (auto& c : l.counters)
        e->gpr[c.reg].lo = sext(static_cast<uint32_t>(e->gpr[c.reg].lo) + static_cast<uint32_t>(k) * static_cast<uint32_t>(c.pre + c.post));
    X::left(e) -= static_cast<int64_t>(k * l.len);
    ++e->blockStats.loopsSkipped; e->blockStats.itersSkipped += k;
}

// A loop without stores that comes back to its start with the same registers is waiting
// for something outside: whole iterations are skipped up to the end of the budget.
void waitingLoop(EE* e, EeFast::Loop& l, uint64_t budget) {
    const uint64_t now = static_cast<uint64_t>(e->ranTo_ - X::left(e));
    const bool again = l.saved && now - l.savedAt == l.len;    // came straight from the last iteration
    if (again) {
        bool same = !std::memcmp(l.gpr, e->gpr, sizeof l.gpr) && !std::memcmp(l.fpr, e->fpr, sizeof l.fpr) &&
                    !std::memcmp(&l.hi, &e->hi, sizeof l.hi) && !std::memcmp(&l.lo, &e->lo, sizeof l.lo);
        // Only plain memory may be read (reading hardware registers can have side effects).
        for (const auto& ld : l.loads) {
            uint32_t a = static_cast<uint32_t>(e->gpr[ld.rs].lo) + static_cast<uint32_t>(ld.imm);
            if (ld.size == 16) a &= ~15u;
            same = same && Bus::plainMemory(a, ld.size);
        }
        if (same) {
            const uint64_t k = budget / l.len;
            if (k) { X::left(e) -= static_cast<int64_t>(k * l.len); ++e->blockStats.loopsSkipped; e->blockStats.itersSkipped += k; }
            l.fails = 0; l.saved = false;
            return;
        }
        if (l.fails < 255) ++l.fails;
    }
    std::memcpy(l.gpr, e->gpr, sizeof l.gpr); std::memcpy(l.fpr, e->fpr, sizeof l.fpr); l.hi = e->hi; l.lo = e->lo;
    l.saved = true; l.savedAt = now;
}
__attribute__((noinline)) void loopEntry(EE* e, EeFast::Loop& l) {
    const uint64_t budget = e->oneBlock_ ? 20000 : static_cast<uint64_t>(std::max<int64_t>(X::left(e), 0));
    if (l.linear) countingLoop(e, l, budget);
    else if (l.fails < 8) waitingLoop(e, l, budget);
}

// ---- which neighbours share a handler ----
using Fn = EeFast::Fn;
struct FnPair { Fn a, b; bool operator==(const FnPair& o) const { return a == o.a && b == o.b; } };
struct FnHash { size_t operator()(const FnPair& p) const { return reinterpret_cast<size_t>(p.a) * 31 + reinterpret_cast<size_t>(p.b); } };
using FuseMap = std::unordered_map<FnPair, Fn, FnHash>;
using Lw = Load<int32_t, int64_t>;
using Ld = Load<uint64_t, uint64_t>;
using Lbu = Load<uint8_t, uint64_t>;
using Lhu = Load<uint16_t, uint64_t>;
using Sw = Store<uint32_t>;                                    // also SWC1
using Sd = Store<uint64_t>;
template <class A, class B> void fuse(FuseMap& m) { m[{h1<A>, h1<B>}] = h2<A, B>; }
template <class A, class... B> void fuseWith(FuseMap& m) { (fuse<A, B>(m), ...); }
template <class... A> struct Each { template <class... B> static void with(FuseMap& m) { (fuseWith<A, B...>(m), ...); } };
const FuseMap& fusions() {
    static const FuseMap map = [] {
        FuseMap m;
        // The most frequent kinds of neighbours in compiled C++: moves, constants,
        // additions, word and doubleword loads, FPU loads and sums.
        Each<Lw, Mov, Li, Addiu, Ld, Lwc1, Addu, Sll>::with<Lw, Mov, Li, Addiu, Ld, Lwc1, Addu, Sll, Andi, Slt, Sltu, Slti, Lbu, Lhu>(m);
        Each<Lwc1, MulS, AddS, SubS, MaddS, Mtc1, MovS>::with<Lwc1, MulS, AddS, SubS, MaddS, MovS, Mtc1>(m);
        fuse<Sd, Sd>(m); fuse<Sw, Sw>(m);
        Each<Lw, Mov, Li, Addiu, Lwc1, Addu>::with<Sw, Sd>(m);
        Each<Sw, Sd>::with<Lw, Mov, Li, Addiu, Lwc1, Addu, Ld>(m);
        // Matrix times vector or matrix, visibility tests, and copies of 16 bytes at a time.
        using Mula = VArith<vMul, true, true>; using Madda = VArith<vMadd, true, true>;
        Each<Mula, Madda>::with<Mula, Madda>(m);
        fuse<Madda, VClip>(m); fuse<Lq, Lq>(m); fuse<Sq, Sq>(m); fuse<Lq, Sq>(m); fuse<Lq, Mula>(m); fuse<Madda, Sq>(m);
        fuse<Mov128, Mov128>(m); fuse<Lwl, Lwr>(m); fuse<Lwr, Lwl>(m); fuse<Swl, Swr>(m);
        return m;
    }();
    return map;
}

uint16_t G(uint32_t r) { return static_cast<uint16_t>(X::gpr + r * 16); }
uint16_t GD(uint32_t r) { return r ? G(r) : static_cast<uint16_t>(X::sink); }     // writes to r0 are dropped
uint16_t F(uint32_t r) { return static_cast<uint16_t>(X::fpr + r * 4); }
uint16_t V(uint32_t r) { return static_cast<uint16_t>(X::vf + r * 16); }        // vf is VU0's first member
inline int32_t simm(uint32_t op) { return static_cast<int16_t>(op & 0xFFFF); }

enum Class { kPlain, kStoreOp, kGeneric, kNone };               // kNone: no record needed

// Does this read VU0's MAC/status flags (or start a microprogram, which could)?
bool readsVu0Flags(uint32_t w) {
    if ((w >> 26) != 0x12) return false;
    const uint32_t rs = (w >> 21) & 31, rdr = (w >> 11) & 31;
    return (rs == 0x02 && (rdr == 16 || rdr == 17)) || (rs >= 16 && ((w & 0x3F) == 0x38 || (w & 0x3F) == 0x39));
}
template <VOp K, bool Bc> Fn arithFn(uint32_t mask) { return mask == 15 ? h1<VArith<K, Bc, true>> : h1<VArith<K, Bc, false>>; }
// COP2 instructions with a handler of their own. False: none; o.fn is then null if nothing
// needs doing at all.
bool cop2For(uint32_t w, Op& o, bool flags) {
    const uint32_t rs = (w >> 21) & 31, rt = (w >> 16) & 31, rdr = (w >> 11) & 31, fd = (w >> 6) & 31, f = w & 0x3F, bc = w & 3, m = rs & 15;
    o.fn = hExit;                                              // anything but null
    auto set = [&](Fn fn, uint32_t d, uint32_t s, uint32_t t, uint32_t im) {
        o.fn = fn; o.d = static_cast<uint16_t>(d); o.s = static_cast<uint16_t>(s); o.t = static_cast<uint16_t>(t); o.imm = static_cast<int32_t>(im); return true; };
    if (rs < 16) {
        if (rs == 0x01 && rt) return set(h1<Mov128>, G(rt), V(rdr), 0, 0);
        if (rs == 0x05 && rdr) return set(h1<Mov128>, V(rdr), G(rt), 0, 0);
        if (rs == 0x02 && rt && rdr == 18) return set(h1<MovW>, G(rt), X::clip, 0, 0);
        if (rs == 0x06 && rdr == 18) return set(h1<ToClip>, 0, G(rt), 0, 0);
        return false;
    }
    if (flags) return false;
    const uint32_t s = V(rdr), t = V(rt), tb = t + 4 * bc;
    if (f < 0x3C) {
        if (fd == 0) return false;
        const uint32_t d = V(fd);
        switch (f) {
        case 0x00: case 0x01: case 0x02: case 0x03: return set(arithFn<vAdd, true>(m), d, s, tb, m);
        case 0x04: case 0x05: case 0x06: case 0x07: return set(arithFn<vSub, true>(m), d, s, tb, m);
        case 0x08: case 0x09: case 0x0A: case 0x0B: return set(arithFn<vMadd, true>(m), d, s, tb, m);
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: return set(arithFn<vMsub, true>(m), d, s, tb, m);
        case 0x18: case 0x19: case 0x1A: case 0x1B: return set(arithFn<vMul, true>(m), d, s, tb, m);
        case 0x28: return set(arithFn<vAdd, false>(m), d, s, t, m);
        case 0x29: return set(arithFn<vMadd, false>(m), d, s, t, m);
        case 0x2A: return set(arithFn<vMul, false>(m), d, s, t, m);
        case 0x2C: return set(arithFn<vSub, false>(m), d, s, t, m);
        case 0x2D: return set(arithFn<vMsub, false>(m), d, s, t, m);
        case 0x2E: return set(h1<VOuter<true>>, d, s, t, 0);
        default: return false;
        }
    }
    const uint32_t acc = X::vacc;
    switch ((fd << 2) | bc) {
    case 0x00: case 0x01: case 0x02: case 0x03: return set(arithFn<vAdd, true>(m), acc, s, tb, m);
    case 0x04: case 0x05: case 0x06: case 0x07: return set(arithFn<vSub, true>(m), acc, s, tb, m);
    case 0x08: case 0x09: case 0x0A: case 0x0B: return set(arithFn<vMadd, true>(m), acc, s, tb, m);
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: return set(arithFn<vMsub, true>(m), acc, s, tb, m);
    case 0x18: case 0x19: case 0x1A: case 0x1B: return set(arithFn<vMul, true>(m), acc, s, tb, m);
    case 0x28: return set(arithFn<vAdd, false>(m), acc, s, t, m);
    case 0x29: return set(arithFn<vMadd, false>(m), acc, s, t, m);
    case 0x2A: return set(arithFn<vMul, false>(m), acc, s, t, m);
    case 0x2C: return set(arithFn<vSub, false>(m), acc, s, t, m);
    case 0x2D: return set(arithFn<vMsub, false>(m), acc, s, t, m);
    case 0x2E: return set(h1<VOuter<false>>, acc, s, t, 0);
    case 0x1F: return set(h1<VClip>, 0, s, t + 12, 0);
    case 0x2F: case 0x3B: o.fn = nullptr; return false;       // VNOP, VWAITQ
    case 0x30: if (rt == 0) return false; return set(m == 15 ? h1<VMove<true>> : h1<VMove<false>>, t, s, 0, m);
    case 0x31: if (rt == 0) return false; return set(m == 15 ? h1<VMr32<true>> : h1<VMr32<false>>, t, s, 0, m);
    default: return false;
    }
}

// The record for a straight-line instruction. flags: VU0's MAC/status flags matter.
Class recordFor(uint32_t w, Op& o, bool flags) {
    const uint32_t rs = (w >> 21) & 31, rt = (w >> 16) & 31, rdr = (w >> 11) & 31, sa = (w >> 6) & 31;
    const int32_t imm = simm(w);
    auto set = [&](Fn f, uint16_t d, uint16_t s, uint16_t t, int32_t im) { o.fn = f; o.d = d; o.s = s; o.t = t; o.imm = im; return kPlain; };
    auto storeOp = [&](Fn f, uint16_t t) { o.fn = f; o.d = 0; o.s = G(rs); o.t = t; o.imm = imm; return kStoreOp; };
    auto generic = [&]() { o.fn = hFull<Generic>; o.d = o.s = o.t = 0; o.imm = static_cast<int32_t>(w); return kGeneric; };
    switch (w >> 26) {
    case 0x00: {
        if (w == 0) return kNone;
        const uint16_t d = GD(rdr);
        const bool side = (w & 0x3F) == 0x18 || (w & 0x3F) == 0x19 || (w & 0x3F) == 0x1A || (w & 0x3F) == 0x1B;
        const bool ours = rdr != 0 || side;
        switch (w & 0x3F) {
        case 0x0F: return kNone;                                // SYNC
        case 0x11: return set(h1<Mov>, static_cast<uint16_t>(X::hi), G(rs), 0, 0);   // MTHI
        case 0x13: return set(h1<Mov>, static_cast<uint16_t>(X::lo), G(rs), 0, 0);   // MTLO
        case 0x18: return set(h1<Mult>, d, G(rs), G(rt), 0);
        case 0x19: return set(h1<Multu>, d, G(rs), G(rt), 0);
        case 0x1A: return set(h1<Div>, 0, G(rs), G(rt), 0);
        case 0x1B: return set(h1<Divu>, 0, G(rs), G(rt), 0);
        default: break;
        }
        if (!ours) return generic();
        switch (w & 0x3F) {
        case 0x00: return sa ? set(h1<Sll>, d, 0, G(rt), static_cast<int32_t>(sa)) : set(h1<MovW>, d, G(rt), 0, 0);
        case 0x02: return set(h1<Srl>, d, 0, G(rt), static_cast<int32_t>(sa));
        case 0x03: return set(h1<Sra>, d, 0, G(rt), static_cast<int32_t>(sa));
        case 0x04: return set(h1<Sllv>, d, G(rs), G(rt), 0);
        case 0x06: return set(h1<Srlv>, d, G(rs), G(rt), 0);
        case 0x07: return set(h1<Srav>, d, G(rs), G(rt), 0);
        case 0x0A: return set(h1<Movz>, d, G(rs), G(rt), 0);
        case 0x0B: return set(h1<Movn>, d, G(rs), G(rt), 0);
        case 0x10: return set(h1<Mov>, d, static_cast<uint16_t>(X::hi), 0, 0);
        case 0x12: return set(h1<Mov>, d, static_cast<uint16_t>(X::lo), 0, 0);
        case 0x14: return set(h1<Dsllv>, d, G(rs), G(rt), 0);
        case 0x16: return set(h1<Dsrlv>, d, G(rs), G(rt), 0);
        case 0x17: return set(h1<Dsrav>, d, G(rs), G(rt), 0);
        case 0x20: case 0x21: return rt ? set(h1<Addu>, d, G(rs), G(rt), 0) : set(h1<MovW>, d, G(rs), 0, 0);
        case 0x22: case 0x23: return set(h1<Subu>, d, G(rs), G(rt), 0);
        case 0x24: return set(h1<And>, d, G(rs), G(rt), 0);
        case 0x25: return rt ? set(h1<Or>, d, G(rs), G(rt), 0) : set(h1<Mov>, d, G(rs), 0, 0);
        case 0x26: return set(h1<Xor>, d, G(rs), G(rt), 0);
        case 0x27: return set(h1<Nor>, d, G(rs), G(rt), 0);
        case 0x2A: return set(h1<Slt>, d, G(rs), G(rt), 0);
        case 0x2B: return set(h1<Sltu>, d, G(rs), G(rt), 0);
        case 0x2C: case 0x2D: return rt ? set(h1<Daddu>, d, G(rs), G(rt), 0) : set(h1<Mov>, d, G(rs), 0, 0);
        case 0x2E: case 0x2F: return set(h1<Dsubu>, d, G(rs), G(rt), 0);
        case 0x38: return set(h1<Dsll>, d, 0, G(rt), static_cast<int32_t>(sa));
        case 0x3A: return set(h1<Dsrl>, d, 0, G(rt), static_cast<int32_t>(sa));
        case 0x3B: return set(h1<Dsra>, d, 0, G(rt), static_cast<int32_t>(sa));
        case 0x3C: return set(h1<Dsll>, d, 0, G(rt), static_cast<int32_t>(sa + 32));
        case 0x3E: return set(h1<Dsrl>, d, 0, G(rt), static_cast<int32_t>(sa + 32));
        case 0x3F: return set(h1<Dsra>, d, 0, G(rt), static_cast<int32_t>(sa + 32));
        default: return generic();
        } }
    case 0x2F: case 0x33: return kNone;                         // CACHE, PREF
    case 0x12: return cop2For(w, o, flags) ? kPlain : (o.fn ? generic() : kNone);
    case 0x1C: {
        if (rdr == 0) return generic();
        const uint32_t f = w & 0x3F;
        if (f == 0x09 && sa == 0x0E) return set(h1<Pcpyld>, G(rdr), G(rs), G(rt), 0);
        if (f == 0x29 && sa == 0x0E) return set(h1<Pcpyud>, G(rdr), G(rs), G(rt), 0);
        if (f == 0x09 && sa == 0x12) return set(h1<Pand>, G(rdr), G(rs), G(rt), 0);
        if (f == 0x29 && sa == 0x12) return set(h1<Por>, G(rdr), G(rs), G(rt), 0);
        if (f == 0x29 && sa == 0x13) return set(h1<Pnor>, G(rdr), G(rs), G(rt), 0);
        if (f == 0x08 && sa == 0x12) return set(h1<Pextlw>, G(rdr), G(rs), G(rt), 0);
        if (f == 0x28 && sa == 0x12) return set(h1<Pextuw>, G(rdr), G(rs), G(rt), 0);
        return generic(); }
    case 0x2A: return storeOp(h1<Swl>, G(rt));
    case 0x2E: return storeOp(h1<Swr>, G(rt));
    case 0x28: return storeOp(h1<Store<uint8_t>>, G(rt));
    case 0x29: return storeOp(h1<Store<uint16_t>>, G(rt));
    case 0x2B: return storeOp(h1<Sw>, G(rt));
    case 0x3F: return storeOp(h1<Sd>, G(rt));
    case 0x1F: return storeOp(h1<Sq>, G(rt));
    case 0x2C: return storeOp(h1<Sdl>, G(rt));
    case 0x2D: return storeOp(h1<Sdr>, G(rt));
    case 0x39: return storeOp(h1<Sw>, F(rt));             // SWC1
    case 0x3E: return storeOp(h1<Sq>, V(rt));             // SQC2
    case 0x31: return set(h1<Lwc1>, F(rt), G(rs), 0, imm);
    case 0x36: return rt ? set(h1<Lq>, V(rt), G(rs), 0, imm) : generic();
    case 0x11: {
        const uint32_t fmt = rs, ft = rt, fs = rdr, fd = sa;
        if (fmt == 0x00) return ft ? set(h1<Mfc1>, G(ft), F(fs), 0, 0) : generic();
        if (fmt == 0x04) return set(h1<Mtc1>, F(fs), G(ft), 0, 0);
        if (fmt == 0x14 && (w & 0x3F) == 0x20) return set(h1<CvtS>, F(fd), F(fs), 0, 0);
        if (fmt != 0x10) return generic();
        const uint16_t acc = static_cast<uint16_t>(X::acc);
        switch (w & 0x3F) {
        case 0x00: return set(h1<AddS>, F(fd), F(fs), F(ft), 0);
        case 0x01: return set(h1<SubS>, F(fd), F(fs), F(ft), 0);
        case 0x02: return set(h1<MulS>, F(fd), F(fs), F(ft), 0);
        case 0x03: return set(h1<DivS>, F(fd), F(fs), F(ft), 0);
        case 0x04: return set(h1<SqrtS>, F(fd), F(fs), F(ft), 0);
        case 0x05: return set(h1<AbsS>, F(fd), F(fs), 0, 0);
        case 0x06: return set(h1<MovS>, F(fd), F(fs), 0, 0);
        case 0x07: return set(h1<NegS>, F(fd), F(fs), 0, 0);
        case 0x18: return set(h1<AddS>, acc, F(fs), F(ft), 0);
        case 0x19: return set(h1<SubS>, acc, F(fs), F(ft), 0);
        case 0x1A: return set(h1<MulS>, acc, F(fs), F(ft), 0);
        case 0x1C: return set(h1<MaddS>, F(fd), F(fs), F(ft), 0);
        case 0x1D: return set(h1<MsubS>, F(fd), F(fs), F(ft), 0);
        case 0x1E: return set(h1<MaddS>, acc, F(fs), F(ft), 0);
        case 0x1F: return set(h1<MsubS>, acc, F(fs), F(ft), 0);
        case 0x24: return set(h1<CvtW>, F(fd), F(fs), 0, 0);
        case 0x28: return set(h1<MaxS>, F(fd), F(fs), F(ft), 0);
        case 0x29: return set(h1<MinS>, F(fd), F(fs), F(ft), 0);
        case 0x32: return set(h1<CEq>, 0, F(fs), F(ft), 0);
        case 0x34: return set(h1<CLt>, 0, F(fs), F(ft), 0);
        case 0x36: return set(h1<CLe>, 0, F(fs), F(ft), 0);
        default: return generic();
        } }
    default: break;
    }
    if (rt == 0) return generic();                              // writes r0: the interpreter's way
    switch (w >> 26) {
    case 0x08: case 0x09: return rs ? set(h1<Addiu>, G(rt), G(rs), 0, imm) : set(h1<Li>, G(rt), 0, 0, imm);
    case 0x18: case 0x19: return set(h1<Daddiu>, G(rt), G(rs), 0, imm);
    case 0x0A: return set(h1<Slti>, G(rt), G(rs), 0, imm);
    case 0x0B: return set(h1<Sltiu>, G(rt), G(rs), 0, imm);
    case 0x0C: return set(h1<Andi>, G(rt), G(rs), 0, static_cast<int32_t>(w & 0xFFFF));
    case 0x0D: return rs ? set(h1<Ori>, G(rt), G(rs), 0, static_cast<int32_t>(w & 0xFFFF)) : set(h1<Li>, G(rt), 0, 0, static_cast<int32_t>(w & 0xFFFF));
    case 0x0E: return set(h1<Xori>, G(rt), G(rs), 0, static_cast<int32_t>(w & 0xFFFF));
    case 0x0F: return set(h1<Li>, G(rt), 0, 0, static_cast<int32_t>(w << 16));
    case 0x1A: return set(h1<Ldl>, G(rt), G(rs), G(rt), imm);
    case 0x1B: return set(h1<Ldr>, G(rt), G(rs), G(rt), imm);
    case 0x22: return set(h1<Lwl>, G(rt), G(rs), G(rt), imm);
    case 0x26: return set(h1<Lwr>, G(rt), G(rs), G(rt), imm);
    case 0x20: return set(h1<Load<int8_t, int64_t>>, G(rt), G(rs), 0, imm);
    case 0x21: return set(h1<Load<int16_t, int64_t>>, G(rt), G(rs), 0, imm);
    case 0x23: return set(h1<Lw>, G(rt), G(rs), 0, imm);
    case 0x24: return set(h1<Lbu>, G(rt), G(rs), 0, imm);
    case 0x25: return set(h1<Lhu>, G(rt), G(rs), 0, imm);
    case 0x27: return set(h1<Load<uint32_t, uint64_t>>, G(rt), G(rs), 0, imm);
    case 0x37: return set(h1<Ld>, G(rt), G(rs), 0, imm);
    case 0x1E: return set(h1<Lq>, G(rt), G(rs), 0, imm);
    default: return generic();
    }
}
uint32_t loadSize(uint32_t w) {
    switch (w >> 26) {
    case 0x20: case 0x24: return 1; case 0x21: case 0x25: return 2;
    case 0x22: case 0x23: case 0x26: case 0x27: case 0x31: return 4; case 0x37: return 8; case 0x1E: return 16;
    default: return 0;
    }
}

// Instructions that may sit inside a block (no control flow, nothing that reads the
// cycle count or changes the CPU mode, nothing that can trap).
bool straightLine(uint32_t w) {
    const uint32_t rs = (w >> 21) & 31, rt = (w >> 16) & 31;
    switch (w >> 26) {
    case 0x00: {
        const uint32_t f = w & 0x3F;
        if (f == 0x08 || f == 0x09 || f == 0x0C || f == 0x0D) return false;     // JR JALR SYSCALL BREAK
        return !(f >= 0x30 && f <= 0x36); }                                      // traps
    case 0x01: return rt == 0x18 || rt == 0x19;                                  // MTSAB/MTSAH only
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1E: case 0x1F:
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F:
    case 0x31: case 0x33: case 0x36: case 0x37: case 0x39: case 0x3E: case 0x3F:
        return true;
    case 0x11: case 0x12: return rs != 0x08;                                     // COP1/COP2 except their branches
    default: return false;                                                       // COP0, J/JAL/branches, HLE hooks, unknown
    }
}
// The integer register an instruction writes (0: none), for delay slots.
uint32_t writes(uint32_t w) {
    const uint32_t p = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rdr = (w >> 11) & 31;
    if (p == 0x00 || p == 0x1C) return rdr;
    if (p == 0x11 || p == 0x12) return rs < 4 ? rt : 0;
    if ((p >= 0x08 && p <= 0x0F) || (p >= 0x18 && p <= 0x1B) || p == 0x1E || (p >= 0x20 && p <= 0x27) || p == 0x37) return rt;
    return 0;
}
bool changesFcr31(uint32_t w) { return (w >> 26) == 0x11; }
template <template <int> class T> Fn condFn(int c) {
    static const Fn t[] = {h1<T<0>>, h1<T<1>>, h1<T<2>>, h1<T<3>>, h1<T<4>>, h1<T<5>>, h1<T<6>>, h1<T<7>>};
    return t[c];
}
Fn branchFn(int c) { static const Fn t[] = {hBranch<0>, hBranch<1>, hBranch<2>, hBranch<3>, hBranch<4>, hBranch<5>, hBranch<6>, hBranch<7>}; return t[c]; }
Fn likelyFn(int c) { static const Fn t[] = {hLikely<0>, hLikely<1>, hLikely<2>, hLikely<3>, hLikely<4>, hLikely<5>, hLikely<6>, hLikely<7>}; return t[c]; }

} // namespace

EeFast::EeFast() { exitOp.fn = hExit; }
EeFast::~EeFast() { for (auto& s : table) for (auto* t : s) delete t; }

const Op* EeFast::find(EE& e, uint32_t pc) {
    CacheEntry& c = cache[(pc >> 2) & (kCache - 1)];
    if (c.pc == pc) return c.op;
    const int seg = segmentOf(pc);
    if (seg < 0 || (pc & 3)) return nullptr;
    const auto* t = table[seg][(pc & (Bus::kRamSize - 1)) >> Bus::kCodePageShift];
    Block* b = t ? (*t)[(pc & 0xFFF) >> 2] : nullptr;
    if (!b) b = compile(e, pc);
    c.pc = pc; c.op = b->ops.data();
    return c.op;
}

EeFast::Block* EeFast::compile(EE& e, uint32_t pc) {
    const uint32_t page = (pc & (Bus::kRamSize - 1)) >> Bus::kCodePageShift;
    all.push_back(std::make_unique<Block>());
    Block* b = all.back().get();
    b->pc = pc;
    std::vector<Op>& ops = b->ops;
    auto readOp = [&](uint32_t a) { uint32_t v; std::memcpy(&v, e.bus.ram.data() + (a & (Bus::kRamSize - 1)), 4); return v; };
    auto add = [&](Fn fn, uint16_t d, uint16_t s, uint16_t t, int32_t imm, uint32_t at_) { Op o{}; o.fn = fn; o.d = d; o.s = s; o.t = t; o.imm = imm; o.pc = at_; ops.push_back(o); };
    auto data = [&](uint32_t to, uint32_t count) { add(hExit, 0, 0, 0, static_cast<int32_t>(count), to); };   // read by the record before
    auto links = [&]() { Op o{}; o.fn = hExit; o.a = o.b = nullptr; ops.push_back(o); };
    std::vector<uint32_t> words;                               // straight-line instructions, then the delay slot
    bool pure = true;
    auto put = [&](uint32_t w, uint32_t at_, uint32_t x) {
        Op o{}; o.pc = at_; o.x = static_cast<uint16_t>(x);
        const Class c = recordFor(w, o, e.vu0FlagsRead);
        o.pc = at_; o.x = static_cast<uint16_t>(x);
        if (c == kNone) return;
        if (c != kPlain || (w >> 26) == 0x11 || (w >> 26) == 0x12) pure = false;
        ops.push_back(o);
    };
    uint32_t at_ = pc, n = 0;
    const uint32_t pageEnd = (pc & ~0xFFFu) + 0x1000;
    if (!e.vu0FlagsRead)
        for (uint32_t a = pc, k = 0; a < pageEnd && k <= 128; a += 4, ++k) {
            const uint32_t v = readOp(a);
            if (readsVu0Flags(v)) { e.vu0FlagsRead = true; dropped = 1u << 30; break; }   // translate everything anew, with flags
            if (!straightLine(v)) break;
        }
    enum { End, Branch, Step } kind = End;
    uint32_t w = 0;
    while (at_ < pageEnd && n < 128) {
        w = readOp(at_);
        if (!straightLine(w)) { kind = Branch; break; }
        put(w, at_, n + 1); words.push_back(w);
        ++n; at_ += 4;
    }
    if (kind == Branch) {
        // A branch/jump this engine handles, with a straight-line delay slot in the same page?
        const uint32_t prim = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rdr = (w >> 11) & 31;
        bool ok = at_ + 4 < pageEnd && straightLine(readOp(at_ + 4));
        int cond = -1; bool likely = false, link = false, jumpReg = false; uint32_t linkReg = 31, target = 0;
        const uint32_t btarget = at_ + 4 + (static_cast<uint32_t>(simm(w)) << 2);
        switch (prim) {
        case 0x02: case 0x03: target = (at_ & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2); link = prim == 0x03; break;
        case 0x04: case 0x14: cond = kEq; break;
        case 0x05: case 0x15: cond = kNe; break;
        case 0x06: case 0x16: cond = kLez; break;
        case 0x07: case 0x17: cond = kGtz; break;
        case 0x01:
            if ((rt & ~0x13u) != 0) { ok = false; break; }
            cond = (rt & 1) ? kGez : kLtz; likely = (rt & 2) != 0; link = (rt & 0x10) != 0;
            break;
        case 0x00:
            if ((w & 0x3F) == 0x08) jumpReg = true;
            else if ((w & 0x3F) == 0x09) { jumpReg = true; link = rdr != 0; linkReg = rdr; }
            else ok = false;
            break;
        case 0x11:                                              // BC1F/BC1T/BC1FL/BC1TL
            if (rs == 0x08 && rt < 4) { cond = (rt & 1) ? kTrue1 : kFalse1; likely = (rt & 2) != 0; }
            else ok = false;
            break;
        default: ok = false; break;
        }
        if (prim >= 0x14 && prim <= 0x17) likely = true;
        if (cond >= 0) target = btarget;
        if (!ok) kind = n ? End : Step;
        else {
            const uint32_t slot = readOp(at_ + 4), slotW = writes(slot), done = n + 2;
            const uint32_t next = at_ + 8;
            const uint16_t so = G(rs), to = G(rt);
            words.push_back(slot);
            auto linkOp = [&]() { if (link) add(h1<Li>, G(linkReg), 0, 0, static_cast<int32_t>(at_ + 8), at_); };
            // (a link address is a sign-extended 32-bit value, as Li makes it)
            if (jumpReg) {
                const bool hazard = (link && linkReg == rs) || (slotW && slotW == rs);
                if (hazard) add(h1<SaveJump>, 0, so, 0, 0, at_);
                linkOp();
                put(slot, at_ + 4, 0);
                add(hazard ? static_cast<Fn>(hJumpSaved) : static_cast<Fn>(hJumpReg), 0, so, 0, static_cast<int32_t>(done), at_);
            } else if (cond < 0) {
                linkOp();
                put(slot, at_ + 4, 0);
                add(hGoto, 0, 0, 0, 0, 0); ops.back().a = ops.back().b = nullptr;
                data(target, done);
            } else if (likely) {
                const bool early = link && rs == 31;            // the test needs the old register
                if (link && !early) linkOp();
                add(likelyFn(cond), 0, so, to, 0, at_);
                const size_t test = ops.size() - 1;
                if (early) linkOp();
                put(slot, at_ + 4, 0);
                add(hGoto, 0, 0, 0, 0, 0); ops.back().a = ops.back().b = nullptr;
                data(target, done);
                ops[test].imm = static_cast<int32_t>(ops.size() - test);
                if (early) linkOp();
                add(hGoto, 0, 0, 0, 0, 0); ops.back().a = ops.back().b = nullptr;
                data(next, done - 1);
            } else {
                const bool two = cond == kEq || cond == kNe, fp = cond >= kFalse1;
                const bool hazard = fp ? changesFcr31(slot) : (link && rs == 31) || (slotW && (slotW == rs || (two && slotW == rt)));
                if (hazard) add(condFn<Test>(cond), 0, so, to, 0, at_);
                linkOp();
                put(slot, at_ + 4, 0);
                add(hazard ? static_cast<Fn>(hCond) : branchFn(cond), 0, so, to, 0, at_);
                data(target, done); data(next, done);
                links();
            }
            // A loop on itself?
            if (cond >= 0 && target == pc && !link) {
                auto l = std::make_unique<Loop>();
                l->pc = pc; l->len = done; l->br = static_cast<uint8_t>(cond); l->rs = static_cast<uint8_t>(rs); l->rt = static_cast<uint8_t>(rt);
                bool lin = true;
                for (size_t k = 0; k < words.size(); ++k) {
                    const uint32_t o = words[k], a = (o >> 21) & 31, t = (o >> 16) & 31;
                    const bool post = k == words.size() - 1;
                    if (o == 0) continue;
                    if ((o >> 26) != 0x09 || a != t || !t) { lin = false; break; }
                    bool found = false;
                    for (auto& c : l->counters) if (c.reg == t) { (post ? c.post : c.pre) += simm(o); found = true; }
                    if (!found) l->counters.push_back({static_cast<uint8_t>(t), post ? 0 : simm(o), post ? simm(o) : 0});
                }
                if (lin && !l->counters.empty() && cond < kFalse1) {
                    bool x = false, y = false;
                    for (auto& c : l->counters) { x |= c.reg == rs; y |= c.reg == rt; }
                    l->linear = x && rs != 0 && ((cond != kEq && cond != kNe) || !y);
                }
                l->pure = pure;
                for (uint32_t o : words) if (const uint32_t size = loadSize(o)) l->loads.push_back({static_cast<uint8_t>((o >> 21) & 31), static_cast<uint8_t>(size), simm(o)});
                if (l->linear || l->pure) {
                    Op head{}; head.fn = hLoop; head.a = reinterpret_cast<const Op*>(l.get()); head.b = nullptr;
                    ops.insert(ops.begin(), head);
                    b->loop = std::move(l);
                }
            }
        }
    }
    if (kind == End) { add(hGoto, 0, 0, 0, 0, 0); ops.back().a = ops.back().b = nullptr; data(at_, n); }
    if (kind == Step) { add(hStep, 0, 0, 0, 0, pc); ++e.blockStats.stepRuns; }
    const FuseMap& fm = fusions();
    for (size_t k = 0; k + 1 < ops.size(); ++k) {
        const auto it = fm.find({ops[k].fn, ops[k + 1].fn});
        if (it == fm.end()) continue;
        ops[k].fn = it->second; ++k;
    }
    // Register it: lookup table + the page it was made from.
    auto*& t = table[segmentOf(pc)][page];
    if (!t) t = new std::vector<Block*>(1024, nullptr);
    (*t)[(pc & 0xFFF) >> 2] = b;
    pageBlocks[page].push_back(b);
    e.bus.codePage[page] = 1;
    ++e.blockStats.compiled;
    return b;
}

void EeFast::invalidate(EE& e, uint32_t page) {
    std::vector<Block*> list;
    list.swap(pageBlocks[page]);
    for (Block* b : list) {
        (*table[segmentOf(b->pc)][page])[(b->pc & 0xFFF) >> 2] = nullptr;
        CacheEntry& c = cache[(b->pc >> 2) & (kCache - 1)];
        if (c.pc == b->pc) c = CacheEntry{};
        // Links lead here from now on: to the dispatcher, which translates the code anew.
        // (Only the handler is changed: this very record may be the store that is running.)
        b->ops[0].fn = hDropped;
        droppedAt[b->ops.data()] = b->pc;
        ++dropped; ++e.blockStats.invalidated;
    }
}

void EeFast::clear(EE& e) {
    for (uint32_t pg = 0; pg < Bus::kCodePages; ++pg) {
        if (!pageBlocks[pg].empty()) e.bus.codePage[pg] = 0;
        pageBlocks[pg].clear();
        for (auto& s : table) if (s[pg]) std::fill(s[pg]->begin(), s[pg]->end(), nullptr);
    }
    for (CacheEntry& c : cache) c = CacheEntry{};
    all.clear(); droppedAt.clear(); dropped = 0;
}

// ---- the parts that belong to EE ----

EE::~EE() = default;

void EE::flushBlocks() { if (fast_) fast_->clear(*this); }

void EE::invalidatePage(uint32_t page) {
    if (page >= Bus::kCodePages) return;
    bus.codePage[page] = 0;
    if (fast_) fast_->invalidate(*this, page);
}

void EE::account(uint64_t n) {
    if (cycleRate8 == 8) { instructionCount += n; return; }
    const uint64_t c = cycleFrac8_ + n * cycleRate8;
    instructionCount += c >> 3;
    cycleFrac8_ = static_cast<uint32_t>(c & 7);
}

// Brings instructionCount up to date with the instructions run since the last time.
void EE::syncCount() {
    account(static_cast<uint64_t>(counted_ - left_));
    counted_ = left_;
}

// One interpreter step inside the block engine.
void EE::stepOnce() {
    syncCount();
    const uint64_t before = instructionCount;
    stepSlow();
    if (instructionCount != before) {                          // native routines count themselves
        const int64_t n = static_cast<int64_t>(((instructionCount - before) * 8 + cycleRate8 - 1) / cycleRate8);
        left_ -= n; native_ += n;
    }
    counted_ = left_;
    --left_;
}

void EE::runFast(int64_t instructions) {
    if (!fast_) fast_ = std::make_shared<EeFast>();
    EeFast& f = *fast_;
    if (f.dropped > 4000) f.clear(*this);                      // nothing is running: safe to forget everything
    left_ = counted_ = instructions;
    ranTo_ += instructions;
    uint8_t* ram = bus.ram.data();
    uint8_t* pages = bus.codePage;
    const Op* op = dispatch(this);
    uint64_t cond = 0;
#if EE_THREADED
    op->fn(op, this, ram, pages, cond);
#else
    while (op) op = op->fn(op, this, ram, pages, cond);
#endif
    ranTo_ -= left_;
    syncCount();
}

uint32_t EE::runOneBlock() {
    stop_ = StopReason::None;
    if (nextPc != pc + 4) { stepSlow(); account(1); return 1; }     // in a delay slot: one interpreter step
    oneBlock_ = true; native_ = 0;
    runFast(1);
    oneBlock_ = false;
    return static_cast<uint32_t>(1 - left_ - native_);
}

} // namespace ps2
