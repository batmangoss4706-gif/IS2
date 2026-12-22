#include "ps2core/ee.h"
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <limits>

namespace ps2 {

namespace {
inline uint32_t RS(uint32_t op) { return (op >> 21) & 31; }
inline uint32_t RT(uint32_t op) { return (op >> 16) & 31; }
inline uint32_t RD(uint32_t op) { return (op >> 11) & 31; }
inline uint32_t SA(uint32_t op) { return (op >> 6) & 31; }
inline int32_t  IMM(uint32_t op) { return static_cast<int16_t>(op & 0xFFFF); }
inline uint32_t UIMM(uint32_t op) { return op & 0xFFFF; }
inline uint64_t sext32(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }

// The R5900 FPU is not IEEE: it has no infinities or NaNs and clamps to +-FLT_MAX.
inline float clampf(float f) {
    if (std::isnan(f)) return std::signbit(f) ? -FLT_MAX : FLT_MAX;
    if (std::isinf(f)) return f > 0 ? FLT_MAX : -FLT_MAX;
    return f;
}
// PS2 floats have no infinities, NaNs or denormals: exponent 255 is an ordinary (huge)
// number and exponent 0 is zero. Operands read from registers that were loaded with raw
// bits (LWC1, LQC2, MTC1, VIF unpacks) go through this before arithmetic, like on hardware.
inline float ps2operand(float f) {
    uint32_t u; std::memcpy(&u, &f, 4);
    const uint32_t e = u & 0x7F800000u;
    if (e == 0x7F800000u) u = (u & 0x80000000u) | 0x7F7FFFFFu;
    else if (e == 0) u &= 0x80000000u;
    std::memcpy(&f, &u, 4);
    return f;
}
// DIV/SQRT/RSQRT round to nearest while the rest of the FPU truncates: the double result is
// rounded to a float by hand, whatever the host's rounding mode.
inline float nearestf(double d) {
    if (!(std::fabs(d) < 3.4e38)) return static_cast<float>(d);
    uint64_t u; std::memcpy(&u, &d, 8);
    u = (u + (1ull << 28)) & ~((1ull << 29) - 1);
    std::memcpy(&d, &u, 8);
    return static_cast<float>(d);
}
inline uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
inline float bitsf(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
constexpr uint32_t kFcrCond = 1u << 23;
} // namespace

EE::EE(Bus& b) : bus(b) {
    bus.onCodeWrite = [this](uint32_t page) { invalidatePage(page); };
}

void EE::reset(uint32_t entry) {
    for (auto& r : gpr) r = {};
    hi = lo = {};
    sa = 0;
    for (auto& c : cop0) c = 0;
    cop0[15] = 0x00002E20; // PRId: R5900
    cop0[12] = 0x00010001; // Status: interrupts enabled (IE, EIE), as the kernel starts user threads
    for (auto& f : fpr) f = 0.f;
    acc = 0.f;
    vu0 = VU0{};
    vu0.vf[0][3] = 1.0f;
    vuNoticed_ = 0;
    fcr31 = 0;
    pc = entry;
    nextPc = entry + 4;
    instructionCount = 0;
    errorMessage.clear();
    stop_ = StopReason::None;
}

void EE::fail(const char* what, uint32_t op) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "%s (opcode 0x%08X at pc 0x%08X)", what, op, curPc_);
    errorMessage = buf;
    stop_ = StopReason::Error;
}

namespace {
// SN/newlib stricmp: lower-cases A-Z on both sides, returns the difference of the first
// differing (or terminating) characters.
const uint32_t kStricmpCode[] = {
    0x2408005Au, 0x90870000u, 0x28E20041u, 0x14400004u, 0x24840001u, 0x24E30020u, 0x0107102Au,
    0x0062380Au, 0x90A60000u, 0x28C20041u, 0x14400004u, 0x24A50001u, 0x24C30020u, 0x0106102Au,
    0x0062300Au, 0x10E00003u, 0x00000000u, 0x50E6FFF0u, 0x90870000u, 0x03E00008u, 0x00E61023u};
// SN strcmp returning -1 / 0 / 1.
const uint32_t kStrcmpCode[] = {
    0x10000003u, 0x90A30000u, 0x24A50001u, 0x90A30000u, 0x90820000u, 0x00433023u, 0x14C00003u, 0x00000000u, 0x5460FFF9u,
    0x24840001u, 0x04C10003u, 0x24030001u, 0x10000003u, 0x2406FFFFu, 0x28C20001u, 0x0062300Au, 0x03E00008u, 0x00C0102Du};
constexpr uint32_t kHookOp = 0x3Bu << 26;                 // unused primary opcode on the R5900
// Midnight Club 3's name lookup (calls the stricmp at 0x004328A0).
const uint32_t kMc3FindCode[] = {
    0x27BDFFE0u, 0xFFB10008u, 0xFFBF0010u, 0xFFB00000u, 0x8C900000u, 0x1200000Cu, 0x00A0882Du, 0x8E040000u,
    0x1091000Au, 0x26020004u, 0x0C10CA28u, 0x0220282Du, 0x54400003u, 0x8E10000Cu, 0x10000004u, 0x26020004u,
    0x5600FFF7u, 0x8E040000u, 0x0000102Du, 0xDFB00000u, 0xDFB10008u, 0xDFBF0010u, 0x03E00008u, 0x27BD0020u};
// Midnight Club 3's logf. It doubles its argument until it reaches 1, so a negative one
// (never passed on a real PS2) would loop forever.
const uint32_t kMc3LogfCode[] = {
    0x3C01B586u, 0x342137BDu, 0x44810000u, 0x460C0036u, 0x4500000Au, 0x00000000u, 0x3C013586u, 0x342137BDu,
    0x44810000u, 0x46006036u, 0x00000000u, 0x45000003u, 0x3C020066u, 0x03E00008u, 0xC44041D4u, 0x3C014000u};
struct LibRoutine { const uint32_t* code; size_t bytes; uint32_t id; const char* name; };
const LibRoutine kRoutines[] = {
    {kStricmpCode, sizeof kStricmpCode, 1, "stricmp"},
    {kStrcmpCode, sizeof kStrcmpCode, 2, "strcmp"},
    {kMc3FindCode, sizeof kMc3FindCode, 3, "MC3 name lookup"},
    {kMc3LogfCode, sizeof kMc3LogfCode, 4, "MC3 logf guard"},
};
}

int EE::installLibHooks(uint32_t lo, uint32_t hi, std::string* report) {
    int n = 0;
    lo &= ~3u;
    for (uint32_t a = lo; a + 16 <= hi; a += 4) {
        for (const LibRoutine& r : kRoutines) {
            if (a + r.bytes > hi) continue;
            uint8_t* p = bus.hostPointer(a, static_cast<uint32_t>(r.bytes));
            if (!p || std::memcmp(p, r.code, r.bytes) != 0) continue;
            if (r.id == 3) {                                  // its jal must reach the real stricmp
                const uint8_t* t = bus.hostPointer(0x004328A0u, sizeof kStricmpCode);
                const uint32_t hooked = kHookOp | 1u;
                if (!t || (std::memcmp(t, kStricmpCode, sizeof kStricmpCode) != 0 && std::memcmp(t, &hooked, 4) != 0)) continue;
            }
            const uint32_t hook = kHookOp | r.id;
            std::memcpy(p, &hook, 4);
            ++n;
            if (report) { char b[64]; std::snprintf(b, sizeof b, "[hle] native %s at 0x%08X\n", r.name, a); *report += b; }
            break;
        }
    }
    return n;
}

void EE::hleCall(uint32_t id) {
    if (id == 2) {
        // strcmp(a0, a1) -> -1/0/1, step for step as the original.
        uint32_t a0 = static_cast<uint32_t>(gpr[4].lo), a1 = static_cast<uint32_t>(gpr[5].lo);
        uint64_t n = 2;                                       // b ; lbu v1
        uint32_t c2 = bus.read8(a1), c1;
        int32_t d;
        for (;;) {
            c1 = bus.read8(a0); d = static_cast<int32_t>(c1) - static_cast<int32_t>(c2); n += 4;
            if (d != 0) break;
            if (c2 == 0) { n += 1; break; }                   // bnel not taken (delay slot nullified)
            ++a0; ++a1; c2 = bus.read8(a1); n += 4;           // bnel ; addiu a0 ; addiu a1 ; lbu v1
        }
        n += 2;                                               // bgez ; li v1,1
        uint64_t v0;
        if (d >= 0) { v0 = d < 1; if (!v0) d = 1; n += 2; }   // slti ; movz
        else { v0 = c1; d = -1; n += 2; }                     // b ; li a2,-1
        (void)v0;
        n += 2;                                               // jr ; move v0,a2
        gpr[2].lo = sext32(static_cast<uint32_t>(d));
        gpr[3].lo = 1;
        gpr[4].lo = sext32(a0); gpr[5].lo = sext32(a1);
        gpr[6].lo = sext32(static_cast<uint32_t>(d));
        pc = static_cast<uint32_t>(gpr[31].lo);
        nextPc = pc + 4;
        instructionCount += ((n - 1) * cycleRate8) >> 3;
        return;
    }
    if (id == 3) { nativeListFind(); return; }
    if (id == 4) {                                            // logf: check the argument, then run the original
        gpr[1].lo = sext32(0xB5860000u);                      // the instruction the hook replaced: lui at
        const float x = ps2operand(fpr[12]);
        if (x < -1e-6f) {
            const uint32_t sp = static_cast<uint32_t>(gpr[29].lo);
            if (onNote && logfNotes_ < 20) {
                ++logfNotes_;
                char b[512]; int k = std::snprintf(b, sizeof b, "[ee] logf(%g = %08X) from %08X, f13=%g f20=%g f21=%g f22=%g a0=%08X s0=%08X s1=%08X, stack:",
                    x, fbits(fpr[12]), static_cast<uint32_t>(gpr[31].lo), fpr[13], fpr[20], fpr[21], fpr[22],
                    static_cast<uint32_t>(gpr[4].lo), static_cast<uint32_t>(gpr[16].lo), static_cast<uint32_t>(gpr[17].lo));
                int shown = 0;                                // likely return addresses, nearest first
                for (uint32_t o = 0; o < 0x400 && shown < 10 && k < 480; o += 8) {
                    const uint32_t v = bus.read32(sp + o);
                    if (v >= 0x100000 && v < 0x700000 && !(v & 3) && (bus.read32(v - 8) >> 26) == 3) { k += std::snprintf(b + k, sizeof b - k, " %X", v); ++shown; }
                }
                onNote(std::string(b) + "\n");
            }
            fpr[12] = -x;                                     // carry on with a finite result
        }
        return;
    }
    if (id != 1) { fail("unknown native routine", kHookOp | id); return; }
    const uint64_t n = nativeStricmp();
    pc = static_cast<uint32_t>(gpr[31].lo);
    nextPc = pc + 4;
    instructionCount += ((n - 1) * cycleRate8) >> 3;                                // the run loop counts this one
}

