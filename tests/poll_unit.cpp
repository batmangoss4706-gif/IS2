// Leaving out the rounds of a thread that asks again and again (core/src/pollskip.cpp) must not be noticeable: programs
// of that kind, most of them put together at random, have to end with the same registers and memory as when every round
// is run.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "ps2core/system.h"

using namespace ps2;

static int fails = 0;
static void check(bool ok, const char* what, uint32_t n = 0) { if (!ok) { ++fails; std::printf("FAILED: %s (%u)\n", what, n); } }

namespace {
constexpr uint32_t kCode = 0x00100000, kData = 0x00200000, kDone = kData + 0x800;
enum { zero, at, v0, v1, a0, a1, t0 = 8, t1, t2, t3, t4, t5, t6, t7, s0, s1, s2, s3 };

struct Asm {
    std::vector<uint32_t> w;
    void i(uint32_t kind, uint32_t rs, uint32_t rt, int imm) { w.push_back(kind << 26 | rs << 21 | rt << 16 | (static_cast<uint32_t>(imm) & 0xFFFF)); }
    void r(uint32_t fn, uint32_t rs, uint32_t rt, uint32_t rd, uint32_t sh = 0) { w.push_back(rs << 21 | rt << 16 | rd << 11 | sh << 6 | fn); }
    void li(uint32_t rt, uint32_t v) { i(0x0F, 0, rt, static_cast<int>(v >> 16)); i(0x0D, rt, rt, static_cast<int>(v & 0xFFFF)); }
    void call(int n) { i(0x09, 0, v1, n); w.push_back(0x0C); }
    void nop() { w.push_back(0); }
};

std::vector<uint8_t> elf(const std::vector<uint32_t>& code) {
    std::vector<uint8_t> f(84 + code.size() * 4);
    auto p16 = [&](size_t at, uint16_t v) { std::memcpy(&f[at], &v, 2); };
    auto p32 = [&](size_t at, uint32_t v) { std::memcpy(&f[at], &v, 4); };
    std::memcpy(f.data(), "\x7F" "ELF\1\1\1", 7);
    p16(16, 2); p16(18, 8); p32(20, 1); p32(24, kCode); p32(28, 52); p16(40, 52); p16(42, 32); p16(44, 1);
    p32(52, 1); p32(56, 84); p32(60, kCode); p32(64, kCode); p32(68, static_cast<uint32_t>(code.size() * 4)); p32(72, static_cast<uint32_t>(code.size() * 4)); p32(76, 7); p32(80, 16);
    std::memcpy(&f[84], code.data(), code.size() * 4);
    return f;
}

struct End { std::vector<uint8_t> memory; uint64_t regs[32]; uint64_t cycles = 0, skipped = 0; bool over = false; };

End run(const std::vector<uint8_t>& program, bool skip, uint32_t flagAt = 0, bool blocks = true) {
    auto s = std::make_unique<System>();
    s->pollSkipping = skip;
    s->setEeBlocks(blocks);
    std::string why;
    End e;
    if (!s->loadElf(program, &why)) { std::printf("%s\n", why.c_str()); return e; }
    const uint64_t from = s->cpu().instructionCount;
    for (uint32_t f = 0; f < 200 && !s->halted(); ++f) {
        if (flagAt && f == flagAt) s->bus().write32(kData + 0x400, 1);
        s->runFrame();
    }
    e.over = s->halted() && s->bus().read32(kDone);
    e.cycles = s->cpu().instructionCount - from; e.skipped = s->pollSkipped;
    for (uint32_t a = kData; a < kData + 0x900; ++a) e.memory.push_back(s->bus().read8(a));
    for (int r = 0; r < 32; ++r) e.regs[r] = s->cpu().gpr[r].lo;
    return e;
}

// A semaphore in s0, the data in s1, the counter in s2 and in memory.
void start(Asm& p, uint32_t count) {
    p.li(s1, kData);
    p.i(0x09, 0, t0, 1);
    p.i(0x2B, s1, t0, 0x704); p.i(0x2B, s1, t0, 0x708);              // at most one, and it is there
    p.i(0x09, s1, a0, 0x700);
    p.call(0x40);                                                    // CreateSema
    p.r(0x25, v0, 0, s0);
    p.li(s2, count);
    p.i(0x2B, s1, s2, 0x404);
}
void finish(Asm& p) {
    p.i(0x09, 0, t0, 1);
    p.i(0x2B, s1, t0, 0x800);
    p.i(0x09, 0, a0, 0); p.call(4);                                  // Exit
}
}

