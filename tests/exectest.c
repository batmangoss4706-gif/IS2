// Booted from a test disc: finds a file with the disc service's search (as sceCdSearchFile does),
// uses an alarm, then starts itself again with LoadExecPS2 and, from there, with ExecPS2.
#include "ps2host.h"
static int kcall(int n, unsigned a0, unsigned a1, unsigned a2, unsigned a3) {
    register int v1 __asm__("$3") = n;
    register unsigned r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r7 __asm__("$7") = a3;
    register int v0 __asm__("$2");
    __asm__ volatile("syscall" : "=r"(v0) : "r"(v1), "r"(r4), "r"(r5), "r"(r6), "r"(r7) : "memory", "$31");
    return v0;
}
static unsigned recvBuf[32] __attribute__((aligned(64)));
static volatile unsigned rpcEnds, client[16] __attribute__((aligned(16)));
static int onSif0(int ch) {
    (void)ch;
    if (recvBuf[2] == 0x80000008u) {
        if (recvBuf[8] == 0x80000009u) { client[9] = recvBuf[9]; client[5] = recvBuf[10]; }
        ++rpcEnds;
    }
    return -1;
}
static volatile int alarms, alarmArg;
static void onAlarm(int id, int lines, int arg) { (void)id; alarms += lines; alarmArg = arg; }
extern void _start(void);

int main(int argc, char** argv) {
    ps2_print("program argc="); ps2_print_int(argc); ps2_print(argc ? " last=" : ""); if (argc) ps2_print(argv[argc - 1]); ps2_print("\n");
    kcall(0x12, 5, (unsigned)onSif0, 0, 0);
    kcall(0x16, 5, 0, 0, 0);
    // The first program sets the command system up; the next ones only say where their buffer is.
    static unsigned init[8] __attribute__((aligned(16))) = {20};
    init[2] = argc > 1 ? 0x80000000u : 0x80000002u; init[4] = (unsigned)recvBuf;
    unsigned x1[4] = {(unsigned)init, 0x1F000, 32, 0};
    kcall(0x77, (unsigned)x1, 1, 0, 0);
    static unsigned bind[12] __attribute__((aligned(16))) = {0x24, 0, 0x80000009u};
    bind[7] = (unsigned)client; bind[8] = 0x80000597u;
    unsigned x2[4] = {(unsigned)bind, 0x1F000, 48, 0};
    kcall(0x77, (unsigned)x2, 1, 0, 0);
    while (!client[9]) {}
    static unsigned req[73] __attribute__((aligned(64)));            // sceCdlFILE, name[256], where to put the answer
    static const char name[] = "\\FILE007.DAT;1";
    for (unsigned i = 0; i < sizeof name; ++i) ((char*)req)[32 + i] = name[i];
    static volatile unsigned found[9], answer[4] __attribute__((aligned(16)));
    req[72] = (unsigned)found;
    static unsigned call[16] __attribute__((aligned(16))) = {0x38, 0, 0x8000000Au};
    call[7] = (unsigned)client; call[9] = sizeof req; call[10] = (unsigned)answer; call[11] = 4; call[13] = client[9];
    unsigned before = rpcEnds;
    unsigned x3[8] = {(unsigned)req, client[5], sizeof req, 0, (unsigned)call, 0x1F000, 64, 0};
    kcall(0x77, (unsigned)x3, 2, 0, 0);
    while (rpcEnds == before) {}
    ps2_print("search="); ps2_print_int(answer[0]); ps2_print(" size="); ps2_print_int(found[1]); ps2_print("\n");
    kcall(0x18, 20, (unsigned)onAlarm, 77, 0);
    while (!alarms) {}
    ps2_print("alarm "); ps2_print_int(alarms); ps2_print(" "); ps2_print_int(alarmArg); ps2_print("\n");
    static char* a1[] = {"second"}; static char* a2[] = {"x", "y", "third"};
    if (argc == 1) kcall(0x06, (unsigned)"cdrom0:\\SLUS_999.99;1", 1, (unsigned)a1, 0);
    if (argc == 2) kcall(0x07, (unsigned)_start, 0, 3, (unsigned)a2);
    ps2_print("exec ok\n");
    return 0;
}
