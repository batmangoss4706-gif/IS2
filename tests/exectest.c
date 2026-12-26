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

static void send(unsigned* transfers, int count) { kcall(0x77, (unsigned)transfers, count, 0, 0); }
// Connects to an IOP service.
static void connect(unsigned sid) {
    static unsigned bind[12] __attribute__((aligned(16))) = {0x24, 0, 0x80000009u};
    client[9] = 0; bind[7] = (unsigned)client; bind[8] = sid;
    unsigned x[4] = {(unsigned)bind, 0x1F000, 48, 0};
    send(x, 1);
    while (!client[9]) {}
}
// Calls it: sends `data`, waits for `size` bytes back.
static void request(unsigned fn, const void* data, unsigned bytes, volatile void* answer, unsigned size) {
    static unsigned call[16] __attribute__((aligned(16))) = {0x38, 0, 0x8000000Au};
    call[7] = (unsigned)client; call[8] = fn; call[9] = bytes; call[10] = (unsigned)answer; call[11] = size; call[13] = client[9];
    const unsigned before = rpcEnds;
    unsigned x[8] = {(unsigned)data, client[5], bytes, 0, (unsigned)call, 0x1F000, 64, 0};
    send(x, 2);
    while (rpcEnds == before) {}
}

// The file service as games built with later libraries call it: each request says which semaphore to
// signal and where to put the result, which may be a stack in the scratchpad (Crash Twinsanity).
static int fileSema, accepted = 1;
static unsigned filePacket[262] __attribute__((aligned(64))), fileAnswer[4] __attribute__((aligned(16)));
static int fileCall(unsigned fn, unsigned words, const char* path, unsigned size) {
    volatile int* result = (volatile int*)0x70003D20;
    *result = -1000;
    filePacket[0] = fileSema; filePacket[1] = (unsigned)result; filePacket[2] = 4;
    if (path) { char* to = (char*)(filePacket + words); while ((*to++ = *path++)) {} }
    request(fn, filePacket, size, fileAnswer, 4);
    if (!fileAnswer[0]) accepted = 0;                       // the service says it took the request, also when the result is 0
    kcall(0x44, fileSema, 0, 0, 0);
    return *result;
}
static int files(void) {
    static unsigned stat[96] __attribute__((aligned(64))), data[4] __attribute__((aligned(64)));
    unsigned sema[6] = {0, 4, 0, 0, 0, 0};
    fileSema = kcall(0x40, (unsigned)sema, 0, 0, 0);
    connect(0x80000001u);
    filePacket[3] = 1; filePacket[4] = 0;
    const int fd = fileCall(0, 5, "cdrom0:\\FILE007.DAT;1", 1048);
    filePacket[3] = fd; filePacket[4] = (unsigned)data; filePacket[5] = 16;
    const int got = fileCall(2, 0, 0, 24);
    filePacket[3] = (unsigned)stat;
    const int found = fileCall(12, 4, "cdrom0:\\FILE007.DAT;1", 16 + 23), size = stat[2], kind = stat[0] >> 12;
    filePacket[3] = (unsigned)stat;
    const int none = fileCall(12, 4, "cdrom0:\\NOTHERE.DAT;1", 16 + 23);
    const int dir = fileCall(9, 3, "cdrom0:\\", 12 + 10);
    int entries = 0;
    do { filePacket[3] = dir; filePacket[4] = (unsigned)stat; ++entries; } while (fileCall(11, 0, 0, 20) > 0);
    ps2_print("files "); ps2_print(fd > 0 ? "open " : "NO "); ps2_print_int(got); ps2_print(" "); ps2_print_int(found);
    ps2_print(" "); ps2_print_int(size); ps2_print(" "); ps2_print_int(kind); ps2_print(" "); ps2_print_int(none);
    ps2_print(entries > 40 ? " folder ok\n" : " folder FAILED\n");
    // IOP memory: Ratchet & Clank puts all its sound drivers in one piece of it.
    static unsigned ask[4] __attribute__((aligned(64))) = {0x78000, 0, 0}, at[4] __attribute__((aligned(16)));
    connect(0x80000003u);
    request(4, ask, 12, at, 4);
    const unsigned first = at[0];
    ask[0] = first; request(5, ask, 4, at, 4);
    ask[0] = 0x78000; request(4, ask, 12, at, 4);
    ps2_print(first >= 0x10000 && at[0] == first ? "iop memory ok\n" : "iop memory FAILED\n");
    return fd > 0 && got == 16 && data[0] == 0x07070707u && !found && size == 100 && accepted && kind == 2 && none == -2 && entries > 40
        && first >= 0x10000 && at[0] == first;
}

int main(int argc, char** argv) {
    ps2_print("program argc="); ps2_print_int(argc); ps2_print(argc ? " last=" : ""); if (argc) ps2_print(argv[argc - 1]); ps2_print("\n");
    kcall(0x12, 5, (unsigned)onSif0, 0, 0);
    kcall(0x16, 5, 0, 0, 0);
    // The first program sets the command system up; the next ones only say where their buffer is.
    static unsigned init[8] __attribute__((aligned(16))) = {20};
    init[2] = argc > 1 ? 0x80000000u : 0x80000002u; init[4] = (unsigned)recvBuf;
    unsigned x1[4] = {(unsigned)init, 0x1F000, 32, 0};
    kcall(0x77, (unsigned)x1, 1, 0, 0);
    connect(0x80000597u);
    static unsigned req[73] __attribute__((aligned(64)));            // sceCdlFILE, name[256], where to put the answer
    static const char name[] = "\\FILE007.DAT;1";
    for (unsigned i = 0; i < sizeof name; ++i) ((char*)req)[32 + i] = name[i];
    static volatile unsigned found[9], answer[4] __attribute__((aligned(16)));
    req[72] = (unsigned)found;
    request(0, req, sizeof req, answer, 4);
    ps2_print("search="); ps2_print_int(answer[0]); ps2_print(" size="); ps2_print_int(found[1]); ps2_print("\n");
    kcall(0x18, 20, (unsigned)onAlarm, 77, 0);
    while (!alarms) {}
    ps2_print("alarm "); ps2_print_int(alarms); ps2_print(" "); ps2_print_int(alarmArg); ps2_print("\n");
    static char* a1[] = {"second"}; static char* a2[] = {"x", "y", "third"};
    if (argc == 1) kcall(0x06, (unsigned)"cdrom0:\\SLUS_999.99;1", 1, (unsigned)a1, 0);
    if (argc == 2) kcall(0x07, (unsigned)_start, 0, 3, (unsigned)a2);
    ps2_print(files() ? "exec ok\n" : "exec FAILED\n");
    return 0;
}
