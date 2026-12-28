// VU micro mode interpreter (see vu.h).
#include "ps2core/vu.h"
#include <vector>
#include "ps2core/ps2float.h"
#include "ps2core/flushzero.h"
#include <algorithm>
#include <array>
#include <type_traits>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace ps2 {

namespace {
// Exponent 0 or 255 (zero/denormal, infinity/NaN) in one test: only those need work.
inline bool oddExponent(uint32_t u) { return ((u + 0x00800000u) & 0x7F800000u) <= 0x00800000u; }
inline float vclamp(float f) {
    uint32_t u; std::memcpy(&u, &f, 4);
    if (__builtin_expect(!oddExponent(u), 1)) return f;
    if ((u & 0x7F800000u) == 0x7F800000u) u = (u & 0x80000000u) | 0x7F7FFFFFu;   // Inf/NaN -> +-max
    else u &= 0x80000000u;                                                      // denormal -> +-0
    std::memcpy(&f, &u, 4);
    return f;
}
inline uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
// Four lanes at once (NEON / SSE through the compiler's vector extensions).
typedef uint32_t v4u __attribute__((vector_size(16)));
typedef int32_t v4i __attribute__((vector_size(16)));
typedef float v4f __attribute__((vector_size(16)));
inline v4u ld4u(const float* f) { v4u v; std::memcpy(&v, f, 16); return v; }
inline v4f ld4f(const float* f) { v4f v; std::memcpy(&v, f, 16); return v; }
inline uint32_t orLanes(v4u v) { return v[0] | v[1] | v[2] | v[3]; }
// Any lane with exponent 0 or 255?
// Any lane the PS2 float rules would change: denormals and exponent 255 (exact +-0 is fine as it is).
inline v4u oddMask(v4u u) {
    const v4u e = u & 0x7F800000u, m = u & 0x007FFFFFu;
    return (v4u)(e == 0x7F800000u) | ((v4u)(e == 0u) & (v4u)(m != 0u));
}
inline bool anyOdd(v4u u) { return orLanes(oddMask(u)) != 0; }
// PS2 floats have no infinities, NaNs or denormals: exponent 255 is an ordinary (huge)
// number and exponent 0 is zero. Operands read from registers that were loaded with raw
// bits (LWC1, LQC2, MTC1, VIF unpacks) go through this before arithmetic, like on hardware.
inline float ps2operand(float f) {
    uint32_t u; std::memcpy(&u, &f, 4);
    if (__builtin_expect(!oddExponent(u), 1)) return f;
    if ((u & 0x7F800000u) == 0x7F800000u) u = (u & 0x80000000u) | 0x7F7FFFFFu;
    else u &= 0x80000000u;
    std::memcpy(&f, &u, 4);
    return f;
}
// VU MAX/MINI compare the raw bit patterns (sign-magnitude) and pass the winner through
// untouched, so they also move integers and denormal-looking data (a common idiom).
inline float vuMaxMin(float a, float b, bool wantMax) {
    uint32_t ua, ub; std::memcpy(&ua, &a, 4); std::memcpy(&ub, &b, 4);
    const int64_t ka = (ua & 0x80000000u) ? -static_cast<int64_t>(ua & 0x7FFFFFFFu) : static_cast<int64_t>(ua);
    const int64_t kb = (ub & 0x80000000u) ? -static_cast<int64_t>(ub & 0x7FFFFFFFu) : static_cast<int64_t>(ub);
    return wantMax ? (ka >= kb ? a : b) : (ka <= kb ? a : b);
}
inline float bitsf(uint32_t u) { float f; std::memcpy(&f, &u, 4); return vclamp(f); }
inline int32_t simm11(uint32_t op) { return static_cast<int32_t>(op << 21) >> 21; }
inline bool field(uint32_t mask, int c) { return (mask >> (3 - c)) & 1; }
}

void VU::reset() {
    codeScanned_ = fCodeSeen_ = fFlagsValid_ = false;
    std::memset(vf, 0, sizeof vf);
    vf[0][3] = 1.0f;
    std::memset(vi, 0, sizeof vi);
    std::memset(acc, 0, sizeof acc);
    q = p = i = 0; r = 0x3F800000u;
    status = mac = clip = 0;
    qPending_ = pPending_ = 0; qWait_ = pWait_ = 0;
    for (FlagSlot& sl : ring_) sl = FlagSlot{};
    pendingFlags_ = 0;
    viBackupAge_ = 0; viBackupReg_ = -1;
    for (InFlight& f : flight_) f = InFlight{};
    pc_ = 0;
}

__attribute__((always_inline)) inline void VU::tickDelays() {
    if (qWait_ > 0 && --qWait_ == 0) q = qPending_;
    if (pWait_ > 0 && --pWait_ == 0) p = pPending_;
    ++cyc_;
    if (!pendingFlags_) return;
    FlagSlot& f = ring_[cyc_ & 3];                 // issued 4 cycles ago
    if (!f.used) return;
    if (f.mac) {
        if (f.raw) { std::memcpy(lastV_, f.v, 16); lastM_ = f.m; flagsStale_ = true; }
        else {
            mac = f.macValue;
            status = (status & 0xFF0) | f.statusBits | (f.statusBits << 6);
            flagsStale_ = false;
        }
    }
    if (f.clip) clip = f.clipValue;
    f.used = f.mac = f.clip = f.raw = false;          // the other fields are written before they are read
    --pendingFlags_;
}

// A pair that needs a result still under way waits for it; so does WAITQ, or a division while another is
// under way (its upper half already reads the new Q), and the same for P.
inline void VU::waitForOperands(const VuUses& u, uint32_t hi, uint32_t lo) {
    int wait = 0;
    for (int age = 3; age >= 1; --age) {
        const InFlight& f = flight_[(cyc_ - static_cast<uint32_t>(age)) & 3];
        if ((f.w[0].reg && vuNeeds(u, f.w[0])) || (f.w[1].reg && vuNeeds(u, f.w[1])) || (f.vi && ((u.viRead >> f.vi) & 1))) wait = 4 - age;
    }
    if ((qWait_ | pWait_) && !(hi & 0x80000000u) && (lo >> 25) == 0x40 && (lo & 0x3C) == 0x3C) {
        const uint32_t f2 = (lo & 3) | ((lo >> 4) & 0x7C);
        if (f2 >= 0x38 && f2 <= 0x3B) wait = std::max(wait, qWait_);
        else if (f2 >= 0x70 && f2 <= 0x7E) wait = std::max(wait, pWait_);
    }
    while (wait-- > 0) { flight_[cyc_ & 3] = InFlight{}; tickDelays(); }
    InFlight& now = flight_[cyc_ & 3];
    now.w[0] = u.write[0]; now.w[1] = u.write[1]; now.vi = u.viLoad;
}

void VU::backupVi(int reg) {
    reg &= 15;
    if (viBackupAge_ > 0 && viBackupReg_ == reg) { viBackupAge_ = 2; return; }   // keep the value from before the chain
    viBackupReg_ = reg;
    viBackupOld_ = vi[reg];
    viBackupAge_ = 2;
}

