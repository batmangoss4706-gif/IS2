// A game that shows two buffers in turn and draws each picture in passes, with a picture of its own
// (a shadow, an outline) in between: every picture has to be whole, also when the emulator is behind.
// Build: sdk/build.sh tests/bin/fliptest.elf tests/fliptest.c -mabi=n32
#include "ps2host.h"
typedef unsigned long long u64;
#define REG64(a) (*(volatile u64*)(a))
#define REG32(a) (*(volatile unsigned*)(a))
static u64 pkt[256] __attribute__((aligned(16)));
static int n;
static void ad(unsigned reg, u64 v) { pkt[n++] = v; pkt[n++] = reg; }
static void target(unsigned page, unsigned w, unsigned h) {
    ad(0x4C, page | (4ull << 16)); ad(0x40, ((u64)(w - 1) << 16) | ((u64)(h - 1) << 48));
}
static void box(int x0, int y0, int x1, int y1, unsigned rgb) {
    ad(0x00, 6); ad(0x01, rgb | (0x80u << 24));
    ad(0x05, (x0 << 4) | ((u64)(y0 << 4) << 16)); ad(0x05, (x1 << 4) | ((u64)(y1 << 4) << 16));
}
static void copy(unsigned block, int x0, int y0, int x1, int y1) {        // from a 64x64 picture
    ad(0x06, block | (1ull << 14) | (6ull << 26) | (6ull << 30) | (1ull << 35)); ad(0x08, 0);
    ad(0x00, 6 | (1 << 4) | (1 << 8));
    ad(0x03, 0); ad(0x05, (x0 << 4) | ((u64)(y0 << 4) << 16));
    ad(0x03, (64 << 4) | ((u64)(64 << 4) << 16)); ad(0x05, (x1 << 4) | ((u64)(y1 << 4) << 16));
}
int main(void) {
    REG64(0x12000000) = 0x1;
    REG64(0x12000070) = (4ull << 9);
    REG64(0x12000080) = (255ull << 32) | (127ull << 44);
    unsigned back = 16;                                      // the buffers are at pages 0 and 16, the extra pictures at 40 and 42
    for (int frame = 0;; ++frame) {
        n = 2;
        ad(0x18, 0); ad(0x47, 0); ad(0x1A, 1); ad(0x3B, 0);
        target(back, 256, 128); box(0, 0, 256, 128, 0x204020);          // the ground
        ad(0x4C, 40 | (1ull << 16)); box(0, 0, 64, 64, 0xC04040);       // a shadow, drawn apart
        ad(0x3F, 0); target(back, 256, 128); copy(40 * 32, 16, 16, 80, 80);
        ad(0x4C, 42 | (1ull << 16)); box(0, 0, 64, 64, 0x40C040);       // an outline, drawn apart
        ad(0x3F, 0); target(back, 256, 128); copy(42 * 32, 96, 16, 160, 80);
        box(176, 16, 240, 80, 0x4040FF);                                 // the fighter
        pkt[0] = (unsigned)(n / 2 - 1) | (1u << 15) | (1ull << 60); pkt[1] = 0xE;
        REG32(0x1000A010) = (unsigned)(unsigned long)pkt; REG32(0x1000A020) = (unsigned)(n / 2); REG32(0x1000A000) = 0x101;
        while (REG32(0x1000A000) & 0x100) {}
        REG64(0x12001000) = 8;                                           // wait for the vertical blank, then show it
        while (!(REG64(0x12001000) & 8)) {}
        REG64(0x12000070) = back | (4ull << 9);
        back ^= 16;
    }
}