uint64_t EE::nativeStricmp() {
    // stricmp(a0, a1), step for step as the original (registers and instruction count).
    uint32_t a0 = static_cast<uint32_t>(gpr[4].lo), a1 = static_cast<uint32_t>(gpr[5].lo);
    uint64_t v1 = gpr[3].lo;
    uint64_t n = 2;                                           // li t0,90 ; lbu a3
    uint32_t c1 = bus.read8(a0), c2;
    for (;;) {
        ++a0; n += 3;
        if (c1 >= 65) { v1 = sext32(c1 + 32); n += 3; if (c1 <= 90) c1 += 32; }
        c2 = bus.read8(a1); ++a1; n += 4;
        if (c2 >= 65) { v1 = sext32(c2 + 32); n += 3; if (c2 <= 90) c2 += 32; }
        n += 2;                                               // beq a3,zero ; nop
        if (c1 == 0) { n += 2; break; }                       // jr ra ; subu
        if (c1 == c2) { n += 2; c1 = bus.read8(a0); continue; }   // beql ; lbu
        n += 3; break;                                        // beql (not taken) ; jr ; subu
    }
    gpr[2].lo = sext32(c1 - c2);
    gpr[3].lo = v1;
    gpr[4].lo = sext32(a0); gpr[5].lo = sext32(a1);
    gpr[6].lo = c2; gpr[7].lo = c1; gpr[8].lo = 90;
    return n;
}

void EE::nativeListFind() {
    // Midnight Club 3: find(list, name) walks a list of {name, data..., next@12} and
    // returns &node->data for the node whose name is `name` (same pointer, or equal
    // ignoring case via stricmp). Step for step as the original.
    const uint64_t ra0 = gpr[31].lo, s0in = gpr[16].lo, s1in = gpr[17].lo;
    const uint32_t sp = static_cast<uint32_t>(gpr[29].lo) - 32;
    bus.write64(sp + 8, s1in); bus.write64(sp + 16, ra0); bus.write64(sp + 0, s0in);
    uint64_t n = 5;                                           // addiu sp ; sd x3 ; lw s0
    uint32_t s0 = bus.read32(static_cast<uint32_t>(gpr[4].lo));
    const uint64_t s1 = gpr[5].lo;
    uint64_t v0 = 0;
    n += 2;                                                   // beq s0,zero ; move s1,a1
    if (s0 != 0) {
        uint32_t a0 = bus.read32(s0); n += 1;                 // lw a0,0(s0)
        for (;;) {
            n += 2; v0 = sext32(s0 + 4);                      // beq a0,s1 ; addiu v0,s0,4
            gpr[4].lo = sext32(a0);
            if (gpr[4].lo == s1) break;
            n += 2;                                           // jal stricmp ; move a1,s1
            gpr[5].lo = s1;
            gpr[31].lo = sext32(0x0020BF40u);
            n += nativeStricmp();
            n += 1;                                           // bnel v0,zero
            if (gpr[2].lo == 0) { n += 2; v0 = sext32(s0 + 4); break; }   // b ; addiu v0,s0,4
            s0 = bus.read32(s0 + 12); n += 1;                 // lw s0,12(s0)
            n += 1;                                           // bnel s0,zero
            if (s0 == 0) { n += 1; v0 = 0; break; }           // move v0,zero
            a0 = bus.read32(s0); n += 1;                      // lw a0,0(s0)
        }
    } else {
        n += 1; v0 = 0;                                       // move v0,zero
    }
    gpr[16].lo = sext32(s0);                                  // as left in s0 before the restore...
    gpr[2].lo = v0;
    gpr[17].lo = s1;
    // ...then the epilogue reloads s0, s1, ra and pops the frame.
    gpr[16].lo = bus.read64(sp + 0); gpr[17].lo = bus.read64(sp + 8); gpr[31].lo = bus.read64(sp + 16);
    gpr[29].lo = sext32(sp + 32);
    n += 5;                                                   // ld x3 ; jr ra ; addiu sp
    pc = static_cast<uint32_t>(gpr[31].lo);
    nextPc = pc + 4;
    instructionCount += ((n - 1) * cycleRate8) >> 3;
}

__attribute__((always_inline)) inline void EE::execSpecial(uint32_t op) {
    u128& rd = gpr[RD(op)];
    const uint64_t s = gpr[RS(op)].lo, t = gpr[RT(op)].lo;
    const uint32_t s32 = static_cast<uint32_t>(s), t32 = static_cast<uint32_t>(t);
    const uint32_t sh = SA(op);

    switch (op & 0x3F) {
    case 0x00: rd.lo = sext32(t32 << sh); break;                                              // SLL
    case 0x02: rd.lo = sext32(t32 >> sh); break;                                              // SRL
    case 0x03: rd.lo = sext32(static_cast<uint32_t>(static_cast<int32_t>(t32) >> sh)); break; // SRA
    case 0x04: rd.lo = sext32(t32 << (s & 31)); break;                                        // SLLV
    case 0x06: rd.lo = sext32(t32 >> (s & 31)); break;                                        // SRLV
    case 0x07: rd.lo = sext32(static_cast<uint32_t>(static_cast<int32_t>(t32) >> (s & 31))); break; // SRAV
    case 0x08: nextPc = s32; break;                                                           // JR
    case 0x09: {                                                                              // JALR
        uint32_t target = s32; rd.lo = sext32(curPc_ + 8); nextPc = target;
        if (traceCalls) noteCall(curPc_, target);
        break; }
    case 0x0A: if (t == 0) rd.lo = s; break;                                                  // MOVZ
    case 0x0B: if (t != 0) rd.lo = s; break;                                                  // MOVN
    case 0x0C:                                                                                // SYSCALL
        if (onSyscall) onSyscall(*this); else fail("SYSCALL with no handler", op);
        break;
    case 0x0D: stop_ = StopReason::Breakpoint; errorMessage = "BREAK instruction"; break;
    case 0x0F: break;                                                                         // SYNC
    case 0x10: rd.lo = hi.lo; break;                                                          // MFHI
    case 0x11: hi.lo = s; break;                                                              // MTHI
    case 0x12: rd.lo = lo.lo; break;                                                          // MFLO
    case 0x13: lo.lo = s; break;                                                              // MTLO
    case 0x14: rd.lo = t << (s & 63); break;                                                  // DSLLV
    case 0x16: rd.lo = t >> (s & 63); break;                                                  // DSRLV
    case 0x17: rd.lo = static_cast<uint64_t>(static_cast<int64_t>(t) >> (s & 63)); break;     // DSRAV
    case 0x18: {                                                                              // MULT (R5900: also writes rd)
        int64_t r = static_cast<int64_t>(static_cast<int32_t>(s32)) * static_cast<int32_t>(t32);
        lo.lo = sext32(static_cast<uint32_t>(r)); hi.lo = sext32(static_cast<uint32_t>(r >> 32));
        rd.lo = lo.lo; break; }
    case 0x19: {                                                                              // MULTU
        uint64_t r = static_cast<uint64_t>(s32) * t32;
        lo.lo = sext32(static_cast<uint32_t>(r)); hi.lo = sext32(static_cast<uint32_t>(r >> 32));
        rd.lo = lo.lo; break; }
    case 0x1A: {                                                                              // DIV
        int32_t a = static_cast<int32_t>(s32), b = static_cast<int32_t>(t32);
        if (b == 0) { lo.lo = sext32(a < 0 ? 1u : 0xFFFFFFFFu); hi.lo = sext32(s32); }
        else if (a == std::numeric_limits<int32_t>::min() && b == -1) { lo.lo = sext32(s32); hi.lo = 0; }
        else { lo.lo = sext32(static_cast<uint32_t>(a / b)); hi.lo = sext32(static_cast<uint32_t>(a % b)); }
        break; }
    case 0x1B:                                                                                // DIVU
        if (t32 == 0) { lo.lo = sext32(0xFFFFFFFFu); hi.lo = sext32(s32); }
        else { lo.lo = sext32(s32 / t32); hi.lo = sext32(s32 % t32); }
        break;
    // DMULT/DMULTU/DDIV/DDIVU don't exist on a real R5900, but generic 64-bit MIPS
    // compilers emit them, so they're supported for homebrew built with clang/gcc.
    case 0x1C: { __int128 r = static_cast<__int128>(static_cast<int64_t>(s)) * static_cast<int64_t>(t);
                 lo.lo = static_cast<uint64_t>(r); hi.lo = static_cast<uint64_t>(r >> 64); break; }
    case 0x1D: { unsigned __int128 r = static_cast<unsigned __int128>(s) * t;
                 lo.lo = static_cast<uint64_t>(r); hi.lo = static_cast<uint64_t>(r >> 64); break; }
    case 0x1E: {
        int64_t a = static_cast<int64_t>(s), b = static_cast<int64_t>(t);
        if (b == 0) { lo.lo = a < 0 ? 1 : ~0ull; hi.lo = s; }
        else if (a == std::numeric_limits<int64_t>::min() && b == -1) { lo.lo = s; hi.lo = 0; }
        else { lo.lo = static_cast<uint64_t>(a / b); hi.lo = static_cast<uint64_t>(a % b); }
        break; }
    case 0x1F:
        if (t == 0) { lo.lo = ~0ull; hi.lo = s; } else { lo.lo = s / t; hi.lo = s % t; }
        break;
    case 0x20:                                                                                // ADD (no overflow trap yet)
    case 0x21: rd.lo = sext32(s32 + t32); break;                                              // ADDU
    case 0x22:                                                                                // SUB
    case 0x23: rd.lo = sext32(s32 - t32); break;                                              // SUBU
    case 0x24: rd.lo = s & t; break;                                                          // AND
    case 0x25: rd.lo = s | t; break;                                                          // OR
    case 0x26: rd.lo = s ^ t; break;                                                          // XOR
    case 0x27: rd.lo = ~(s | t); break;                                                       // NOR
    case 0x28: rd.lo = sa; break;                                                             // MFSA
    case 0x29: sa = s; break;                                                                 // MTSA
    case 0x2A: rd.lo = static_cast<int64_t>(s) < static_cast<int64_t>(t); break;              // SLT
    case 0x2B: rd.lo = s < t; break;                                                          // SLTU
    case 0x2C:                                                                                // DADD
    case 0x2D: rd.lo = s + t; break;                                                          // DADDU
    case 0x2E:                                                                                // DSUB
    case 0x2F: rd.lo = s - t; break;                                                          // DSUBU
    case 0x30: if (static_cast<int64_t>(s) >= static_cast<int64_t>(t)) fail("trap (TGE)", op); break;
    case 0x31: if (s >= t) fail("trap (TGEU)", op); break;
    case 0x32: if (static_cast<int64_t>(s) < static_cast<int64_t>(t)) fail("trap (TLT)", op); break;
    case 0x33: if (s < t) fail("trap (TLTU)", op); break;
    case 0x34: if (s == t) fail("trap (TEQ) - usually a divide by zero in the game", op); break;
    case 0x36: if (s != t) fail("trap (TNE)", op); break;
    case 0x38: rd.lo = t << sh; break;                                                        // DSLL
    case 0x3A: rd.lo = t >> sh; break;                                                        // DSRL
    case 0x3B: rd.lo = static_cast<uint64_t>(static_cast<int64_t>(t) >> sh); break;           // DSRA
    case 0x3C: rd.lo = t << (sh + 32); break;                                                 // DSLL32
    case 0x3E: rd.lo = t >> (sh + 32); break;                                                 // DSRL32
    case 0x3F: rd.lo = static_cast<uint64_t>(static_cast<int64_t>(t) >> (sh + 32)); break;    // DSRA32
    default: fail("unknown SPECIAL instruction", op); break;
    }
}

