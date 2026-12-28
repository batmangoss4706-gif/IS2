// Block engine vs interpreter, in lockstep.
//
// Two identical machines run the same code from the same register state: one with the
// block engine (one block at a time), the other with the interpreter for exactly as many
// instructions. After every block all registers, the cycle count and (periodically) all
// of RAM must match.
//
//   ee_block_unit                 random synthetic code (no game data)
//   ee_block_unit RAM.bin [N]     code from a RAM snapshot (read at run time, never stored)
//
// Prints speed figures for both engines on the same code at the end.
#include "ps2core/ee.h"
#include "ps2core/vu.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <vector>

using namespace ps2;

namespace {
std::mt19937_64 rng(12345);
uint64_t r64() { return rng(); }

struct Machine {
    Bus bus;
    EE cpu{bus};
};

bool g_dataOnly = false;   // speed runs: pointers only into a data area (no code rewritten)
uint64_t randomValue(uint32_t textLo, uint32_t textHi) {
    switch (r64() % 6) {
    case 0: return r64() % 64;
    case 1: return static_cast<uint64_t>(-static_cast<int64_t>(r64() % 64));
    case 2: return g_dataOnly ? 0x01000000u + (r64() % 0x00E00000u & ~3ull)
                              : 0x00100000u + (r64() % 0x01E00000u & ~3ull);     // a RAM pointer
    case 3: return g_dataOnly ? 0x01000000u + (r64() % 0x00E00000u & ~3ull)
                              : textLo + (r64() % (textHi - textLo) & ~3ull);    // a code pointer
    case 4: return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(r64())));
    default: return r64();
    }
}

void randomState(EE& a, uint32_t textLo, uint32_t textHi) {
    for (int i = 1; i < 32; ++i) { a.gpr[i].lo = randomValue(textLo, textHi); a.gpr[i].hi = r64(); }
    a.gpr[0] = {};
    a.gpr[29].lo = 0x01F00000u - (r64() % 0x1000) * 16;                          // a sane stack
    a.hi.lo = r64(); a.lo.lo = r64(); a.hi.hi = r64(); a.lo.hi = r64();
    a.sa = r64() % 16;
    for (int i = 0; i < 32; ++i) a.fpr[i] = static_cast<float>(static_cast<int32_t>(r64() % 2000) - 1000) / 7.0f;
    for (int i = 1; i < 32; ++i) for (int k = 0; k < 4; ++k) {
        a.vu0.vf[i][k] = static_cast<float>(static_cast<int32_t>(r64() % 2000) - 1000) / 3.0f;
        if (r64() % 8 == 0) { const uint32_t bits = static_cast<uint32_t>(r64()) | (r64() % 2 ? 0x7F000000u : 0u); std::memcpy(&a.vu0.vf[i][k], &bits, 4); }
        if (r64() % 16 == 0) { const uint32_t bits = static_cast<uint32_t>(r64()) & 0x80FFFFFFu; std::memcpy(&a.vu0.vf[i][k], &bits, 4); }
    }
    for (int k = 0; k < 4; ++k) a.vu0.acc[k] = static_cast<float>(static_cast<int32_t>(r64() % 2000) - 1000) / 5.0f;
    for (int i = 1; i < 16; ++i) a.vu0.vi[i] = static_cast<uint16_t>(r64());
}

void copyState(const EE& a, EE& b) {
    std::memcpy(b.gpr, a.gpr, sizeof a.gpr);
    b.hi = a.hi; b.lo = a.lo; b.sa = a.sa; b.pc = a.pc; b.nextPc = a.nextPc;
    std::memcpy(b.cop0, a.cop0, sizeof a.cop0);
    std::memcpy(b.fpr, a.fpr, sizeof a.fpr);
    b.acc = a.acc; b.fcr31 = a.fcr31; b.vu0 = a.vu0; b.instructionCount = a.instructionCount;
}

