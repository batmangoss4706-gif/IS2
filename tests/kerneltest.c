// Exercises the emulated EE kernel: VBLANK interrupt handlers, semaphores,
// a game-installed syscall, and a few info calls. Output is compared in CI.
#include "ps2host.h"

static int kcall(int n, unsigned a0, unsigned a1, unsigned a2, unsigned a3) {
    register int v1 __asm__("$3") = n;
    register unsigned r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r7 __asm__("$7") = a3;
    register int v0 __asm__("$2");
    __asm__ volatile("syscall" : "=r"(v0) : "r"(v1), "r"(r4), "r"(r5), "r"(r6), "r"(r7) : "memory", "$31");
    return v0;
}

static volatile int vblanks, vblankEnds, lastCause, lastArg;
static int onVBlank(int cause, unsigned arg) { ++vblanks; lastCause = cause; lastArg = (int)arg; return -1; }
static volatile unsigned handlerGp, handlerSp;
static int onVBlankGp(int cause) { unsigned g, s; (void)cause; __asm__("move %0, $28\n move %1, $29" : "=r"(g), "=r"(s)); handlerGp = g; handlerSp = s; return 0; }
static void waitVblanks(int n) {                                  // by the flag, whether the interrupt is on or not
    volatile unsigned* stat = (volatile unsigned*)0x1000F000;
    while (n--) { *stat = 4; while (!(*stat & 4)) {} }
}
static int onVBlankEnd(int cause) { (void)cause; ++vblankEnds; return -1; }
static int addThree(int a, int b, int c) { return a * 100 + b * 10 + c; }   // installed as a syscall

// Same idea as the PS2 SDK's kernel-patch code: install a search routine as a syscall,
// then use it to find the syscall table entry that points at it.
static unsigned findAddress(unsigned* start, unsigned* end, unsigned value) {
    for (unsigned* p = start; p < end; ++p) if (*p == value) return (unsigned)p;
    return 0;
}
static int fakeMemorySize(void) { return 64 << 20; }

static volatile int timerHits;
static int onTimer1(int cause) {
    (void)cause;
    ++timerHits;
    volatile unsigned* mode = (volatile unsigned*)0x10000810;
    *mode = *mode | (1u << 10);                                  // acknowledge the compare (write 1 to clear)
    return -1;
}