__attribute__((always_inline)) inline void EE::step() {
    curPc_ = pc;
    if (__builtin_expect(pc == watchTarget_ || watchRetCount_, 0)) {
    if (pc == watchTarget_) {                                   // a watched function was entered
        watchTarget_ = 0xFFFFFFFFu;
        if (onWatchedCall) onWatchedCall(watchSite_, pc, watchedCalls[pc]);
        if (watchRetCount_ < 16) watchRets_[watchRetCount_++] = {static_cast<uint32_t>(gpr[31].lo), pc};
    } else if (watchRetCount_ && pc == watchRets_[watchRetCount_ - 1].ra) {   // ...and returned
        --watchRetCount_;
        if (onWatchedReturn) onWatchedReturn(watchRets_[watchRetCount_].target, gpr[2].lo);
    }
    }
    if (__builtin_expect(pc & 3, 0)) { fail("misaligned instruction fetch", 0); return; }
    const uint32_t op = bus.read32(pc);
    pc = nextPc;
    nextPc += 4;
    execOp(op);
}

// One instruction, already fetched (pc/nextPc already advanced past it).
__attribute__((always_inline)) inline void EE::execOp(uint32_t op) {
    u128& rt = gpr[RT(op)];
    const u128& rs = gpr[RS(op)];
    const uint32_t addr = static_cast<uint32_t>(rs.lo) + static_cast<uint32_t>(IMM(op));

    switch (op >> 26) {
    case 0x00: execSpecial(op); break;
    case 0x01: execRegimm(op); break;
    case 0x02: nextPc = (curPc_ & 0xF0000000u) | ((op & 0x03FFFFFFu) << 2); break;          // J
    case 0x03: gpr[31].lo = sext32(curPc_ + 8);                                                       // JAL
               nextPc = (curPc_ & 0xF0000000u) | ((op & 0x03FFFFFFu) << 2);
               if (traceCalls) noteCall(curPc_, nextPc);
               break;
    case 0x04: branch(rs.lo == rt.lo, op, false); break;                                      // BEQ
    case 0x05: branch(rs.lo != rt.lo, op, false); break;                                      // BNE
    case 0x06: branch(static_cast<int64_t>(rs.lo) <= 0, op, false); break;                    // BLEZ
    case 0x07: branch(static_cast<int64_t>(rs.lo) > 0, op, false); break;                     // BGTZ
    case 0x08:                                                                                // ADDI (no overflow trap yet)
    case 0x09: rt.lo = sext32(static_cast<uint32_t>(rs.lo) + IMM(op)); break;                 // ADDIU
    case 0x0A: rt.lo = static_cast<int64_t>(rs.lo) < static_cast<int64_t>(IMM(op)); break;   // SLTI
    case 0x0B: rt.lo = rs.lo < static_cast<uint64_t>(static_cast<int64_t>(IMM(op))); break;   // SLTIU
    case 0x0C: rt.lo = rs.lo & UIMM(op); break;                                               // ANDI
    case 0x0D: rt.lo = rs.lo | UIMM(op); break;                                               // ORI
    case 0x0E: rt.lo = rs.lo ^ UIMM(op); break;                                               // XORI
    case 0x0F: rt.lo = sext32(UIMM(op) << 16); break;                                         // LUI
    case 0x10: execCop0(op); break;
    case 0x11: execCop1(op); break;
    case 0x12: execCop2(op); break;
    case 0x14: branch(rs.lo == rt.lo, op, true); break;                                       // BEQL
    case 0x15: branch(rs.lo != rt.lo, op, true); break;                                       // BNEL
    case 0x16: branch(static_cast<int64_t>(rs.lo) <= 0, op, true); break;                     // BLEZL
    case 0x17: branch(static_cast<int64_t>(rs.lo) > 0, op, true); break;                      // BGTZL
    case 0x18:                                                                                // DADDI
    case 0x19: rt.lo = rs.lo + static_cast<uint64_t>(static_cast<int64_t>(IMM(op))); break;   // DADDIU
    case 0x1A: {                                                                              // LDL
        uint32_t s = addr & 7; uint64_t mem = bus.read64(addr & ~7u);
        uint64_t mask = s == 7 ? 0 : (~0ull >> (8 * (s + 1)));
        rt.lo = (rt.lo & mask) | (mem << (56 - 8 * s));
        break; }
    case 0x1B: {                                                                              // LDR
        uint32_t s = addr & 7; uint64_t mem = bus.read64(addr & ~7u);
        uint64_t mask = s == 0 ? 0 : (~0ull << (8 * (8 - s)));
        rt.lo = (rt.lo & mask) | (mem >> (8 * s));
        break; }
    case 0x1C: execMmi(op); break;
    case 0x3B: hleCall(op & 0xFFFF); break;                                                   // native library routine
    case 0x1E: { uint32_t a = addr & ~15u; rt.lo = bus.read64(a); rt.hi = bus.read64(a + 8); break; } // LQ
    case 0x1F: { uint32_t a = addr & ~15u; bus.write64(a, rt.lo); bus.write64(a + 8, rt.hi); break; } // SQ
    case 0x20: rt.lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(bus.read8(addr)))); break;   // LB
    case 0x21: rt.lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(bus.read16(addr)))); break; // LH
    case 0x22: {                                                                              // LWL
        static const uint32_t mask[4] = {0x00FFFFFF, 0x0000FFFF, 0x000000FF, 0x00000000};
        static const uint32_t sh[4] = {24, 16, 8, 0};
        uint32_t s = addr & 3; uint32_t mem = bus.read32(addr & ~3u);
        rt.lo = sext32((static_cast<uint32_t>(rt.lo) & mask[s]) | (mem << sh[s]));
        break; }
    case 0x23: rt.lo = sext32(bus.read32(addr)); break;                                       // LW
    case 0x24: rt.lo = bus.read8(addr); break;                                                // LBU
    case 0x25: rt.lo = bus.read16(addr); break;                                               // LHU
    case 0x26: {                                                                              // LWR
        static const uint32_t mask[4] = {0x00000000, 0xFF000000, 0xFFFF0000, 0xFFFFFF00};
        static const uint32_t sh[4] = {0, 8, 16, 24};
        uint32_t s = addr & 3; uint32_t mem = bus.read32(addr & ~3u);
        uint32_t v = (static_cast<uint32_t>(rt.lo) & mask[s]) | (mem >> sh[s]);
        if (s == 0) rt.lo = sext32(v);
        else rt.lo = (rt.lo & 0xFFFFFFFF00000000ull) | v;
        break; }
    case 0x27: rt.lo = bus.read32(addr); break;                                               // LWU
    case 0x28: bus.write8(addr, static_cast<uint8_t>(rt.lo)); break;                          // SB
    case 0x29: bus.write16(addr, static_cast<uint16_t>(rt.lo)); break;                        // SH
    case 0x2A: {                                                                              // SWL
        static const uint32_t mask[4] = {0xFFFFFF00, 0xFFFF0000, 0xFF000000, 0x00000000};
        static const uint32_t sh[4] = {24, 16, 8, 0};
        uint32_t s = addr & 3; uint32_t mem = bus.read32(addr & ~3u);
        bus.write32(addr & ~3u, (static_cast<uint32_t>(rt.lo) >> sh[s]) | (mem & mask[s]));
        break; }
    case 0x2B: bus.write32(addr, static_cast<uint32_t>(rt.lo)); break;                        // SW
    case 0x2C: {                                                                              // SDL
        uint32_t s = addr & 7; uint64_t mem = bus.read64(addr & ~7u);
        uint64_t mask = s == 7 ? 0 : (~0ull << (8 * (s + 1)));
        bus.write64(addr & ~7u, (rt.lo >> (56 - 8 * s)) | (mem & mask));
        break; }
    case 0x2D: {                                                                              // SDR
        uint32_t s = addr & 7; uint64_t mem = bus.read64(addr & ~7u);
        uint64_t mask = s == 0 ? 0 : (~0ull >> (8 * (8 - s)));
        bus.write64(addr & ~7u, (rt.lo << (8 * s)) | (mem & mask));
        break; }
    case 0x2E: {                                                                              // SWR
        static const uint32_t mask[4] = {0x00000000, 0x000000FF, 0x0000FFFF, 0x00FFFFFF};
        static const uint32_t sh[4] = {0, 8, 16, 24};
        uint32_t s = addr & 3; uint32_t mem = bus.read32(addr & ~3u);
        bus.write32(addr & ~3u, (static_cast<uint32_t>(rt.lo) << sh[s]) | (mem & mask[s]));
        break; }
    case 0x2F: break;                                                                         // CACHE
    case 0x31: fpr[RT(op)] = bitsf(bus.read32(addr)); break;                                  // LWC1
    case 0x33: break;                                                                         // PREF
    case 0x36: {                                                                              // LQC2
        uint32_t a = addr & ~15u;
        if (RT(op)) {
            uint32_t w[4] = {bus.read32(a), bus.read32(a + 4), bus.read32(a + 8), bus.read32(a + 12)};
            std::memcpy(vu0.vf[RT(op)], w, 16);
        }
        break; }
    case 0x37: rt.lo = bus.read64(addr); break;                                               // LD
    case 0x39: bus.write32(addr, fbits(fpr[RT(op)])); break;                                  // SWC1
    case 0x3E: {                                                                              // SQC2
        uint32_t a = addr & ~15u, w[4];
        std::memcpy(w, vu0.vf[RT(op)], 16);
        for (int k = 0; k < 4; ++k) bus.write32(a + k * 4, w[k]);
        break; }
    case 0x3F: bus.write64(addr, rt.lo); break;                                               // SD
    default: fail("unknown instruction", op); break;
    }
    gpr[0] = {};
}

