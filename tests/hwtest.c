// Hardware that games lean on in different ways: waiting for DMA with BC0F/BC0T, VIF marks and
// interrupts, PATH3 masking, pictures read back from the GS and interleaved DMA. Build: sdk/build.sh tests/bin/hwtest.elf tests/hwtest.c -mabi=n32
#include "ps2host.h"
typedef unsigned long long u64;
#define REG64(a) (*(volatile u64*)(a))
#define REG32(a) (*(volatile unsigned*)(a))
#define SHOW(label, v) do { ps2_print(label ": "); ps2_print_int(v); ps2_print("\n"); } while (0)

static u64 pkt[256] __attribute__((aligned(16))), tex[256] __attribute__((aligned(16)));
static unsigned vif[256] __attribute__((aligned(16))), back[256] __attribute__((aligned(16)));
static int n, t;
static void ad(u64* p, int* i, unsigned reg, u64 v) { p[(*i)++] = v; p[(*i)++] = reg; }
static void tag(u64* p, int* i, unsigned nloop, unsigned flg, u64 regs) {
    p[(*i)++] = nloop | (1ull << 15) | ((u64)flg << 58) | (1ull << 60); p[(*i)++] = regs;
}
static void dma(unsigned base, void* p, unsigned qwc, unsigned chcr) {
    REG32(base + 0x10) = (unsigned)(unsigned long)p; REG32(base + 0x20) = qwc; REG32(base) = chcr;
}
static int bc0(int which) {                                       // was the branch taken?
    int r = 0;
    if (which == 0) __asm__ volatile(".set push\n.set noreorder\n.word 0x41000002\nli %0, 2\nli %0, 1\n.set pop" : "=r"(r));   // bc0f +2
    else __asm__ volatile(".set push\n.set noreorder\n.word 0x41010002\nli %0, 2\nli %0, 1\n.set pop" : "=r"(r));               // bc0t +2
    return r == 2;                                                // skipped the last one
}
// One 8x8 picture in one colour to block 0x1000, as one GIF packet each for setup and data.
static void upload(unsigned colour) {
    tag(tex, &t, 4, 0, 0xE);
    ad(tex, &t, 0x50, (0x1000ull << 32) | (1ull << 48)); ad(tex, &t, 0x51, 0); ad(tex, &t, 0x52, 8 | (8ull << 32)); ad(tex, &t, 0x53, 0);
    tex[t - 10] &= ~(1ull << 15);                                 // setup and picture are one packet
    tag(tex, &t, 32, 2, 0);
    for (int i = 0; i < 64; ++i) tex[t++] = colour | ((u64)colour << 32);
}
// Copies block 0x1000 to `to` inside the GS (through VIF1 DIRECT).
static void copyTo(unsigned to) {
    if (n & 3) while ((n & 3) != 3) vif[n++] = 0;
    else { vif[n++] = 0; vif[n++] = 0; vif[n++] = 0; }
    vif[n++] = 0x50000005;
    u64* p = (u64*)&vif[n]; int i = 0;
    tag(p, &i, 4, 0, 0xE);
    ad(p, &i, 0x50, 0x1000 | (1 << 16) | ((u64)to << 32) | (1ull << 48)); ad(p, &i, 0x51, 0); ad(p, &i, 0x52, 8 | (8ull << 32)); ad(p, &i, 0x53, 2);
    n += i * 2;
}
static unsigned readBack(unsigned from) {
    int i = 0;
    tag(pkt, &i, 4, 0, 0xE);
    ad(pkt, &i, 0x50, from | (1 << 16)); ad(pkt, &i, 0x51, 0); ad(pkt, &i, 0x52, 8 | (8ull << 32)); ad(pkt, &i, 0x53, 1);
    dma(0x1000A000, pkt, i / 2, 0x101); while (REG32(0x1000A000) & 0x100) {}
    dma(0x10009000, back, 16, 0x100); while (REG32(0x10009000) & 0x100) {}
    for (int k = 1; k < 64; ++k) if (back[k] != back[0]) return 0xBAD;
    return back[0];
}