__attribute__((always_inline)) inline void VU::pushFlags(const FlagUpdate& f) {
    FlagSlot& sl = ring_[cyc_ & 3];
    if (!sl.used) { sl.used = true; ++pendingFlags_; }
    if (f.mac) { sl.mac = true; sl.raw = false; sl.macValue = f.macValue; sl.statusBits = f.statusBits; }
    if (f.clip) { sl.clip = true; sl.clipValue = f.clipValue; }
}

__attribute__((always_inline)) inline void VU::commit(const Pending& pd) {
    if (__builtin_expect(pd.clipWrite, 0)) {
        // CLIP shifts the flag history as it stands when the result lands.
        uint32_t base = clip;
        for (uint32_t d = 3; d >= 1; --d) {                   // pending CLIP results, oldest first
            const FlagSlot& sl = ring_[(cyc_ - d) & 3];
            if (sl.used && sl.clip) base = sl.clipValue;
        }
        pushFlags({4, false, 0, 0, true, ((base << 6) | (pd.clipValue & 0x3F)) & 0xFFFFFF});
    }
    if (pd.reg < 0 && !pd.toAcc) return;
    const uint32_t m = pd.mask;
    if (pd.toAcc || pd.reg != 0) {                         // vf0 is constant (results still set flags)
        float* dst = pd.toAcc ? acc : vf[pd.reg];
        if (m & 8) dst[0] = pd.v[0];
        if (m & 4) dst[1] = pd.v[1];
        if (m & 2) dst[2] = pd.v[2];
        if (m & 1) dst[3] = pd.v[3];
    }
    if (pd.setsFlags && lazy_) {                              // keep the result; MAC/status when read
        FlagSlot& sl = ring_[cyc_ & 3];
        if (!sl.used) { sl.used = true; ++pendingFlags_; }
        sl.mac = true; sl.raw = true; std::memcpy(sl.v, pd.v, 16); sl.m = m;
    } else if (pd.setsFlags && macUsed_) {
        // Zero (+-0), sign and overflow (+-FLT_MAX) per field (x = bit 3), then keep the written fields.
        const v4u u = ld4u(pd.v), ab = u & 0x7FFFFFFFu;
        const v4u w = {8, 4, 2, 1};
        const v4u bits = ((v4u)(ab == 0u) & w) | (((v4u)((v4i)u < 0)) & (w << 4)) | ((v4u)(ab == 0x7F7FFFFFu) & (w << 12));
        const uint32_t macNew = orLanes(bits) & (m | (m << 4) | (m << 12));
        uint32_t st = 0;
        if (macNew & 0x000F) st |= 1;
        if (macNew & 0x00F0) st |= 2;
        if (macNew & 0x0F00) st |= 4;
        if (macNew & 0xF000) st |= 8;
        pushFlags({4, true, macNew, st, false, 0});
    }
}