// The usual kind: take the lock, look, count down, give it back.
static void usual() {
    for (uint32_t flagAt : {0u, 7u, 20u}) {
        Asm p;
        start(p, flagAt ? 3000000 : 200000);
        const size_t loop = p.w.size();
        p.r(0x25, s0, 0, a0); p.call(0x44);
        p.i(0x23, s1, t1, 0x400);
        p.i(0x23, s1, t2, 0x404); p.i(0x09, t2, t2, -1); p.i(0x2B, s1, t2, 0x404);
        p.r(0x25, s0, 0, a0); p.call(0x42);
        p.call(0x2F);
        p.i(0x05, t1, 0, 3); p.nop();                                // the flag: out
        p.i(0x05, t2, 0, static_cast<int>(loop) - static_cast<int>(p.w.size()) - 1); p.nop();
        finish(p);
        const std::vector<uint8_t> f = elf(p.w);
        const End a = run(f, false, flagAt), b = run(f, true, flagAt);
        check(a.over && b.over, "it ends", flagAt);
        check(b.skipped > b.cycles / 2 && !a.skipped, "most of it is left out", flagAt);
        const double off = static_cast<double>(b.cycles) / static_cast<double>(a.cycles) - 1;
        check(off < 0.02 && off > -0.02, "it takes as long", flagAt);
        if (!flagAt) check(a.memory == b.memory && !std::memcmp(a.regs, b.regs, sizeof a.regs), "nothing else is different", flagAt);
        else {
            int32_t x, y; std::memcpy(&x, &a.memory[0x404], 4); std::memcpy(&y, &b.memory[0x404], 4);
            check(std::abs((3000000 - x) - (3000000 - y)) < (3000000 - x) / 50 + 20, "the counter has come as far", flagAt);
        }
    }
}

// Waiting for the vblank by looking at INTC_STAT, whose address may be made anew in every round (Jak and Daxter), with
// another way out after so many rounds or without.
static void vblanks() {
    for (uint32_t kind = 0; kind < 6; ++kind) {
        Asm p;
        p.li(s1, kData);
        p.i(0x09, 0, s2, 12);
        p.li(s3, 0x1000F000);
        const size_t again = p.w.size();
        if (kind >= 4) p.li(t2, 40000000);
        const size_t loop = p.w.size();
        if (kind == 0) p.i(0x23, s3, t0, 0);
        else if (kind < 3) { p.i(0x0F, 0, t0, 0x1001); p.i(0x23, t0, t0, -0x1000); }
        else { p.i(0x0F, 0, t0, 0x1000); p.i(0x0D, t0, t0, 0xF000); p.i(0x23, t0, t0, 0); }
        p.i(0x0C, t0, t0, 4);
        if (kind & 1) { p.nop(); p.nop(); }
        if (kind >= 4) {
            p.i(0x05, t0, 0, 4); p.nop();
            if (kind == 5) p.i(0x09, t2, t2, -1); else p.i(0x23, s1, t2, 0x20);
            p.i(kind == 5 ? 0x05 : 0x04, t2, 0, static_cast<int>(loop) - static_cast<int>(p.w.size()) - 1); p.nop();
        } else { p.i(0x04, t0, 0, static_cast<int>(loop) - static_cast<int>(p.w.size()) - 1); p.nop(); }
        p.i(0x09, 0, t1, 4); p.i(0x2B, s3, t1, 0);                   // seen
        p.i(0x23, s1, t1, 0); p.i(0x09, t1, t1, 1); p.i(0x2B, s1, t1, 0);
        p.i(0x09, s2, s2, -1);
        p.i(0x05, s2, 0, static_cast<int>(again) - static_cast<int>(p.w.size()) - 1); p.nop();
        finish(p);
        const std::vector<uint8_t> f = elf(p.w);
        const End a = run(f, false, 0, false), b = run(f, true);
        check(a.over && b.over && a.memory == b.memory && a.memory[0] == 12, "twelve vblanks are waited for", kind);
        const double off = static_cast<double>(b.cycles) - static_cast<double>(a.cycles);
        check(off < 41000 && off > -41000, "and it takes as long", kind);
    }
}