StopReason EE::run(uint64_t maxInstructions) {
    if (stop_ == StopReason::Error || stop_ == StopReason::Exit) return stop_;
    stop_ = StopReason::None;
    if (blockEngine && !diagnosticsOn()) {
        const uint64_t start = instructionCount;
        Block* prev = nullptr;
        while (instructionCount - start < maxInstructions && stop_ == StopReason::None) {
            if (nextPc != pc + 4) { step(); account(1); prev = nullptr; continue; }   // a delay slot left by the interpreter
            Block* b = nextBlock(prev);
            if (!b) { step(); account(1); prev = nullptr; continue; }
            budgetLeft_ = maxInstructions - (instructionCount - start);
            execBlock(b);
            prev = b;                       // a dropped block is only freed after run(), and its links are stale
        }
        freeDead();
        return stop_ == StopReason::None ? StopReason::Budget : stop_;
    }
    // maxInstructions is a cycle budget; each instruction costs cycleRate8/8 cycles.
    if (cycleRate8 == 8) {
        for (uint64_t i = 0; i < maxInstructions && stop_ == StopReason::None; ++i) {
            step();
            ++instructionCount;
        }
    } else {
        const uint64_t start = instructionCount;
        while (instructionCount - start < maxInstructions && stop_ == StopReason::None) {
            step();
            cycleFrac8_ += cycleRate8;
            instructionCount += cycleFrac8_ >> 3;
            cycleFrac8_ &= 7;
        }
    }
    return stop_ == StopReason::None ? StopReason::Budget : stop_;
}

void EE::branch(bool taken, uint32_t op, bool likely) {
    if (taken) {
        nextPc = curPc_ + 4 + (static_cast<uint32_t>(IMM(op)) << 2);
    } else if (likely) {
        // "Likely" branches nullify the delay slot when not taken.
        pc = nextPc;
        nextPc = pc + 4;
    }
}



void EE::execRegimm(uint32_t op) {
    const int64_t s = static_cast<int64_t>(gpr[RS(op)].lo);
    const int64_t imm = IMM(op);
    switch (RT(op)) {
    case 0x00: branch(s < 0, op, false); break;                                              // BLTZ
    case 0x01: branch(s >= 0, op, false); break;                                             // BGEZ
    case 0x02: branch(s < 0, op, true); break;                                               // BLTZL
    case 0x03: branch(s >= 0, op, true); break;                                              // BGEZL
    case 0x08: if (s >= imm) fail("trap (TGEI)", op); break;
    case 0x09: if (static_cast<uint64_t>(s) >= static_cast<uint64_t>(imm)) fail("trap (TGEIU)", op); break;
    case 0x0A: if (s < imm) fail("trap (TLTI)", op); break;
    case 0x0B: if (static_cast<uint64_t>(s) < static_cast<uint64_t>(imm)) fail("trap (TLTIU)", op); break;
    case 0x0C: if (s == imm) fail("trap (TEQI)", op); break;
    case 0x0E: if (s != imm) fail("trap (TNEI)", op); break;
    case 0x10: gpr[31].lo = sext32(curPc_ + 8); branch(s < 0, op, false); break;                     // BLTZAL
    case 0x11: gpr[31].lo = sext32(curPc_ + 8); branch(s >= 0, op, false); break;                    // BGEZAL
    case 0x12: gpr[31].lo = sext32(curPc_ + 8); branch(s < 0, op, true); break;                      // BLTZALL
    case 0x13: gpr[31].lo = sext32(curPc_ + 8); branch(s >= 0, op, true); break;                     // BGEZALL
    case 0x18: sa = (static_cast<uint64_t>(s) ^ static_cast<uint64_t>(imm)) & 15; break;      // MTSAB (bytes)
    case 0x19: sa = ((static_cast<uint64_t>(s) ^ static_cast<uint64_t>(imm)) & 7) << 1; break; // MTSAH (halfwords -> bytes)
    default: fail("unknown REGIMM instruction", op); break;
    }
}

void EE::execCop0(uint32_t op) {
    switch (RS(op)) {
    case 0x00: {                                                                             // MFC0
        uint32_t r = RD(op);
        uint32_t v = (r == 9) ? static_cast<uint32_t>(instructionCount) : cop0[r];
        gpr[RT(op)].lo = sext32(v);
        break; }
    case 0x04:                                                                               // MTC0
        cop0[RD(op)] = static_cast<uint32_t>(gpr[RT(op)].lo);
        if (RD(op) == 12 && onInterruptEnable) onInterruptEnable();
        break;
    case 0x10:                                                                               // CO: TLB ops, ERET, EI, DI
        switch (op & 0x3F) {
        case 0x18: {                                                                         // ERET
            // Return to ErrorEPC if ERL is set, otherwise to EPC, and leave the
            // error/exception level. Games use this to drop back from kernel mode.
            uint32_t& status = cop0[12];
            uint32_t target;
            if (status & 4) { target = cop0[30]; status &= ~4u; }
            else { target = cop0[14]; status &= ~2u; }
            pc = target;              // ERET has no delay slot
            nextPc = target + 4;
            if (onInterruptEnable) onInterruptEnable();
            break; }
        case 0x38:                                                                           // EI (sets EIE)
            cop0[12] |= 1u << 16;
            if (onInterruptEnable) onInterruptEnable();
            break;
        case 0x39: cop0[12] &= ~(1u << 16); break;                                           // DI
        default: break; // TLBR/TLBWI/TLBWR/TLBP: harmless no-ops (no TLB emulation needed yet)
        }
        break;
    default: fail("COP0 instruction not emulated yet", op); break;
    }
}