__attribute__((always_inline)) inline void VU::upper(uint32_t op, Pending& out) {
    const uint32_t mask = (op >> 21) & 0xF;
    const int ft = (op >> 16) & 31, fs = (op >> 11) & 31, fd = (op >> 6) & 31;
    const uint32_t funct = op & 0x3F;
    const float* S = vf[fs];
    const float* T = vf[ft];
    out.mask = mask;
    out.setsFlags = true;
    auto bcast = [&](int bc) { float b = T[bc]; return std::array<float, 4>{b, b, b, b}; };
    auto vecT = [&]() { return std::array<float, 4>{T[0], T[1], T[2], T[3]}; };
    auto scalar = [](float b) { return std::array<float, 4>{b, b, b, b}; };
    auto toFd = [&](int reg) { out.reg = reg; };
    auto op3 = [](const float* f, int c) { return ps2operand(f[c]); };
    // Generic op: kind 0 add, 1 sub, 2 madd, 3 msub, 4 max, 5 min, 6 mul
    // `kind` is a compile-time constant at every call, so each use compiles to straight-line code.
    auto apply = [&](auto kindC, const std::array<float, 4>& b) __attribute__((always_inline)) {
        constexpr int kind = decltype(kindC)::value;
        if constexpr (kind == 4 || kind == 5) {
            for (int c = 0; c < 4; ++c) out.v[c] = vuMaxMin(S[c], b[c], kind == 4);   // raw, no clamp
        } else {
            // Common case first: no operand is zero/denormal/Inf/NaN-patterned, so the
            // PS2 operand rules change nothing and the four lanes are plain float math.
            v4u oddv = oddMask(ld4u(S)) | oddMask(ld4u(b.data()));
            if constexpr (kind == 2 || kind == 3) oddv |= oddMask(ld4u(acc));
            // VU0: the adder's lost bits matter (tri-Ace's games decode their data with them).
            if (exactAdd_) {
                for (int c = 0; c < 4; ++c) {
                    const uint32_t x = fpu::asBits(ps2operand(S[c])), y = fpu::asBits(ps2operand(b[c]));
                    uint32_t r;
                    if constexpr (kind == 0) r = fpu::add(x, y);
                    else if constexpr (kind == 1) r = fpu::sub(x, y);
                    else if constexpr (kind == 6) r = fpu::mul(x, y);
                    else r = fpu::madd(fpu::asBits(ps2operand(acc[c])), x, y, kind == 3 ? fpu::kSign : 0);
                    out.v[c] = fpu::held(r);
                }
                return;
            }
            const bool odd = orLanes(oddv) != 0;
            if (__builtin_expect(!odd, 1)) {
                const v4f sv = ld4f(S), bv = ld4f(b.data());
                v4f v;
                if constexpr (kind == 0) v = sv + bv;
                else if constexpr (kind == 1) v = sv - bv;
                else if constexpr (kind == 2) v = ld4f(acc) + sv * bv;
                else if constexpr (kind == 3) v = ld4f(acc) - sv * bv;
                else v = sv * bv;
                std::memcpy(out.v, &v, 16);
                if (__builtin_expect(anyOdd(ld4u(out.v)), 0)) for (int c = 0; c < 4; ++c) out.v[c] = vclamp(out.v[c]);
                return;
            }
            for (int c = 0; c < 4; ++c) {
                const float a = ps2operand(S[c]), bb = ps2operand(b[c]);
                float v;
                if constexpr (kind == 0) v = a + bb;
                else if constexpr (kind == 1) v = a - bb;
                else if constexpr (kind == 2) v = ps2operand(acc[c]) + a * bb;
                else if constexpr (kind == 3) v = ps2operand(acc[c]) - a * bb;
                else v = a * bb;
                out.v[c] = vclamp(v);
            }
        }
    };

    if (funct < 0x3C) {
        switch (funct) {
        case 0x00: case 0x01: case 0x02: case 0x03: apply(std::integral_constant<int, 0>{}, bcast(funct & 3)); toFd(fd); break;
        case 0x04: case 0x05: case 0x06: case 0x07: apply(std::integral_constant<int, 1>{}, bcast(funct & 3)); toFd(fd); break;
        case 0x08: case 0x09: case 0x0A: case 0x0B: apply(std::integral_constant<int, 2>{}, bcast(funct & 3)); toFd(fd); break;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: apply(std::integral_constant<int, 3>{}, bcast(funct & 3)); toFd(fd); break;
        case 0x10: case 0x11: case 0x12: case 0x13: apply(std::integral_constant<int, 4>{}, bcast(funct & 3)); toFd(fd); out.setsFlags = false; break;
        case 0x14: case 0x15: case 0x16: case 0x17: apply(std::integral_constant<int, 5>{}, bcast(funct & 3)); toFd(fd); out.setsFlags = false; break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: apply(std::integral_constant<int, 6>{}, bcast(funct & 3)); toFd(fd); break;
        case 0x1C: apply(std::integral_constant<int, 6>{}, scalar(q)); toFd(fd); break;          // MULq
        case 0x1D: apply(std::integral_constant<int, 4>{}, scalar(i)); toFd(fd); out.setsFlags = false; break;   // MAXi
        case 0x1E: apply(std::integral_constant<int, 6>{}, scalar(i)); toFd(fd); break;          // MULi
        case 0x1F: apply(std::integral_constant<int, 5>{}, scalar(i)); toFd(fd); out.setsFlags = false; break;   // MINIi
        case 0x20: apply(std::integral_constant<int, 0>{}, scalar(q)); toFd(fd); break;          // ADDq
        case 0x21: apply(std::integral_constant<int, 2>{}, scalar(q)); toFd(fd); break;          // MADDq
        case 0x22: apply(std::integral_constant<int, 0>{}, scalar(i)); toFd(fd); break;          // ADDi
        case 0x23: apply(std::integral_constant<int, 2>{}, scalar(i)); toFd(fd); break;          // MADDi
        case 0x24: apply(std::integral_constant<int, 1>{}, scalar(q)); toFd(fd); break;          // SUBq
        case 0x25: apply(std::integral_constant<int, 3>{}, scalar(q)); toFd(fd); break;          // MSUBq
        case 0x26: apply(std::integral_constant<int, 1>{}, scalar(i)); toFd(fd); break;          // SUBi
        case 0x27: apply(std::integral_constant<int, 3>{}, scalar(i)); toFd(fd); break;          // MSUBi
        case 0x28: apply(std::integral_constant<int, 0>{}, vecT()); toFd(fd); break;             // ADD
        case 0x29: apply(std::integral_constant<int, 2>{}, vecT()); toFd(fd); break;             // MADD
        case 0x2A: apply(std::integral_constant<int, 6>{}, vecT()); toFd(fd); break;             // MUL
        case 0x2B: apply(std::integral_constant<int, 4>{}, vecT()); toFd(fd); out.setsFlags = false; break;   // MAX
        case 0x2C: apply(std::integral_constant<int, 1>{}, vecT()); toFd(fd); break;             // SUB
        case 0x2D: apply(std::integral_constant<int, 3>{}, vecT()); toFd(fd); break;             // MSUB
        case 0x2E:                                                 // OPMSUB
            out.v[0] = vclamp(op3(acc, 0) - op3(S, 1) * op3(T, 2));
            out.v[1] = vclamp(op3(acc, 1) - op3(S, 2) * op3(T, 0));
            out.v[2] = vclamp(op3(acc, 2) - op3(S, 0) * op3(T, 1));
            out.v[3] = 0; out.mask = mask & 0xE; toFd(fd); break;
        case 0x2F: apply(std::integral_constant<int, 5>{}, vecT()); toFd(fd); out.setsFlags = false; break;   // MINI
        default: out.setsFlags = false; break;
        }
        return;
    }
    // Special2 table
    const uint32_t f2 = (op & 3) | ((op >> 4) & 0x7C);
    auto toAcc = [&]() { out.toAcc = true; };
    switch (f2) {
    case 0x00: case 0x01: case 0x02: case 0x03: apply(std::integral_constant<int, 0>{}, bcast(f2 & 3)); toAcc(); break;   // ADDAbc
    case 0x04: case 0x05: case 0x06: case 0x07: apply(std::integral_constant<int, 1>{}, bcast(f2 & 3)); toAcc(); break;   // SUBAbc
    case 0x08: case 0x09: case 0x0A: case 0x0B: apply(std::integral_constant<int, 2>{}, bcast(f2 & 3)); toAcc(); break;   // MADDAbc
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: apply(std::integral_constant<int, 3>{}, bcast(f2 & 3)); toAcc(); break;   // MSUBAbc
    case 0x10: case 0x11: case 0x12: case 0x13: {                                          // ITOF0/4/12/15
        static const float sc[4] = {1.0f, 1.0f / 16, 1.0f / 4096, 1.0f / 32768};
        for (int c = 0; c < 4; ++c) out.v[c] = static_cast<float>(static_cast<int32_t>(fbits(S[c]))) * sc[f2 & 3];
        out.reg = ft; out.setsFlags = false; break; }
    case 0x14: case 0x15: case 0x16: case 0x17: {                                          // FTOI0/4/12/15
        static const float sc[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
        for (int c = 0; c < 4; ++c) {
            const double d = static_cast<double>(ps2operand(S[c])) * sc[f2 & 3];
            int32_t iv = d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(d);
            uint32_t u = static_cast<uint32_t>(iv);
            std::memcpy(&out.v[c], &u, 4);
        }
        out.reg = ft; out.setsFlags = false; break; }
    case 0x18: case 0x19: case 0x1A: case 0x1B: apply(std::integral_constant<int, 6>{}, bcast(f2 & 3)); toAcc(); break;   // MULAbc
    case 0x1C: apply(std::integral_constant<int, 6>{}, scalar(q)); toAcc(); break;            // MULAq
    case 0x1D:                                                 // ABS
        for (int c = 0; c < 4; ++c) out.v[c] = std::fabs(S[c]);
        out.reg = ft; out.setsFlags = false; break;
    case 0x1E: apply(std::integral_constant<int, 6>{}, scalar(i)); toAcc(); break;            // MULAi
    case 0x1F: {                                               // CLIP fs.xyz against |ft.w|
        const float w = std::fabs(ps2operand(T[3]));
        const float held[3] = {ps2operand(S[0]), ps2operand(S[1]), ps2operand(S[2])};
        uint32_t f = 0;
        if (held[0] > w) f |= 1;
        if (held[0] < -w) f |= 2;
        if (held[1] > w) f |= 4;
        if (held[1] < -w) f |= 8;
        if (held[2] > w) f |= 16;
        if (held[2] < -w) f |= 32;
        out.clipWrite = true;
        out.clipValue = f;
        out.setsFlags = false; break; }
    case 0x20: apply(std::integral_constant<int, 0>{}, scalar(q)); toAcc(); break;            // ADDAq
    case 0x21: apply(std::integral_constant<int, 2>{}, scalar(q)); toAcc(); break;            // MADDAq
    case 0x22: apply(std::integral_constant<int, 0>{}, scalar(i)); toAcc(); break;            // ADDAi
    case 0x23: apply(std::integral_constant<int, 2>{}, scalar(i)); toAcc(); break;            // MADDAi
    case 0x24: apply(std::integral_constant<int, 1>{}, scalar(q)); toAcc(); break;            // SUBAq
    case 0x25: apply(std::integral_constant<int, 3>{}, scalar(q)); toAcc(); break;            // MSUBAq
    case 0x26: apply(std::integral_constant<int, 1>{}, scalar(i)); toAcc(); break;            // SUBAi
    case 0x27: apply(std::integral_constant<int, 3>{}, scalar(i)); toAcc(); break;            // MSUBAi
    case 0x28: apply(std::integral_constant<int, 0>{}, vecT()); toAcc(); break;               // ADDA
    case 0x29: apply(std::integral_constant<int, 2>{}, vecT()); toAcc(); break;               // MADDA
    case 0x2A: apply(std::integral_constant<int, 6>{}, vecT()); toAcc(); break;               // MULA
    case 0x2C: apply(std::integral_constant<int, 1>{}, vecT()); toAcc(); break;               // SUBA
    case 0x2D: apply(std::integral_constant<int, 3>{}, vecT()); toAcc(); break;               // MSUBA
    case 0x2E:                                                 // OPMULA
        out.v[0] = vclamp(op3(S, 1) * op3(T, 2)); out.v[1] = vclamp(op3(S, 2) * op3(T, 0)); out.v[2] = vclamp(op3(S, 0) * op3(T, 1));
        out.v[3] = 0; out.mask = mask & 0xE; toAcc(); break;
    default: out.setsFlags = false; break;                     // NOP and unused
    }
}

__attribute__((always_inline)) inline void VU::lower(uint32_t op, uint32_t& nextPc, bool& branched) {
    const uint32_t mask = (op >> 21) & 0xF;
    const int it = (op >> 16) & 31, is = (op >> 11) & 31, id = (op >> 6) & 31;
    const int ft = it & 31, fs = is & 31;
    const int fsf = (op >> 21) & 3, ftf = (op >> 23) & 3;
    const uint32_t op7 = op >> 25;
    auto setVi = [&](int reg, uint32_t v) { if (reg & 15) vi[reg & 15] = static_cast<uint16_t>(v); };
    auto viS = [&](int reg) { return vi[reg & 15]; };
    auto viB = [&](int reg) {                       // value as a conditional branch sees it
        reg &= 15;
        return (viBackupAge_ > 0 && viBackupReg_ == reg) ? viBackupOld_ : vi[reg];
    };
    auto branchTo = [&](int32_t off) {
        branched = true;
        nextPc = static_cast<uint32_t>(static_cast<int32_t>(pc_) + 8 + off * 8);
    };
    auto storeVec = [&](uint32_t qaddr, const float* src) {
        uint32_t* d = memw(qaddr);
        for (int c = 0; c < 4; ++c) if (field(mask, c)) std::memcpy(&d[c], &src[c], 4);
    };
    auto loadVec = [&](int reg, uint32_t qaddr) {
        if (!reg) return;
        const uint32_t* s = memw(qaddr);
        for (int c = 0; c < 4; ++c) if (field(mask, c)) std::memcpy(&vf[reg][c], &s[c], 4);
    };

    if (op7 == 0x40) {
        const uint32_t funct = op & 0x3F;
        if (funct < 0x3C) {
            switch (funct) {
            case 0x30: backupVi(id); setVi(id, viS(is) + viS(it)); break;                    // IADD
            case 0x31: backupVi(id); setVi(id, viS(is) - viS(it)); break;                    // ISUB
            case 0x32: backupVi(it); setVi(it, viS(is) + (static_cast<int32_t>(op << 21) >> 27)); break;   // IADDI imm5
            case 0x34: backupVi(id); setVi(id, viS(is) & viS(it)); break;                    // IAND
            case 0x35: backupVi(id); setVi(id, viS(is) | viS(it)); break;                    // IOR
            default: break;
            }
            return;
        }
        const uint32_t f2 = (op & 3) | ((op >> 4) & 0x7C);
        switch (f2) {
        case 0x30: if (ft) for (int c = 0; c < 4; ++c) if (field(mask, c)) vf[ft][c] = vf[fs][c]; break;   // MOVE
        case 0x31: if (ft) { float s[4] = {vf[fs][1], vf[fs][2], vf[fs][3], vf[fs][0]};               // MR32
                       for (int c = 0; c < 4; ++c) if (field(mask, c)) vf[ft][c] = s[c]; } break;
        case 0x34: loadVec(ft, viS(is)); backupVi(is); setVi(is, viS(is) + 1); break;        // LQI
        case 0x35: storeVec(viS(it), vf[fs]); backupVi(it); setVi(it, viS(it) + 1); break;   // SQI
        case 0x36: backupVi(is); setVi(is, viS(is) - 1); loadVec(ft, viS(is)); break;        // LQD
        case 0x37: backupVi(it); setVi(it, viS(it) - 1); storeVec(viS(it), vf[fs]); break;   // SQD
        case 0x38: if (flagsStale_) resolveFlags(); qPending_ = fpu::vuDiv(vf[fs][fsf], vf[ft][ftf], status); qWait_ = 7; break;       // DIV
        case 0x39: if (flagsStale_) resolveFlags(); qPending_ = fpu::vuRoot(vf[ft][ftf], status); qWait_ = 7; break;   // SQRT
        case 0x3A: if (flagsStale_) resolveFlags(); qPending_ = fpu::vuDivRoot(vf[fs][fsf], vf[ft][ftf], status); qWait_ = 13; break;   // RSQRT
        case 0x3B: if (qWait_) { q = qPending_; qWait_ = 0; } break;           // WAITQ
        case 0x3C: backupVi(it); setVi(it, fbits(vf[fs][fsf]) & 0xFFFF); break;              // MTIR
        case 0x3D: if (ft) for (int c = 0; c < 4; ++c) if (field(mask, c)) {   // MFIR
                       const uint32_t v = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(viS(is))));
                       std::memcpy(&vf[ft][c], &v, 4); } break;
        case 0x3E: {                                                           // ILWR
            const uint32_t* s = memw(viS(is));
            for (int c = 0; c < 4; ++c) if (field(mask, c)) { setVi(it, s[c] & 0xFFFF); break; }
            break; }
        case 0x3F: {                                                           // ISWR
            uint32_t* d = memw(viS(is));
            for (int c = 0; c < 4; ++c) if (field(mask, c)) d[c] = viS(it);
            break; }
        case 0x40: {                                                           // RNEXT
            uint32_t x = r & 0x7FFFFF;
            const uint32_t b = ((x >> 4) ^ (x >> 22)) & 1;
            x = ((x << 1) | b) & 0x7FFFFF;
            r = 0x3F800000u | x;
            if (ft) for (int c = 0; c < 4; ++c) if (field(mask, c)) std::memcpy(&vf[ft][c], &r, 4);
            break; }
        case 0x41: if (ft) for (int c = 0; c < 4; ++c) if (field(mask, c)) std::memcpy(&vf[ft][c], &r, 4); break;   // RGET
        case 0x42: r = 0x3F800000u | (fbits(vf[fs][fsf]) & 0x7FFFFF); break;   // RINIT
        case 0x43: r = 0x3F800000u | ((r ^ fbits(vf[fs][fsf])) & 0x7FFFFF); break;   // RXOR
        case 0x64: if (ft) for (int c = 0; c < 4; ++c) if (field(mask, c)) vf[ft][c] = p; break;   // MFP
        case 0x68: setVi(it, readTop ? readTop() : 0); break;                  // XTOP
        case 0x69: setVi(it, readItop ? readItop() : 0); break;                // XITOP
        case 0x6C: holdKick(static_cast<uint32_t>(viS(is)) * 16); break;   // XGKICK
        // EFU (result in P after a latency)
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x78: case 0x79: case 0x7A:
        case 0x7C: case 0x7D: case 0x7E: {
            static constexpr uint8_t wait[15] = {11, 18, 18, 24, 54, 54, 12, 0, 12, 18, 12, 0, 29, 54, 44};
            pPending_ = fpu::asFloat(fpu::elementary(f2, vf[fs], static_cast<int>(fsf))); pWait_ = wait[f2 - 0x70]; break; }
        case 0x7B: if (pWait_) { p = pPending_; pWait_ = 0; } break;           // WAITP
        default: break;                                                        // NOP etc.
        }
        return;
    }

    const int32_t imm11 = simm11(op);
    if (flagsStale_ && op7 >= 0x14 && op7 <= 0x1B) resolveFlags();      // MAC/status read or written
    if (__builtin_expect(!macUsed_, 0) && op7 >= 0x14 && op7 <= 0x1B && op7 != 0x15 && op7 != 0x19) macUsed_ = true;   // code changed unseen
    switch (op7) {
    case 0x00: loadVec(ft, static_cast<uint32_t>(static_cast<int32_t>(viS(is)) + imm11)); break;            // LQ
    case 0x01: storeVec(static_cast<uint32_t>(static_cast<int32_t>(viS(it)) + imm11), vf[fs]); break;     // SQ
    case 0x04: {                                                                // ILW
        const uint32_t* s = memw(static_cast<uint32_t>(static_cast<int32_t>(viS(is)) + imm11));
        for (int c = 0; c < 4; ++c) if (field(mask, c)) { setVi(it, s[c] & 0xFFFF); break; }
        break; }
    case 0x05: {                                                                // ISW
        uint32_t* d = memw(static_cast<uint32_t>(static_cast<int32_t>(viS(is)) + imm11));
        for (int c = 0; c < 4; ++c) if (field(mask, c)) d[c] = viS(it);
        break; }
    case 0x08: backupVi(it); setVi(it, viS(is) + (((op >> 10) & 0x7800) | (op & 0x7FF))); break;   // IADDIU
    case 0x09: backupVi(it); setVi(it, viS(is) - (((op >> 10) & 0x7800) | (op & 0x7FF))); break;   // ISUBIU
    case 0x10: setVi(1, (clip & 0xFFFFFF) == (op & 0xFFFFFF) ? 1 : 0); break;          // FCEQ
    case 0x11:                                                                          // FCSET
        clip = op & 0xFFFFFF;
        for (FlagSlot& sl : ring_) sl.clip = false;
        break;
    case 0x12: setVi(1, (clip & op & 0xFFFFFF) ? 1 : 0); break;                         // FCAND
    case 0x13: setVi(1, ((clip | op) & 0xFFFFFF) == 0xFFFFFF ? 1 : 0); break;          // FCOR
    case 0x14: { const uint32_t imm = ((op >> 10) & 0x800) | (op & 0x7FF); setVi(it, (status & 0xFFF) == imm ? 1 : 0); break; }   // FSEQ
    case 0x15: { const uint32_t imm = ((op >> 10) & 0x800) | (op & 0x7FF); status = (status & 0x3F) | (imm & 0xFC0); break; }   // FSSET
    case 0x16: { const uint32_t imm = ((op >> 10) & 0x800) | (op & 0x7FF); setVi(it, status & imm); break; }   // FSAND
    case 0x17: { const uint32_t imm = ((op >> 10) & 0x800) | (op & 0x7FF); setVi(it, (status | imm) & 0xFFF); break; }   // FSOR
    case 0x18: setVi(it, (mac & 0xFFFF) == viS(is) ? 1 : 0); break;                     // FMEQ
    case 0x1A: setVi(it, mac & viS(is)); break;                                         // FMAND
    case 0x1B: setVi(it, (mac | viS(is)) & 0xFFFF); break;                              // FMOR
    case 0x1C: setVi(it, clip & 0xFFF); break;                                          // FCGET
    case 0x20: branchTo(imm11); break;                                                  // B
    case 0x21: setVi(it, ((pc_ + 16) / 8) & 0xFFFF); branchTo(imm11); break;            // BAL
    case 0x24: branched = true; nextPc = static_cast<uint32_t>(viS(is)) * 8; break;    // JR
    case 0x25: { const uint32_t t = static_cast<uint32_t>(viS(is)) * 8;                // JALR
                 setVi(it, ((pc_ + 16) / 8) & 0xFFFF); branched = true; nextPc = t; break; }
    case 0x28: if (viB(it) == viB(is)) branchTo(imm11); break;                          // IBEQ
    case 0x29: if (viB(it) != viB(is)) branchTo(imm11); break;                          // IBNE
    case 0x2C: if (static_cast<int16_t>(viB(is)) < 0) branchTo(imm11); break;           // IBLTZ
    case 0x2D: if (static_cast<int16_t>(viB(is)) > 0) branchTo(imm11); break;           // IBGTZ
    case 0x2E: if (static_cast<int16_t>(viB(is)) <= 0) branchTo(imm11); break;          // IBLEZ
    case 0x2F: if (static_cast<int16_t>(viB(is)) >= 0) branchTo(imm11); break;          // IBGEZ
    default: break;
    }
}