int main(void) {
    REG32(0x1000E020) = 1 << 2; REG32(0x1000E010) = 1 << 2;       // D_PCR: GIF; its status cleared
    SHOW("GIF DMA not done: bc0f taken", bc0(0));
    SHOW("GIF DMA not done: bc0t taken", bc0(1));
    { int i = 0; tag(pkt, &i, 1, 0, 0xE); ad(pkt, &i, 0x3D, 0); dma(0x1000A000, pkt, i / 2, 0x101); }
    SHOW("GIF DMA done: bc0f taken", bc0(0));
    SHOW("GIF DMA done: bc0t taken", bc0(1));

    // Two textures go to the same place; each has to be used before the next one arrives.
    REG64(0x10005000) = 0x06008000ull; REG64(0x10005008) = 0;     // MSKPATH3 on, through the FIFO
    t = 0; upload(0x11223344); upload(0x55667788);
    dma(0x1000A000, tex, t / 2, 0x101);
    n = 0;
    vif[n++] = 0x06000000; vif[n++] = 0; vif[n++] = 0x06008000; vif[n++] = 0x13000000;    // one packet through, FLUSHA
    copyTo(0x1100);
    vif[n++] = 0x06000000; vif[n++] = 0; vif[n++] = 0x06008000; vif[n++] = 0x13000000;
    copyTo(0x1200);
    vif[n++] = 0x07001234; vif[n++] = 0x06000000; while (n & 3) vif[n++] = 0;             // MARK, PATH3 open again
    dma(0x10009000, vif, n / 4, 0x101);
    while (REG32(0x10003C30) != 0x1234) {}
    SHOW("VIF1 mark arrived", (REG32(0x10003C00) >> 6) & 1);
    SHOW("first texture", readBack(0x1100) == 0x11223344);
    SHOW("second texture", readBack(0x1200) == 0x55667788);

    vif[0] = 0x80000042; vif[1] = 0; vif[2] = 0; vif[3] = 0x07004321;                    // NOP with an interrupt: the VIF stops
    dma(0x10009000, vif, 1, 0x101);
    while (!(REG32(0x1000F000) & 32)) {}
    SHOW("VIF1 interrupt code", REG32(0x10003C80));
    SHOW("stopped after it", (REG32(0x10003C00) >> 10) & 1);
    SHOW("mark not reached", REG32(0x10003C30) != 0x4321);
    REG32(0x10003C10) = 8;                                        // go on
    SHOW("mark reached", REG32(0x10003C30) == 0x4321);
    SHOW("interrupt flag cleared", ((REG32(0x10003C00) >> 11) & 1) == 0);

    for (int i = 0; i < 64; ++i) back[i] = i;                     // take 1 quadword, leave out 3, take 1...
    REG32(0x1000E030) = 3 | (1 << 16);
    REG32(0x1000D480) = 0x100; dma(0x1000D400, back, 4, 0x108);
    volatile unsigned* spr = (volatile unsigned*)0x70000100;
    SHOW("interleaved to scratchpad", spr[0] == 0 && spr[4] == 16 && spr[8] == 32 && spr[12] == 48);
    for (int i = 0; i < 64; ++i) back[i] = 0;
    REG32(0x1000D080) = 0x100; dma(0x1000D000, back, 4, 0x108);
    SHOW("interleaved back", back[16] == 16 && back[32] == 32 && back[48] == 48 && back[4] == 0);

    // toIPU: a chain that ended at a refe tag and is started again goes on with the tag after it.
    static u64 tags[4] __attribute__((aligned(16)));
    tags[0] = 1 | ((u64)(unsigned)(unsigned long)pkt << 32); tags[2] = 1 | ((u64)(unsigned)(unsigned long)tex << 32);
    REG32(0x10002010) = 0x40000000;                               // IPU reset
    REG32(0x1000B430) = (unsigned)(unsigned long)tags; dma(0x1000B400, 0, 0, 0x105); while (REG32(0x1000B400) & 0x100) {}
    SHOW("next tag after the first part", REG32(0x1000B430) == (unsigned)(unsigned long)&tags[2]);
    REG32(0x1000B400) = 0x105; while (REG32(0x1000B400) & 0x100) {}
    SHOW("the second part came from the next tag", REG32(0x1000B410) == (unsigned)(unsigned long)tex + 16);

    // A chain to the scratchpad with its tags: the end tag gets there too, though it has no data.
    static u64 packed[6] __attribute__((aligned(16)));
    packed[0] = 1 | 1ull << 28 | (u64)0x1111 << 32; packed[1] = 0; packed[2] = 0x2222; packed[3] = 0;   // CNT, one quadword
    packed[4] = 7ull << 28 | (u64)0x3333 << 32; packed[5] = 0;                                             // END
    for (int i = 0; i < 16; ++i) spr[i] = 0;
    REG32(0x1000D480) = 0x100; REG32(0x1000D430) = (unsigned)(unsigned long)packed; REG32(0x1000D420) = 0; REG32(0x1000D400) = 0x144;
    while (REG32(0x1000D400) & 0x100) {}
    SHOW("tags in the scratchpad", spr[1] == 0x1111 && spr[4] == 0x2222 && spr[8] == 0x70000000 && spr[9] == 0x3333);

    // Registers read and written a byte or half at a time (Crash Twinsanity looks at the second byte of a CHCR).
    REG32(0x1000D410) = 0x00123450;
    SHOW("bytes of a register", *(volatile unsigned char*)0x1000D411 == 0x34 && *(volatile unsigned char*)0x1000D412 == 0x12
         && *(volatile unsigned short*)0x1000D412 == 0x0012);
    *(volatile unsigned char*)0x1000D412 = 0x56;
    SHOW("a byte written, the rest kept", REG32(0x1000D410) == 0x00563450);
    REG32(0x1000D410) = 0;

    // Stall control: a transfer to VIF1 waits for what fromSPR still has to bring.
    static unsigned late[32] __attribute__((aligned(16)));
    for (int i = 0; i < 32; ++i) { late[i] = 0; spr[i] = 0; }
    spr[16] = 0x07001234; spr[20] = 0x07005678;                     // MARKs, for the fifth and sixth quadword
    REG32(0x1000E000) = 1 | 2 << 4 | 1 << 6;                        // STS = fromSPR, STD = VIF1
    REG32(0x1000E060) = (unsigned)(unsigned long)late;              // nothing there yet
    REG32(0x1000E010) = 1 << 13;
    dma(0x10009000, late, 8, 0x101);
    SHOW("waits for its data", (REG32(0x10009000) >> 8) & 1);
    SHOW("stall reported", (REG32(0x1000E010) >> 13) & 1);
    REG32(0x1000D080) = 0x100; dma(0x1000D000, late, 5, 0x100);
    SHOW("went as far as the data", ((REG32(0x10009000) >> 8) & 1) && REG32(0x10009020) == 3);
    REG32(0x1000D080) = 0x150; dma(0x1000D000, &late[20], 3, 0x100);
    while (REG32(0x10009000) & 0x100) {}
    unsigned mark = 0;
    for (int i = 0; i < 100000 && mark != 0x5678; ++i) mark = REG32(0x10003C30);
    SHOW("the rest followed", mark == 0x5678);
    REG32(0x1000E000) = 1;
    ps2_print("done\n");
    return 0;
}
