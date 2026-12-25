// R5900 multimedia instructions (MMI): 128-bit SIMD on the general-purpose
// registers, plus the second multiply/divide pipeline (HI1/LO1).
//
// Lane numbering is little-endian: word 0 / halfword 0 / byte 0 are the lowest bits.
// HI and LO are 128-bit here too: hi.lo/lo.lo are HI/LO, hi.hi/lo.hi are HI1/LO1.
#include <cstring>
#include <limits>
#include "ps2core/ee.h"

namespace ps2 {

namespace {

struct V {
    uint8_t b[16] = {};
    V() = default;
    explicit V(const u128& r) { std::memcpy(b, &r.lo, 8); std::memcpy(b + 8, &r.hi, 8); }
    u128 r() const { u128 x; std::memcpy(&x.lo, b, 8); std::memcpy(&x.hi, b + 8, 8); return x; }
    template <typename T> T get(int i) const { T v; std::memcpy(&v, b + i * sizeof(T), sizeof(T)); return v; }
    template <typename T> void set(int i, T v) { std::memcpy(b + i * sizeof(T), &v, sizeof(T)); }
    uint32_t w(int i) const { return get<uint32_t>(i); }
    int32_t sw(int i) const { return get<int32_t>(i); }
    uint16_t h(int i) const { return get<uint16_t>(i); }
    int16_t sh(int i) const { return get<int16_t>(i); }
    uint8_t  u8(int i) const { return b[i]; }
    int8_t   s8(int i) const { return static_cast<int8_t>(b[i]); }
};

inline uint64_t sext(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }

template <typename T> T satS(int64_t v) {
    if (v > std::numeric_limits<T>::max()) return std::numeric_limits<T>::max();
    if (v < std::numeric_limits<T>::min()) return std::numeric_limits<T>::min();
    return static_cast<T>(v);
}
template <typename T> T satU(int64_t v) {
    if (v > static_cast<int64_t>(std::numeric_limits<T>::max())) return std::numeric_limits<T>::max();
    if (v < 0) return 0;
    return static_cast<T>(v);
}

// Applies f to every lane of type T, writing the result lane.
template <typename T, typename F> V lanes(const V& s, const V& t, F f) {
    V d;
    for (int i = 0; i < static_cast<int>(16 / sizeof(T)); ++i) d.set<T>(i, f(s.get<T>(i), t.get<T>(i)));
    return d;
}

// 32-bit signed division with the R5900's divide-by-zero / overflow results.
void div32(int32_t a, int32_t b, uint32_t& q, uint32_t& r) {
    if (b == 0) { q = a < 0 ? 1u : 0xFFFFFFFFu; r = static_cast<uint32_t>(a); }
    else if (a == std::numeric_limits<int32_t>::min() && b == -1) { q = static_cast<uint32_t>(a); r = 0; }
    else { q = static_cast<uint32_t>(a / b); r = static_cast<uint32_t>(a % b); }
}
void divu32(uint32_t a, uint32_t b, uint32_t& q, uint32_t& r) {
    if (b == 0) { q = 0xFFFFFFFFu; r = a; }
    else { q = a / b; r = a % b; }
}

} // namespace

void EE::execMmi(uint32_t op) {
    const uint32_t rdi = (op >> 11) & 31, sub = (op >> 6) & 31;
    const V s(gpr[(op >> 21) & 31]), t(gpr[(op >> 16) & 31]);
    V H(hi), L(lo);
    V d(gpr[rdi]);
    bool writeRd = true, writeHL = false;

    auto madd = [&](bool pipe1, bool isSigned, bool subtract, bool accumulate) {
        uint64_t& Hr = pipe1 ? hi.hi : hi.lo;
        uint64_t& Lr = pipe1 ? lo.hi : lo.lo;
        const uint32_t a = s.w(0), b = t.w(0);
        int64_t prod = isSigned ? static_cast<int64_t>(static_cast<int32_t>(a)) * static_cast<int32_t>(b)
                                : static_cast<int64_t>(static_cast<uint64_t>(a) * b);
        uint64_t acc = accumulate ? (static_cast<uint64_t>(static_cast<uint32_t>(Hr)) << 32) | static_cast<uint32_t>(Lr) : 0;
        acc = subtract ? acc - static_cast<uint64_t>(prod) : acc + static_cast<uint64_t>(prod);
        Lr = sext(static_cast<uint32_t>(acc));
        Hr = sext(static_cast<uint32_t>(acc >> 32));
        u128 out = gpr[rdi]; out.lo = Lr; gpr[rdi] = out;
        writeRd = false;
    };

    switch (op & 0x3F) {
    case 0x00: madd(false, true, false, true); return;                    // MADD
    case 0x01: madd(false, false, false, true); return;                   // MADDU
    case 0x04: {                                                          // PLZCW
        auto lzc = [](uint32_t v) {
            uint32_t n = 0, sign = v >> 31;
            for (int i = 30; i >= 0 && ((v >> i) & 1) == sign; --i) ++n;
            return n;
        };
        d.set<uint32_t>(0, lzc(s.w(0)));
        d.set<uint32_t>(1, lzc(s.w(1)));
        break; }
    case 0x10: { u128 o = gpr[rdi]; o.lo = hi.hi; gpr[rdi] = o; return; } // MFHI1
    case 0x11: hi.hi = s.r().lo; return;                                  // MTHI1
    case 0x12: { u128 o = gpr[rdi]; o.lo = lo.hi; gpr[rdi] = o; return; } // MFLO1
    case 0x13: lo.hi = s.r().lo; return;                                  // MTLO1
    case 0x18: madd(true, true, false, false); return;                    // MULT1
    case 0x19: madd(true, false, false, false); return;                   // MULTU1
    case 0x1A: { uint32_t q, r; div32(s.sw(0), t.sw(0), q, r); lo.hi = sext(q); hi.hi = sext(r); return; }  // DIV1
    case 0x1B: { uint32_t q, r; divu32(s.w(0), t.w(0), q, r); lo.hi = sext(q); hi.hi = sext(r); return; }   // DIVU1
    case 0x20: madd(true, true, false, true); return;                     // MADD1
    case 0x21: madd(true, false, false, true); return;                    // MADDU1

    case 0x30:                                                            // PMFHL.fmt
        switch (sub) {
        case 0: for (int i = 0; i < 2; ++i) { d.set<uint32_t>(2 * i, L.w(2 * i)); d.set<uint32_t>(2 * i + 1, H.w(2 * i)); } break;          // LW
        case 1: for (int i = 0; i < 2; ++i) { d.set<uint32_t>(2 * i, L.w(2 * i + 1)); d.set<uint32_t>(2 * i + 1, H.w(2 * i + 1)); } break;  // UW
        case 2: for (int i = 0; i < 2; ++i) {                                                                                                // SLW
            int64_t v = static_cast<int64_t>((static_cast<uint64_t>(H.w(2 * i)) << 32) | L.w(2 * i));
            d.set<uint64_t>(i, sext(static_cast<uint32_t>(satS<int32_t>(v)))); } break;
        case 3: {                                                                                                                             // LH
            const int order[8][2] = {{0, 0}, {0, 2}, {1, 0}, {1, 2}, {0, 4}, {0, 6}, {1, 4}, {1, 6}};
            for (int i = 0; i < 8; ++i) d.set<uint16_t>(i, (order[i][0] ? H : L).h(order[i][1]));
            break; }
        case 4: {                                                                                                                             // SH
            const int order[8][2] = {{0, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}};
            for (int i = 0; i < 8; ++i) d.set<int16_t>(i, satS<int16_t>((order[i][0] ? H : L).sw(order[i][1])));
            break; }
        default: fail("unknown PMFHL format", op); return;
        }
        break;
    case 0x31:                                                            // PMTHL.LW
        if (sub != 0) { fail("unknown PMTHL format", op); return; }
        L.set<uint32_t>(0, s.w(0)); H.set<uint32_t>(0, s.w(1));
        L.set<uint32_t>(2, s.w(2)); H.set<uint32_t>(2, s.w(3));
        writeRd = false; writeHL = true;
        break;
    case 0x34: for (int i = 0; i < 8; ++i) d.set<uint16_t>(i, static_cast<uint16_t>(t.h(i) << (sub & 15))); break;   // PSLLH
    case 0x36: for (int i = 0; i < 8; ++i) d.set<uint16_t>(i, static_cast<uint16_t>(t.h(i) >> (sub & 15))); break;   // PSRLH
    case 0x37: for (int i = 0; i < 8; ++i) d.set<int16_t>(i, static_cast<int16_t>(t.sh(i) >> (sub & 15))); break;    // PSRAH
    case 0x3C: for (int i = 0; i < 4; ++i) d.set<uint32_t>(i, t.w(i) << sub); break;                                 // PSLLW
    case 0x3E: for (int i = 0; i < 4; ++i) d.set<uint32_t>(i, t.w(i) >> sub); break;                                 // PSRLW
    case 0x3F: for (int i = 0; i < 4; ++i) d.set<int32_t>(i, t.sw(i) >> sub); break;                                 // PSRAW

    case 0x08:                                                            // MMI0
        switch (sub) {
        case 0x00: d = lanes<uint32_t>(s, t, [](uint32_t a, uint32_t b) { return a + b; }); break;              // PADDW
        case 0x01: d = lanes<uint32_t>(s, t, [](uint32_t a, uint32_t b) { return a - b; }); break;              // PSUBW
        case 0x02: d = lanes<int32_t>(s, t, [](int32_t a, int32_t b) { return a > b ? -1 : 0; }); break;        // PCGTW
        case 0x03: d = lanes<int32_t>(s, t, [](int32_t a, int32_t b) { return a > b ? a : b; }); break;         // PMAXW
        case 0x04: d = lanes<uint16_t>(s, t, [](uint16_t a, uint16_t b) { return static_cast<uint16_t>(a + b); }); break; // PADDH
        case 0x05: d = lanes<uint16_t>(s, t, [](uint16_t a, uint16_t b) { return static_cast<uint16_t>(a - b); }); break; // PSUBH
        case 0x06: d = lanes<int16_t>(s, t, [](int16_t a, int16_t b) { return static_cast<int16_t>(a > b ? -1 : 0); }); break; // PCGTH
        case 0x07: d = lanes<int16_t>(s, t, [](int16_t a, int16_t b) { return a > b ? a : b; }); break;         // PMAXH
        case 0x08: d = lanes<uint8_t>(s, t, [](uint8_t a, uint8_t b) { return static_cast<uint8_t>(a + b); }); break;    // PADDB
        case 0x09: d = lanes<uint8_t>(s, t, [](uint8_t a, uint8_t b) { return static_cast<uint8_t>(a - b); }); break;    // PSUBB
        case 0x0A: d = lanes<int8_t>(s, t, [](int8_t a, int8_t b) { return static_cast<int8_t>(a > b ? -1 : 0); }); break; // PCGTB
        case 0x10: d = lanes<int32_t>(s, t, [](int32_t a, int32_t b) { return satS<int32_t>(int64_t(a) + b); }); break; // PADDSW
        case 0x11: d = lanes<int32_t>(s, t, [](int32_t a, int32_t b) { return satS<int32_t>(int64_t(a) - b); }); break; // PSUBSW
        case 0x12: d.set<uint32_t>(0, t.w(0)); d.set<uint32_t>(1, s.w(0));                                      // PEXTLW
                   d.set<uint32_t>(2, t.w(1)); d.set<uint32_t>(3, s.w(1)); break;
        case 0x13: d.set<uint32_t>(0, t.w(0)); d.set<uint32_t>(1, t.w(2));                                      // PPACW
                   d.set<uint32_t>(2, s.w(0)); d.set<uint32_t>(3, s.w(2)); break;
        case 0x14: d = lanes<int16_t>(s, t, [](int16_t a, int16_t b) { return satS<int16_t>(int64_t(a) + b); }); break; // PADDSH
        case 0x15: d = lanes<int16_t>(s, t, [](int16_t a, int16_t b) { return satS<int16_t>(int64_t(a) - b); }); break; // PSUBSH
        case 0x16: for (int i = 0; i < 4; ++i) { d.set<uint16_t>(2 * i, t.h(i)); d.set<uint16_t>(2 * i + 1, s.h(i)); } break; // PEXTLH
        case 0x17: for (int i = 0; i < 4; ++i) { d.set<uint16_t>(i, t.h(2 * i)); d.set<uint16_t>(4 + i, s.h(2 * i)); } break; // PPACH
        case 0x18: d = lanes<int8_t>(s, t, [](int8_t a, int8_t b) { return satS<int8_t>(int64_t(a) + b); }); break;    // PADDSB
        case 0x19: d = lanes<int8_t>(s, t, [](int8_t a, int8_t b) { return satS<int8_t>(int64_t(a) - b); }); break;    // PSUBSB
        case 0x1A: for (int i = 0; i < 8; ++i) { d.b[2 * i] = t.u8(i); d.b[2 * i + 1] = s.u8(i); } break;       // PEXTLB
        case 0x1B: for (int i = 0; i < 8; ++i) { d.b[i] = t.u8(2 * i); d.b[8 + i] = s.u8(2 * i); } break;       // PPACB
        case 0x1E: for (int i = 0; i < 4; ++i) {                                                                  // PEXT5
            uint32_t x = t.w(i);
            d.set<uint32_t>(i, ((x & 0x1F) << 3) | (((x >> 5) & 0x1F) << 11) | (((x >> 10) & 0x1F) << 19) | ((x & 0x8000) << 16)); }
            break;
        case 0x1F: for (int i = 0; i < 4; ++i) {                                                                  // PPAC5
            uint32_t x = t.w(i);
            d.set<uint32_t>(i, ((x >> 3) & 0x1F) | (((x >> 11) & 0x1F) << 5) | (((x >> 19) & 0x1F) << 10) | ((x >> 16) & 0x8000)); }
            break;
        default: fail("unknown MMI0 instruction", op); return;
        }
        break;

    case 0x28:                                                            // MMI1
        switch (sub) {
        case 0x01: d = lanes<int32_t>(s, t, [](int32_t, int32_t b) {                                             // PABSW
                       return b == std::numeric_limits<int32_t>::min() ? std::numeric_limits<int32_t>::max() : (b < 0 ? -b : b); }); break;
        case 0x02: d = lanes<uint32_t>(s, t, [](uint32_t a, uint32_t b) { return a == b ? 0xFFFFFFFFu : 0u; }); break; // PCEQW
        case 0x03: d = lanes<int32_t>(s, t, [](int32_t a, int32_t b) { return a < b ? a : b; }); break;         // PMINW
        case 0x04: for (int i = 0; i < 8; ++i)                                                                    // PADSBH
                       d.set<uint16_t>(i, static_cast<uint16_t>(i < 4 ? s.h(i) - t.h(i) : s.h(i) + t.h(i)));
                   break;
        case 0x05: d = lanes<int16_t>(s, t, [](int16_t, int16_t b) {                                             // PABSH
                       return b == std::numeric_limits<int16_t>::min() ? std::numeric_limits<int16_t>::max()
                                                                         : static_cast<int16_t>(b < 0 ? -b : b); }); break;
        case 0x06: d = lanes<uint16_t>(s, t, [](uint16_t a, uint16_t b) { return static_cast<uint16_t>(a == b ? 0xFFFF : 0); }); break; // PCEQH
        case 0x07: d = lanes<int16_t>(s, t, [](int16_t a, int16_t b) { return a < b ? a : b; }); break;         // PMINH
        case 0x0A: d = lanes<uint8_t>(s, t, [](uint8_t a, uint8_t b) { return static_cast<uint8_t>(a == b ? 0xFF : 0); }); break;   // PCEQB
        case 0x10: d = lanes<uint32_t>(s, t, [](uint32_t a, uint32_t b) { return satU<uint32_t>(int64_t(a) + b); }); break; // PADDUW
        case 0x11: d = lanes<uint32_t>(s, t, [](uint32_t a, uint32_t b) { return satU<uint32_t>(int64_t(a) - b); }); break; // PSUBUW
        case 0x12: d.set<uint32_t>(0, t.w(2)); d.set<uint32_t>(1, s.w(2));                                      // PEXTUW
                   d.set<uint32_t>(2, t.w(3)); d.set<uint32_t>(3, s.w(3)); break;
        case 0x14: d = lanes<uint16_t>(s, t, [](uint16_t a, uint16_t b) { return satU<uint16_t>(int64_t(a) + b); }); break; // PADDUH
        case 0x15: d = lanes<uint16_t>(s, t, [](uint16_t a, uint16_t b) { return satU<uint16_t>(int64_t(a) - b); }); break; // PSUBUH
        case 0x16: for (int i = 0; i < 4; ++i) { d.set<uint16_t>(2 * i, t.h(4 + i)); d.set<uint16_t>(2 * i + 1, s.h(4 + i)); } break; // PEXTUH
        case 0x18: d = lanes<uint8_t>(s, t, [](uint8_t a, uint8_t b) { return satU<uint8_t>(int64_t(a) + b); }); break;    // PADDUB
        case 0x19: d = lanes<uint8_t>(s, t, [](uint8_t a, uint8_t b) { return satU<uint8_t>(int64_t(a) - b); }); break;    // PSUBUB
        case 0x1A: for (int i = 0; i < 8; ++i) { d.b[2 * i] = t.u8(8 + i); d.b[2 * i + 1] = s.u8(8 + i); } break; // PEXTUB
        case 0x1B: {                                                                                              // QFSRV
            uint8_t cat[32];                                                                                      // rt is the low half
            std::memcpy(cat, t.b, 16); std::memcpy(cat + 16, s.b, 16);
            const uint32_t shift = static_cast<uint32_t>(sa & 15);
            std::memcpy(d.b, cat + shift, 16);
            break; }
        default: fail("unknown MMI1 instruction", op); return;
        }
        break;

    case 0x09:                                                            // MMI2
        switch (sub) {
        case 0x00: case 0x04: case 0x0C: {                                // PMADDW / PMSUBW / PMULTW
            for (int i = 0; i < 2; ++i) {
                int64_t prod = static_cast<int64_t>(s.sw(2 * i)) * t.sw(2 * i);
                uint64_t acc = (static_cast<uint64_t>(H.w(2 * i)) << 32) | L.w(2 * i);
                uint64_t r = sub == 0x0C ? static_cast<uint64_t>(prod)
                           : sub == 0x00 ? acc + static_cast<uint64_t>(prod) : acc - static_cast<uint64_t>(prod);
                L.set<uint64_t>(i, sext(static_cast<uint32_t>(r)));
                H.set<uint64_t>(i, sext(static_cast<uint32_t>(r >> 32)));
                d.set<uint64_t>(i, r);
            }
            writeHL = true;
            break; }
        case 0x02: for (int i = 0; i < 2; ++i) d.set<uint64_t>(i, sext(t.w(2 * i) << (s.w(2 * i) & 31))); break;  // PSLLVW
        case 0x03: for (int i = 0; i < 2; ++i) d.set<uint64_t>(i, sext(t.w(2 * i) >> (s.w(2 * i) & 31))); break;  // PSRLVW
        case 0x08: d = H; break;                                                                                  // PMFHI
        case 0x09: d = L; break;                                                                                  // PMFLO
        case 0x0A: for (int i = 0; i < 4; ++i) { d.set<uint16_t>(2 * i, t.h(i)); d.set<uint16_t>(2 * i + 1, s.h(4 + i)); } break; // PINTH
        case 0x0D: for (int i = 0; i < 2; ++i) {                                                                 // PDIVW
            uint32_t q, r; div32(s.sw(2 * i), t.sw(2 * i), q, r);
            L.set<uint64_t>(i, sext(q)); H.set<uint64_t>(i, sext(r)); }
            writeRd = false; writeHL = true;
            break;
        case 0x0E: d.set<uint64_t>(0, t.get<uint64_t>(0)); d.set<uint64_t>(1, s.get<uint64_t>(0)); break;        // PCPYLD
        case 0x10: case 0x14: case 0x1C: {                                // PMADDH / PMSUBH / PMULTH
            static const int dst[8][2] = {{0, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}};
            for (int i = 0; i < 8; ++i) {
                int32_t p = int32_t(s.sh(i)) * int32_t(t.sh(i));
                V& acc = dst[i][0] ? H : L;
                uint32_t old = acc.w(dst[i][1]);
                uint32_t r = sub == 0x1C ? uint32_t(p) : sub == 0x10 ? old + uint32_t(p) : old - uint32_t(p);
                acc.set<uint32_t>(dst[i][1], r);
            }
            d.set<uint32_t>(0, L.w(0)); d.set<uint32_t>(1, H.w(0));
            d.set<uint32_t>(2, L.w(2)); d.set<uint32_t>(3, H.w(2));
            writeHL = true;
            break; }
        case 0x11: case 0x15: {                                           // PHMADH / PHMSBH
            auto p = [&](int i) { return int32_t(s.sh(i)) * int32_t(t.sh(i)); };
            auto f = [&](int i) { return uint32_t(sub == 0x11 ? p(2 * i + 1) + p(2 * i) : p(2 * i + 1) - p(2 * i)); };
            auto odd = [&](int i) { return sub == 0x11 ? uint32_t(p(2 * i + 1)) : ~uint32_t(p(2 * i + 1)); };    // left over in the upper halves
            L.set<uint32_t>(1, odd(0)); H.set<uint32_t>(1, odd(1));
            L.set<uint32_t>(3, odd(2)); H.set<uint32_t>(3, odd(3));
            L.set<uint32_t>(0, f(0)); H.set<uint32_t>(0, f(1));
            L.set<uint32_t>(2, f(2)); H.set<uint32_t>(2, f(3));
            d.set<uint32_t>(0, f(0)); d.set<uint32_t>(1, f(1)); d.set<uint32_t>(2, f(2)); d.set<uint32_t>(3, f(3));
            writeHL = true;
            break; }
        case 0x12: for (int i = 0; i < 16; ++i) d.b[i] = s.b[i] & t.b[i]; break;                                // PAND
        case 0x13: for (int i = 0; i < 16; ++i) d.b[i] = s.b[i] ^ t.b[i]; break;                                // PXOR
        case 0x1A: { const int o[8] = {2, 1, 0, 3, 6, 5, 4, 7}; for (int i = 0; i < 8; ++i) d.set<uint16_t>(i, t.h(o[i])); break; } // PEXEH
        case 0x1B: { const int o[8] = {3, 2, 1, 0, 7, 6, 5, 4}; for (int i = 0; i < 8; ++i) d.set<uint16_t>(i, t.h(o[i])); break; } // PREVH
        case 0x1D: for (int i = 0; i < 4; ++i) {                                                                 // PDIVBW
            uint32_t q, r; div32(s.sw(i), int32_t(t.sh(0)), q, r);
            L.set<uint32_t>(i, q); H.set<uint32_t>(i, r); }
            writeRd = false; writeHL = true;
            break;
        case 0x1E: { const int o[4] = {2, 1, 0, 3}; for (int i = 0; i < 4; ++i) d.set<uint32_t>(i, t.w(o[i])); break; } // PEXEW
        case 0x1F: { const int o[4] = {1, 2, 0, 3}; for (int i = 0; i < 4; ++i) d.set<uint32_t>(i, t.w(o[i])); break; } // PROT3W
        default: fail("unknown MMI2 instruction", op); return;
        }
        break;

    case 0x29:                                                            // MMI3
        switch (sub) {
        case 0x00: case 0x0C: {                                           // PMADDUW / PMULTUW
            for (int i = 0; i < 2; ++i) {
                uint64_t prod = uint64_t(s.w(2 * i)) * t.w(2 * i);
                uint64_t acc = (static_cast<uint64_t>(H.w(2 * i)) << 32) | L.w(2 * i);
                uint64_t r = sub == 0x0C ? prod : acc + prod;
                L.set<uint64_t>(i, sext(static_cast<uint32_t>(r)));
                H.set<uint64_t>(i, sext(static_cast<uint32_t>(r >> 32)));
                d.set<uint64_t>(i, r);
            }
            writeHL = true;
            break; }
        case 0x03: for (int i = 0; i < 2; ++i)                                                                    // PSRAVW
                       d.set<uint64_t>(i, sext(static_cast<uint32_t>(t.sw(2 * i) >> (s.w(2 * i) & 31))));
                   break;
        case 0x08: H = s; writeRd = false; writeHL = true; break;                                                 // PMTHI
        case 0x09: L = s; writeRd = false; writeHL = true; break;                                                 // PMTLO
        case 0x0A: for (int i = 0; i < 4; ++i) { d.set<uint16_t>(2 * i, t.h(2 * i)); d.set<uint16_t>(2 * i + 1, s.h(2 * i)); } break; // PINTEH
        case 0x0D: for (int i = 0; i < 2; ++i) {                                                                 // PDIVUW
            uint32_t q, r; divu32(s.w(2 * i), t.w(2 * i), q, r);
            L.set<uint64_t>(i, sext(q)); H.set<uint64_t>(i, sext(r)); }
            writeRd = false; writeHL = true;
            break;
        case 0x0E: d.set<uint64_t>(0, s.get<uint64_t>(1)); d.set<uint64_t>(1, t.get<uint64_t>(1)); break;        // PCPYUD
        case 0x12: for (int i = 0; i < 16; ++i) d.b[i] = s.b[i] | t.b[i]; break;                                // POR
        case 0x13: for (int i = 0; i < 16; ++i) d.b[i] = static_cast<uint8_t>(~(s.b[i] | t.b[i])); break;      // PNOR
        case 0x1A: { const int o[8] = {0, 2, 1, 3, 4, 6, 5, 7}; for (int i = 0; i < 8; ++i) d.set<uint16_t>(i, t.h(o[i])); break; } // PEXCH
        case 0x1B: for (int i = 0; i < 4; ++i) { d.set<uint16_t>(i, t.h(0)); d.set<uint16_t>(4 + i, t.h(4)); } break; // PCPYH
        case 0x1E: { const int o[4] = {0, 2, 1, 3}; for (int i = 0; i < 4; ++i) d.set<uint32_t>(i, t.w(o[i])); break; } // PEXCW
        default: fail("unknown MMI3 instruction", op); return;
        }
        break;

    default:
        fail("unknown MMI instruction", op);
        return;
    }

    if (writeHL) { hi = H.r(); lo = L.r(); }
    if (writeRd) gpr[rdi] = d.r();
}

} // namespace ps2