void EE::execCop1(uint32_t op) {
    const uint32_t fmt = RS(op);
    const uint32_t ft = RT(op), fs = RD(op), fd = SA(op);
    switch (fmt) {
    case 0x00: gpr[ft].lo = sext32(fbits(fpr[fs])); return;                                  // MFC1
    case 0x02: gpr[ft].lo = sext32(fs == 31 ? fcr31 : (fs == 0 ? 0x2E00u : 0u)); return;     // CFC1
    case 0x04: fpr[fs] = bitsf(static_cast<uint32_t>(gpr[ft].lo)); return;                   // MTC1
    case 0x06: if (fs == 31) fcr31 = static_cast<uint32_t>(gpr[ft].lo); return;              // CTC1
    case 0x08: {                                                                             // BC1F/BC1T/BC1FL/BC1TL
        bool c = (fcr31 & kFcrCond) != 0;
        switch (ft) {
        case 0: branch(!c, op, false); break;
        case 1: branch(c, op, false); break;
        case 2: branch(!c, op, true); break;
        case 3: branch(c, op, true); break;
        default: fail("unknown BC1 instruction", op); break;
        }
        return; }
    case 0x14:                                                                               // W format
        if ((op & 0x3F) == 0x20) { fpr[fd] = static_cast<float>(static_cast<int32_t>(fbits(fpr[fs]))); return; } // CVT.S.W
        fail("unknown COP1.W instruction", op); return;
    case 0x10: break;                                                                        // S format, below
    default: fail("unknown COP1 instruction", op); return;
    }

    const float a = ps2operand(fpr[fs]), b = ps2operand(fpr[ft]);
    acc = ps2operand(acc);
    auto setCond = [&](bool c) { if (c) fcr31 |= kFcrCond; else fcr31 &= ~kFcrCond; };
    switch (op & 0x3F) {
    case 0x00: fpr[fd] = clampf(a + b); break;                                               // ADD.S
    case 0x01: fpr[fd] = clampf(a - b); break;                                               // SUB.S
    case 0x02: fpr[fd] = clampf(a * b); break;                                               // MUL.S
    case 0x03: fpr[fd] = b == 0.f ? (std::signbit(a) != std::signbit(b) ? -FLT_MAX : FLT_MAX)
                                  : clampf(nearestf(static_cast<double>(a) / b)); break;                                    // DIV.S
    case 0x04: fpr[fd] = nearestf(std::sqrt(std::fabs(static_cast<double>(b)))); break;                                     // SQRT.S
    case 0x05: fpr[fd] = std::fabs(a); break;                                                // ABS.S
    case 0x06: fpr[fd] = a; break;                                                           // MOV.S
    case 0x07: fpr[fd] = -a; break;                                                          // NEG.S
    // ROUND/TRUNC/CEIL/FLOOR.W.S are not R5900 instructions (games use CVT.W.S),
    // but standard MIPS compilers emit them, so homebrew built with clang needs them.
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: {
        float r = (op & 0x3F) == 0x0C ? std::nearbyint(a) : (op & 0x3F) == 0x0D ? std::trunc(a)
                : (op & 0x3F) == 0x0E ? std::ceil(a) : std::floor(a);
        int32_t v = r >= 2147483648.0f ? std::numeric_limits<int32_t>::max()
                  : r <= -2147483648.0f ? std::numeric_limits<int32_t>::min() : static_cast<int32_t>(r);
        fpr[fd] = bitsf(static_cast<uint32_t>(v));
        break; }
    case 0x16: fpr[fd] = clampf(nearestf(a / std::sqrt(std::fabs(static_cast<double>(b))))); break;                         // RSQRT.S
    case 0x18: acc = clampf(a + b); break;                                                   // ADDA.S
    case 0x19: acc = clampf(a - b); break;                                                   // SUBA.S
    case 0x1A: acc = clampf(a * b); break;                                                   // MULA.S
    case 0x1C: fpr[fd] = clampf(acc + a * b); break;                                         // MADD.S
    case 0x1D: fpr[fd] = clampf(acc - a * b); break;                                         // MSUB.S
    case 0x1E: acc = clampf(acc + a * b); break;                                             // MADDA.S
    case 0x1F: acc = clampf(acc - a * b); break;                                             // MSUBA.S
    case 0x24: {                                                                             // CVT.W.S (truncates, saturates)
        int32_t v;
        if (a >= 2147483648.0f) v = std::numeric_limits<int32_t>::max();
        else if (a <= -2147483648.0f) v = std::numeric_limits<int32_t>::min();
        else v = static_cast<int32_t>(a);
        fpr[fd] = bitsf(static_cast<uint32_t>(v));
        break; }
    case 0x28: fpr[fd] = a > b ? a : b; break;                                               // MAX.S
    case 0x29: fpr[fd] = a < b ? a : b; break;                                               // MIN.S
    // C.cond.S: bit 1 = equal, bit 2 = less. The R5900 has no NaNs, so the
    // "unordered" variants clang emits behave like the ordered ones.
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F: {
        uint32_t c = op & 0x3F;
        setCond(((c & 4) && a < b) || ((c & 2) && a == b));
        break; }
    default: fail("unknown COP1.S instruction", op); break;
    }
}


// ============================================================================
// Block engine
//
// A block is straight-line code decoded once: up to the first branch/jump (plus
// its delay slot), an instruction that must run through the interpreter (SYSCALL,
// COP0, traps, native hooks, unusual branches), or the end of a 4 KB page. Each
// instruction becomes an 8-byte record: a handler number and the instruction word
// (small, so decoded code stays in the CPU caches). Everything is cycle-for-cycle and
// result-for-result the same as step(): the cycle count is added in one go per block
// (the same total), and instructions that read it (MFC0 Count, SYSCALL...) run
// through the interpreter after it is added. Writes to a RAM page that blocks were
// made from drop those blocks. Blocks remember the block that followed them.
// ============================================================================

namespace {
enum H : uint16_t {
    hGeneric, hNop, hAddiu, hDaddiu, hSlti, hSltiu, hAndi, hOri, hXori, hLui,
    hSll, hSrl, hSra, hSllv, hSrlv, hSrav, hAddu, hSubu, hAnd, hOr, hXor, hNor, hSlt, hSltu,
    hDaddu, hDsubu, hDsll, hDsrl, hDsra, hDsll32, hDsrl32, hDsra32, hMovz, hMovn, hMfhi, hMflo,
    hLb, hLbu, hLh, hLhu, hLw, hLwu, hLd, hLq, hSb, hSh, hSw, hSd, hSq, hLwc1, hSwc1, hCount
};
inline bool isStoreH(uint16_t h) { return (h >= hSb && h <= hSq) || h == hSwc1; }
inline uint32_t loadSize(uint16_t h) {
    switch (h) {
    case hLb: case hLbu: return 1; case hLh: case hLhu: return 2;
    case hLw: case hLwu: case hLwc1: return 4; case hLd: return 8; case hLq: return 16;
    default: return 0;
    }
}
} // namespace

struct EE::Block {
    uint32_t pc = 0, endPc = 0;          // first instruction; first one after the straight part
    enum Kind : uint8_t { End, Branch, Step } kind = End;
    enum Br : uint8_t { BEQ, BNE, BLEZ, BGTZ, BLTZ, BGEZ, J, JAL, JR, JALR, BC1F, BC1T } br = BEQ;
    bool likely = false, link = false, hasGeneric = false, dead = false;
    uint8_t rs = 0, rt = 0, rd = 0;
    uint16_t n = 0;                      // straight-line records; recs[n] is the delay slot
    uint32_t branchPc = 0, target = 0;
    std::vector<BlockRec> recs;
    uint32_t page = ~0u;
    // The blocks that followed this one last time (taken / not taken).
    Block* next[2] = {nullptr, nullptr};
    uint32_t nextPc[2] = {~0u, ~0u};
    uint32_t nextGen = 0;
    // Loops that branch back to their own start:
    //  - counting loops (only NOPs and `addiu r,r,imm`, exiting on a counter test) are
    //    advanced many iterations at once, with exactly the interpreter's results;
    //  - "pure" loops (no stores) that come back to the same registers each time are
    //    waiting for something outside: their iterations are skipped to the budget end.
    bool selfLoop = false, pure = false, linear = false;
    uint8_t fixFails = 0;
    struct Counter { uint8_t reg; int32_t pre, post; };   // increments before/after the branch test
    std::vector<Counter> counters;
};

