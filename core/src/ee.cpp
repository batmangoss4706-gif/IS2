#include "ps2core/ee.h"
#include "ps2core/ps2float.h"
#include <algorithm>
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
    countZero_ = perfStart_ = 0; perfBase_[0] = perfBase_[1] = 0;
    for (auto& c : cop0) c = 0;
    cop0[15] = 0x00002E20; // PRId: R5900
    cop0[12] = 0x00010001; // Status: interrupts enabled (IE, EIE), as the kernel starts user threads
    for (auto& f : fpr) f = 0.f;
    acc = 0.f;
    vu0 = VU0{};
    vu0.vf[0][3] = 1.0f;
    vuNoticed_ = 0;
    vu0Live = vu0Shared = vu0Parked = false;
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
// loops forever. Its tyre-sound code wraps a phase with x - (int)(x / y) * y, which only
// stays >= 0 when the division truncates (see Ps2Rounding); this is the safety net.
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
    case 0x28: rd.lo = sa & 15; break;                                                             // MFSA
    case 0x29: sa = s & 15; break;                                                                 // MTSA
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
        if (vu0Live && !vu0Parked) vu0Meet(CatchUp);
        uint32_t a = addr & ~15u;
        if (RT(op)) {
            uint32_t w[4] = {bus.read32(a), bus.read32(a + 4), bus.read32(a + 8), bus.read32(a + 12)};
            std::memcpy(vu0Vf(RT(op)), w, 16);
        }
        break; }
    case 0x37: rt.lo = bus.read64(addr); break;                                               // LD
    case 0x39: bus.write32(addr, fbits(fpr[RT(op)])); break;                                  // SWC1
    case 0x3E: {                                                                              // SQC2
        if (vu0Live && !vu0Parked) vu0Meet(CatchUp);
        uint32_t a = addr & ~15u, w[4];
        std::memcpy(w, vu0Vf(RT(op)), 16);
        for (int k = 0; k < 4; ++k) bus.write32(a + k * 4, w[k]);
        break; }
    case 0x3F: bus.write64(addr, rt.lo); break;                                               // SD
    default: fail("unknown instruction", op); break;
    }
    gpr[0] = {};
}

void EE::execGeneric(uint32_t op) { execOp(op); }
void EE::stepSlow() { step(); }