void VU::macOf(const float* v, uint32_t m, uint32_t& mac, uint32_t& st) {
    const v4u u = ld4u(v), ab = u & 0x7FFFFFFFu;
    const v4u w = {8, 4, 2, 1};
    const v4u bits = ((v4u)(ab == 0u) & w) | (((v4u)((v4i)u < 0)) & (w << 4)) | ((v4u)(ab == 0x7F7FFFFFu) & (w << 12));
    mac = orLanes(bits) & (m | (m << 4) | (m << 12));
    st = 0;
    if (mac & 0x000F) st |= 1;
    if (mac & 0x00F0) st |= 2;
    if (mac & 0x0F00) st |= 4;
    if (mac & 0xF000) st |= 8;
}

void VU::resolveFlags() {
    uint32_t st;
    macOf(lastV_, lastM_, mac, st);
    status = (status & 0xFF0) | st | (st << 6);
    flagsStale_ = false;
}

void VU::scanCode() {
    if (flagsStale_) resolveFlags();
    codeScanned_ = true;
    macUsed_ = false;
    bool sticky = false;
    for (uint32_t a = 0; a < codeSize_; a += 8) {
        uint32_t lo, hi;
        std::memcpy(&lo, code_ + a, 4);
        std::memcpy(&hi, code_ + a + 4, 4);
        if (hi & 0x80000000u) continue;                       // lower word is an immediate for I
        const uint32_t op7 = lo >> 25;
        if (op7 == 0x14 || op7 == 0x16 || op7 == 0x17 || op7 == 0x18 || op7 == 0x1A || op7 == 0x1B) macUsed_ = true;
        const uint32_t imm = ((lo >> 10) & 0x800) | (lo & 0x7FF);
        if (op7 == 0x14 || ((op7 == 0x16 || op7 == 0x17) && (imm & 0xFC0))) sticky = true;   // FSEQ sees every bit
    }
    lazy_ = allowLazyFlags && macUsed_ && !sticky;
    stickyUsed_ = sticky;
}