// Whatever else such a loop may do with its registers and memory.
static void atRandom(uint32_t seed, uint32_t& left) {
    uint32_t x = seed * 2654435761u + 1;
    auto rnd = [&](uint32_t n) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x % n; };
    Asm p;
    const int down = rnd(3) ? -1 : -static_cast<int>(1 + rnd(3));
    const uint32_t count = (4000 + rnd(9000)) * static_cast<uint32_t>(-down);
    start(p, count);
    for (uint32_t r = t0; r <= t7; ++r) p.li(r, rnd(3) ? rnd(200) : rnd(2) ? 0xFFFFFFF0u + rnd(16) : rnd(1u << 31));
    for (int k = 0; k < 8; ++k) p.i(0x2B, s1, t0 + rnd(8), k * 4);
    const size_t loop = p.w.size();
    p.r(0x25, s0, 0, a0); p.call(rnd(2) ? 0x44 : 0x45);
    const bool memory = rnd(2);                                      // where the counter is kept
    if (memory) { p.i(0x23, s1, s2, 0x404); }
    p.i(0x09, s2, s2, down);
    if (memory) p.i(0x2B, s1, s2, 0x404);
    const uint32_t many = 2 + rnd(12);
    for (uint32_t k = 0; k < many; ++k) {
        auto reg = [&] { return rnd(5) ? t0 + rnd(3) : rnd(2) ? static_cast<uint32_t>(s2) : t0 + rnd(8); };
        const uint32_t a = reg(), b = rnd(4) ? reg() : 0, to = t0 + rnd(4);
        const int near = rnd(2) ? static_cast<int>(rnd(60)) - 30 : static_cast<int>(rnd(8000)), at = static_cast<int>(rnd(8)) * 4;
        switch (rnd(22)) {
        case 0: case 1: p.i(0x09, a, to, static_cast<int>(rnd(9)) - 4); break;
        case 2: case 3: p.r(0x21, a, b, to); break;                  // ADDU
        case 4: p.r(0x23, a, b, to); break;                          // SUBU
        case 5: p.r(0x25, a, b, to); break;                          // OR
        case 6: p.r(0x2A, a, b, to); break;                          // SLT
        case 7: p.i(0x0A, a, to, near); break;                       // SLTI
        case 8: p.r(0x2B, a, b, to); break;                          // SLTU
        case 9: p.i(0x0C, a, to, near & 0xFF); break;                // ANDI
        case 10: case 11: p.i(0x23, s1, to, at); break;              // LW
        case 12: case 13: case 14: p.i(0x2B, s1, a, at); break;      // SW
        case 15: p.i(rnd(2) ? 0x28 : 0x24, s1, to, at + static_cast<int>(rnd(4))); break;                       // SB, LBU
        case 16: p.i(rnd(2) ? 0x3F : 0x37, s1, to, at & ~7); break;  // SD, LD
        case 17: p.r(0x0A + rnd(2), a, b, to); break;                // MOVZ, MOVN
        case 18: p.r(0x2D, a, b, to); break;                         // DADDU
        case 19: p.r(0x00, 0, a, to, rnd(4)); break;                 // SLL
        case 20: p.i(4 + rnd(4), a, rnd(2) ? b : 0, 2); p.nop(); p.i(0x09, b, to, 1); break;                    // a branch over one (for BLEZ and BGTZ, b is no part of it)
        default: p.i(0x01, a, rnd(2), 2); p.nop(); p.i(0x09, to, to, 1); break;                                 // BLTZ, BGEZ
        }
        // (BLEZ and BGTZ have nothing where the second register is.)
        const size_t n = p.w.size();
        for (size_t j = n >= 3 ? n - 3 : 0; j < n; ++j) if ((p.w[j] >> 26 == 6 || p.w[j] >> 26 == 7)) p.w[j] &= ~(31u << 16);
    }
    // Something that comes out differently from some round in the middle on, or only in that one, and leaves a trace.
    for (uint32_t k = rnd(3); k--; ) {
        const uint32_t half = (count / static_cast<uint32_t>(-down) / 4 * (1 + rnd(3)) + rnd(50)) * static_cast<uint32_t>(-down) + rnd(2);
        const int slot = 0x40 + static_cast<int>(rnd(4)) * 4;
        p.li(t6, half);
        switch (rnd(7)) {
        case 0: p.r(0x2A, s2, t6, at); p.i(0x04, at, 0, 2); break;   // counter < half
        case 1: p.r(0x2A, t6, s2, at); p.i(0x04, at, 0, 2); break;   // half < counter
        case 2: p.i(0x0A, s2, at, static_cast<int>(half & 0x7FFF)); p.i(0x05, at, 0, 2); break;
        case 3: p.i(0x05, s2, t6, 2); break;                         // only when it is just that
        case 4: p.i(0x04, t6, s2, 2); break;
        case 5: p.r(0x23, s2, t6, at); p.i(6 + rnd(2), at, 0, 2); break;
        default: p.r(0x23, s2, t6, at); p.i(0x01, at, rnd(2), 2); break;
        }
        p.nop();
        if (rnd(3)) p.i(0x2B, s1, s2, slot);
        else { p.i(0x23, s1, t5, slot); p.i(0x09, t5, t5, 1); p.i(0x2B, s1, t5, slot); }
    }
    p.r(0x25, s0, 0, a0); p.call(0x42);
    if (rnd(2)) p.i(0x07, s2, 0, static_cast<int>(loop) - static_cast<int>(p.w.size()) - 1);                    // BGTZ
    else { p.i(0x0A, s2, at, 1); p.i(0x04, at, 0, static_cast<int>(loop) - static_cast<int>(p.w.size()) - 1); }
    p.nop();
    finish(p);
    const std::vector<uint8_t> f = elf(p.w);
    const End a = run(f, false), b = run(f, true);
    check(a.over == b.over, "it ends", seed);
    left += b.skipped != 0;
    if (a.over && !(a.memory == b.memory && !std::memcmp(a.regs, b.regs, sizeof a.regs))) {
        check(false, "a program ends as if every round had been run", seed);
        for (int r = 0; r < 32; ++r) if (a.regs[r] != b.regs[r]) std::printf("  r%d %llX, not %llX\n", r, static_cast<unsigned long long>(b.regs[r]), static_cast<unsigned long long>(a.regs[r]));
    }
}

int main(int argc, char** argv) {
    usual();
    vblanks();
    uint32_t left = 0;
    const uint32_t many = argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 150;
    for (uint32_t n = 1; n <= many; ++n) atRandom(n, left);
    check(left > many / 20, "some of those at random are such loops", left);
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::printf("loops that wait: all good (%u of %u at random had rounds left out)\n", left, many);
}
