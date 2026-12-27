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

    // The same way back as Sony's sceGsExecStoreImage: FDR, the bulk by DMA, the rest out of the FIFO by hand.
    { int i = 0;
      tag(pkt, &i, 4, 0, 0xE);
      ad(pkt, &i, 0x50, 0x1200 | (1 << 16)); ad(pkt, &i, 0x51, 0); ad(pkt, &i, 0x52, 6 | (6ull << 32)); ad(pkt, &i, 0x53, 1);   // 6x6: nine quadwords
      dma(0x1000A000, pkt, i / 2, 0x101); while (REG32(0x1000A000) & 0x100) {}
      REG32(0x10003C00) = 1 << 23;
      SHOW("quadwords waiting in the FIFO", (REG32(0x10003C00) >> 24) & 31);
      dma(0x10009000, back, 8, 0x100); while (REG32(0x10009000) & 0x100) {}
      SHOW("and after eight were taken", (REG32(0x10003C00) >> 24) & 31);
      const unsigned lo = REG32(0x10005000), hi = REG32(0x10005008);
      SHOW("the last one by hand", lo == 0x55667788 && hi == lo && back[31] == 0x55667788);
      SHOW("nothing left", ((REG32(0x10003C00) >> 24) & 31) == 0);
      REG32(0x10003C00) = 0; }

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

    // A big piece of memory moved through the scratchpad as Vice City does it: toSPR brings pieces with their
    // tags, fromSPR runs right behind it and finds in each tag where the piece goes. 40 KB, 16 KB of scratchpad.
    static u64 from[2 * 2700] __attribute__((aligned(16))), moved[2 * 2700] __attribute__((aligned(16)));
    { unsigned at = 0, out = 0, piece = 1;
      while (at < 2560) {
          from[2 * at] = piece | 1ull << 28 | (u64)(unsigned)(unsigned long)&moved[2 * out] << 32; from[2 * at + 1] = 0;
          for (unsigned i = 1; i <= piece; ++i) { from[2 * (at + i)] = out + i; from[2 * (at + i) + 1] = ~(u64)(out + i); }
          at += piece + 1; out += piece; piece = piece * 3 % 101 + 1;
      }
      from[2 * at] = 7ull << 28; from[2 * at + 1] = 0;
      REG32(0x1000D480) = 0x200; REG32(0x1000D430) = (unsigned)(unsigned long)from; REG32(0x1000D420) = 0; REG32(0x1000D400) = 0x144;
      REG32(0x1000D080) = 0x200; REG32(0x1000D020) = 0; REG32(0x1000D000) = 0x104;
      while (REG32(0x1000D000) & 0x100) {}
      while (REG32(0x1000D400) & 0x100) {}
      unsigned wrong = 0;
      for (unsigned i = 0; i < out; ++i) if (moved[2 * i] != i + 1 || moved[2 * i + 1] != ~(u64)(i + 1)) ++wrong;
      SHOW("a big block moved through the scratchpad: wrong quadwords", wrong + (moved[2 * out] != 0)); }
    // The two started while the DMA controller stands still, the way out first: they go together.
    { for (unsigned i = 0; i < 2 * 2700; ++i) moved[i] = 0;
      const unsigned en = REG32(0x1000F520);
      REG32(0x1000F590) = en | 1 << 16;
      REG32(0x1000D080) = 0x300; REG32(0x1000D020) = 0; REG32(0x1000D000) = 0x104;
      REG32(0x1000D480) = 0x300; REG32(0x1000D430) = (unsigned)(unsigned long)from; REG32(0x1000D420) = 0; REG32(0x1000D400) = 0x144;
      SHOW("both wait", (REG32(0x1000D000) & 0x100) && (REG32(0x1000D400) & 0x100) && !moved[0]);
      REG32(0x1000F590) = en;
      while (REG32(0x1000D000) & 0x100) {}
      while (REG32(0x1000D400) & 0x100) {}
      unsigned wrong = 0, out = 0; while (out < 2600 && moved[2 * out]) ++out;
      for (unsigned i = 0; i < out; ++i) if (moved[2 * i] != i + 1 || moved[2 * i + 1] != ~(u64)(i + 1)) ++wrong;
      SHOW("the block moved: wrong quadwords", wrong + (out < 2000)); }
    // The chain is over (END is still in CHCR). A plain copy started by setting only STR, as RenderWare does, is
    // that copy and nothing more, although the mode still says "chain".
    { for (unsigned i = 0x400; i < 0x440; ++i) spr[i] = 0;
      for (unsigned i = 0; i < 16; ++i) moved[i] = 0;
      spr[0x400] = 0x5555;
      spr[0x404] = 1 | 1u << 28; spr[0x405] = (unsigned)(unsigned long)&moved[4]; spr[0x408] = 0x6666;     // looks like a tag
      spr[0x40C] = 7u << 28;
      SHOW("the END tag stays in CHCR", REG32(0x1000D000) >> 28 == 7);
      REG32(0x1000D080) = 0x1100; REG32(0x1000D010) = (unsigned)(unsigned long)moved; REG32(0x1000D020) = 1;
      REG32(0x1000D000) |= 0x100;
      while (REG32(0x1000D000) & 0x100) {}
      volatile u64* got = moved;
      SHOW("a plain copy after a chain", got[0] == 0x5555 && !got[2] && !got[4]); }
    // VIF1's double buffering: BASE 442 + OFFSET 582 is 1024, and TOPS has ten bits, so the second buffer is at 0.
    { static unsigned vif[12] __attribute__((aligned(64)));
      vif[0] = 0; vif[1] = 0x4A020000;                                       // MPG: two instruction pairs at 0
      vif[2] = 0x8000033C; vif[3] = 0x400002FF; vif[4] = 0x8000033C; vif[5] = 0x000002FF;
      vif[6] = 0x030001BA; vif[7] = 0x02000246;                              // BASE 442, OFFSET 582
      vif[8] = 0x14000000; vif[9] = 0x10000000; vif[10] = 0; vif[11] = 0;     // MSCAL 0, FLUSHE
      dma(0x10009000, vif, 3, 0x101);
      while (REG32(0x10009000) & 0x100) {}
      SHOW("TOP after a program", REG32(0x10003CE0));
      SHOW("TOPS after a program", REG32(0x10003CC0)); }
    // The same without anyone taking it out: it runs over itself and ends.
    REG32(0x1000D480) = 0; dma(0x1000D400, from, 1500, 0x100);
    while (REG32(0x1000D400) & 0x100) {}
    SHOW("a big one into the scratchpad ends", REG32(0x1000D480) == (1500 * 16 & 0x3FF0) && *(volatile u64*)0x70000000 == from[2 * 1024] && *(volatile u64*)0x70003FF0 == from[2 * 1023]);

    // A chain that waits at a tag leading back to itself, until the program changes the tag.
    { static u64 loop[8] __attribute__((aligned(16)));
      const unsigned at = (unsigned)(unsigned long)loop;
      volatile unsigned* tag0 = (volatile unsigned*)(0x20000000u | at);
      tag0[0] = 2u << 28; tag0[1] = at; tag0[2] = tag0[3] = 0;
      tag0[4] = 7u << 28 | 1; tag0[5] = tag0[6] = tag0[7] = 0;
      tag0[8] = 0x07000777; tag0[9] = tag0[10] = tag0[11] = 0;                                     // END: VIF code MARK
      REG32(0x10009030) = at; REG32(0x10009020) = 0; REG32(0x10009000) = 0x145;
      for (volatile int i = 0; i < 3000; ++i) {}
      SHOW("waits at its tag", (REG32(0x10009000) & 0x100) && REG32(0x10003C30) != 0x777);
      tag0[1] = at + 16;
      while (REG32(0x10009000) & 0x100) {}
      SHOW("goes on when it is changed", REG32(0x10003C30) == 0x777); }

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

    // A VU0 program that works together with the EE: it waits for a number in vi1, puts twice that in
    // vf9 and vi2, clears vi1 and waits again, until vi3 is set (Ratchet & Clank draws with one like it).
    volatile unsigned* vu = (volatile unsigned*)0x11000000;
    const unsigned nop = 0x8000033C;
    const unsigned prog[13] = {
        0x52030000 | 10, nop,                                      // ibne vi3, vi0, end
        0x50010000 | (-3 & 0x7FF), nop,                            // ibeq vi1, vi0, start
        0x80000000 | 1 << 16 | 1 << 11 | 2 << 6 | 0x30,            // iadd vi2, vi1, vi1
        0x80000000 | 8 << 21 | 9 << 16 | 2 << 11 | 0x3FD,          // mfir.x vf9, vi2
        nop, nop,
        0x80000000 | 1 << 6 | 0x30,                                // iadd vi1, vi0, vi0
        0x40000000 | (-10 & 0x7FF), nop,                           // b start
        nop, nop };                                                // end
    for (int i = 0; i < 13; ++i) { vu[2 * i] = prog[i]; vu[2 * i + 1] = i == 11 ? 0x400002FF : 0x000002FF; }
    for (int round = 0; round < 2; ++round) {
        unsigned right = 0, tries = 0, busy;
        __asm__ volatile(".word 0x48C00800\n.word 0x48C01800\n.word 0x4A000038" : : : "memory");   // ctc2 $0, vi1; ctc2 $0, vi3; vcallms 0
        for (unsigned i = 1; i <= 50; ++i) {
            register unsigned r8 __asm__("$8") = i;
            register unsigned r9 __asm__("$9");
            register unsigned r10 __asm__("$10");
            __asm__ volatile(".word 0x48C80800" : : "r"(r8));      // ctc2 $8, vi1
            do { __asm__ volatile(".word 0x48490800" : "=r"(r9)); ++tries; } while (r9 && tries < 100000);   // cfc2 $9, vi1
            __asm__ volatile(".word 0x48291000\n.word 0x482A4800" : "=r"(r9), "=r"(r10));   // qmfc2 $9, vf2 (nothing); qmfc2 $10, vf9
            __asm__ volatile(".word 0x48491000" : "=r"(r9));       // cfc2 $9, vi2
            right += r9 == 2 * i && r10 == 2 * i;
        }
        SHOW("answers from the running VU0 program", right);
        __asm__ volatile(".word 0x4848E800\nmove %0, $8" : "=r"(busy) : : "$8");      // cfc2 $8, VPU_STAT
        SHOW("still running", busy & 1);
        __asm__ volatile("li $8, 1\n.word 0x48C81800" : : : "$8");                     // ctc2 $8, vi3
        for (tries = 0, busy = 1; busy && tries < 1000; ++tries) __asm__ volatile(".word 0x4848E800\nmove %0, $8" : "=r"(busy) : : "$8");
        SHOW("ended when told to", busy == 0);
    }
    ps2_print("done\n");
    return 0;
}
