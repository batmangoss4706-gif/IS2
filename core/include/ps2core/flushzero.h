#pragma once
#include <cstdint>
#if defined(__SSE2__)
#include <immintrin.h>
#endif

namespace ps2 {
// Denormals count as zero on the PS2; the CPU does that by itself in this mode.
struct FlushToZero {
#if defined(__aarch64__)
    uint64_t old;
    FlushToZero() { __asm__ volatile("mrs %0, fpcr" : "=r"(old)); set(old | (1ull << 24)); }
    ~FlushToZero() { set(old); }
    static void set(uint64_t v) { __asm__ volatile("msr fpcr, %0" : : "r"(v)); }
    static uint64_t get() { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
    static uint64_t normal(uint64_t v) { return v & ~(1ull << 24); }
#elif defined(__SSE2__)
    unsigned old;
    FlushToZero() : old(_mm_getcsr()) { set(old | 0x8040); }
    ~FlushToZero() { set(old); }
    static void set(uint64_t v) { _mm_setcsr(static_cast<unsigned>(v)); }
    static uint64_t get() { return _mm_getcsr(); }
    static uint64_t normal(uint64_t v) { return v & ~0x8040ull; }
#endif
};
} // namespace ps2