// Enters "kernel mode" like Sony's SDK does (set ERL, put the return address in
// ErrorEPC) and leaves with ERET. Returns 77 if ERET jumped to ErrorEPC.
static int eretTest(void) {
    int result;
    __asm__ volatile(
        ".set noreorder\n"
        "la    $8, 1f\n"
        "mtc0  $8, $30\n"
        "mfc0  $9, $12\n"
        "ori   $9, $9, 4\n"
        "mtc0  $9, $12\n"
        "sync\n"
        ".word 0x42000018\n"     /* eret */
        "li    %0, 11\n"          /* skipped */
        "1: li %0, 77\n"
        ".set reorder\n"
        : "=r"(result) : : "$8", "$9");
    return result;
}
// A tiny version of the SIF command receiver in Sony's library: the IOP DMAs a
// packet into our buffer and raises the SIF0 DMA interrupt.
static unsigned recvBuf[32] __attribute__((aligned(64)));
static volatile unsigned sregs[8];
static volatile int sifInterrupts, rpcEnds;
static int onSif0(int channel) {
    (void)channel;
    ++sifInterrupts;
    if (recvBuf[2] == 0x80000001u && recvBuf[4] < 8) sregs[recvBuf[4]] = recvBuf[5];   // SET_SREG
    if (recvBuf[2] == 0x80000008u) {                                                    // RPC_END
        unsigned* client = (unsigned*)recvBuf[7];
        if (recvBuf[8] == 0x80000009u) { client[9] = recvBuf[9]; client[5] = recvBuf[10]; }  // server, buff
        ++rpcEnds;
    }
    return -1;
}
static volatile int waitSid, signalledFromInterrupt;
static int onTimer0(int cause) {
    (void)cause;
    volatile unsigned* mode = (volatile unsigned*)0x10000010;
    *mode = 0;                                                    // stop timer 0 (one-shot)
    signalledFromInterrupt = 1;
    kcall(0x43, waitSid, 0, 0, 0);                                // iSignalSema
    return -1;
}
// Minimal sceSifBindRpc / sceSifCallRpc, enough to talk to the emulated IOP services.
static volatile unsigned rpcClient[3][16] __attribute__((aligned(16)));
static void rpcBind(int slot, unsigned sid) {
    static unsigned pkt[12] __attribute__((aligned(16)));
    pkt[0] = 0x24; pkt[2] = 0x80000009u; pkt[7] = (unsigned)rpcClient[slot]; pkt[8] = sid;
    unsigned x[4] = {(unsigned)pkt, 0x1F000, 48, 0};
    rpcClient[slot][9] = 0;
    kcall(0x77, (unsigned)x, 1, 0, 0);
    while (!rpcClient[slot][9]) {}
}
static void rpcCall(int slot, unsigned fn, const void* send, unsigned sendSize, void* recv, unsigned recvSize) {
    static unsigned pkt[16] __attribute__((aligned(16)));
    pkt[0] = 0x38; pkt[2] = 0x8000000Au; pkt[7] = (unsigned)rpcClient[slot]; pkt[8] = fn; pkt[9] = sendSize;
    pkt[10] = (unsigned)recv; pkt[11] = recvSize; pkt[13] = rpcClient[slot][9];
    unsigned x[8] = {(unsigned)send, rpcClient[slot][5], sendSize, 0, (unsigned)pkt, 0x1F000, 64, 0};
    int before = rpcEnds;
    kcall(0x77, (unsigned)x, 2, 0, 0);
    while (rpcEnds == before) {}
}
static unsigned statusReg(void) { unsigned v; __asm__ volatile("mfc0 %0, $12" : "=r"(v)); return v; }

struct Sema { int count, max_count, init_count, wait_threads; unsigned attr, option; };

#define SHOW(label, v) do { ps2_print(label ": "); ps2_print_int(v); ps2_print("\n"); } while (0)

static volatile int timer3;
static void onTimer3(void) { ++timer3; }

// A store that lets a waiting interrupt in, in the middle of other work: the handler has to run
// right there, once, and the work go on with its own registers. slot: the store is in a branch's delay slot.
static volatile int doorHits, doorCause;
static int onDoor(int cause) { ++doorHits; doorCause = cause; return 0; }
static unsigned storeInTheMiddle(volatile unsigned* reg, unsigned value, volatile int* hits, int* after, int slot) {
    register unsigned r4 __asm__("$4") = 0x1000;
    unsigned seen;
    if (slot) __asm__ volatile(
        ".set push\n.set noreorder\n"
        "addiu $4, $4, 1\n addiu $4, $4, 2\n b 1f\n sw %3, 0(%2)\n 1: lw %1, 0(%4)\n addiu $4, $4, 4\n addiu $4, $4, 8\n"
        ".set pop" : "+r"(r4), "=&r"(seen) : "r"(reg), "r"(value), "r"(hits) : "memory");
    else __asm__ volatile(
        ".set push\n.set noreorder\n"
        "addiu $4, $4, 1\n addiu $4, $4, 2\n sw %3, 0(%2)\n nop\n nop\n nop\n nop\n lw %1, 0(%4)\n addiu $4, $4, 4\n addiu $4, $4, 8\n"
        ".set pop" : "+r"(r4), "=&r"(seen) : "r"(reg), "r"(value), "r"(hits) : "memory");
    *after = (int)seen;
    return r4;
}