struct BlockOps {
    using F = void (*)(EE&, uint32_t);
    static uint32_t rsOf(uint32_t op) { return (op >> 21) & 31; }
    static uint32_t rtOf(uint32_t op) { return (op >> 16) & 31; }
    static uint32_t rdOf(uint32_t op) { return (op >> 11) & 31; }
    static uint32_t saOf(uint32_t op) { return (op >> 6) & 31; }
    static int32_t immOf(uint32_t op) { return static_cast<int16_t>(op & 0xFFFF); }
    // curPc_ holds the instruction's address when a generic record runs.
    static void generic(EE& e, uint32_t op) { e.pc = e.curPc_ + 4; e.nextPc = e.curPc_ + 8; e.execOp(op); }
    static void nop(EE&, uint32_t) {}
    static void addiu(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = sext32(static_cast<uint32_t>(e.gpr[rsOf(op)].lo) + static_cast<uint32_t>(immOf(op))); }
    static void daddiu(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.gpr[rsOf(op)].lo + static_cast<uint64_t>(static_cast<int64_t>(immOf(op))); }
    static void slti(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = static_cast<int64_t>(e.gpr[rsOf(op)].lo) < static_cast<int64_t>(immOf(op)); }
    static void sltiu(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.gpr[rsOf(op)].lo < static_cast<uint64_t>(static_cast<int64_t>(immOf(op))); }
    static void andi(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.gpr[rsOf(op)].lo & (op & 0xFFFF); }
    static void ori(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.gpr[rsOf(op)].lo | (op & 0xFFFF); }
    static void xori(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.gpr[rsOf(op)].lo ^ (op & 0xFFFF); }
    static void lui(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = sext32((op & 0xFFFF) << 16); }
#define PS2_RR(name, expr) static void name(EE& e, uint32_t op) { const uint64_t s = e.gpr[rsOf(op)].lo, t = e.gpr[rtOf(op)].lo; \
        const uint32_t sa = saOf(op); (void)s; (void)t; (void)sa; e.gpr[rdOf(op)].lo = (expr); }
    PS2_RR(sll,  sext32(static_cast<uint32_t>(t) << sa))
    PS2_RR(srl,  sext32(static_cast<uint32_t>(t) >> sa))
    PS2_RR(sra,  sext32(static_cast<uint32_t>(static_cast<int32_t>(static_cast<uint32_t>(t)) >> sa)))
    PS2_RR(sllv, sext32(static_cast<uint32_t>(t) << (s & 31)))
    PS2_RR(srlv, sext32(static_cast<uint32_t>(t) >> (s & 31)))
    PS2_RR(srav, sext32(static_cast<uint32_t>(static_cast<int32_t>(static_cast<uint32_t>(t)) >> (s & 31))))
    PS2_RR(addu, sext32(static_cast<uint32_t>(s) + static_cast<uint32_t>(t)))
    PS2_RR(subu, sext32(static_cast<uint32_t>(s) - static_cast<uint32_t>(t)))
    PS2_RR(and_, s & t)
    PS2_RR(or_,  s | t)
    PS2_RR(xor_, s ^ t)
    PS2_RR(nor_, ~(s | t))
    PS2_RR(slt,  static_cast<uint64_t>(static_cast<int64_t>(s) < static_cast<int64_t>(t)))
    PS2_RR(sltu, static_cast<uint64_t>(s < t))
    PS2_RR(daddu, s + t)
    PS2_RR(dsubu, s - t)
    PS2_RR(dsll, t << sa)
    PS2_RR(dsrl, t >> sa)
    PS2_RR(dsra, static_cast<uint64_t>(static_cast<int64_t>(t) >> sa))
    PS2_RR(dsll32, t << (sa + 32))
    PS2_RR(dsrl32, t >> (sa + 32))
    PS2_RR(dsra32, static_cast<uint64_t>(static_cast<int64_t>(t) >> (sa + 32)))
#undef PS2_RR
    static void movz(EE& e, uint32_t op) { if (e.gpr[rtOf(op)].lo == 0) e.gpr[rdOf(op)].lo = e.gpr[rsOf(op)].lo; }
    static void movn(EE& e, uint32_t op) { if (e.gpr[rtOf(op)].lo != 0) e.gpr[rdOf(op)].lo = e.gpr[rsOf(op)].lo; }
    static void mfhi(EE& e, uint32_t op) { e.gpr[rdOf(op)].lo = e.hi.lo; }
    static void mflo(EE& e, uint32_t op) { e.gpr[rdOf(op)].lo = e.lo.lo; }
    static uint32_t ea(EE& e, uint32_t op) { return static_cast<uint32_t>(e.gpr[rsOf(op)].lo) + static_cast<uint32_t>(immOf(op)); }
    static void lb(EE& e, uint32_t op)  { e.gpr[rtOf(op)].lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(e.bus.read8(ea(e, op))))); }
    static void lbu(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.bus.read8(ea(e, op)); }
    static void lh(EE& e, uint32_t op)  { e.gpr[rtOf(op)].lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(e.bus.read16(ea(e, op))))); }
    static void lhu(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.bus.read16(ea(e, op)); }
    static void lw(EE& e, uint32_t op)  { e.gpr[rtOf(op)].lo = sext32(e.bus.read32(ea(e, op))); }
    static void lwu(EE& e, uint32_t op) { e.gpr[rtOf(op)].lo = e.bus.read32(ea(e, op)); }
    static void ld(EE& e, uint32_t op)  { e.gpr[rtOf(op)].lo = e.bus.read64(ea(e, op)); }
    static void lq(EE& e, uint32_t op)  { const uint32_t a = ea(e, op) & ~15u; e.gpr[rtOf(op)].lo = e.bus.read64(a); e.gpr[rtOf(op)].hi = e.bus.read64(a + 8); }
    static void sb(EE& e, uint32_t op)  { e.bus.write8(ea(e, op), static_cast<uint8_t>(e.gpr[rtOf(op)].lo)); }
    static void sh(EE& e, uint32_t op)  { e.bus.write16(ea(e, op), static_cast<uint16_t>(e.gpr[rtOf(op)].lo)); }
    static void sw(EE& e, uint32_t op)  { e.bus.write32(ea(e, op), static_cast<uint32_t>(e.gpr[rtOf(op)].lo)); }
    static void sd(EE& e, uint32_t op)  { e.bus.write64(ea(e, op), e.gpr[rtOf(op)].lo); }
    static void sq(EE& e, uint32_t op)  { const uint32_t a = ea(e, op) & ~15u; e.bus.write64(a, e.gpr[rtOf(op)].lo); e.bus.write64(a + 8, e.gpr[rtOf(op)].hi); }
    static void lwc1(EE& e, uint32_t op) { e.fpr[rtOf(op)] = bitsf(e.bus.read32(ea(e, op))); }
    static void swc1(EE& e, uint32_t op) { e.bus.write32(ea(e, op), fbits(e.fpr[rtOf(op)])); }

    static constexpr F table[hCount] = {
        generic, nop, addiu, daddiu, slti, sltiu, andi, ori, xori, lui,
        sll, srl, sra, sllv, srlv, srav, addu, subu, and_, or_, xor_, nor_, slt, sltu,
        daddu, dsubu, dsll, dsrl, dsra, dsll32, dsrl32, dsra32, movz, movn, mfhi, mflo,
        lb, lbu, lh, lhu, lw, lwu, ld, lq, sb, sh, sw, sd, sq, lwc1, swc1};
    static uint16_t handlerFor(uint32_t op);
};

namespace {
// Instructions that may sit inside a block (no control flow, nothing that reads the
// cycle count or changes the CPU mode, nothing that can trap).
bool straightLine(uint32_t op) {
    switch (op >> 26) {
    case 0x00: {
        const uint32_t f = op & 0x3F;
        if (f == 0x08 || f == 0x09 || f == 0x0C || f == 0x0D) return false;     // JR JALR SYSCALL BREAK
        if (f >= 0x30 && f <= 0x36) return false;                                // traps
        return true; }
    case 0x01: return RT(op) == 0x18 || RT(op) == 0x19;                          // MTSAB/MTSAH only
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F:
    case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1E: case 0x1F:
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F:
    case 0x31: case 0x33: case 0x36: case 0x37: case 0x39: case 0x3E: case 0x3F:
        return true;
    case 0x11: return RS(op) != 0x08;                                            // COP1 except BC1x
    case 0x12: return RS(op) != 0x08;                                            // COP2 except BC2x
    default: return false;                                                       // COP0, J/JAL/branches, HLE hooks, unknown
    }
}
} // namespace

// The handler for a straight-line instruction (hGeneric: the interpreter's code).
uint16_t BlockOps::handlerFor(uint32_t op) {
    const uint32_t rt = RT(op), rd = RD(op);
    switch (op >> 26) {
    case 0x00:
        if (op == 0) return hNop;
        if (rd == 0) return hGeneric;
        switch (op & 0x3F) {
        case 0x00: return hSll;   case 0x02: return hSrl;   case 0x03: return hSra;
        case 0x04: return hSllv;  case 0x06: return hSrlv;  case 0x07: return hSrav;
        case 0x0A: return hMovz;  case 0x0B: return hMovn;
        case 0x10: return hMfhi;  case 0x12: return hMflo;
        case 0x20: case 0x21: return hAddu;  case 0x22: case 0x23: return hSubu;
        case 0x24: return hAnd;   case 0x25: return hOr;    case 0x26: return hXor;   case 0x27: return hNor;
        case 0x2A: return hSlt;   case 0x2B: return hSltu;
        case 0x2C: case 0x2D: return hDaddu; case 0x2E: case 0x2F: return hDsubu;
        case 0x38: return hDsll;  case 0x3A: return hDsrl;  case 0x3B: return hDsra;
        case 0x3C: return hDsll32; case 0x3E: return hDsrl32; case 0x3F: return hDsra32;
        default: return hGeneric;
        }
    case 0x2B: return hSw;  case 0x29: return hSh;  case 0x28: return hSb;
    case 0x3F: return hSd;  case 0x1F: return hSq;  case 0x39: return hSwc1;
    case 0x31: return hLwc1;
    case 0x2F: case 0x33: return hNop;                                           // CACHE, PREF
    default: break;
    }
    if (rt == 0) return hGeneric;                                                // writes r0: the generic path keeps it zero
    switch (op >> 26) {
    case 0x08: case 0x09: return hAddiu;  case 0x18: case 0x19: return hDaddiu;
    case 0x0A: return hSlti;  case 0x0B: return hSltiu;
    case 0x0C: return hAndi;  case 0x0D: return hOri;   case 0x0E: return hXori;  case 0x0F: return hLui;
    case 0x20: return hLb;    case 0x21: return hLh;    case 0x23: return hLw;
    case 0x24: return hLbu;   case 0x25: return hLhu;   case 0x27: return hLwu;
    case 0x37: return hLd;    case 0x1E: return hLq;
    default: return hGeneric;
    }
}

