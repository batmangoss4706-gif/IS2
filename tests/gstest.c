// GS test: sends GIF packets through DMA channel 2 (and a DMA chain) to draw a
// background sprite, a Gouraud triangle and a sprite textured from a 4-bit
// texture with a CLUT, then waits a few frames so the display is read out.
// Build: sdk/build.sh tests/bin/gstest.elf tests/gstest.c -mabi=n32
#include "ps2host.h"

typedef unsigned long long u64;
#define REG64(a) (*(volatile u64*)(a))
#define REG32(a) (*(volatile unsigned*)(a))

static u64 pkt[512] __attribute__((aligned(16)));
static u64 chain[64] __attribute__((aligned(16)));
static int n;

static void giftag(unsigned nloop, int eop, unsigned flg, unsigned nreg, u64 regs) {
    pkt[n++] = nloop | ((u64)eop << 15) | ((u64)flg << 58) | ((u64)nreg << 60);
    pkt[n++] = regs;
}
static void ad(unsigned reg, u64 v) { pkt[n++] = v; pkt[n++] = reg; }

static void dmaGif(void* p, unsigned qwc) {
    REG32(0x1000A010) = (unsigned)(unsigned long)p;   // MADR
    REG32(0x1000A020) = qwc;                          // QWC
    REG32(0x1000A000) = 0x101;                        // CHCR: from memory, normal, start
    while (REG32(0x1000A000) & 0x100) {}
}

