// EE kernel threads: priorities, semaphores, sleep/wakeup, yielding, exit.
// The printed order is what the real kernel's scheduling rules produce.
#include "ps2host.h"

static int kcall(int n, unsigned a0, unsigned a1, unsigned a2, unsigned a3) {
    register int v1 __asm__("$3") = n;
    register unsigned r4 __asm__("$4") = a0, r5 __asm__("$5") = a1, r6 __asm__("$6") = a2, r7 __asm__("$7") = a3;
    register int v0 __asm__("$2");
    __asm__ volatile("syscall" : "=r"(v0) : "r"(v1), "r"(r4), "r"(r5), "r"(r6), "r"(r7) : "memory", "$31");
    return v0;
}
struct ThreadParam { int status; void* func; void* stack; int stackSize; void* gp; int initPriority, curPriority, attr, option; };
struct Sema { int count, max, init, waitThreads; unsigned attr, option; };
extern char _gp[];

static char stacks[4][4096] __attribute__((aligned(16)));
static int sema, mainId;
static volatile int order[32], n;
static void mark(int v) { order[n++] = v; }

static void worker(void* arg) {                 // priority 10, higher than main (20)
    int id = (int)arg;
    mark(100 + id);                             // runs as soon as it's started
    kcall(0x44, sema, 0, 0, 0);                 // WaitSema: main gets the CPU back
    mark(200 + id);
    kcall(0x32, 0, 0, 0, 0);                    // SleepThread
    mark(300 + id);
}                                               // returning ends the thread

static void sameA(void* arg) { (void)arg; mark(1); kcall(0x2B, 30, 0, 0, 0); mark(3); }
static void sameB(void* arg) { (void)arg; mark(2); kcall(0x2B, 30, 0, 0, 0); mark(4); }

static int make(void (*fn)(void*), int prio, int slot) {
    struct ThreadParam p = {0, (void*)fn, stacks[slot], 4096, _gp, prio, prio, 0, 0};
    return kcall(0x20, (unsigned)&p, 0, 0, 0);
}

int main(void) {
    mainId = kcall(0x2F, 0, 0, 0, 0);
    kcall(0x29, 0, 20, 0, 0);                    // main: priority 20
    struct Sema sp = {0, 10, 0, 0, 0, 0};
    sema = kcall(0x40, (unsigned)&sp, 0, 0, 0);

    int w = make(worker, 10, 0);
    kcall(0x22, w, 7, 0, 0);                     // StartThread: worker runs first (higher priority)
    mark(50);                                    // back in main once the worker waits
    kcall(0x42, sema, 0, 0, 0);                  // SignalSema: worker wakes and runs immediately
    mark(51);                                    // after the worker went to sleep
    kcall(0x33, w, 0, 0, 0);                     // WakeupThread: worker finishes
    mark(52);

    int a = make(sameA, 30, 1), b = make(sameB, 30, 2);
    kcall(0x22, a, 0, 0, 0);
    kcall(0x22, b, 0, 0, 0);
    kcall(0x29, 0, 40, 0, 0);                    // main drops below them: A and B take turns
    mark(53);

    struct { int status; int pad[11]; } st;
    kcall(0x30, w, (unsigned)&st, 0, 0);
    ps2_print("order:");
    for (int i = 0; i < n; ++i) { ps2_print(" "); ps2_print_int(order[i]); }
    ps2_print("\nfinished worker is dormant: ");
    ps2_print_int(st.status == 16);
    ps2_print("\nmain thread id: ");
    ps2_print_int(mainId);
    ps2_print("\n");
    return 0;
}
