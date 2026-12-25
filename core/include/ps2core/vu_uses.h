// Which registers a VU instruction pair reads and writes, for the pipeline: a result is there
// four cycles after its instruction, and a pair that needs it sooner waits. While it waits, the
// divider, the EFU and the flags go on, so it matters for more than speed.
#pragma once
#include <cstdint>

namespace ps2 {

struct VuUses {
    struct Reg { uint8_t reg = 0, mask = 0; };                    // mask: x = 8 ... w = 1
    Reg read[5]; uint8_t reads = 0;
    Reg write[2];                                                 // upper and lower half (reg 0: none)
    uint16_t viRead = 0;                                          // integer registers read, one bit each
    uint8_t viLoad = 0;                                           // the one loaded from memory (ILW, ILWR): also takes four cycles
};

inline VuUses vuUses(uint32_t hi, uint32_t lo) {
    VuUses u;
    auto reads = [&](uint32_t reg, uint32_t mask) { if (reg && mask) { u.read[u.reads].reg = static_cast<uint8_t>(reg); u.read[u.reads++].mask = static_cast<uint8_t>(mask); } };
    auto writes = [&](int half, uint32_t reg, uint32_t mask) { if (reg && mask) { u.write[half].reg = static_cast<uint8_t>(reg); u.write[half].mask = static_cast<uint8_t>(mask); } };
    {
        const uint32_t m = (hi >> 21) & 15, ft = (hi >> 16) & 31, fs = (hi >> 11) & 31, fd = (hi >> 6) & 31;
        const bool special = (hi & 0x3F) >= 0x3C;
        const uint32_t f = special ? (hi & 3) | ((hi >> 4) & 0x7C) : hi & 0x3F;
        if (special && ((f >= 0x10 && f <= 0x17) || f == 0x1D)) { reads(fs, m); writes(0, ft, m); }     // ITOF, FTOI, ABS
        else if (special && f == 0x1F) { reads(fs, 0xE); reads(ft, 1); }                                // CLIP
        else if (f == 0x2E) { reads(fs, 0xE); reads(ft, 0xE); if (!special) writes(0, fd, m & 0xE); }   // OPMULA, OPMSUB
        else if (f < 0x1C) { reads(fs, m); reads(ft, 8u >> (f & 3)); if (!special) writes(0, fd, m); }  // broadcast
        else if (f < 0x28) { reads(fs, m); if (!special) writes(0, fd, m); }                            // Q and I
        else if (f <= 0x2D || (f == 0x2F && !special)) { if (!(special && f == 0x2B)) { reads(fs, m); reads(ft, m); if (!special) writes(0, fd, m); } }
    }
    if ((hi & 0x80000000u) || lo == 0x8000033Cu) return u;
    const uint32_t m = (lo >> 21) & 15, it = (lo >> 16) & 31, is = (lo >> 11) & 31, op7 = lo >> 25;
    const uint32_t fsf = 8u >> ((lo >> 21) & 3), ftf = 8u >> ((lo >> 23) & 3);
    auto vi = [&](uint32_t r) { u.viRead |= static_cast<uint16_t>(1u << (r & 15)); };
    if (op7 == 0x40) {
        const uint32_t fn = lo & 0x3F;
        if (fn < 0x3C) {
            if (fn == 0x30 || fn == 0x31 || fn == 0x34 || fn == 0x35) { vi(is); vi(it); }
            else if (fn == 0x32) vi(is);
        } else switch ((lo & 3) | ((lo >> 4) & 0x7C)) {
        case 0x30: reads(is, m); writes(1, it, m); break;                                               // MOVE
        case 0x31: reads(is, ((m >> 1) | (m << 3)) & 15); writes(1, it, m); break;                      // MR32
        case 0x34: case 0x36: vi(is); writes(1, it, m); break;                                          // LQI, LQD
        case 0x35: case 0x37: vi(it); reads(is, m); break;                                              // SQI, SQD
        case 0x38: case 0x3A: reads(is, fsf); reads(it, ftf); break;                                    // DIV, RSQRT
        case 0x39: reads(it, ftf); break;                                                               // SQRT
        case 0x3C: case 0x42: case 0x43: reads(is, fsf); break;                                         // MTIR, RINIT, RXOR
        case 0x3D: vi(is); writes(1, it, m); break;                                                     // MFIR
        case 0x3E: vi(is); u.viLoad = it & 15; break;                                                   // ILWR
        case 0x3F: vi(is); vi(it); break;                                                               // ISWR
        case 0x40: case 0x41: case 0x64: writes(1, it, m); break;                                       // RNEXT, RGET, MFP
        case 0x6C: vi(is); break;                                                                       // XGKICK
        case 0x70: case 0x71: case 0x72: case 0x73: reads(is, 0xE); break;
        case 0x74: reads(is, 0xC); break;
        case 0x75: reads(is, 0xA); break;
        case 0x76: reads(is, 0xF); break;
        case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D: case 0x7E: reads(is, fsf); break;
        default: break;
        }
    } else switch (op7) {
    case 0x00: vi(is); writes(1, it, m); break;                                                         // LQ
    case 0x01: vi(it); reads(is, m); break;                                                             // SQ
    case 0x04: vi(is); u.viLoad = it & 15; break;                                                       // ILW
    case 0x05: case 0x28: case 0x29: vi(is); vi(it); break;                                             // ISW, IBEQ, IBNE
    case 0x08: case 0x09: case 0x18: case 0x1A: case 0x1B: case 0x24: case 0x25: case 0x2C: case 0x2D: case 0x2E: case 0x2F: vi(is); break;
    default: break;
    }
    u.viRead &= 0xFFFE;
    return u;
}

// Does the pair have to wait for this result?
inline bool vuNeeds(const VuUses& u, VuUses::Reg w) {
    for (int k = 0; k < u.reads; ++k) if (u.read[k].reg == w.reg && (u.read[k].mask & w.mask)) return true;
    return false;
}

} // namespace ps2