int main(void) {
    // Display: circuit 1, 256x128, 32-bit, frame buffer at page 0
    REG64(0x12000000) = 0x1;                                          // PMODE EN1
    REG64(0x12000070) = (4ull << 9);                                  // DISPFB1: FBW 4 (256 px)
    REG64(0x12000080) = (255ull << 32) | (127ull << 44);              // DISPLAY1: 256x128

    n = 0;
    giftag(9, 0, 0, 1, 0xE);
    ad(0x4C, (4ull << 16));                                           // FRAME_1: FBP 0, FBW 4, CT32
    ad(0x40, (255ull << 16) | (127ull << 48));                        // SCISSOR_1
    ad(0x18, 0);                                                      // XYOFFSET_1
    ad(0x47, 0);                                                      // TEST_1
    ad(0x1A, 1);                                                      // PRMODECONT
    ad(0x00, 6);                                                      // PRIM: sprite
    ad(0x01, 32 | (32 << 8) | (64u << 16) | (0x80u << 24));           // RGBAQ
    ad(0x05, 0);                                                      // XYZ2 (0,0)
    ad(0x05, (256 << 4) | ((u64)(128 << 4) << 16));                   // XYZ2 (256,128)
    // Gouraud triangle in PACKED mode: PRIM via PRE, then RGBAQ + XYZ2 per vertex
    giftag(3, 0, 0, 2, 0x51);
    pkt[n - 2] |= (1ull << 46) | ((u64)(3 | 8) << 47);                // PRE, PRIM = triangle, IIP
    pkt[n++] = 255; pkt[n++] = 0;                                     // red
    pkt[n++] = (10 << 4) | ((u64)(10 << 4) << 32); pkt[n++] = 0;
    pkt[n++] = 0 | ((u64)255 << 32); pkt[n++] = 0;                    // green
    pkt[n++] = (120 << 4) | ((u64)(10 << 4) << 32); pkt[n++] = 0;
    pkt[n++] = 0; pkt[n++] = 255;                                     // blue
    pkt[n++] = (10 << 4) | ((u64)(120 << 4) << 32); pkt[n++] = 0;
    // Upload a 16x16 4-bit texture at block 0x1000 and its 16-colour CLUT at 0x1100
    giftag(4, 0, 0, 1, 0xE);
    ad(0x50, (0x1000ull << 32) | (1ull << 48) | (0x14ull << 56));     // BITBLTBUF: T4, DBW 1
    ad(0x51, 0);
    ad(0x52, 16 | (16ull << 32));
    ad(0x53, 0);
    giftag(8, 0, 2, 0, 0);                                            // IMAGE: 128 bytes
    for (int i = 0; i < 16; ++i) {
        u64 w = 0;
        for (int k = 0; k < 16; ++k) {                                // texel index = (x/4 + y/4*4) & 15
            int texel = i * 16 + k, x = texel & 15, y = texel >> 4;
            w |= (u64)(((x >> 2) + (y >> 2) * 4) & 15) << (k * 4);
        }
        pkt[n++] = w;
    }
    giftag(4, 0, 0, 1, 0xE);
    ad(0x50, (0x1100ull << 32) | (1ull << 48) | (0ull << 56));        // CLUT as CT32, 8x2
    ad(0x51, 0);
    ad(0x52, 8 | (2ull << 32));
    ad(0x53, 0);
    giftag(4, 0, 2, 0, 0);
    for (int i = 0; i < 16; ++i) {
        unsigned c = (unsigned)((i * 16) | ((255 - i * 16) << 8) | (((i & 3) * 80) << 16) | (0x80u << 24));
        if (i & 1) pkt[n - 1] |= (u64)c << 32; else pkt[n++] = c;
    }
    dmaGif(pkt, (unsigned)(n / 2));

    // Second packet through a DMA chain (cnt + end tags): the textured sprite.
    n = 0;
    giftag(7, 1, 0, 1, 0xE);
    ad(0x06, 0x1000ull | (1ull << 14) | (0x14ull << 20) | (4ull << 26) | (4ull << 30) | (1ull << 35) |
             (0x1100ull << 37) | (1ull << 61));                       // TEX0_1: T4 16x16, decal, CLUT CT32
    ad(0x08, 0);                                                      // CLAMP_1: repeat
    ad(0x00, 6 | (1 << 4) | (1 << 8));                                // PRIM: sprite, textured, UV
    ad(0x03, 0);                                                      // UV (0,0)
    ad(0x05, (140 << 4) | ((u64)(20 << 4) << 16));
    ad(0x03, (32 << 4) | ((u64)(32 << 4) << 16));                     // UV (32,32): repeats twice
    ad(0x05, (204 << 4) | ((u64)(84 << 4) << 16));
    giftag(1, 1, 0, 1, 0xE);
    ad(0x61, 0);                                                      // FINISH
    int q = n / 2;
    chain[0] = (u64)q | (1ull << 28); chain[1] = 0;                   // cnt: q qwords follow
    for (int i = 0; i < n; ++i) chain[2 + i] = pkt[i];
    chain[2 + n] = (7ull << 28); chain[3 + n] = 0;                    // end
    REG32(0x1000A030) = (unsigned)(unsigned long)chain;               // TADR
    REG32(0x1000A020) = 0;
    REG32(0x1000A000) = 0x105;                                        // chain mode, start
    while (REG32(0x1000A000) & 0x100) {}

    // VU1: upload a microprogram (MPG) and a GIF packet with float positions (UNPACK),
    // run it (MSCAL). It converts the positions to 12.4 fixed point with FTOI4 and
    // sends the packet to the GS with XGKICK: a yellow triangle.
    {
        static unsigned vif[128] __attribute__((aligned(16)));
        int k = 0;
        const unsigned NOPU = 0x000002FF, NOPL = 0x8000033C;
        const unsigned FTOI4 = (0xFu << 21) | (2u << 16) | (1u << 11) | (5u << 6) | 0x3D;   // ftoi4 vf2, vf1
        unsigned prog[2 * 12]; int pc = 0;
        for (int v = 0; v < 3; ++v) {
            unsigned addr = 2 + 2 * v;
            prog[pc++] = (0xFu << 21) | (1u << 16) | addr;  prog[pc++] = NOPU;           // lq vf1, addr(vi0)
            prog[pc++] = NOPL;                              prog[pc++] = FTOI4;
            prog[pc++] = (1u << 25) | (0xFu << 21) | (2u << 11) | addr; prog[pc++] = NOPU;   // sq vf2, addr(vi0)
        }
        prog[pc++] = 0x800006FC; prog[pc++] = NOPU | 0x40000000u;                        // xgkick vi0 [E]
        prog[pc++] = NOPL;       prog[pc++] = NOPU;
        vif[k++] = 0;                                                                    // NOP (aligns the code)
        vif[k++] = (0x4Au << 24) | ((unsigned)(pc / 2) << 16) | 0;                       // MPG n at 0
        for (int i = 0; i < pc; ++i) vif[k++] = prog[i];
        while (k & 3) vif[k++] = 0;
        vif[k++] = 0x01000404;                                                           // STCYCL 4,4
        vif[k++] = (0x6Cu << 24) | (7u << 16) | 0;                                       // UNPACK V4-32, 7 qwords at 0
        // GIF tag: 3 loops, EOP, PRE triangle, PACKED, 2 regs RGBAQ, XYZ2
        unsigned long long tag0 = 3 | (1ull << 15) | (1ull << 46) | (3ull << 47) | (2ull << 60);
        vif[k++] = (unsigned)tag0; vif[k++] = (unsigned)(tag0 >> 32); vif[k++] = 0x51; vif[k++] = 0;
        float pos[3][2] = {{220, 90}, {250, 120}, {190, 120}};
        for (int v = 0; v < 3; ++v) {
            vif[k++] = 255; vif[k++] = 255; vif[k++] = 0; vif[k++] = 128;                   // RGBA
            union { float f; unsigned u; } x = {pos[v][0]}, y = {pos[v][1]}, z = {0.0f};
            vif[k++] = x.u; vif[k++] = y.u; vif[k++] = z.u; vif[k++] = 0;                 // float x, y
        }
        vif[k++] = (0x14u << 24) | 0;                                                    // MSCAL 0
        while (k & 3) vif[k++] = 0;
        REG32(0x10009010) = (unsigned)(unsigned long)vif;
        REG32(0x10009020) = (unsigned)(k / 4);
        REG32(0x10009000) = 0x101;
        while (REG32(0x10009000) & 0x100) {}
    }

    ps2_print("finish: ");
    ps2_print_int((int)((REG64(0x12001000) >> 1) & 1));
    ps2_print("\n");
    for (;;) {}
}