namespace {
int segmentOf(uint32_t pc) {
    if (pc < Bus::kRamSize) return 0;                                            // KUSEG
    if ((pc & 0xFE000000u) == 0x80000000u) return 1;                             // KSEG0
    if ((pc & 0xFE000000u) == 0xA0000000u) return 2;                             // KSEG1
    return -1;
}
inline uint32_t ctz32(uint32_t v) { return v ? static_cast<uint32_t>(__builtin_ctz(v)) : 32; }
// Inverse of an odd number modulo 2^32.
inline uint32_t inverseOdd(uint32_t a) { uint32_t x = a; for (int i = 0; i < 5; ++i) x *= 2 - a * x; return x; }
} // namespace

EE::~EE() { flushBlocks(); }

void EE::freeDead() {
    for (auto* d : dead_) delete d;
    dead_.clear();
}

void EE::flushBlocks() {
    for (uint32_t pg = 0; pg < Bus::kCodePages; ++pg) if (!pageBlocks_[pg].empty()) invalidatePage(pg);
    freeDead();
}

void EE::invalidatePage(uint32_t page) {
    if (page >= Bus::kCodePages) return;
    bus.codePage[page] = 0;
    if (page == curPage_) selfHit_ = true;
    std::vector<Block*> list;
    list.swap(pageBlocks_[page]);
    for (Block* b : list) {
        if (b->dead) continue;
        b->dead = true;
        const int seg = segmentOf(b->pc);
        const uint32_t pg = (b->pc & (Bus::kRamSize - 1)) >> Bus::kCodePageShift;
        if (seg >= 0 && table_[seg][pg]) (*table_[seg][pg])[(b->pc & 0xFFF) >> 2] = nullptr;
        dead_.push_back(b);                                    // freed between blocks, never mid-block
        ++blockStats.invalidated;
    }
    ++linkGen_;                                                // every remembered "next block" is now suspect
}

EE::Block* EE::lookupBlock(uint32_t pc) {
    const int seg = segmentOf(pc);
    if (seg < 0 || (pc & 3)) return nullptr;
    const auto* t = table_[seg][(pc & (Bus::kRamSize - 1)) >> Bus::kCodePageShift];
    return t ? (*t)[(pc & 0xFFF) >> 2] : nullptr;
}

EE::Block* EE::compileBlock(uint32_t pc) {
    const int seg = segmentOf(pc);
    if (seg < 0 || (pc & 3)) return nullptr;
    const uint32_t phys = pc & (Bus::kRamSize - 1);
    const uint32_t page = phys >> Bus::kCodePageShift;
    auto* b = new Block;
    b->pc = pc;
    auto rec = [&](uint32_t op) {
        BlockRec r{};
        r.op = op;
        r.h = BlockOps::handlerFor(op);
        if (r.h == hGeneric || isStoreH(r.h)) b->hasGeneric = true;   // generic ops and stores need the checked loop
        return r;
    };
    auto readOp = [&](uint32_t at) { uint32_t v; std::memcpy(&v, bus.ram.data() + (at & (Bus::kRamSize - 1)), 4); return v; };
    uint32_t at = pc;
    const uint32_t pageEnd = (pc & ~0xFFFu) + 0x1000;
    while (at < pageEnd && b->recs.size() < 128) {
        const uint32_t op = readOp(at);
        if (straightLine(op)) { b->recs.push_back(rec(op)); at += 4; continue; }
        // A branch/jump this engine handles, with a straight-line delay slot in the same page.
        bool ok = at + 4 < pageEnd && straightLine(readOp(at + 4));
        const uint32_t prim = op >> 26;
        Block::Br br = Block::BEQ; bool likely = false, link = false; uint32_t target = 0;
        const uint32_t btarget = at + 4 + (static_cast<uint32_t>(IMM(op)) << 2);
        switch (prim) {
        case 0x02: br = Block::J; target = (at & 0xF0000000u) | ((op & 0x03FFFFFFu) << 2); break;
        case 0x03: br = Block::JAL; target = (at & 0xF0000000u) | ((op & 0x03FFFFFFu) << 2); break;
        case 0x04: br = Block::BEQ; target = btarget; break;
        case 0x05: br = Block::BNE; target = btarget; break;
        case 0x06: br = Block::BLEZ; target = btarget; break;
        case 0x07: br = Block::BGTZ; target = btarget; break;
        case 0x14: br = Block::BEQ; likely = true; target = btarget; break;
        case 0x15: br = Block::BNE; likely = true; target = btarget; break;
        case 0x16: br = Block::BLEZ; likely = true; target = btarget; break;
        case 0x17: br = Block::BGTZ; likely = true; target = btarget; break;
        case 0x01:
            switch (RT(op)) {
            case 0x00: br = Block::BLTZ; break;  case 0x01: br = Block::BGEZ; break;
            case 0x02: br = Block::BLTZ; likely = true; break;  case 0x03: br = Block::BGEZ; likely = true; break;
            case 0x10: br = Block::BLTZ; link = true; break;  case 0x11: br = Block::BGEZ; link = true; break;
            case 0x12: br = Block::BLTZ; link = true; likely = true; break;  case 0x13: br = Block::BGEZ; link = true; likely = true; break;
            default: ok = false; break;
            }
            target = btarget;
            break;
        case 0x00:
            if ((op & 0x3F) == 0x08) br = Block::JR;
            else if ((op & 0x3F) == 0x09) br = Block::JALR;
            else ok = false;
            break;
        case 0x11:                                                    // BC1F/BC1T/BC1FL/BC1TL
            if (RS(op) == 0x08 && RT(op) < 4) {
                br = (RT(op) & 1) ? Block::BC1T : Block::BC1F;
                likely = (RT(op) & 2) != 0;
                target = btarget;
            } else {
                ok = false;
            }
            break;
        default: ok = false; break;
        }
        if (ok) {
            b->kind = Block::Branch;
            b->br = br; b->likely = likely; b->link = link;
            b->rs = static_cast<uint8_t>(RS(op)); b->rt = static_cast<uint8_t>(RT(op)); b->rd = static_cast<uint8_t>(RD(op));
            b->branchPc = at; b->target = target;
        } else if (b->recs.empty()) {
            b->kind = Block::Step;                                  // run this one through the interpreter
        }
        break;
    }
    b->n = static_cast<uint16_t>(b->recs.size());
    b->endPc = pc + 4 * static_cast<uint32_t>(b->n);
    if (b->kind == Block::Branch) b->recs.push_back(rec(readOp(b->branchPc + 4)));   // delay slot = recs[n]
    if (b->kind == Block::End && b->n == 0) b->kind = Block::Step;
    if (b->kind == Block::Branch && b->target == pc && !b->link &&
        b->br != Block::JR && b->br != Block::JALR && b->br != Block::JAL) {
        b->selfLoop = true;
        b->pure = true;
        for (const auto& r : b->recs) if (r.h == hGeneric || isStoreH(r.h)) b->pure = false;
        // Counting loop?
        bool lin = true;
        auto addCounter = [&](const BlockRec& r, bool post) {
            if (r.h == hNop) return true;
            const uint32_t rs = BlockOps::rsOf(r.op), rt = BlockOps::rtOf(r.op);
            if (r.h != hAddiu || rs != rt || (r.op >> 26) != 0x09) return false;
            const int32_t imm = BlockOps::immOf(r.op);
            for (auto& c : b->counters) if (c.reg == rt) { (post ? c.post : c.pre) += imm; return true; }
            b->counters.push_back({static_cast<uint8_t>(rt), post ? 0 : imm, post ? imm : 0});
            return true;
        };
        for (uint32_t i = 0; i < b->n; ++i) lin = lin && addCounter(b->recs[i], false);
        lin = lin && addCounter(b->recs[b->n], true);
        if (lin && !b->counters.empty() && b->br != Block::J && b->br != Block::BC1F && b->br != Block::BC1T) {
            bool xIsCounter = false, yIsCounter = false;
            for (auto& c : b->counters) { xIsCounter |= c.reg == b->rs; yIsCounter |= c.reg == b->rt; }
            const bool twoReg = b->br == Block::BEQ || b->br == Block::BNE;
            b->linear = xIsCounter && b->rs != 0 && (!twoReg || !yIsCounter);
        }
    }
    // Register it: lookup table + the page it was made from.
    auto*& t = table_[seg][page];
    if (!t) t = new std::vector<Block*>(1024, nullptr);
    (*t)[(pc & 0xFFF) >> 2] = b;
    pageBlocks_[page].push_back(b);
    b->page = page;
    bus.codePage[page] = 1;
    ++blockStats.compiled;
    return b;
}