bool same(const EE& a, const EE& b, std::string& why) {
    char buf[160];
    for (int i = 0; i < 32; ++i)
        if (a.gpr[i].lo != b.gpr[i].lo || a.gpr[i].hi != b.gpr[i].hi) {
            std::snprintf(buf, sizeof buf, "r%d %016llx:%016llx vs %016llx:%016llx", i,
                          (unsigned long long)a.gpr[i].hi, (unsigned long long)a.gpr[i].lo,
                          (unsigned long long)b.gpr[i].hi, (unsigned long long)b.gpr[i].lo);
            why = buf; return false;
        }
    if (a.pc != b.pc || a.nextPc != b.nextPc) { std::snprintf(buf, sizeof buf, "pc %08x/%08x vs %08x/%08x", a.pc, a.nextPc, b.pc, b.nextPc); why = buf; return false; }
    if (a.hi.lo != b.hi.lo || a.lo.lo != b.lo.lo || a.hi.hi != b.hi.hi || a.lo.hi != b.lo.hi) { why = "hi/lo"; return false; }
    if (a.sa != b.sa) { why = "sa"; return false; }
    if (std::memcmp(a.fpr, b.fpr, sizeof a.fpr) || std::memcmp(&a.acc, &b.acc, 4) || a.fcr31 != b.fcr31) { why = "fpu"; return false; }
    if (std::memcmp(a.vu0.vf, b.vu0.vf, sizeof a.vu0.vf) || std::memcmp(a.vu0.vi, b.vu0.vi, sizeof a.vu0.vi) ||
        std::memcmp(a.vu0.acc, b.vu0.acc, sizeof a.vu0.acc) || std::memcmp(&a.vu0.q, &b.vu0.q, 4) || a.vu0.clip != b.vu0.clip) { why = "vu0"; return false; }
    if (std::memcmp(a.cop0, b.cop0, sizeof a.cop0)) { why = "cop0"; return false; }
    if (a.instructionCount != b.instructionCount) {
        std::snprintf(buf, sizeof buf, "cycles %llu vs %llu", (unsigned long long)a.instructionCount, (unsigned long long)b.instructionCount);
        why = buf; return false;
    }
    if (a.errorMessage != b.errorMessage) { why = "error: '" + a.errorMessage + "' vs '" + b.errorMessage + "'"; return false; }
    return true;
}