void VU::lowerOnce(uint32_t op, uint32_t& nextPc, bool& branched) { lower(op, nextPc, branched); }

uint64_t VU::run(uint32_t start, uint64_t maxInstr) {
#ifdef VU_VERIFY
    if (allowLazyFlags) return runVerify(start, maxInstr);
#endif
    static const bool off = std::getenv("PS2_VU_FAST") && *std::getenv("PS2_VU_FAST") == '0';   // for comparisons
    if (useFast && !off && allowLazyFlags && codeSize_ == 16384 && !traceOut) return runFast(start, maxInstr);
    fFlagsValid_ = false;
    return runSlow(start, maxInstr);
}

bool VU::begin(uint32_t start, uint64_t maxInstr) {
    static const bool off = std::getenv("PS2_VU0_FAST") && *std::getenv("PS2_VU0_FAST") == '0';     // for comparisons
    portions_ = true; hold_ = Hold{};
    midway_ = false;
    fFlagsValid_ = false;                                      // the EE's own vector instructions leave flags too
    if (!codeScanned_) { scanCode(); usesKnown_.assign(codeSize_ / 8, 0); uses_.resize(codeSize_ / 8); }
    // (Translated, only the last result's flags are worked out, not all that ever were.)
    if (off || traceOut || stickyUsed_ || wantSticky) { runSlow(start, maxInstr); return hitLimit_; }
#ifdef VU_VERIFY
    // Test builds: in the interpreter as well; both must leave the same state.
    static uint64_t runs = 0, bad = 0;
    std::string before, sa, sb; saveState(before);
    std::string d0(reinterpret_cast<char*>(data_), dataSize_);
    const uint64_t na = runSlow(start, maxInstr);
    const bool limitA = hitLimit_;
    std::string da(reinterpret_cast<char*>(data_), dataSize_); saveState(sa);
    std::memcpy(data_, d0.data(), dataSize_);
    const char* p0 = before.data(); loadState(p0, p0 + before.size());
    portions_ = true; hold_ = Hold{};
    const uint64_t nb = runFast0(start, maxInstr);
    constexpr size_t kept = sizeof vf + sizeof vi + sizeof acc + 4 * sizeof(float) + 4 * sizeof(uint32_t);      // up to pc
    constexpr size_t stAt = sizeof vf + sizeof vi + sizeof acc + 4 * sizeof(float);
    saveState(sb);
    for (std::string* s : {&sa, &sb}) { uint32_t v; std::memcpy(&v, &(*s)[stAt], 4); v &= ~0x3C0u; std::memcpy(&(*s)[stAt], &v, 4); }
    if (!limitA) {
        ++runs;
        if (na != nb || hitLimit_ || std::memcmp(da.data(), data_, dataSize_) != 0 || sa.compare(0, kept, sb, 0, kept) != 0) {
            size_t at = 0; while (at < kept && sa[at] == sb[at]) ++at;
            if (++bad <= 20) std::fprintf(stderr, "[verify] VU0 run %llu pc %04X: %llu / %llu pairs, state differs at %zu\n", (unsigned long long)runs, start, (unsigned long long)na, (unsigned long long)nb, at);
        }
        if (runs % 20000 == 0) std::fprintf(stderr, "[verify] VU0: %llu runs, %llu differ\n", (unsigned long long)runs, (unsigned long long)bad);
    }
#else
    runFast0(start, maxInstr);
#endif
    if (!hitLimit_) { portions_ = false; hold_ = Hold{}; }
    return hitLimit_;
}

