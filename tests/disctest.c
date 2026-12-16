// Booted from a test disc image: checks argv, then reads sector 16 (the ISO volume
// descriptor) through the CD/DVD RPC service, the way Sony's sceCdRead does.
#include "ps2host.h"

static int kcall(int n, unsigned a0, unsigned a1, unsigned a2, unsigned a3) {
    register int v1 __asm__("$3") = n;
    register unsigned r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r7 __asm__("$7") = a3;
    register int v0 __asm__("$2");
    __asm__ volatile("syscall" : "=r"(v0) : "r"(v1), "r"(r4), "r"(r5), "r"(r6), "r"(r7) : "memory", "$31");
    return v0;
}

static unsigned recvBuf[32] __attribute__((aligned(64)));
static volatile unsigned sreg0, rpcEnds;
static volatile unsigned client[16] __attribute__((aligned(16)));
static int onSif0(int ch) {
    (void)ch;
    if (recvBuf[2] == 0x80000001u && recvBuf[4] == 0) sreg0 = recvBuf[5];
    if (recvBuf[2] == 0x80000008u) {
        if (recvBuf[8] == 0x80000009u) { client[9] = recvBuf[9]; client[5] = recvBuf[10]; }
        ++rpcEnds;
    }
    return -1;
}
static void send(unsigned* list, int n) { kcall(0x77, (unsigned)list, n, 0, 0); }

static unsigned char sector[2048] __attribute__((aligned(64)));
static unsigned edges[16] __attribute__((aligned(64)));

int main(int argc, char** argv) {
    ps2_print("disc boot ok, argc="); ps2_print_int(argc); ps2_print("\n");
    for (int i = 0; i < argc; ++i) { ps2_print("argv: "); ps2_print(argv[i]); ps2_print("\n"); }

    kcall(0x12, 5, (unsigned)onSif0, 0, 0);
    kcall(0x16, 5, 0, 0, 0);
    static unsigned init[8] __attribute__((aligned(16))) = {20, 0, 0x80000002u, 0, 0};
    init[4] = (unsigned)recvBuf;
    unsigned x1[4] = {(unsigned)init, 0x1F000, 32, 0};
    send(x1, 1);
    while (!sreg0) {}

    static unsigned bind[12] __attribute__((aligned(16))) = {0x24, 0, 0x80000009u};
    bind[7] = (unsigned)client; bind[8] = 0x80000595u;
    unsigned x2[4] = {(unsigned)bind, 0x1F000, 48, 0};
    send(x2, 1);
    while (!client[9]) {}

    unsigned req[6] = {16, 1, (unsigned)sector, 0x108, (unsigned)edges, 0};
    static unsigned call[16] __attribute__((aligned(16))) = {0x38, 0, 0x8000000Au};
    call[7] = (unsigned)client; call[8] = 1; call[9] = sizeof req; call[13] = client[9];
    unsigned before = rpcEnds;
    unsigned x3[8] = {(unsigned)req, client[5], sizeof req, 0, (unsigned)call, 0x1F000, 64, 0};
    send(x3, 2);
    while (rpcEnds == before) {}
    ps2_print("sector 16: type ");
    ps2_print_int(sector[0]);
    char id[6] = {(char)sector[1], (char)sector[2], (char)sector[3], (char)sector[4], (char)sector[5], 0};
    ps2_print(" id ");
    ps2_print(id);
    ps2_print("\n");
    return 0;
}