StopReason EE::run(uint64_t maxInstructions) {
    if (stop_ == StopReason::Error || stop_ == StopReason::Exit) return stop_;
    stop_ = StopReason::None;
    if (blockEngine && !diagnosticsOn()) {
        // The budget is in cycles; the engine counts instructions.
        const uint64_t start = instructionCount;
        while (instructionCount - start < maxInstructions && stop_ == StopReason::None) {
            const uint64_t need = (maxInstructions - (instructionCount - start)) * 8;
            runFast(static_cast<int64_t>((need - std::min<uint64_t>(need, cycleFrac8_) + cycleRate8 - 1) / cycleRate8));
        }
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

// The two performance counters. Whatever they are told to count, they count cycles.
uint32_t EE::perfCount(int n) const {
    const uint32_t set = cop0[25] >> (n ? 10 : 0), event = (set >> 5) & 31;
    const bool runs = (cop0[25] >> 31) && (set & 0x1C) && event && event != 16;
    return static_cast<uint32_t>(perfBase_[n] + (runs ? instructionCount - perfStart_ : 0));
}

void EE::perfWrite(uint32_t op, uint32_t v) {
    for (int n = 0; n < 2; ++n) perfBase_[n] = perfCount(n);
    perfStart_ = instructionCount;
    if (op & 1) perfBase_[(op >> 1) & 1] = v;
    else if (!((op >> 1) & 31)) cop0[25] = v & 0x800FFBFEu;
}

void EE::execCop0(uint32_t op) {
    switch (RS(op)) {
    case 0x00: {                                                                             // MFC0
        uint32_t r = RD(op);
        uint32_t v = (r == 9) ? static_cast<uint32_t>(instructionCount - countZero_) : cop0[r];
        if (r == 25) v = (op & 1) ? perfCount((op >> 1) & 1) : cop0[25];                      // MFPC / MFPS
        gpr[RT(op)].lo = sext32(v);
        break; }
    case 0x04:                                                                               // MTC0
        if (RD(op) == 9) { countZero_ = instructionCount - static_cast<uint32_t>(gpr[RT(op)].lo); break; }
        if (RD(op) == 25) { perfWrite(op, static_cast<uint32_t>(gpr[RT(op)].lo)); break; }    // MTPC / MTPS
        cop0[RD(op)] = static_cast<uint32_t>(gpr[RT(op)].lo);
        if (RD(op) == 12 && onInterruptEnable) onInterruptEnable();
        break;
    case 0x08: {                                                                             // BC0F / BC0T / BC0FL / BC0TL
        const bool done = !dmaCondition || dmaCondition();
        switch (RT(op)) {
        case 0: branch(!done, op, false); break;
        case 1: branch(done, op, false); break;
        case 2: branch(!done, op, true); break;
        case 3: branch(done, op, true); break;
        default: fail("unknown BC0 instruction", op); break;
        }
        break; }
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
    case 0x02: gpr[ft].lo = sext32(fpu::readControl(fs, fcr31)); return;                    // CFC1
    case 0x04: fpr[fs] = bitsf(static_cast<uint32_t>(gpr[ft].lo)); return;                   // MTC1
    case 0x06: if (fs == 31) fcr31 = static_cast<uint32_t>(gpr[ft].lo) & 0x0083C078u; return;              // CTC1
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

    const uint32_t s = fbits(fpr[fs]), t = fbits(fpr[ft]), sum = fbits(acc);
    const float a = ps2operand(fpr[fs]);
    auto setCond = [&](bool c) { if (c) fcr31 |= kFcrCond; else fcr31 &= ~kFcrCond; };
    switch (op & 0x3F) {                                                                     // (the arithmetic is in ps2float.h)
    case 0x00: fpr[fd] = bitsf(fpu::add(s, t)); break;                                       // ADD.S
    case 0x01: fpr[fd] = bitsf(fpu::sub(s, t)); break;                                       // SUB.S
    case 0x02: fpr[fd] = bitsf(fpu::mul(s, t)); break;                                       // MUL.S
    case 0x03: fpr[fd] = bitsf(fpu::div(s, t, fcr31)); break;                                // DIV.S
    case 0x04: fpr[fd] = bitsf(fpu::root(t, fcr31)); break;                                  // SQRT.S
    case 0x05: fpr[fd] = bitsf(s & fpu::kMost); break;                                       // ABS.S
    case 0x06: fpr[fd] = bitsf(s); break;                                                    // MOV.S
    case 0x07: fpr[fd] = bitsf(s ^ fpu::kSign); break;                                       // NEG.S
    // ROUND/TRUNC/CEIL/FLOOR.W.S are not R5900 instructions (games use CVT.W.S),
    // but standard MIPS compilers emit them, so homebrew built with clang needs them.
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: {
        float r = (op & 0x3F) == 0x0C ? std::nearbyint(a) : (op & 0x3F) == 0x0D ? std::trunc(a)
                : (op & 0x3F) == 0x0E ? std::ceil(a) : std::floor(a);
        int32_t v = r >= 2147483648.0f ? std::numeric_limits<int32_t>::max()
                  : r <= -2147483648.0f ? std::numeric_limits<int32_t>::min() : static_cast<int32_t>(r);
        fpr[fd] = bitsf(static_cast<uint32_t>(v));
        break; }
    case 0x16: fpr[fd] = bitsf(fpu::divRoot(s, t, fcr31)); break;                            // RSQRT.S
    case 0x18: acc = bitsf(fpu::add(s, t)); break;                                           // ADDA.S
    case 0x19: acc = bitsf(fpu::sub(s, t)); break;                                           // SUBA.S
    case 0x1A: acc = bitsf(fpu::mul(s, t)); break;                                           // MULA.S
    case 0x1C: fpr[fd] = bitsf(fpu::madd(sum, s, t)); break;                                 // MADD.S
    case 0x1D: fpr[fd] = bitsf(fpu::madd(sum, s, t, fpu::kSign)); break;                     // MSUB.S
    case 0x1E: acc = bitsf(fpu::madd(sum, s, t)); break;                                     // MADDA.S
    case 0x1F: acc = bitsf(fpu::madd(sum, s, t, fpu::kSign)); break;                         // MSUBA.S
    case 0x24: fpr[fd] = bitsf(fpu::toWord(s)); break;                                       // CVT.W.S (cuts off, saturates)
    case 0x28: fpr[fd] = bitsf(fpu::most(s, t)); break;                                      // MAX.S
    case 0x29: fpr[fd] = bitsf(fpu::least(s, t)); break;                                     // MIN.S
    // C.cond.S: bit 1 = equal, bit 2 = less. The R5900 has no NaNs, so the
    // "unordered" variants clang emits behave like the ordered ones.
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F: {
        uint32_t c = op & 0x3F;
        setCond(((c & 4) && fpu::less(s, t)) || ((c & 2) && fpu::same(s, t)));
        break; }
    default: fail("unknown COP1.S instruction", op); break;
    }
}


} // namespace ps2