bool VU::goOn(uint64_t maxInstr, bool toMbit) {
    if (midway_ && !toMbit) {
        runFast0(~0u, maxInstr);
        if (!hitLimit_) { portions_ = false; hold_ = Hold{}; }
        return hitLimit_;
    }
    leaveFast();
    hold_.toMbit = toMbit;
    runSlow(pc_, maxInstr);
    return hitLimit_;
}

void VU::leaveFast() {
    if (!midway_) return;
    midway_ = false;
    pc_ = fHandOver0();
}

#ifdef VU_VERIFY
} // namespace ps2
#include <vector>
#include <cstdlib>
namespace ps2 {
// Test builds: every microprogram runs in the interpreter and translated; both must leave the same state.
uint64_t VU::runVerify(uint32_t start, uint64_t maxInstr) {
    static uint64_t runs = 0, bad = 0;
    struct Kick { uint32_t addr; std::vector<uint8_t> mem; };
    std::vector<Kick> ka, kb;
    std::string before; saveState(before);
    std::vector<uint8_t> dataBefore(data_, data_ + dataSize_);
    auto real = onXgkick;
    onXgkick = [&](uint32_t a) { ka.push_back({a, {data_, data_ + dataSize_}}); };
    fFlagsValid_ = false;
    const uint64_t na = runSlow(start, maxInstr);
    std::string sa; saveState(sa);
    VU snapA(*this);
    std::vector<uint8_t> da(data_, data_ + dataSize_);
    std::memcpy(data_, dataBefore.data(), dataSize_);
    const char* p0 = before.data(); loadState(p0, p0 + before.size());
    onXgkick = [&](uint32_t a) { kb.push_back({a, {data_, data_ + dataSize_}}); real(a); };
    const uint64_t nb = runFast(start, maxInstr);
    onXgkick = real;
    ++runs;
    const char* why = nullptr;
    char buf[256] = "";
    auto same = [](uint32_t a, uint32_t b) { return a == b || (!(a & 0x7F800000u) && !(b & 0x7F800000u)); };
    if (na != nb) { why = "count"; std::snprintf(buf, sizeof buf, "%llu %llu", (unsigned long long)na, (unsigned long long)nb); }
    else if (snapA.pc_ != pc_) why = "pc";
    else if (ka.size() != kb.size()) why = "kicks";
    else {
        for (size_t i = 0; !why && i < ka.size(); ++i) if (ka[i].addr != kb[i].addr) why = "kick address"; else for (uint32_t x = 0; x < dataSize_; x += 4) { uint32_t a, b; std::memcpy(&a, &ka[i].mem[x], 4); std::memcpy(&b, &kb[i].mem[x], 4); if (!same(a, b)) { why = "kick data"; std::snprintf(buf, sizeof buf, "kick %zu at %X: %08X %08X", i, x, a, b); break; } }
        for (uint32_t x = 0; !why && x < dataSize_; x += 4) { uint32_t a, b; std::memcpy(&a, &da[x], 4); std::memcpy(&b, data_ + x, 4); if (!same(a, b)) { why = "data"; std::snprintf(buf, sizeof buf, "at %X: %08X %08X", x, a, b); } }
        for (int r = 0; !why && r < 32; ++r) for (int c = 0; c < 4; ++c) if (!same(fbits(snapA.vf[r][c]), fbits(vf[r][c]))) { why = "vf"; std::snprintf(buf, sizeof buf, "vf%d.%d %08X %08X", r, c, fbits(snapA.vf[r][c]), fbits(vf[r][c])); }
        for (int r = 0; !why && r < 16; ++r) if (snapA.vi[r] != vi[r]) { why = "vi"; std::snprintf(buf, sizeof buf, "vi%d %04X %04X", r, snapA.vi[r], vi[r]); }
        for (int c = 0; !why && c < 4; ++c) if (!same(fbits(snapA.acc[c]), fbits(acc[c]))) why = "acc";
        if (!why && (!same(fbits(snapA.q), fbits(q)) || !same(fbits(snapA.p), fbits(p)) || fbits(snapA.i) != fbits(i) || snapA.r != r)) why = "q/p/i/r";
        if (!why && snapA.clip != clip) { why = "clip"; std::snprintf(buf, sizeof buf, "%06X %06X", snapA.clip, clip); }
        if (!why && macUsed_ && (snapA.mac & 0xFFFF) != (mac & 0xFFFF)) { why = "mac"; std::snprintf(buf, sizeof buf, "%04X %04X", snapA.mac, mac); }
        if (!why && macUsed_ && (snapA.status & 0x3F) != (status & 0x3F)) { why = "status"; std::snprintf(buf, sizeof buf, "%03X %03X", snapA.status, status); }
    }
    if (why && ++bad <= 30) std::fprintf(stderr, "[verify] run %llu pc %04X: %s %s\n", (unsigned long long)runs, start, why, buf);
    if (runs % 20000 == 0) std::fprintf(stderr, "[verify] %llu runs, %llu differ\n", (unsigned long long)runs, (unsigned long long)bad);
    return nb;
}
#endif

// Lets everything in flight land before the unit goes idle.
void VU::settle() {
    sendKick();
    for (int i = 0; i < 64 && (pendingFlags_ || qWait_ || pWait_); ++i) tickDelays();
    if (flagsStale_) resolveFlags();
    for (InFlight& f : flight_) f = InFlight{};
}

bool VU::looksAtOldFlags(uint32_t pc) const {
    auto at = [&](uint32_t a, uint32_t& lo, uint32_t& hi) { a &= codeSize_ - 8; std::memcpy(&lo, code_ + a, 4); std::memcpy(&hi, code_ + a + 4, 4); };
    auto reads = [](uint32_t lo, uint32_t hi) { const uint32_t op = lo >> 25; return !(hi & 0x80000000u) && (op == 0x14 || op == 0x16 || op == 0x17 || op == 0x18 || op == 0x1A || op == 0x1B); };
    // The sticky status bits remember everything since they were last cleared.
    for (uint32_t a = 0; a < codeSize_; a += 8) {
        uint32_t lo, hi; at(a, lo, hi);
        if (reads(lo, hi) && (lo >> 25) <= 0x17 && ((((lo >> 10) & 0x800) | (lo & 0x7FF)) & 0xFC0)) return true;
    }
    // The others: until a result of its own is through, four instructions after it.
    struct Way { uint32_t pc; int age, steps; };
    std::vector<Way> ways{{pc, -1, 0}};
    for (size_t k = 0; k < ways.size() && k < 32; ++k) {
        Way w = ways[k];
        while (w.age < 4) {
            uint32_t lo, hi; at(w.pc, lo, hi);
            if (reads(lo, hi)) return true;
            if (++w.steps > 32) return true;
            if (w.age >= 0) ++w.age;
            else if ((hi & 0x7FF) != 0x2FF) w.age = 0;
            const uint32_t op = lo >> 25;
            const bool jump = !(hi & 0x80000000u) && op >= 0x20 && op <= 0x2F;
            if (jump || (hi & 0x40000000u)) {
                uint32_t lo2, hi2; at(w.pc + 8, lo2, hi2);
                if (reads(lo2, hi2)) return true;
                if (hi & 0x40000000u) break;
                if (op == 0x24 || op == 0x25) return true;             // anywhere
                ways.push_back({w.pc + 8 + (static_cast<uint32_t>(simm11(lo)) << 3), w.age, w.steps});
                if (op == 0x20 || op == 0x21) break;
            }
            w.pc += 8;
        }
    }
    return ways.size() > 32;
}

bool VU::onlyWaits() const {
    if (hold_.ending) return false;
    uint32_t pc = pc_, target = hold_.target;
    bool branch = hold_.branch;
    const bool branch0 = branch;
    for (int k = 0; k < 16; ++k) {
        uint32_t lo, hi;
        std::memcpy(&lo, code_ + pc, 4);
        std::memcpy(&hi, code_ + pc + 4, 4);
        if ((hi & 0xE00007FFu) != 0x2FF) return false;         // the upper half: NOP, and no E, M or I bit
        const uint32_t op = lo >> 25;
        const int16_t s = static_cast<int16_t>(vi[(lo >> 11) & 15]), t = static_cast<int16_t>(vi[(lo >> 16) & 15]);
        bool take = false;
        if (lo != 0x8000033Cu) {
            if (branch) return false;
            switch (op) {
            case 0x20: take = true; break;
            case 0x28: take = s == t; break;
            case 0x29: take = s != t; break;
            case 0x2C: take = s < 0; break;
            case 0x2D: take = s > 0; break;
            case 0x2E: take = s <= 0; break;
            case 0x2F: take = s >= 0; break;
            default: return false;
            }
        }
        const uint32_t next = branch ? target : (pc + 8) & (codeSize_ - 1);
        branch = take;
        if (take) target = (pc + 8 + (static_cast<uint32_t>(static_cast<int32_t>(lo << 21) >> 21) << 3)) & (codeSize_ - 1);
        pc = next;
        if (pc == pc_ && branch == branch0 && (!branch || target == hold_.target)) return true;
    }
    return false;
}

void VU::stop() { leaveFast(); portions_ = false; hold_ = Hold{}; settle(); }

uint64_t VU::runSlow(uint32_t start, uint64_t maxInstr) {
    if (!codeScanned_) { scanCode(); usesKnown_.assign(codeSize_ / 8, 0); uses_.resize(codeSize_ / 8); }
    FlushToZero ftz;
    vf[0][0] = vf[0][1] = vf[0][2] = 0; vf[0][3] = 1.0f; vi[0] = 0;   // constant registers (writes to them are dropped)
    pc_ = start & (codeSize_ - 8);
    hitLimit_ = false;
    uint64_t count = 0;
    bool ended = false;
    bool ending = hold_.ending;   // E bit seen: run one more pair, then stop
    uint32_t delayedTarget = hold_.target;
    bool branchPending = hold_.branch, mbit = false;
    const bool toMbit = hold_.toMbit;
    const bool trace = static_cast<bool>(traceOut);
    while (count < maxInstr) {
        uint32_t lo, hi;
        std::memcpy(&lo, code_ + pc_, 4);
        std::memcpy(&hi, code_ + pc_ + 4, 4);
        uint32_t nextPc = (pc_ + 8) & (codeSize_ - 1);
        bool takeBranch = false;
        uint32_t branchTo = 0;

        if (viBackupAge_ > 0) --viBackupAge_;
        float vfBefore[32][4]; uint16_t viBefore[16];
        if (__builtin_expect(trace, 0)) { std::memcpy(vfBefore, vf, sizeof vf); std::memcpy(viBefore, vi, sizeof vi); }
        // NOPs are common (latency filler): skip them outright.
        {
            const uint32_t at = pc_ / 8;
            if (!usesKnown_[at]) { usesKnown_[at] = 1; uses_[at] = vuUses(hi, lo); }
            waitForOperands(uses_[at], hi, lo);
        }
        const bool upperNop = (hi & 0x7FFu) == 0x2FFu;
        Pending up;
        if (!upperNop) upper(hi, up);
        if (hi & 0x80000000u) {                                    // I bit: lower word is a float for I
            i = bitsf(lo);
        } else if (lo != 0x8000033Cu) {                            // lower NOP
            uint32_t target = nextPc; bool br = false;
            lower(lo, target, br);
            if (br) { takeBranch = true; branchTo = target; }
        }
        if (!upperNop) commit(up);
        if (kickHeld_ == 2) kickHeld_ = 1; else if (kickHeld_) sendKick();
        tickDelays();
        ++count;
        if (__builtin_expect(trace, 0)) {
            char line[1200];
            int n = std::snprintf(line, sizeof line, "  %04X: %08X %08X", pc_, hi, lo);
            for (int r = 1; r < 32; ++r)
                if (std::memcmp(vfBefore[r], vf[r], sizeof vf[r]))
                    n += std::snprintf(line + n, sizeof line - n, " vf%d=(%g,%g,%g,%g)", r, vf[r][0], vf[r][1], vf[r][2], vf[r][3]);
            for (int r = 1; r < 16 && n < 1100; ++r)
                if (viBefore[r] != vi[r]) n += std::snprintf(line + n, sizeof line - n, " vi%d=%u", r, vi[r]);
            std::snprintf(line + n, sizeof line - n, " q=%g\n", q);
            traceOut(line);
        }

        if (branchPending) { nextPc = delayedTarget; branchPending = false; }
        if (takeBranch) { delayedTarget = branchTo & (codeSize_ - 1); branchPending = true; }
        pc_ = nextPc;
        if (ending) { ending = false; ended = true; break; }
        if (hi & 0x40000000u) ending = true;                       // E bit: the next pair is the last
        if (toMbit && (hi & 0x20000000u)) { mbit = true; break; }
    }
    hitLimit_ = !ended;
    totalInstr += count;
    if (portions_ && !ended) { hold_.ending = ending; hold_.branch = branchPending; hold_.target = delayedTarget; hold_.toMbit = mbit; return count; }
    portions_ = false; hold_ = Hold{};
    settle();
    return count;
}

} // namespace ps2