// Random synthetic code: mostly straight-line ops with branches/jumps sprinkled in.
uint32_t randomOp(uint32_t at, uint32_t textLo, uint32_t textHi) {
    auto reg = [] { return static_cast<uint32_t>(r64() % 32); };
    auto imm = [] { return static_cast<uint32_t>(r64() & 0xFFFF); };
    const uint32_t rs = reg(), rt = reg(), rd = reg(), sa = static_cast<uint32_t>(r64() % 32);
    const uint32_t k = static_cast<uint32_t>(r64() % 100);
    if (k < 30) {                                                                   // SPECIAL ALU
        static const uint32_t f[] = {0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x0A, 0x0B, 0x10, 0x11, 0x12, 0x13, 0x14, 0x16, 0x17,
                                     0x18, 0x19, 0x1A, 0x1B, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29,
                                     0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x38, 0x3A, 0x3B, 0x3C, 0x3E, 0x3F};
        return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | f[r64() % (sizeof f / 4)];
    }
    if (k < 50) {                                                                   // immediate ALU
        static const uint32_t p[] = {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x19};
        return (p[r64() % 8] << 26) | (rs << 21) | (rt << 16) | imm();
    }
    if (k < 75) {                                                                   // loads/stores off sp or a pointer register
        static const uint32_t p[] = {0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37, 0x1E, 0x28, 0x29, 0x2B, 0x3F, 0x1F, 0x31, 0x39,
                                     0x22, 0x26, 0x2A, 0x2E, 0x1A, 0x1B, 0x2C, 0x2D, 0x36, 0x3E};
        const uint32_t base = (r64() % 2) ? 29 : rs;
        return (p[r64() % (sizeof p / 4)] << 26) | (base << 21) | (rt << 16) | (imm() & 0x3FF8);
    }
    if (k < 82) {                                                                   // FPU
        static const uint32_t f[] = {0x00, 0x01, 0x02, 0x03, 0x05, 0x06, 0x07, 0x18, 0x19, 0x1C, 0x1D, 0x30, 0x32, 0x34, 0x36};
        if (r64() % 3 == 0) return (0x11u << 26) | ((r64() % 2 ? 0x00u : 0x04u) << 21) | (rt << 16) | (rd << 11);  // MFC1/MTC1
        return (0x11u << 26) | (0x10u << 21) | (rt << 16) | (rd << 11) | (sa << 6) | f[r64() % (sizeof f / 4)];
    }
    if (k < 88 && r64() % 2) {                                                      // VU0 macro mode, 128-bit integers
        if (r64() % 4 == 0) {
            static const uint32_t f[] = {0x09 | 0x0E << 6, 0x29 | 0x0E << 6, 0x09 | 0x12 << 6, 0x29 | 0x12 << 6, 0x29 | 0x13 << 6, 0x08 | 0x12 << 6, 0x28 | 0x12 << 6};
            return (0x1Cu << 26) | (rs << 21) | (rt << 16) | (rd << 11) | f[r64() % 7];
        }
        static const uint32_t t1[] = {0x00, 0x04, 0x08, 0x0C, 0x10, 0x14, 0x18, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F};
        static const uint32_t t2[] = {0x00, 0x04, 0x08, 0x0C, 0x18, 0x28, 0x29, 0x2A, 0x2C, 0x2D, 0x2E, 0x1F, 0x2F, 0x30, 0x31, 0x38, 0x3B, 0x1D, 0x10, 0x14};
        static const uint32_t moves[] = {0x01, 0x05, 0x02, 0x06};
        const uint32_t mask = r64() % 2 ? 15u : static_cast<uint32_t>(r64() % 16);
        const uint32_t head = (0x12u << 26) | ((16u | mask) << 21) | (rt << 16) | (rd << 11);
        const uint32_t which = static_cast<uint32_t>(r64() % 5);
        if (which == 0) { const uint32_t mv = moves[r64() % 4]; return (0x12u << 26) | (mv << 21) | (rt << 16) | ((mv & 2 ? 18u : rd) << 11); }
        if (which < 3) { uint32_t f = t1[r64() % 15]; if (f < 0x1C) f += static_cast<uint32_t>(r64() % 4); return head | (sa << 6) | f; }
        uint32_t f = t2[r64() % 20]; if (f < 0x1C) f += static_cast<uint32_t>(r64() % 4);
        return head | ((f >> 2) << 6) | 0x3C | (f & 3);
    }
    if (k < 84) return 0;                                                           // NOP
    const uint32_t off = static_cast<uint32_t>(static_cast<int32_t>(r64() % 64) - 32) & 0xFFFF;
    switch (r64() % 12) {
    case 0: return (0x04u << 26) | (rs << 21) | (rt << 16) | off;                   // BEQ
    case 1: return (0x05u << 26) | (rs << 21) | (rt << 16) | off;                   // BNE
    case 2: return (0x06u << 26) | (rs << 21) | off;                                // BLEZ
    case 3: return (0x07u << 26) | (rs << 21) | off;                                // BGTZ
    case 4: return (0x14u << 26) | (rs << 21) | (rt << 16) | off;                   // BEQL
    case 5: return (0x15u << 26) | (rs << 21) | (rt << 16) | off;                   // BNEL
    case 6: return (0x01u << 26) | (rs << 21) | (static_cast<uint32_t>(r64() % 4) << 16) | off;   // BLTZ/BGEZ(L)
    case 7: return (0x01u << 26) | (rs << 21) | ((0x10u + static_cast<uint32_t>(r64() % 4)) << 16) | off; // ...AL
    case 8: return (0x02u << 26) | (((textLo + (r64() % (textHi - textLo))) >> 2) & 0x03FFFFFFu);   // J
    case 9: return (0x03u << 26) | (((textLo + (r64() % (textHi - textLo))) >> 2) & 0x03FFFFFFu);   // JAL
    case 10: return (rs << 21) | 0x08u;                                             // JR
    default: return (rs << 21) | (rd << 11) | 0x09u;                                // JALR
    }
    (void)at;
}

double secondsSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}
// VU1's XGKICK: the packet leaves after the next instruction pair, wherever that pair is, in both engines.
long testKicks() {
    constexpr uint32_t kNop = 0x8000033Cu, kUp = 0x000002FFu, kEnd = 0x400002FFu;
    auto kick = [](int is) { return 0x800006FCu | uint32_t(is) << 11; };
    auto isw = [](int it, int is, int at) { return 5u << 25 | 8u << 21 | uint32_t(it) << 16 | uint32_t(is) << 11 | (uint32_t(at) & 0x7FF); };
    auto iaddiu = [](int it, int is, uint32_t n) { return 8u << 25 | uint32_t(it) << 16 | uint32_t(is) << 11 | n; };
    auto branch = [](int skip) { return 0x20u << 25 | (uint32_t(skip) & 0x7FF); };
    auto ibne = [](int it, int is, int skip) { return 0x29u << 25 | uint32_t(it) << 16 | uint32_t(is) << 11 | (uint32_t(skip) & 0x7FF); };
    struct Sent { uint32_t at; uint32_t word; bool operator==(const Sent& o) const { return at == o.at && word == o.word; } };
    std::vector<uint8_t> code(16384), data(16384);
    auto runIt = [&](const std::vector<std::pair<uint32_t, uint32_t>>& prog, bool fast) {
        for (size_t k = 0; k < code.size() / 8; ++k) {
            const uint32_t w[2] = {k < prog.size() ? prog[k].second : kNop, k < prog.size() ? prog[k].first : kEnd};
            std::memcpy(&code[k * 8], w, 8);
        }
        std::fill(data.begin(), data.end(), uint8_t(0));
        VU v(code.data(), 16384, data.data(), 16384);
        v.allowLazyFlags = true;
        v.useFast = fast;
        std::vector<Sent> sent;
        v.onXgkick = [&](uint32_t a) { uint32_t w; std::memcpy(&w, &data[a & 0x3FF0], 4); sent.push_back({a, w}); };
        v.run(0, 5000);
        return sent;
    };
    long bad = 0, n = 0;
    auto expect = [&](const char* what, const std::vector<std::pair<uint32_t, uint32_t>>& prog, const std::vector<Sent>& want) {
        for (int fast = 0; fast < 2; ++fast) { ++n; if (!(runIt(prog, fast) == want)) { ++bad; std::printf("kick, %s, %s: wrong\n", what, fast ? "translated" : "interpreter"); } }
    };
    const std::pair<uint32_t, uint32_t> one{kUp, iaddiu(1, 0, 1)}, two{kUp, iaddiu(2, 0, 2)}, at{kUp, iaddiu(3, 0, 5)};
    expect("store right after", {one, two, at, {kUp, kick(3)}, {kUp, isw(1, 0, 5)}, {kUp, isw(2, 0, 5)}, {kEnd, kNop}, {kUp, kNop}}, {{80, 1}});
    expect("store in the last pair", {one, two, at, {kEnd, kick(3)}, {kUp, isw(1, 0, 5)}, {kUp, isw(2, 0, 5)}}, {{80, 1}});
    expect("in the last pair", {one, two, at, {kEnd, kNop}, {kUp, kick(3)}, {kUp, isw(2, 0, 5)}}, {{80, 0}});
    expect("in a delay slot", {one, two, at, {kUp, branch(3)}, {kUp, kick(3)}, {kUp, isw(2, 0, 5)}, {kUp, kNop}, {kUp, isw(1, 0, 5)}, {kUp, isw(2, 0, 5)}, {kEnd, kNop}, {kUp, kNop}}, {{80, 1}});
    expect("two in a row", {one, two, at, {kUp, isw(1, 0, 5)}, {kUp, kick(3)}, {kUp, kick(0)}, {kUp, isw(2, 0, 0)}, {kUp, isw(1, 0, 0)}, {kEnd, kNop}, {kUp, kNop}}, {{80, 1}, {0, 2}});
    std::mt19937 rnd(4711);
    for (int c = 0; c < 20000; ++c) {
        std::vector<std::pair<uint32_t, uint32_t>> prog;
        const int len = 6 + int(rnd() % 60);
        for (int k = 0; k < len; ++k) {
            uint32_t lo = kNop;
            const int a = 1 + int(rnd() % 3), b = int(rnd() % 4);
            switch (rnd() % 8) {
            case 0: case 1: lo = kick(b); break;
            case 2: case 3: lo = isw(a, b, int(rnd() % 6)); break;
            case 4: case 5: lo = iaddiu(a, b, rnd() % 4); break;
            case 6: if (k + 8 < len && !prog.empty() && (prog.back().second >> 25) != 0x20 && (prog.back().second >> 25) != 0x29) lo = rnd() % 2 ? branch(1 + int(rnd() % 5)) : ibne(a, b, 1 + int(rnd() % 5)); break;
            default: break;
            }
            prog.push_back({kUp, lo});
        }
        if ((prog.back().second >> 25) == 0x20 || (prog.back().second >> 25) == 0x29) prog.back().second = kNop;
        ++n;
        if (!(runIt(prog, false) == runIt(prog, true)) && ++bad <= 5) std::printf("kick, random program %d: the engines differ\n", c);
    }
    std::printf("VU1 packets: %ld checks, %ld wrong\n", n, bad);
    return bad;
}
// Every COP2 macro instruction and 128-bit one with a handler, alone, on numbers with many zeros, denormals and
// huge ones among them; in blocks that keep the MAC and status flags the flags have to be right as well.
long testMacro(Machine& a, Machine& b) {
    std::vector<uint32_t> heads;
    for (uint32_t f = 0; f < 0x32; ++f) heads.push_back(f);
    for (uint32_t i = 0; i < 0x33; ++i) if (i != 0x23 && i != 0x27) heads.push_back((i >> 2) << 6 | 0x3C | (i & 3));
    static const uint32_t mmi[] = {0x09 | 0x10 << 6, 0x09 | 0x1C << 6, 0x09 | 0x1F << 6, 0x09 | 0x13 << 6, 0x08 | 0x02 << 6, 0x08 | 0x03 << 6,
                                   0x08 | 0x07 << 6, 0x28 | 0x03 << 6, 0x28 | 0x07 << 6, 0x28 | 0x1A << 6, 0x30 | 0x03 << 6, 0x30 | 0x04 << 6};
    const uint32_t base = 0x00190000u;
    long n = 0, bad = 0;
    for (int flags = 0; flags < 2; ++flags) {
        a.cpu.vu0FlagsRead = b.cpu.vu0FlagsRead = flags;
        b.cpu.flushBlocks();
        for (size_t h = 0; h < heads.size() + 12; ++h) {
            long wrong = 0;
            for (int c = 0; c < 3000; ++c) {
                const uint32_t rt = r64() % 32, rs = r64() % 32, rd = r64() % 8 ? r64() % 32 : 0;
                const uint32_t mask = r64() % 2 ? 15u : static_cast<uint32_t>(r64() % 16);
                uint32_t op;
                if (h >= heads.size()) op = 0x1Cu << 26 | rs << 21 | rt << 16 | rd << 11 | mmi[h - heads.size()];
                else op = 0x12u << 26 | (16u | mask) << 21 | rt << 16 | rs << 11 | heads[h] | (heads[h] < 0x3C ? rd << 6 : 0);
                const uint32_t code[3] = {op, 31u << 21 | 8u, 0};                 // op; jr ra; nop
                for (uint32_t i = 0; i < 3; ++i) {
                    std::memcpy(a.bus.ram.data() + base + 4 * i, &code[i], 4);
                    std::memcpy(b.bus.hostPointer(base + 4 * i, 4), &code[i], 4);
                }
                randomState(a.cpu, base, base + 0x100);
                static const uint32_t odd[] = {0, 0x80000000u, 1, 0x807FFFFFu, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7F800000u, 0xFFFFFFFFu, 0x00800000u, 0x80800000u, 0x4F000000u, 0xCF000000u};
                for (int i = 1; i < 32; ++i) for (int k = 0; k < 4; ++k) if (r64() % 6 == 0) std::memcpy(&a.cpu.vu0.vf[i][k], &odd[r64() % 12], 4);
                for (int k = 0; k < 4; ++k) if (r64() % 6 == 0) std::memcpy(&a.cpu.vu0.acc[k], &odd[r64() % 12], 4);
                if (r64() % 3 == 0) std::memcpy(&a.cpu.vu0.q, &odd[r64() % 12], 4); else a.cpu.vu0.q = 1.5f;
                if (r64() % 3 == 0) std::memcpy(&a.cpu.vu0.i, &odd[r64() % 12], 4); else a.cpu.vu0.i = -2.25f;
                a.cpu.vu0.mac = r64() & 0xFFFF; a.cpu.vu0.status = r64() & 0xFFF;
                a.cpu.gpr[31].lo = base + 0x80;
                a.cpu.pc = base; a.cpu.nextPc = base + 4;
                a.cpu.requestStop(StopReason::None); b.cpu.requestStop(StopReason::None);
                a.cpu.errorMessage.clear(); b.cpu.errorMessage.clear();
                copyState(a.cpu, b.cpu);
                const EE::VU0 was = a.cpu.vu0;
                const uint32_t k = b.cpu.runOneBlock();
                for (uint32_t i = 0; i < k; ++i) { a.cpu.requestStop(StopReason::None); a.cpu.errorMessage.clear(); a.cpu.run(1); }
                ++n;
                std::string why;
                bool ok = same(a.cpu, b.cpu, why);
                if (ok && flags && (a.cpu.vu0.mac != b.cpu.vu0.mac || a.cpu.vu0.status != b.cpu.vu0.status)) { ok = false; why = "vu0 flags"; }
                if (!ok && ++wrong <= 2) {
                    std::printf("macro %08x (flags %d): %s\n", op, flags, why.c_str());
                    auto line = [](const char* what, const float* v) { uint32_t u[4]; std::memcpy(u, v, 16); std::printf("    %-9s %08x %08x %08x %08x\n", what, u[0], u[1], u[2], u[3]); };
                    line("s", was.vf[rs]); line("t", was.vf[rt]); line("acc", was.acc);
                    line("d", a.cpu.vu0.vf[rd]); line("d fast", b.cpu.vu0.vf[rd]); line("t", a.cpu.vu0.vf[rt]); line("t fast", b.cpu.vu0.vf[rt]);
                    line("acc", a.cpu.vu0.acc); line("acc fast", b.cpu.vu0.acc);
                    std::printf("    mac %x/%x status %x/%x\n", a.cpu.vu0.mac, b.cpu.vu0.mac, a.cpu.vu0.status, b.cpu.vu0.status);
                }
            }
            bad += wrong;
        }
    }
    a.cpu.vu0FlagsRead = b.cpu.vu0FlagsRead = false;
    b.cpu.flushBlocks();
    std::printf("vector instructions: %ld checks, %ld mismatches\n", n, bad);
    return bad;
}
} // namespace

