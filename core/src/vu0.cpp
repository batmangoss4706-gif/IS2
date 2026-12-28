// VU0 in macro mode: the vector unit's instructions issued directly by the EE as
// COP2 instructions. Covers register transfers, all macro arithmetic (with
// broadcast/Q/I/accumulator forms), integer ops, VU0 memory loads/stores, division,
// conversions, clipping and the random-number unit.
//
// Like the R5900 FPU, the VUs have no infinities or NaNs; results are clamped.
// VCALLMS runs a VU0 microprogram (System::runVu0Micro).
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <limits>
#include "ps2core/ee.h"
#include "ps2core/ps2float.h"

namespace ps2 {

namespace {
inline float vclamp(float f) {
    if (std::isnan(f)) return std::signbit(f) ? -FLT_MAX : FLT_MAX;
    if (std::isinf(f)) return f > 0 ? FLT_MAX : -FLT_MAX;
    return f;
}
inline uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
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
// VU MAX/MINI compare the raw bit patterns (sign-magnitude) and pass the winner through
// untouched, so they also move integers and denormal-looking data (a common idiom).
inline float vuMaxMin(float a, float b, bool wantMax) {
    uint32_t ua, ub; std::memcpy(&ua, &a, 4); std::memcpy(&ub, &b, 4);
    const int64_t ka = (ua & 0x80000000u) ? -static_cast<int64_t>(ua & 0x7FFFFFFFu) : static_cast<int64_t>(ua);
    const int64_t kb = (ub & 0x80000000u) ? -static_cast<int64_t>(ub & 0x7FFFFFFFu) : static_cast<int64_t>(ub);
    return wantMax ? (ka >= kb ? a : b) : (ka <= kb ? a : b);
}
inline uint64_t sext32(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }
}

void EE::vuNotice(uint32_t key, const char* what) {
    if (vuNoticed_ & key) return;
    vuNoticed_ |= key;
    if (onNotice) onNotice(what);
}

void EE::execCop2(uint32_t op) {
    const uint32_t rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31;
    if (vu0Live) {
        // Macro instructions wait for the program's end; moves do only when they ask for it (I bit).
        if (rs & 0x10) vu0Meet(UntilEnd);
        else if (rs != 0x08 && (op & 1)) vu0Meet(rs >= 0x05 ? UntilEndOrMbit : UntilEnd);
        else if (!vu0Parked) vu0Meet(CatchUp);
        // The special registers: all of them over here, and back again.
        if (vu0Live && (rs == 0x02 || rs == 0x06) && rd >= 16) {
            onVu0Registers(false);
            cop2Move(rs, rt, rd, op);
            if (vu0Live && rs == 0x06) onVu0Registers(true);
            return;
        }
        if (vu0Live && rs == 0x06 && rd) {
            vu0LiveVi[rd] = static_cast<uint16_t>(gpr[rt].lo);
            vu0Parked = false;
            return;
        }
        if (vu0Live && rs == 0x02) { gpr[rt].lo = rd ? vu0LiveVi[rd] : 0; return; }
    }
    if (rs & 0x10) { vu0Macro(op); return; }
    cop2Move(rs, rt, rd, op);
}

void EE::cop2Move(uint32_t rs, uint32_t rt, uint32_t rd, uint32_t op) {
    VU0& v = vu0;
    switch (rs) {
    case 0x01: {                                        // QMFC2 rt, vf[rd]
        uint32_t w[4]; std::memcpy(w, vu0Vf(rd), 16);
        if (rt) { gpr[rt].lo = w[0] | (static_cast<uint64_t>(w[1]) << 32); gpr[rt].hi = w[2] | (static_cast<uint64_t>(w[3]) << 32); }
        break; }
    case 0x02: {                                        // CFC2 rt, control register
        uint32_t val;
        if (rd < 16) val = v.vi[rd];
        else switch (rd) {
            case 16: val = v.status; vu0StatusRead = true; break;
            case 17: val = v.mac; break;
            case 18: val = v.clip; break;
            case 20: val = v.r & 0x7FFFFF; break;
            case 21: val = fbits(v.i); break;
            case 22: val = fbits(v.q); break;
            case 19: val = 0x2E30; break;               // the unit's revision
            case 26: val = v.tpc; break;                // where the last program stopped
            case 27: val = v.cmsar0; break;
            case 31: val = v.cmsar1; break;
            case 24: val = 0x0C0C; break;               // (what the console answers for it)
            case 28: val = 0; break;                    // FBRST: the reset bits don't stay
            case 29: val = vu0Live ? 1 : 0; break;      // VPU_STAT: is VU0 running (VU1: always done here)
            default: val = 0; break;
        }
        gpr[rt].lo = sext32(val);
        break; }
    case 0x05: {                                        // QMTC2 rt, vf[rd]
        if (rd) {
            uint32_t w[4] = {static_cast<uint32_t>(gpr[rt].lo), static_cast<uint32_t>(gpr[rt].lo >> 32),
                             static_cast<uint32_t>(gpr[rt].hi), static_cast<uint32_t>(gpr[rt].hi >> 32)};
            std::memcpy(vu0Vf(rd), w, 16);
        }
        break; }
    case 0x06: {                                        // CTC2 rt, control register
        const uint32_t val = static_cast<uint32_t>(gpr[rt].lo);
        if (rd > 0 && rd < 16) v.vi[rd] = static_cast<uint16_t>(val);
        else switch (rd) {
            case 16: v.status = (v.status & 0x3F) | (val & 0xFC0); break;
            case 17: break;                             // MAC flags are read-only
            case 18: v.clip = val & 0xFFFFFF; break;
            case 20: v.r = 0x3F800000u | (val & 0x7FFFFF); break;
            case 21: std::memcpy(&v.i, &val, 4); break;
            case 22: std::memcpy(&v.q, &val, 4); break;
            case 27: v.cmsar0 = val & 0xFFFF; break;
            case 28: if ((val & 3) && vu0Live) vu0Meet(Stop); break;    // FBRST: force break, reset
            case 31:                                    // CMSAR1: starts VU1
                v.cmsar1 = val & 0xFFFF;
                if (onVu1Micro) onVu1Micro((val & 0xFFFF) * 8);
                break;
            default: break;
        }
        break; }
    case 0x08: {                                        // BC2F / BC2T / BC2FL / BC2TL: "VU0 busy?"
        const bool busy = vu0Live;
        switch (rt) {
        case 0: branch(!busy, op, false); break;
        case 1: branch(busy, op, false); break;
        case 2: branch(!busy, op, true); break;
        case 3: branch(busy, op, true); break;
        default: fail("unknown BC2 instruction", op); break;
        }
        break; }
    default:
        fail("unknown COP2 instruction", op);
        break;
    }
}

void EE::vu0Macro(uint32_t op) {
    VU0& v = vu0;
    const uint32_t ft = (op >> 16) & 31, fs = (op >> 11) & 31, fd = (op >> 6) & 31;
    const bool dx = op & (1u << 24), dy = op & (1u << 23), dz = op & (1u << 22), dw = op & (1u << 21);
    const bool dest[4] = {dx, dy, dz, dw};
    const uint32_t bc = op & 3;
    const uint32_t funct = op & 0x3F;

    // Snapshot sources (a destination may also be a source).
    float S[4], T[4], A[4];
    std::memcpy(S, v.vf[fs], 16);
    std::memcpy(T, v.vf[ft], 16);
    std::memcpy(A, v.acc, 16);
    float SR[4], TR[4];                                 // raw source bits, for moves/conversions/stores/MAX/MINI
    std::memcpy(SR, S, 16);
    std::memcpy(TR, T, 16);
    const uint32_t funct0 = op & 0x3F;
    const uint32_t idx0 = (((op >> 6) & 31) << 2) | (op & 3);
    const bool rawOp = funct0 >= 0x3C && (idx0 == 0x10 || idx0 == 0x11 || idx0 == 0x12 || idx0 == 0x13 ||   // ITOF
                                          idx0 == 0x30 || idx0 == 0x31 || idx0 == 0x35 || idx0 == 0x37 ||   // MOVE/MR32/SQI/SQD
                                          idx0 == 0x3C || idx0 == 0x3D);                                     // MTIR/MFIR
    if (!rawOp) for (int k = 0; k < 4; ++k) { S[k] = ps2operand(S[k]); T[k] = ps2operand(T[k]); A[k] = ps2operand(A[k]); }

    auto writeVec = [&](uint32_t reg, const float r[4]) {
        if (reg == 0) return;
        for (int k = 0; k < 4; ++k) if (dest[k]) v.vf[reg][k] = vclamp(r[k]);
    };
    auto writeRaw = [&](uint32_t reg, const float r[4]) {      // exact bit copies (may hold integers)
        if (reg == 0) return;
        for (int k = 0; k < 4; ++k) if (dest[k]) std::memcpy(&v.vf[reg][k], &r[k], 4);
    };
    auto writeAcc = [&](const float r[4]) { for (int k = 0; k < 4; ++k) if (dest[k]) v.acc[k] = vclamp(r[k]); };
    auto updateFlags = [&](const float r[4]) {
        uint32_t mac = 0;
        for (int k = 0; k < 4; ++k) {
            if (!dest[k]) continue;
            const int bit = 3 - k;                      // x is the highest bit of each group
            if (r[k] == 0.f) mac |= 1u << bit;
            if (std::signbit(r[k]) && r[k] != 0.f) mac |= 1u << (bit + 4);
        }
        v.mac = mac;
        v.status = (v.status & ~3u) | ((mac & 0xF) ? 1u : 0u) | ((mac & 0xF0) ? 2u : 0u);
        v.status |= (v.status & 3u) << 6;              // sticky copies
    };

    enum Src { kVec, kBc, kQ, kI };
    enum Kind { kAdd, kSub, kMadd, kMsub, kMul, kMax, kMin };
    auto arith = [&](Kind kind, Src src, bool toAcc) {
        float b[4];
        for (int k = 0; k < 4; ++k)
            b[k] = src == kVec ? T[k] : src == kBc ? T[bc] : ps2operand(src == kQ ? v.q : v.i);
        float r[4];
        for (int k = 0; k < 4; ++k) {
            switch (kind) {
            case kAdd:  r[k] = S[k] + b[k]; break;
            case kSub:  r[k] = S[k] - b[k]; break;
            case kMadd: r[k] = A[k] + S[k] * b[k]; break;
            case kMsub: r[k] = A[k] - S[k] * b[k]; break;
            case kMul:  r[k] = S[k] * b[k]; break;
            case kMax:  r[k] = std::max(S[k], b[k]); break;
            case kMin:  r[k] = std::min(S[k], b[k]); break;
            }
        }
        if (kind == kMax || kind == kMin) {            // raw bit compare of the original operands, written untouched
            float rb[4];
            for (int k = 0; k < 4; ++k) {
                const float bs = src == kVec ? TR[k] : src == kBc ? TR[bc] : src == kQ ? v.q : v.i;
                rb[k] = vuMaxMin(SR[k], bs, kind == kMax);
            }
            writeRaw(fd, rb);
            return;
        }
        if (toAcc) writeAcc(r); else writeVec(fd, r);
        updateFlags(r);
    };

    if (funct < 0x3C) {                                 // ---- "special 1" table
        switch (funct) {
        case 0x00: case 0x01: case 0x02: case 0x03: arith(kAdd, kBc, false); return;
        case 0x04: case 0x05: case 0x06: case 0x07: arith(kSub, kBc, false); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: arith(kMadd, kBc, false); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: arith(kMsub, kBc, false); return;
        case 0x10: case 0x11: case 0x12: case 0x13: arith(kMax, kBc, false); return;
        case 0x14: case 0x15: case 0x16: case 0x17: arith(kMin, kBc, false); return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: arith(kMul, kBc, false); return;
        case 0x1C: arith(kMul, kQ, false); return;      // VMULq
        case 0x1D: arith(kMax, kI, false); return;      // VMAXi
        case 0x1E: arith(kMul, kI, false); return;      // VMULi
        case 0x1F: arith(kMin, kI, false); return;      // VMINIi
        case 0x20: arith(kAdd, kQ, false); return;      // VADDq
        case 0x21: arith(kMadd, kQ, false); return;     // VMADDq
        case 0x22: arith(kAdd, kI, false); return;      // VADDi
        case 0x23: arith(kMadd, kI, false); return;     // VMADDi
        case 0x24: arith(kSub, kQ, false); return;      // VSUBq
        case 0x25: arith(kMsub, kQ, false); return;     // VMSUBq
        case 0x26: arith(kSub, kI, false); return;      // VSUBi
        case 0x27: arith(kMsub, kI, false); return;     // VMSUBi
        case 0x28: arith(kAdd, kVec, false); return;    // VADD
        case 0x29: arith(kMadd, kVec, false); return;   // VMADD
        case 0x2A: arith(kMul, kVec, false); return;    // VMUL
        case 0x2B: arith(kMax, kVec, false); return;    // VMAX
        case 0x2C: arith(kSub, kVec, false); return;    // VSUB
        case 0x2D: arith(kMsub, kVec, false); return;   // VMSUB
        case 0x2E: {                                    // VOPMSUB: fd.xyz = ACC - fs.yzx * ft.zxy
            float r[4] = {A[0] - S[1] * T[2], A[1] - S[2] * T[0], A[2] - S[0] * T[1], 0.f};
            const bool keep[4] = {true, true, true, false};
            if (fd) for (int k = 0; k < 3; ++k) if (keep[k]) v.vf[fd][k] = vclamp(r[k]);
            updateFlags(r);
            return; }
        case 0x2F: arith(kMin, kVec, false); return;    // VMINI
        case 0x30: {                                    // VIADD id, is, it
            uint32_t id = (op >> 6) & 15, is = (op >> 11) & 15, it = (op >> 16) & 15;
            if (id) v.vi[id] = static_cast<uint16_t>(v.vi[is] + v.vi[it]);
            return; }
        case 0x31: {                                    // VISUB
            uint32_t id = (op >> 6) & 15, is = (op >> 11) & 15, it = (op >> 16) & 15;
            if (id) v.vi[id] = static_cast<uint16_t>(v.vi[is] - v.vi[it]);
            return; }
        case 0x32: {                                    // VIADDI it, is, imm5
            uint32_t is = (op >> 11) & 15, it = (op >> 16) & 15;
            int32_t imm = static_cast<int32_t>((op >> 6) & 31);
            if (imm & 16) imm -= 32;
            if (it) v.vi[it] = static_cast<uint16_t>(v.vi[is] + imm);
            return; }
        case 0x34: {                                    // VIAND
            uint32_t id = (op >> 6) & 15, is = (op >> 11) & 15, it = (op >> 16) & 15;
            if (id) v.vi[id] = v.vi[is] & v.vi[it];
            return; }
        case 0x35: {                                    // VIOR
            uint32_t id = (op >> 6) & 15, is = (op >> 11) & 15, it = (op >> 16) & 15;
            if (id) v.vi[id] = v.vi[is] | v.vi[it];
            return; }
        case 0x38: case 0x39: {                         // VCALLMS imm15 / VCALLMSR (start at CMSAR0)
            const uint32_t start = funct == 0x38 ? ((op >> 6) & 0x7FFF) * 8 : (v.cmsar0 & 0xFFFF) * 8;
            if (onVu0Micro) onVu0Micro(start & 0xFFF);
            else vuNotice(2, "[vu] game called a VU0 microprogram (no VU0 micro mode hooked up; skipped)\n");
            return; }
        default:
            fail("unknown VU0 macro instruction", op);
            return;
        }
    }

    // ---- "special 2" table: index from bits 6-10 and 0-1
    const uint32_t idx = (((op >> 6) & 31) << 2) | (op & 3);
    switch (idx) {
    case 0x00: case 0x01: case 0x02: case 0x03: arith(kAdd, kBc, true); return;    // VADDAbc
    case 0x04: case 0x05: case 0x06: case 0x07: arith(kSub, kBc, true); return;    // VSUBAbc
    case 0x08: case 0x09: case 0x0A: case 0x0B: arith(kMadd, kBc, true); return;   // VMADDAbc
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: arith(kMsub, kBc, true); return;   // VMSUBAbc
    case 0x10: case 0x11: case 0x12: case 0x13: {     // VITOF0/4/12/15
        static const float scale[4] = {1.f, 1.f / 16.f, 1.f / 4096.f, 1.f / 32768.f};
        float r[4];
        for (int k = 0; k < 4; ++k) r[k] = static_cast<float>(static_cast<int32_t>(fbits(S[k]))) * scale[idx & 3];
        writeVec(ft, r);
        return; }
    case 0x14: case 0x15: case 0x16: case 0x17: {     // VFTOI0/4/12/15
        static const float scale[4] = {1.f, 16.f, 4096.f, 32768.f};
        if (!ft) return;
        for (int k = 0; k < 4; ++k) {
            if (!dest[k]) continue;
            double x = static_cast<double>(S[k]) * scale[idx & 3];
            int32_t i = x >= 2147483647.0 ? std::numeric_limits<int32_t>::max()
                      : x <= -2147483648.0 ? std::numeric_limits<int32_t>::min() : static_cast<int32_t>(x);
            uint32_t u = static_cast<uint32_t>(i);
            std::memcpy(&v.vf[ft][k], &u, 4);           // raw integer bits, no clamping
        }
        return; }
    case 0x18: case 0x19: case 0x1A: case 0x1B: arith(kMul, kBc, true); return;    // VMULAbc
    case 0x1C: arith(kMul, kQ, true); return;           // VMULAq
    case 0x1D: {                                        // VABS
        float r[4]; for (int k = 0; k < 4; ++k) r[k] = std::fabs(S[k]);
        writeVec(ft, r);
        return; }
    case 0x1E: arith(kMul, kI, true); return;           // VMULAi
    case 0x1F: {                                        // VCLIPw.xyz fs, ft
        const float w = std::fabs(T[3]);
        uint32_t c = 0;
        if (S[0] > w) c |= 1;
        if (S[0] < -w) c |= 2;
        if (S[1] > w) c |= 4;
        if (S[1] < -w) c |= 8;
        if (S[2] > w) c |= 16;
        if (S[2] < -w) c |= 32;
        v.clip = ((v.clip << 6) | c) & 0xFFFFFF;
        return; }
    case 0x20: arith(kAdd, kQ, true); return;           // VADDAq
    case 0x21: arith(kMadd, kQ, true); return;          // VMADDAq
    case 0x22: arith(kAdd, kI, true); return;           // VADDAi
    case 0x23: arith(kMadd, kI, true); return;          // VMADDAi
    case 0x24: arith(kSub, kQ, true); return;           // VSUBAq
    case 0x25: arith(kMsub, kQ, true); return;          // VMSUBAq
    case 0x26: arith(kSub, kI, true); return;           // VSUBAi
    case 0x27: arith(kMsub, kI, true); return;          // VMSUBAi
    case 0x28: arith(kAdd, kVec, true); return;         // VADDA
    case 0x29: arith(kMadd, kVec, true); return;        // VMADDA
    case 0x2A: arith(kMul, kVec, true); return;         // VMULA
    case 0x2C: arith(kSub, kVec, true); return;         // VSUBA
    case 0x2D: arith(kMsub, kVec, true); return;        // VMSUBA
    case 0x2E: {                                        // VOPMULA: ACC.xyz = fs.yzx * ft.zxy
        v.acc[0] = vclamp(S[1] * T[2]);
        v.acc[1] = vclamp(S[2] * T[0]);
        v.acc[2] = vclamp(S[0] * T[1]);
        return; }
    case 0x2F: return;                                  // VNOP
    case 0x30: writeRaw(ft, S); return;                 // VMOVE
    case 0x31: { float r[4] = {S[1], S[2], S[3], S[0]}; writeRaw(ft, r); return; }   // VMR32
    case 0x34: case 0x35: case 0x36: case 0x37: {     // VLQI / VSQI / VLQD / VSQD
        const bool store = idx & 1, pre = idx & 2;
        const uint32_t ireg = store ? ((op >> 16) & 15) : ((op >> 11) & 15);
        if (pre && ireg) v.vi[ireg] = static_cast<uint16_t>(v.vi[ireg] - 1);
        const uint32_t a = (v.vi[ireg] & 0xFF) * 16;    // VU0 data memory is 4 KB
        if (store) {
            for (int k = 0; k < 4; ++k) if (dest[k]) std::memcpy(&bus.vu0Data[a + k * 4], &S[k], 4);
        } else if (ft) {
            for (int k = 0; k < 4; ++k) if (dest[k]) std::memcpy(&v.vf[ft][k], &bus.vu0Data[a + k * 4], 4);
        }
        if (!pre && ireg) v.vi[ireg] = static_cast<uint16_t>(v.vi[ireg] + 1);
        return; }
    case 0x38: {                                        // VDIV Q = fs.fsf / ft.ftf
        v.q = fpu::vuDiv(S[(op >> 21) & 3], T[(op >> 23) & 3], v.status);
        return; }
    case 0x39: v.q = fpu::vuRoot(T[(op >> 23) & 3], v.status); return;                                // VSQRT
    case 0x3A: v.q = fpu::vuDivRoot(S[(op >> 21) & 3], T[(op >> 23) & 3], v.status); return;          // VRSQRT Q = fs.fsf / sqrt(ft.ftf)
    case 0x3B: return;                                  // VWAITQ
    case 0x3C: {                                        // VMTIR it, fs.fsf
        const uint32_t it = (op >> 16) & 15;
        if (it) v.vi[it] = static_cast<uint16_t>(fbits(S[(op >> 21) & 3]));
        return; }
    case 0x3D: {                                        // VMFIR ft, is
        if (!ft) return;
        const uint32_t val = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v.vi[(op >> 11) & 15])));
        for (int k = 0; k < 4; ++k) if (dest[k]) std::memcpy(&v.vf[ft][k], &val, 4);
        return; }
    case 0x3E: case 0x3F: {                             // VILWR it, (is) / VISWR it, (is)
        const uint32_t it = (op >> 16) & 15, is = (op >> 11) & 15;
        const uint32_t a = (v.vi[is] & 0xFF) * 16;
        int lane = dx ? 0 : dy ? 1 : dz ? 2 : 3;
        uint8_t* p = &bus.vu0Data[a + lane * 4];
        if (idx == 0x3E) { if (it) { uint32_t w; std::memcpy(&w, p, 4); v.vi[it] = static_cast<uint16_t>(w); } }
        else { for (int k = 0; k < 4; ++k) if (dest[k]) { uint32_t w = v.vi[it]; std::memcpy(&bus.vu0Data[a + k * 4], &w, 4); } }
        return; }
    case 0x40: case 0x41: {                             // VRNEXT / VRGET
        if (idx == 0x40) {
            // 23-bit LFSR step (taps as documented for the VU random unit).
            uint32_t x = v.r & 0x7FFFFF;
            const uint32_t bit = ((x >> 4) ^ (x >> 22)) & 1;
            x = ((x << 1) | bit) & 0x7FFFFF;
            v.r = 0x3F800000u | x;
        }
        if (!ft) return;
        for (int k = 0; k < 4; ++k) if (dest[k]) std::memcpy(&v.vf[ft][k], &v.r, 4);
        return; }
    case 0x42: v.r = 0x3F800000u | (fbits(S[(op >> 21) & 3]) & 0x7FFFFF); return;   // VRINIT
    case 0x43: v.r = 0x3F800000u | ((v.r ^ fbits(S[(op >> 21) & 3])) & 0x7FFFFF); return;  // VRXOR
    default:
        fail("unknown VU0 macro instruction", op);
        return;
    }
}

} // namespace ps2