namespace ps2 {
namespace {
template <typename T> void vuPut(std::string& o, const T& v) { o.append(reinterpret_cast<const char*>(&v), sizeof v); }
template <typename T> bool vuGet(const char*& p, const char* end, T& v) {
    if (end - p < static_cast<std::ptrdiff_t>(sizeof v)) return false;
    std::memcpy(&v, p, sizeof v); p += sizeof v; return true;
}
}
void VU::saveState(std::string& o) const {
    vuPut(o, vf); vuPut(o, vi); vuPut(o, acc); vuPut(o, q); vuPut(o, p); vuPut(o, i); vuPut(o, r);
    uint32_t st = status, mc = mac;
    if (flagsStale_) { uint32_t b; macOf(lastV_, lastM_, mc, b); st = (st & 0xFF0) | b | (b << 6); }
    vuPut(o, st); vuPut(o, mc); vuPut(o, clip); vuPut(o, pc_); vuPut(o, qPending_); vuPut(o, pPending_);
    FlagUpdate pipe[8] = {};
    int count = 0;
    for (uint32_t d = 3; d >= 1; --d) {
        const FlagSlot& sl = ring_[(cyc_ - d) & 3];
        if (!sl.used) continue;
        uint32_t mv = sl.macValue, sb = sl.statusBits;
        if (sl.raw) macOf(sl.v, sl.m, mv, sb);
        pipe[count++] = FlagUpdate{static_cast<int>(4 - d), sl.mac, mv, sb, sl.clip, sl.clipValue};
    }
    vuPut(o, qWait_); vuPut(o, pWait_); vuPut(o, pipe); vuPut(o, count);
    vuPut(o, viBackupReg_); vuPut(o, viBackupAge_); vuPut(o, viBackupOld_);
}
bool VU::loadState(const char*& s, const char* end) {
    FlagUpdate pipe[8];
    int count = 0;
    const bool ok = vuGet(s, end, vf) && vuGet(s, end, vi) && vuGet(s, end, acc) && vuGet(s, end, q) && vuGet(s, end, p) && vuGet(s, end, i) &&
           vuGet(s, end, r) && vuGet(s, end, status) && vuGet(s, end, mac) && vuGet(s, end, clip) && vuGet(s, end, pc_) &&
           vuGet(s, end, qPending_) && vuGet(s, end, pPending_) && vuGet(s, end, qWait_) && vuGet(s, end, pWait_) &&
           vuGet(s, end, pipe) && vuGet(s, end, count) && vuGet(s, end, viBackupReg_) && vuGet(s, end, viBackupAge_) &&
           vuGet(s, end, viBackupOld_);
    for (FlagSlot& sl : ring_) sl = FlagSlot{};
    pendingFlags_ = 0;
    fFlagsValid_ = false;
    // An update with `wait` cycles left was issued at cyc_ - (4 - wait).
    for (int k = 0; ok && k < count && k < 8; ++k) {
        FlagSlot& sl = ring_[(cyc_ - static_cast<uint32_t>(4 - std::max(1, pipe[k].wait))) & 3];
        if (!sl.used) { sl.used = true; ++pendingFlags_; }
        if (pipe[k].mac) { sl.mac = true; sl.macValue = pipe[k].macValue; sl.statusBits = pipe[k].statusBits; }
        if (pipe[k].clip) { sl.clip = true; sl.clipValue = pipe[k].clipValue; }
    }
    return ok;
}
} // namespace ps2