// Called on entry to a self-loop block at its start. Advances whole iterations that are
// certain to loop again, as long as the budget allows. Returns instructions advanced.
uint32_t EE::fastForward(Block* b) {
    const uint32_t len = static_cast<uint32_t>(b->n) + 2;   // body + branch + delay slot
    const uint64_t affordable = (budgetLeft_ * 8) / cycleRate8 / len;
    if (affordable < 4) return 0;
    // Counter x is tested after its "pre" increments; iteration i (0-based) tests
    // x0 + pre + i*(pre+post). Find how many iterations still loop.
    int32_t pre = 0, step = 0;
    for (auto& c : b->counters) if (c.reg == b->rs) { pre = c.pre; step = c.pre + c.post; }
    const uint64_t x0 = gpr[b->rs].lo;
    const uint32_t first = static_cast<uint32_t>(x0) + static_cast<uint32_t>(pre);
    uint64_t loops = 0;            // iterations (from now) whose test says "loop again"
    if (step == 0) return 0;
    // Counter values after an addiu are sign-extended 32-bit values; the first test may
    // see x0 itself if pre == 0, so require x0 to be in that form.
    if (pre == 0 && x0 != sext32(static_cast<uint32_t>(x0))) return 0;
    switch (b->br) {
    case Block::BNE: {
        const uint64_t y = gpr[b->rt].lo;
        if (y != sext32(static_cast<uint32_t>(y))) return 0;          // never equal: leave it to the normal path
        const uint32_t rhs = static_cast<uint32_t>(y) - first;
        const uint32_t s = static_cast<uint32_t>(step);
        const uint32_t tz = ctz32(s);
        if (tz && (rhs & ((1u << tz) - 1))) return 0;                  // never reaches y
        loops = tz >= 32 ? 0 : ((rhs >> tz) * inverseOdd(s >> tz)) & (tz ? (0xFFFFFFFFu >> tz) : 0xFFFFFFFFu);
        break; }
    case Block::BGTZ: case Block::BGEZ: case Block::BLTZ: case Block::BLEZ: {
        const int64_t v = static_cast<int32_t>(first);
        const int64_t d = step;
        auto loopsWhile = [&](auto cond) -> uint64_t {
            if (!cond(v)) return 0;
            // Monotone towards the exit without wrapping (int32 range) only.
            int64_t lo = 0, hi = static_cast<int64_t>(affordable) + 1;
            while (lo < hi) { const int64_t mid = (lo + hi + 1) / 2; const int64_t xv = v + mid * d;
                              if (xv < INT32_MIN || xv > INT32_MAX) { hi = mid - 1; continue; }
                              if (cond(xv)) lo = mid; else hi = mid - 1; }
            return static_cast<uint64_t>(lo) + 1;   // iterations 0..lo all loop
        };
        if (b->br == Block::BGTZ) loops = loopsWhile([](int64_t x) { return x > 0; });
        else if (b->br == Block::BGEZ) loops = loopsWhile([](int64_t x) { return x >= 0; });
        else if (b->br == Block::BLTZ) loops = loopsWhile([](int64_t x) { return x < 0; });
        else loops = loopsWhile([](int64_t x) { return x <= 0; });
        break; }
    default: return 0;
    }
    const uint64_t k = std::min<uint64_t>(loops, affordable);
    if (k < 2) return 0;
    for (auto& c : b->counters)
        gpr[c.reg].lo = sext32(static_cast<uint32_t>(gpr[c.reg].lo) + static_cast<uint32_t>(k) * static_cast<uint32_t>(c.pre + c.post));
    account(static_cast<uint32_t>(k * len));
    budgetLeft_ -= std::min<uint64_t>(budgetLeft_, (k * len * cycleRate8) / 8);
    ++blockStats.loopsSkipped; blockStats.itersSkipped += k;
    return static_cast<uint32_t>(k * len);
}

void EE::account(uint32_t n) {
    if (cycleRate8 == 8) { instructionCount += n; return; }
    cycleFrac8_ += n * cycleRate8;
    instructionCount += cycleFrac8_ >> 3;
    cycleFrac8_ &= 7;
}

// Runs one block; returns instructions executed. pc/nextPc are left exactly as the
// interpreter would leave them.
uint32_t EE::execBlock(Block* b) {
    if (b->kind == Block::Step) {
        ++blockStats.stepRuns;
        { uint32_t op = 0; if ((pc & 0x1FFFFFFCu) < Bus::kRamSize) std::memcpy(&op, bus.ram.data() + (pc & 0x1FFFFFFCu), 4);
          ++blockStats.stepOp[op >> 26]; }
        step(); account(1);
        return 1;
    }
    ++blockStats.blockRuns;
    blockStats.instrInBlocks += b->n + (b->kind == Block::Branch ? 2 : 0);
    // Self loops: counting loops jump ahead; a pure loop that comes back unchanged is
    // only waiting, so the rest of the budget is spent at once (whole iterations).
    bool checkFix = false;
    uint32_t ff = 0;
    u128 saveGpr[32]; float saveFpr[32]; u128 saveHi, saveLo;
    if (b->selfLoop && budgetLeft_ && pc == b->pc) {
        if (b->linear) ff = fastForward(b);
        else if (b->pure && b->fixFails < 8) {
            checkFix = true;
            std::memcpy(saveGpr, gpr, sizeof gpr); std::memcpy(saveFpr, fpr, sizeof fpr); saveHi = hi; saveLo = lo;
        }
    }
    const uint32_t n = b->n;
    const BlockRec* r = b->recs.data();
    if (b->hasGeneric) {
        // Stores and generic ops: stop right after one that stopped the CPU or rewrote
        // this block's own page (the interpreter would fetch the new code next).
        curPage_ = b->page; selfHit_ = false;
        for (uint32_t i = 0; i < n; ++i) {
            curPc_ = b->pc + 4 * i;
            BlockOps::table[r[i].h](*this, r[i].op);
            if (__builtin_expect(stop_ != StopReason::None || selfHit_, 0)) {
                curPage_ = ~0u;
                pc = curPc_ + 4; nextPc = pc + 4;
                account(i + 1);
                return ff + i + 1;
            }
        }
        curPage_ = ~0u;
    } else {
        for (uint32_t i = 0; i < n; ++i) BlockOps::table[r[i].h](*this, r[i].op);
    }
    if (b->kind == Block::End) {
        pc = b->endPc; nextPc = pc + 4;
        account(n);
        return ff + n;
    }
    // Branch: condition and link use the registers before the delay slot, like step().
    const uint64_t s = gpr[b->rs].lo, t = gpr[b->rt].lo;
    bool taken = true;
    uint32_t target = b->target;
    switch (b->br) {
    case Block::BEQ: taken = s == t; break;
    case Block::BNE: taken = s != t; break;
    case Block::BLEZ: taken = static_cast<int64_t>(s) <= 0; break;
    case Block::BGTZ: taken = static_cast<int64_t>(s) > 0; break;
    case Block::BLTZ: taken = static_cast<int64_t>(s) < 0; break;
    case Block::BGEZ: taken = static_cast<int64_t>(s) >= 0; break;
    case Block::BC1F: taken = (fcr31 & kFcrCond) == 0; break;
    case Block::BC1T: taken = (fcr31 & kFcrCond) != 0; break;
    case Block::J: break;
    case Block::JAL: gpr[31].lo = sext32(b->branchPc + 8); break;
    case Block::JR: target = static_cast<uint32_t>(s); break;
    case Block::JALR: target = static_cast<uint32_t>(s); gpr[b->rd].lo = sext32(b->branchPc + 8); break;
    }
    if (b->link) gpr[31].lo = sext32(b->branchPc + 8);
    gpr[0] = {};
    uint32_t count = n + 1;
    if (taken || !b->likely) {
        curPc_ = b->branchPc + 4;
        BlockOps::table[r[n].h](*this, r[n].op);
        ++count;
    }
    pc = taken ? target : b->branchPc + 8;
    nextPc = pc + 4;
    account(count);
    if (checkFix) {
        bool fixed = taken && !std::memcmp(saveGpr, gpr, sizeof gpr) && !std::memcmp(saveFpr, fpr, sizeof fpr) &&
                     saveHi.lo == hi.lo && saveHi.hi == hi.hi && saveLo.lo == lo.lo && saveLo.hi == lo.hi;
        // Only plain memory may be read (reading hardware registers can have side effects).
        auto loadOk = [&](const BlockRec& rr) {
            const uint32_t size = loadSize(rr.h);
            if (!size) return true;
            uint32_t a = static_cast<uint32_t>(gpr[BlockOps::rsOf(rr.op)].lo) + static_cast<uint32_t>(BlockOps::immOf(rr.op));
            if (size == 16) a &= ~15u;
            return Bus::plainMemory(a, size);
        };
        for (uint32_t i = 0; i <= n && fixed; ++i) fixed = loadOk(r[i]);
        if (fixed) {
            budgetLeft_ -= std::min<uint64_t>(budgetLeft_, (static_cast<uint64_t>(count) * cycleRate8) / 8);
            const uint64_t k = (budgetLeft_ * 8) / cycleRate8 / count;
            if (k) {
                account(static_cast<uint32_t>(k * count));
                ++blockStats.loopsSkipped; blockStats.itersSkipped += k;
                count += static_cast<uint32_t>(k * count);
            }
            b->fixFails = 0;
        } else if (b->fixFails < 255) {
            ++b->fixFails;
        }
    }
    return ff + count;
}

// The block to run at pc, using what followed `prev` last time when still valid.
inline EE::Block* EE::nextBlock(Block* prev) {
    if (prev && prev->nextGen == linkGen_) {
        if (prev->nextPc[0] == pc) return prev->next[0];
        if (prev->nextPc[1] == pc) return prev->next[1];
    }
    Block* b = lookupBlock(pc);
    if (!b) b = compileBlock(pc);
    if (b && prev && !prev->dead) {
        if (prev->nextGen != linkGen_) { prev->nextGen = linkGen_; prev->nextPc[0] = prev->nextPc[1] = ~0u; }
        const int slot = prev->nextPc[0] == ~0u ? 0 : 1;
        prev->nextPc[slot] = pc; prev->next[slot] = b;
    }
    return b;
}

uint32_t EE::runOneBlock() {
    stop_ = StopReason::None;
    if (nextPc != pc + 4) { step(); account(1); return 1; }   // in a delay slot: one interpreter step
    Block* b = lookupBlock(pc);
    if (!b) b = compileBlock(pc);
    budgetLeft_ = 20000;
    const uint32_t n = b ? execBlock(b) : (step(), account(1), 1u);
    freeDead();
    return n;
}

} // namespace ps2
