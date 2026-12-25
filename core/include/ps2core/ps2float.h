// Arithmetic of the EE's floating point unit. Its numbers look like IEEE single precision, but
// exponent 255 is an ordinary exponent (no infinities, no NaNs), exponent 0 is always zero, what is
// too big becomes the largest number (0x7FFFFFFF), and results are cut off, except those of
// divisions and square roots, which are rounded. Checked with ps2autotests (cpu/ee_fpu).
// The processor is expected to round toward zero.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ps2::fpu {

constexpr uint32_t kSign = 0x80000000u, kMost = 0x7FFFFFFFu, kExp = 0x7F800000u;
constexpr uint32_t kFcrI = 1u << 17, kFcrD = 1u << 16, kFcrSI = 1u << 6, kFcrSD = 1u << 5;

inline float asFloat(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
inline uint32_t asBits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
inline bool isHuge(uint32_t u) { return (u & kExp) == kExp; }
inline bool isZero(uint32_t u) { return (u & kExp) == 0; }
inline uint32_t flush(uint32_t u) { return __builtin_expect(isZero(u), 0) ? u & kSign : u; }

// The exact value in double precision, which has room for exponent 255.
inline double wide(uint32_t u) {
    uint64_t d = static_cast<uint64_t>(u & kSign) << 32;
    if (!isZero(u)) d |= (static_cast<uint64_t>((u >> 23) & 255) + 896) << 52 | static_cast<uint64_t>(u & 0x7FFFFF) << 29;
    double f; std::memcpy(&f, &d, 8); return f;
}
inline uint32_t narrow(double f, bool nearest = false) {
    uint64_t d; std::memcpy(&d, &f, 8);
    if (nearest) d += 1ull << 28;
    const uint32_t sign = static_cast<uint32_t>(d >> 32) & kSign;
    const int e = static_cast<int>((d >> 52) & 2047) - 896;
    if (e <= 0) return sign;
    if (e > 255) return sign | kMost;
    return sign | static_cast<uint32_t>(e) << 23 | static_cast<uint32_t>(d >> 29 & 0x7FFFFF);
}

// An ordinary result, or one that has to be done again in double precision.
inline bool plain(uint32_t a, uint32_t b, uint32_t r) {
    return __builtin_expect(!isHuge(a) && !isHuge(b) && (r & kMost) < 0x7F7FFFFFu, 1);
}
// The adder keeps one bit below the larger number's last: what the smaller one has further down is lost
// before the sum, so that taking something tiny away changes nothing (ordinary rounding would step down).
inline void align(uint32_t& a, uint32_t& b) {
    const int apart = static_cast<int>((a >> 23) & 255) - static_cast<int>((b >> 23) & 255);
    if (apart > 1) b &= apart > 24 ? kSign : ~0u << (apart - 1);
    else if (apart < -1) a &= apart < -24 ? kSign : ~0u << (-apart - 1);
}
inline uint32_t add(uint32_t a, uint32_t b) {
    a = flush(a); b = flush(b);
    align(a, b);
    const uint32_t r = asBits(asFloat(a) + asFloat(b));
    return plain(a, b, r) ? flush(r) : narrow(wide(a) + wide(b));
}
inline uint32_t sub(uint32_t a, uint32_t b) { return add(a, b ^ kSign); }
inline uint32_t mul(uint32_t a, uint32_t b) {
    a = flush(a); b = flush(b);
    const uint32_t r = asBits(asFloat(a) * asFloat(b));
    return plain(a, b, r) ? flush(r) : narrow(wide(a) * wide(b));
}
// acc + a * b, or acc - a * b. A product that is too big is the result, whatever acc is.
inline uint32_t madd(uint32_t acc, uint32_t a, uint32_t b, uint32_t negate = 0) {
    a = flush(a); b = flush(b);
    uint32_t p = asBits(asFloat(a) * asFloat(b));
    if (!plain(a, b, p)) {
        const double exact = wide(a) * wide(b);
        p = narrow(exact);
        if (std::fabs(exact) >= 680564733841876926926749214863536422912.0) return p ^ negate;     // 2^129
    }
    return add(acc, p ^ negate);
}
inline uint32_t div(uint32_t a, uint32_t b, uint32_t& fcr31) {
    fcr31 &= ~(kFcrI | kFcrD);
    if (__builtin_expect(isZero(b), 0)) {
        fcr31 |= isZero(a) ? kFcrI | kFcrSI : kFcrD | kFcrSD;
        return ((a ^ b) & kSign) | kMost;
    }
    return narrow(wide(a) / wide(b), true);
}
inline uint32_t root(uint32_t b, uint32_t& fcr31) {
    fcr31 &= ~(kFcrI | kFcrD);
    if (isZero(b)) return 0;
    if (b & kSign) fcr31 |= kFcrI | kFcrSI;
    return narrow(std::sqrt(wide(b & kMost)), true);
}
inline uint32_t divRoot(uint32_t a, uint32_t b, uint32_t& fcr31) {
    fcr31 &= ~(kFcrI | kFcrD);
    if (__builtin_expect(isZero(b), 0)) { fcr31 |= kFcrD | kFcrSD; return (a & kSign) | kMost; }
    if (b & kSign) fcr31 |= kFcrI | kFcrSI;
    return narrow(wide(a) / wide(narrow(std::sqrt(wide(b & kMost)), true)), true);
}
// Numbers in the order the unit compares them in: whole numbers do.
inline int32_t order(uint32_t u) { return static_cast<int32_t>(u ^ (static_cast<uint32_t>(static_cast<int32_t>(u) >> 31) >> 1)); }
inline uint32_t most(uint32_t a, uint32_t b) { return order(a) >= order(b) ? a : b; }
inline uint32_t least(uint32_t a, uint32_t b) { return order(a) <= order(b) ? a : b; }
inline uint32_t oneZero(uint32_t u) { return isZero(u) ? 0 : u; }
inline bool less(uint32_t a, uint32_t b) { return order(oneZero(a)) < order(oneZero(b)); }
inline bool same(uint32_t a, uint32_t b) { return oneZero(a) == oneZero(b); }
inline uint32_t toWord(uint32_t u) {
    if (((u >> 23) & 255) >= 158) return (u & kSign) ? 0x80000000u : 0x7FFFFFFFu;
    return static_cast<uint32_t>(static_cast<int32_t>(asFloat(flush(u))));
}
// What a program sees in the control registers: 0 to 15 say what the unit is, 16 to 31 are FCR31.
inline uint32_t readControl(uint32_t which, uint32_t fcr31) { return which < 16 ? 0x2E30u : (fcr31 & 0x0083C078u) | 0x01000001u; }

// ---- the vector units ----
// They have the same divider. Their registers here never get exponent 255 from arithmetic: results
// stop at +-FLT_MAX (which the flags also take for an overflow).
inline float held(uint32_t u) { return asFloat(isHuge(u) ? (u & kSign) | 0x7F7FFFFFu : u); }
// `status`: bit 4 = I (0 / 0, root of a negative), bit 5 = D (x / 0), 10 and 11 the ones that stay.
inline void divStatus(uint32_t fcr, uint32_t& status) {
    status &= ~0x30u;
    if (fcr & kFcrI) status |= 0x10 | 0x400;
    if (fcr & kFcrD) status |= 0x20 | 0x800;
}
inline float vuDiv(float a, float b, uint32_t& status) {
    uint32_t fcr = 0; const uint32_t r = div(asBits(a), asBits(b), fcr); divStatus(fcr, status); return held(r);
}
inline float vuRoot(float b, uint32_t& status) {
    uint32_t fcr = 0; const uint32_t r = root(asBits(b), fcr); divStatus(fcr, status); return held(r);
}
inline float vuDivRoot(float a, float b, uint32_t& status) {
    uint32_t fcr = 0; const uint32_t r = divRoot(asBits(a), asBits(b), fcr); divStatus(fcr, status); return held(r);
}

// The elementary function unit of VU1, with the series from its manual. `op`: 0x70 (ESADD) to 0x7E (EEXP).
inline uint32_t elementary(uint32_t op, const float* v, int field) {
    const uint32_t x = asBits(v[0]), y = asBits(v[1]), z = asBits(v[2]), w = asBits(v[3]), s = asBits(v[field]);
    uint32_t none = 0;
    auto squares = [&] { return add(add(mul(x, x), mul(y, y)), mul(z, z)); };
    auto over = [&](uint32_t d) { return div(0x3F800000u, d, none); };
    // Term by term, every step cut to a float, as the unit does it.
    auto terms = [](uint32_t t, uint32_t step, const uint32_t* c, int n, uint32_t sum) {
        for (int i = 0; i < n; ++i) { sum = add(sum, mul(t, c[i])); t = mul(t, step); }
        return sum;
    };
    auto arcTan = [&](uint32_t up, uint32_t down) {
        static constexpr uint32_t c[8] = {0x3F7FFFF5u, 0xBEAAA61Cu, 0x3E4C40A6u, 0xBE0E6C63u, 0x3DC577DFu, 0xBD6501C4u, 0x3CB31652u, 0xBB84D7E7u};
        const uint32_t t = div(up, down, none);
        return add(terms(t, mul(t, t), c, 8, 0), 0x3F490FDAu);
    };
    switch (op) {
    case 0x70: return squares();                                                         // ESADD
    case 0x71: return over(squares());                                                   // ERSADD
    case 0x72: return root(squares(), none);                                             // ELENG
    case 0x73: return divRoot(0x3F800000u, squares(), none);                             // ERLENG
    case 0x74: return arcTan(sub(y, x), add(y, x));                                      // EATANxy
    case 0x75: return arcTan(sub(z, x), add(z, x));                                      // EATANxz
    case 0x76: return add(add(add(x, y), z), w);                                         // ESUM
    case 0x78: return root(s, none);                                                     // ESQRT
    case 0x79: return divRoot(0x3F800000u, s, none);                                     // ERSQRT
    case 0x7A: return over(s);                                                           // ERCPR
    case 0x7C: {                                                                         // ESIN
        static constexpr uint32_t c[5] = {0x3F800000u, 0xBE2AAAA4u, 0x3C08873Eu, 0xB94FB21Fu, 0x362E9C14u};
        return terms(s, mul(s, s), c, 5, 0); }
    case 0x7D: return arcTan(sub(s, 0x3F800000u), add(s, 0x3F800000u));                  // EATAN
    case 0x7E: {                                                                         // EEXP
        static constexpr uint32_t c[6] = {0x3E7FFFA8u, 0x3D0007F4u, 0x3B29D3FFu, 0x3933E553u, 0x36B63510u, 0x353961ACu};
        uint32_t p = terms(s, s, c, 6, 0x3F800000u);
        p = mul(p, p);
        return over(mul(p, p)); }
    default: return 0;
    }
}

} // namespace ps2::fpu