int main(int argc, char** argv) {
    Machine a, b;                     // a: interpreter, b: block engine
    a.cpu.blockEngine = false;
    uint32_t textLo = 0x00100000u, textHi = 0x00110000u;
    long cases = 200000;
    if (argc > 1) {
        std::ifstream f(argv[1], std::ios::binary);
        if (!f) { std::printf("can't read %s\n", argv[1]); return 2; }
        f.read(reinterpret_cast<char*>(a.bus.ram.data()), Bus::kRamSize);
        textHi = 0x00600000u;
        // Native library hooks (left by the emulator the snapshot is from) would search random data forever.
        for (uint32_t at = 0; at + 4 <= Bus::kRamSize; at += 4) {
            uint32_t op; std::memcpy(&op, a.bus.ram.data() + at, 4);
            if ((op >> 26) == 0x3B && at >= textLo && at < textHi) { op = 0; std::memcpy(a.bus.ram.data() + at, &op, 4); }
        }
        if (argc > 2) cases = std::atol(argv[2]);
    } else {
        for (uint32_t at = textLo; at < textHi; at += 4) {
            const uint32_t op = randomOp(at, textLo, textHi);
            std::memcpy(a.bus.ram.data() + at, &op, 4);
        }
    }
    std::memcpy(b.bus.ram.data(), a.bus.ram.data(), Bus::kRamSize);
    const uint32_t rates[] = {8, 8, 12, 16, 20};
    long fails = 0, blocks = 0, instrs = 0;
    for (long c = 0; c < cases; ++c) {
        randomState(a.cpu, textLo, textHi);
        a.cpu.pc = textLo + static_cast<uint32_t>(r64() % ((textHi - textLo) / 4)) * 4;
        a.cpu.nextPc = a.cpu.pc + 4;
        a.cpu.cycleRate8 = b.cpu.cycleRate8 = rates[c % 5];
        copyState(a.cpu, b.cpu);
        for (int k = 0; k < 8; ++k) {
            a.cpu.requestStop(StopReason::None); b.cpu.requestStop(StopReason::None);
            a.cpu.errorMessage.clear(); b.cpu.errorMessage.clear();
            const uint64_t before = b.cpu.instructionCount;
            const uint32_t pcBefore = b.cpu.pc, npcBefore = b.cpu.nextPc;
            const uint32_t n = b.cpu.runOneBlock();
            ++blocks; instrs += n;
            // The interpreter's budget is in cycles: run it for the same number of instructions.
            for (uint32_t i = 0; i < n; ++i) { a.cpu.requestStop(StopReason::None); a.cpu.errorMessage.clear(); if (a.cpu.run(1) == StopReason::Error) {} }
            (void)before;
            std::string why;
            if (!same(a.cpu, b.cpu, why)) {
                if (++fails <= 10) {
                    uint32_t op; std::memcpy(&op, a.bus.ram.data() + (b.cpu.pc & 0x01FFFFFF), 4);
                    std::printf("case %ld block %d (%u instrs) from %08x/%08x: %s\n", c, k, n, pcBefore, npcBefore, why.c_str());
                    if (fails <= 4) for (uint32_t q = 0; q < n + 2 && q < 12; ++q) {
                        uint32_t o; std::memcpy(&o, a.bus.ram.data() + ((pcBefore + 4 * q) & 0x01FFFFFF), 4);
                        uint32_t o2; std::memcpy(&o2, b.bus.ram.data() + ((pcBefore + 4 * q) & 0x01FFFFFF), 4);
                        std::printf("   %08x: %08x %08x\n", pcBefore + 4 * q, o, o2);
                    }
                }
                copyState(a.cpu, b.cpu);
                break;
            }
        }
        if (c % 2000 == 1999 && std::memcmp(a.bus.ram.data(), b.bus.ram.data(), Bus::kRamSize)) {
            for (uint32_t i = 0; i < Bus::kRamSize; ++i)
                if (a.bus.ram[i] != b.bus.ram[i]) { std::printf("RAM differs at %08x (by case %ld)\n", i, c); break; }
            ++fails;
            std::memcpy(b.bus.ram.data(), a.bus.ram.data(), Bus::kRamSize);
            b.cpu.flushBlocks();
        }
    }
    std::printf("%ld cases, %ld blocks, %ld instructions, %ld mismatches; compiled %llu, invalidated %llu, step blocks %llu\n",
                cases, blocks, instrs, fails, (unsigned long long)b.cpu.blockStats.compiled,
                (unsigned long long)b.cpu.blockStats.invalidated, (unsigned long long)b.cpu.blockStats.stepRuns);

    // Whole run() calls (block linking, budget handling): the block engine runs a budget,
    // the interpreter then runs exactly as many cycles.
    {
        long runFails = 0;
        for (long c = 0; c < cases / 10; ++c) {
            randomState(a.cpu, textLo, textHi);
            a.cpu.pc = textLo + static_cast<uint32_t>(r64() % ((textHi - textLo) / 4)) * 4;
            a.cpu.nextPc = a.cpu.pc + 4;
            a.cpu.cycleRate8 = b.cpu.cycleRate8 = 8;
            copyState(a.cpu, b.cpu);
            for (int k = 0; k < 4; ++k) {
                a.cpu.requestStop(StopReason::None); b.cpu.requestStop(StopReason::None);
                a.cpu.errorMessage.clear(); b.cpu.errorMessage.clear();
                const uint64_t before = b.cpu.instructionCount;
                b.cpu.run(50 + r64() % 3000);
                uint64_t left = b.cpu.instructionCount - before;
                // The interpreter stops at errors; resume it the same way the engine does.
                while (left) {
                    a.cpu.requestStop(StopReason::None); a.cpu.errorMessage.clear();
                    const uint64_t s0 = a.cpu.instructionCount;
                    a.cpu.run(1);
                    left -= std::min<uint64_t>(left, a.cpu.instructionCount - s0 ? a.cpu.instructionCount - s0 : 1);
                    if (b.cpu.errorMessage.size() && a.cpu.errorMessage == b.cpu.errorMessage) break;
                }
                std::string why;
                if (!same(a.cpu, b.cpu, why)) {
                    if (++runFails <= 5) std::printf("run case %ld/%d: %s\n", c, k, why.c_str());
                    copyState(a.cpu, b.cpu);
                    break;
                }
                if (b.cpu.errorMessage.size()) break;
            }
        }
        std::printf("run() checks: %ld cases, %ld mismatches\n", cases / 10, runFails);
        fails += runFails;
    }

    // Counting loops (fast-forwarded by the block engine): many shapes, both engines.
    {
        long loopFails = 0, loopCases = 0;
        const uint32_t base = 0x00180000u;
        for (int c = 0; c < 20000; ++c) {
            const uint32_t x = 1 + static_cast<uint32_t>(r64() % 30), y = (r64() % 3) ? 0u : 1 + static_cast<uint32_t>(r64() % 30);
            const uint32_t other = 1 + static_cast<uint32_t>(r64() % 30);
            const int32_t steps[] = {-1, 1, -2, 2, -3, 4, -8, 7};
            const int32_t st = steps[r64() % 8];
            std::vector<uint32_t> code;
            const int nops = static_cast<int>(r64() % 4);
            const bool preInc = r64() % 2, postInc = !preInc || r64() % 2;
            if (preInc) code.push_back((0x09u << 26) | (x << 21) | (x << 16) | (static_cast<uint32_t>(st) & 0xFFFF));
            if (r64() % 2) code.push_back((0x09u << 26) | (other << 21) | (other << 16) | (static_cast<uint32_t>(r64() % 9) & 0xFFFF));
            for (int i = 0; i < nops; ++i) code.push_back(0);
            const uint32_t kinds[] = {0x05u << 26 | (x << 21) | (y << 16), 0x07u << 26 | (x << 21), 0x06u << 26 | (x << 21),
                                      0x01u << 26 | (x << 21) | (1u << 16), 0x01u << 26 | (x << 21), 0x15u << 26 | (x << 21) | (y << 16)};
            const uint32_t br = kinds[r64() % 6];
            const uint32_t off = static_cast<uint32_t>(-static_cast<int32_t>(code.size() + 1)) & 0xFFFF;
            code.push_back(br | off);
            code.push_back(postInc ? ((0x09u << 26) | (x << 21) | (x << 16) | (static_cast<uint32_t>(st) & 0xFFFF)) : 0);
            code.push_back(0x0000000Du);                                   // BREAK after the loop
            for (size_t i = 0; i < code.size(); ++i) {
                std::memcpy(a.bus.ram.data() + base + 4 * i, &code[i], 4);
                std::memcpy(b.bus.hostPointer(base + 4 * static_cast<uint32_t>(i), 4), &code[i], 4);   // drops old blocks
            }
            randomState(a.cpu, textLo, textHi);
            const int64_t starts[] = {0, 1, -1, 5, -5, 100, -100, 1000, 70000, -70000, 0x7FFFFFF0, -0x7FFFFFF0};
            a.cpu.gpr[x].lo = static_cast<uint64_t>(starts[r64() % 12] + static_cast<int64_t>(r64() % 3));
            if (r64() % 4 == 0) a.cpu.gpr[x].lo ^= 0x100000000ull;               // not sign-extended
            if (y) a.cpu.gpr[y].lo = static_cast<uint64_t>(starts[r64() % 12]);
            a.cpu.pc = base; a.cpu.nextPc = base + 4;
            a.cpu.cycleRate8 = b.cpu.cycleRate8 = rates[c % 5];
            copyState(a.cpu, b.cpu);
            for (int k = 0; k < 6; ++k) {
                a.cpu.requestStop(StopReason::None); b.cpu.requestStop(StopReason::None);
                a.cpu.errorMessage.clear(); b.cpu.errorMessage.clear();
                const uint32_t n = b.cpu.runOneBlock();
                for (uint32_t i = 0; i < n; ++i) { a.cpu.requestStop(StopReason::None); a.cpu.errorMessage.clear(); a.cpu.run(1); }
                ++loopCases;
                std::string why;
                if (!same(a.cpu, b.cpu, why)) {
                    if (++loopFails <= 5) std::printf("loop case %d step %d (%u instrs, step %d): %s\n", c, k, n, st, why.c_str());
                    break;
                }
            }
        }
        std::printf("counting loops: %ld checks, %ld mismatches; loops skipped %llu, iterations %llu\n", loopCases, loopFails,
                    (unsigned long long)b.cpu.blockStats.loopsSkipped, (unsigned long long)b.cpu.blockStats.itersSkipped);
        fails += loopFails;
    }

    fails += testKicks();
    fails += testMacro(a, b);

    // Speed: long runs from the same states (errors and wild jumps just keep going).
    g_dataOnly = true;
    auto timeRun = [&](Machine& m, bool blocksOn) {
        m.cpu.blockEngine = blocksOn;
        m.cpu.cycleRate8 = 8;
        uint64_t total = 0;
        const auto t = std::chrono::steady_clock::now();
        for (int c = 0; c < 12000; ++c) {
            rng.seed(777 + c % 100);                 // the same code again and again, as games do
            randomState(m.cpu, textLo, textHi);
            m.cpu.pc = textLo + static_cast<uint32_t>(r64() % ((textHi - textLo) / 4)) * 4;
            m.cpu.nextPc = m.cpu.pc + 4;
            m.cpu.gpr[29].lo = 0x01F00000u;
            for (int k = 0; k < 20; ++k) {
                m.cpu.requestStop(StopReason::None);
                const uint64_t before = m.cpu.instructionCount;
                m.cpu.run(500);
                total += m.cpu.instructionCount - before;
            }
        }
        return total / secondsSince(t) / 1e6;
    };
    const double mi = timeRun(a, false), mb = timeRun(b, true);
    std::printf("speed: interpreter %.1f M instr/s, block engine %.1f M instr/s (%.2fx); blocks compiled %llu, invalidated %llu\n",
                mi, mb, mb / mi, (unsigned long long)b.cpu.blockStats.compiled, (unsigned long long)b.cpu.blockStats.invalidated);
    return fails ? 1 : 0;
}