int main(void) {
    int h1 = kcall(0x10, 2, (unsigned)onVBlank, 0, 0x1234);     // AddIntcHandler(VBLANK_S)
    int h2 = kcall(0x10, 3, (unsigned)onVBlankEnd, 0, 0);       // AddIntcHandler(VBLANK_E)
    SHOW("handler ids valid", h1 > 0 && h2 > 0 && h1 != h2);
    SHOW("enable vblank", kcall(0x14, 2, 0, 0, 0));
    kcall(0x14, 3, 0, 0, 0);
    while (vblanks < 10) {}                                     // waits on the interrupt, like games do
    SHOW("vblank handler ran 10 times", vblanks >= 10);
    SHOW("vblank end handler ran", vblankEnds >= 9);
    SHOW("cause", lastCause);
    SHOW("arg", lastArg);
    // libgraph's sceGsSyncV: spins on INTC_STAT for vblank while the handler above is installed.
    volatile unsigned* stat = (volatile unsigned*)0x1000F000;
    int countBefore = vblanks;
    for (int i = 0; i < 5; ++i) {
        *stat = 4;
        while (!(*stat & 4)) {}
        *stat = 4;
    }
    SHOW("5 vblank waits took 5 vblanks", vblanks - countBefore == 5);
    // A handler gets the global pointer it was installed with, and the kernel's stack.
    __asm__ volatile("li $28, 0x1234");
    kcall(0x10, 2, (unsigned)onVBlankGp, 0, 0);
    __asm__ volatile("move $28, $0");
    for (int n = vblanks; vblanks < n + 2;) {}
    SHOW("handler gp", handlerGp);
    SHOW("handler on the kernel's stack", handlerSp >> 28 == 8);
    kcall(0x15, 2, 0, 0, 0);                                    // DisableIntc
    int seen = vblanks, spin = 0;
    for (volatile int i = 0; i < 20000000; ++i) ++spin;         // ~4 frames of busy work
    SHOW("disabled stays quiet", vblanks == seen);

    struct Sema p = {0, 3, 1, 0, 0, 0};
    int sid = kcall(0x40, (unsigned)&p, 0, 0, 0);               // CreateSema
    SHOW("sema id", sid);
    SHOW("poll 1", kcall(0x45, sid, 0, 0, 0) == sid);
    SHOW("poll 2 empty", kcall(0x45, sid, 0, 0, 0));
    kcall(0x42, sid, 0, 0, 0); kcall(0x42, sid, 0, 0, 0);       // SignalSema x2
    struct Sema st;
    kcall(0x47, sid, (unsigned)&st, 0, 0);                      // ReferSemaStatus
    SHOW("count after signals", st.count);
    SHOW("delete", kcall(0x41, sid, 0, 0, 0) == sid);

    kcall(0x74, 0x5A, (unsigned)addThree, 0, 0);                // SetSyscall(0x5A, addThree)
    SHOW("custom syscall", kcall(0x5A, 1, 2, 3, 0));
    SHOW("memory size MB", kcall(0x7F, 0, 0, 0, 0) >> 20);

    kcall(0x74, 0xFFFFC402u, 0x0C01D126u, 0, 0);                // a patch for the kernel's own code, not a syscall
    SHOW("a patch outside the table changes no syscall", kcall(0x5B, 0xFE, 0, 0, 0) != 0x0C01D126);
    kcall(0x74, 0x12C, (unsigned)onTimer3, 0, 0);               // except the library's alarm routine: every timer 3 interrupt calls it
    *(volatile unsigned*)0x10001820 = 60; *(volatile unsigned*)0x10001800 = 0; *(volatile unsigned*)0x10001810 = 0xD83;
    for (int i = 0; i < 20000000 && !timer3; ++i) {}
    SHOW("the library's alarm routine runs", timer3 > 0);
    *(volatile unsigned*)0x10001810 = 0xC00;
    kcall(0x74, 0x12C, 0, 0, 0);
    SHOW("GS FIFO empty, not full", (*(volatile unsigned*)0x12001000 >> 14 & 3) == 1);
    static volatile int flag; static volatile unsigned csr[2] __attribute__((aligned(8)));
    kcall(0x73, (unsigned)&flag, (unsigned)csr, 0, 0);          // SetVSyncFlag: tells of the next vblank, and only of that
    while (!flag) {}
    flag = 0;
    for (int i = 0; i < 3; ++i) { *(volatile unsigned*)0x1000F000 = 4; while (!(*(volatile unsigned*)0x1000F000 & 4)) {} }
    SHOW("vsync flag set once", flag == 0);
    kcall(0x74, 0x83, (unsigned)findAddress, 0, 0);
    unsigned entry = kcall(0x83, 0x80000000u, 0x80080000u, (unsigned)findAddress, 0);
    SHOW("table entry found in kernel memory", entry >= 0x80000000u && entry < 0x80080000u);
    unsigned* table = (unsigned*)(entry - 0x83 * 4);
    unsigned original = table[0x7F];
    table[0x7F] = (unsigned)fakeMemorySize;                     // patch the table directly
    SHOW("patched entry used", kcall(0x7F, 0, 0, 0, 0) >> 20);
    SHOW("original handler still callable", ((int (*)(void))original)() >> 20);
    table[0x7F] = original;
    SHOW("restored", kcall(0x7F, 0, 0, 0, 0) >> 20);

    SHOW("eret returns to ErrorEPC", eretTest());
    SHOW("eret leaves error level", (statusReg() & 4) == 0);

    // DI holds interrupts back; EI lets the pending one through.
    kcall(0x14, 2, 0, 0, 0);
    __asm__ volatile(".word 0x42000039");                          /* R5900 DI */
    seen = vblanks;
    for (volatile int i = 0; i < 20000000; ++i) {}
    SHOW("di blocks interrupts", vblanks == seen);
    __asm__ volatile(".word 0x42000038");                          /* R5900 EI */
    for (volatile int i = 0; i < 1000; ++i) {}
    SHOW("ei delivers pending", vblanks > seen);
    kcall(0x15, 2, 0, 0, 0);

    // Timer 1: BUSCLK/256, compare at 1000, reset on compare, interrupt on compare.
    volatile unsigned* t1 = (volatile unsigned*)0x10000800;
    t1[8] = 1000;                                                // COMP (0x10000820)
    t1[0] = 0;                                                   // COUNT
    kcall(0x10, 10, (unsigned)onTimer1, 0, 0);                   // AddIntcHandler(INTC_TIM1)
    kcall(0x14, 10, 0, 0, 0);
    t1[4] = 0x80 | 0x40 | 0x100 | 2;                             // MODE (0x10000810): CUE|ZRET|CMPE|1/256
    unsigned c1 = t1[0];
    for (volatile int i = 0; i < 100000; ++i) {}
    unsigned c2 = t1[0];
    SHOW("timer counts", c2 != c1);
    while (timerHits < 5) {}
    SHOW("timer interrupts", timerHits >= 5);
    SHOW("timer count below compare", t1[0] < 1000);

    SHOW("IOP command system ready", (kcall(0x7A, 4, 0, 0, 0) & 0x20000) != 0);
    kcall(0x79, 0x80000001u, 5, 0, 0);
    SHOW("sif kernel register", kcall(0x7A, 0x80000001u, 0, 0, 0));
    SHOW("thread id", kcall(0x2F, 0, 0, 0, 0));

    kcall(0x12, 5, (unsigned)onSif0, 0, 0);                     // AddDmacHandler(SIF0)
    kcall(0x16, 5, 0, 0, 0);                                    // EnableDmac(SIF0)
    static unsigned initPkt[8] __attribute__((aligned(16)));
    initPkt[0] = 20; initPkt[1] = 0; initPkt[2] = 0x80000002u; initPkt[3] = 0; initPkt[4] = (unsigned)recvBuf;
    unsigned xfer[4] = {(unsigned)initPkt, 0x1F000, 32, 0};
    kcall(0x77, (unsigned)xfer, 1, 0, 0);                       // SifSetDma(INIT_CMD)
    while (!sregs[0]) {}
    SHOW("IOP replied through SIF0", sregs[0]);
    SHOW("sif0 interrupts", sifInterrupts);

    // RPC bind to the CD/DVD init service, the way sceCdInit does, then one call.
    static volatile unsigned client[16] __attribute__((aligned(16)));
    static unsigned bindPkt[12] __attribute__((aligned(16)));
    bindPkt[0] = 0x24; bindPkt[2] = 0x80000009u; bindPkt[4] = 1; bindPkt[5] = (unsigned)bindPkt;
    bindPkt[6] = 7; bindPkt[7] = (unsigned)client; bindPkt[8] = 0x80000592u;
    unsigned x2[4] = {(unsigned)bindPkt, 0x1F000, 48, 0};
    kcall(0x77, (unsigned)x2, 1, 0, 0);
    while (!client[9]) {}
    SHOW("bound to a server", client[9] != 0);
    static unsigned reply[4] = {0xAAAAAAAAu, 0xAAAAAAAAu, 0, 0};
    static unsigned callPkt[16] __attribute__((aligned(16)));
    callPkt[0] = 0x38; callPkt[2] = 0x8000000Au; callPkt[7] = (unsigned)client; callPkt[8] = 0;
    callPkt[10] = (unsigned)reply; callPkt[11] = 8; callPkt[13] = client[9];
    int before = rpcEnds;
    unsigned x3[4] = {(unsigned)callPkt, 0x1F000, 64, 0};
    kcall(0x77, (unsigned)x3, 1, 0, 0);
    while (rpcEnds == before) {}
    SHOW("rpc call finished", 1);
    SHOW("reply buffer written", reply[0] == 1 && reply[1] == 0);

    // WaitSema blocks until an interrupt handler signals the semaphore.
    struct Sema zero = {0, 1, 0, 0, 0, 0};
    waitSid = kcall(0x40, (unsigned)&zero, 0, 0, 0);
    volatile unsigned* t0 = (volatile unsigned*)0x10000000;
    t0[8] = 5000; t0[0] = 0;
    kcall(0x10, 9, (unsigned)onTimer0, 0, 0);
    kcall(0x14, 9, 0, 0, 0);
    t0[4] = 0x80 | 0x100 | 1;                                    // CUE|CMPE|1/16
    kcall(0x44, waitSid, 0, 0, 0);                               // WaitSema
    SHOW("wait ended by interrupt", signalledFromInterrupt);

    rpcBind(0, 0x80000003u);                                    // IOP heap
    unsigned size = 4096, addr[4] = {0, 0, 0, 0};
    rpcCall(0, 1, &size, 4, addr, 4);
    SHOW("IOP heap alloc gave an address", addr[0] != 0);
    rpcBind(1, 0x80000006u);                                    // module loader
    static struct { int argLen; int modres; char path[252]; char args[252]; } lf;
    const char* mod = "cdrom0:\\MODULES\\SIO2MAN.IRX;1";
    for (int i = 0; (lf.path[i] = mod[i]); ++i) {}
    int lres[2] = {0, -1};
    rpcCall(1, 0, &lf, sizeof lf, lres, 8);
    SHOW("module loaded", lres[0] > 0 && lres[1] == 0);
    unsigned ver = 0;
    rpcCall(1, 255, 0, 0, &ver, 4);
    SHOW("loader version is the wildcard", ver == 0x2E2E2E2Eu);
    rpcBind(2, 0x80000595u);                                    // an unimplemented call: its data is logged
    static const char name[] = "\\TEST.DAT;1";
    unsigned probe[6] = {0x1234, (unsigned)name, 0, 0, 0, 0};
    rpcCall(2, 99, probe, sizeof probe, 0, 0);                  // function 99 doesn't exist
    SHOW("unimplemented call still completes", 1);

    // Controllers: a buffer gets new data at each vblank while its port (or its multitap slot) is open.
    // After the end command the memory is the game's again.
    static unsigned padArea[2][64] __attribute__((aligned(64)));
    static unsigned padCmd[32] __attribute__((aligned(16)));
    rpcBind(2, 0x80000100u);
    for (int slot = 0; slot < 2; ++slot) {
        padCmd[0] = 1; padCmd[1] = 0; padCmd[2] = slot; padCmd[4] = (unsigned)padArea[slot];
        rpcCall(2, 1, padCmd, 128, padCmd, 128);
    }
    waitVblanks(3);
    SHOW("pad there, nothing in the multitap", ((unsigned char*)padArea[0])[112] == 6 && ((unsigned char*)padArea[1])[112] == 0);
    SHOW("both slots written", padArea[0][22] && padArea[1][22]);
    padCmd[0] = 0x0F;
    rpcCall(2, 1, padCmd, 128, padCmd, 128);
    for (int i = 0; i < 128; ++i) (&padArea[0][0])[i] = 0;
    waitVblanks(3);
    unsigned any = 0;
    for (int i = 0; i < 128; ++i) any |= (&padArea[0][0])[i];
    SHOW("nothing written after the end", any == 0);

    static unsigned some[4] __attribute__((aligned(16)));
    volatile unsigned* spr = (volatile unsigned*)0x1000D000;        // fromSPR
    kcall(0x12, 8, (unsigned)onDoor, 0, 0);                          // AddDmacHandler, but the channel stays masked for now
    kcall(0x10, 2, (unsigned)onDoor, 0, 0);
    for (int slot = 0; slot < 2; ++slot) {
        int after = 0;
        doorHits = 0;
        spr[4] = (unsigned)some; spr[8] = 1; spr[32] = 0; spr[0] = 0x100;
        while (spr[0] & 0x100) {}
        unsigned r = storeInTheMiddle((volatile unsigned*)0x1000E010, 1u << 24, &doorHits, &after, slot);
        *(volatile unsigned*)0x1000E010 = 1u << 24;
        SHOW("D_STAT lets a DMA interrupt in: the program's registers", r == 0x100F);
        SHOW("handled once", doorHits == 1 && doorCause == 8);
        SHOW("handled at the store", slot || after == 1);
        doorHits = 0;
        waitVblanks(1);
        r = storeInTheMiddle((volatile unsigned*)0x1000F010, 1u << 2, &doorHits, &after, slot);
        *(volatile unsigned*)0x1000F010 = 1u << 2;
        SHOW("INTC_MASK lets a vblank in: the program's registers", r == 0x100F);
        SHOW("handled once", doorHits == 1 && doorCause == 2);
        SHOW("handled at the store", slot || after == 1);
    }

    // IOP reboot, as sceSifRebootIop does: send RESET, clear BOOTEND, wait for it.
    static unsigned resetPkt[32] __attribute__((aligned(16)));
    const char* img = "rom0:UDNL cdrom0:\\IOPRP300.IMG;1";
    unsigned n = 0; while (img[n]) ++n;
    resetPkt[0] = 24 + 80; resetPkt[2] = 0x80000003u; resetPkt[4] = n + 1; resetPkt[5] = 0;
    __builtin_memcpy(&resetPkt[6], img, n + 1);
    unsigned x4[4] = {(unsigned)resetPkt, 0x1F000, 24 + 80, 0};
    kcall(0x77, (unsigned)x4, 1, 0, 0);
    kcall(0x79, 4, 0x10000 | 0x20000 | 0x40000, 0, 0);          // clear SIFINIT, CMDINIT, BOOTEND
    SHOW("flags cleared for reboot", (kcall(0x7A, 4, 0, 0, 0) & 0x40000) == 0);
    while (!(kcall(0x7A, 4, 0, 0, 0) & 0x40000)) {}
    SHOW("IOP reboot finished", 1);
    ps2_print("done\n");
    return 0;
}
