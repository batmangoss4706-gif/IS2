// A small IOP module that uses the recreated kernel libraries the way sound drivers do:
// message boxes, memory pools, heaps, alarms, strtok. Built by build.sh, run by iop_unit.
int CreateThread(), StartThread(), DelayThread(), SetAlarm(), CancelAlarm(), GetThreadId(), CreateMbx(), SendMbx(), ReceiveMbx(), PollMbx();
int CreateFpl(), AllocateFpl(), pAllocateFpl(), FreeFpl(), CreateVpl(), pAllocateVpl(), FreeVpl(), DeleteVpl(), CreateHeap(), AllocHeapMemory(), FreeHeapMemory(), HeapTotalFreeSize(), DeleteHeap();
int printf(const char*, ...); char* strtok(char*, const char*);
int CpuSuspendIntr(), CpuResumeIntr(), sceCdSync(), sceCdCallback(), sceCdRead(), RegisterVblankHandler(), ReleaseVblankHandler(), sceCdStInit(), sceCdStStart(), sceCdStRead();

struct Msg { struct Msg* next; unsigned char prio, pad[3]; int value; };
static int box, box2, fpl; static struct Msg m1, m2, m3; static volatile int got, order[4], nOrder, alarms, vblanks, cdDone, waited;
static void receiver(void* a) {
    struct Msg* m; (void)a;
    for (;;) { if (ReceiveMbx(&m, box) == 0) { got += m->value; order[nOrder++ & 3] = m->value; } }
}
static void poolWaiter(void* a) { (void)a; waited = AllocateFpl(fpl); }
static unsigned onAlarm(void* a) { alarms += (int)a; return alarms < 30 ? 36864 : 0; }   // every ms, three times
static int onVblank(void* a) { vblanks += (int)a; return 1; }
static void onCd(int reason) { cdDone = reason; }
static unsigned buf[1024];
int setjmp(unsigned*) __attribute__((returns_twice)); void longjmp(unsigned*, int) __attribute__((noreturn));
int AllocHardTimer(), FreeHardTimer(), SetTimerMode(), GetTimerStatus(), SetTimerCompare(), GetTimerCounter(), GetHardTimerIntrCode();
int RegisterIntrHandler(), EnableIntr(), DisableIntr(), CpuInvokeInKmode(), GetThreadCurrentPriority(), sceCdReadClock(), dmac_ch_set_madr(), dmac_ch_get_madr();
static unsigned jump[12]; static volatile int ticks;
static int onTick(void* a) { ticks += *(int*)a; return 1; }
static int add3(int a, int b, int c) { return a * 100 + b * 10 + c; }
int open(const char*, int); int close(int); int read(int, void*, int); int lseek(int, int, int); int AddDrv(void*); int DelDrv(const char*);
// A device driver: reading gives its unit number, and the read sleeps to check that it may block.
struct DevFile { int mode, unit; void* device; void* priv; };
static int devOn, devPath;
static int devInit(void* d) { (void)d; devOn = 1; return 0; }
static int devDeinit(void* d) { (void)d; devOn = 0; return 0; }
static int devOpen(struct DevFile* f, const char* name, int mode) { devPath = name[0]; f->priv = (void*)(mode + 1); return name[0] == 'x' ? -2 : 0; }
static int devClose(struct DevFile* f) { (void)f; return 0; }
static int devRead(struct DevFile* f, int* p, int n) { DelayThread(500); p[0] = f->unit; p[1] = (int)f->priv; return n; }
static void* devOps[17] = {devInit, devDeinit, 0, devOpen, devClose, devRead};
static struct { const char* name; unsigned type, version; const char* desc; void* ops; } dev = {"testdev", 0x10, 1, "test", devOps};

int sio2_pad2_transfer_init(), sio2_transfer2(), sio2_transfer_reset3(), sio2_stat6c_get(), GetModuleIdList(), ReferModuleStatus();
// The controller, as a driver of the game's own (sio2d and ds2u) talks to it: both ports in one go.
static struct { unsigned stat6c, ctrl1[4], ctrl2[4], stat70, cmd[16], stat74, in, out; unsigned char *inBuf, *outBuf; unsigned dma[6]; } td;
static unsigned char wire[64], back[64];
static int padCommand(int ports, int bytes, int cmd, int a, int b, int c) {
    int i, p;
    for (p = 0; p < ports; ++p) {
        for (i = 0; i < bytes; ++i) wire[p * bytes + i] = 0;
        wire[p * bytes] = 1; wire[p * bytes + 1] = cmd; wire[p * bytes + 3] = a; wire[p * bytes + 4] = b; wire[p * bytes + 5] = c;
        td.cmd[p] = bytes << 18 | bytes << 8 | 0x40 | p;
    }
    td.cmd[ports] = 0; td.in = td.out = ports * bytes; td.inBuf = wire; td.outBuf = back;
    sio2_pad2_transfer_init(); sio2_transfer2(&td); sio2_transfer_reset3();
    return td.stat6c == sio2_stat6c_get() ? td.stat6c >> 12 : -1;
}
static struct { char name[56]; unsigned version; int id; unsigned entry, gp, text, textSize, dataSize, bssSize, none[2]; } status;

// A server that fetches its requests itself, the way some drivers do; the test calls it.
int SleepThread(), CreateEventFlag(), WaitEventFlag(), PollEventFlag(), sceCdSC(), sceCdRE(), sceCdNop(), sceCdstm0Cb(), sceCdGetError(), sceCdGetToc(), sceCdDiskReady();
int sceSifSetRpcQueue(), sceSifRegisterRpc(), sceSifGetNextRequest(), sceSifExecRequest();
static unsigned queue[16], serverData[32], serverBuf[16], serverReply[4]; static volatile int streamed;
static void* onRequest(int fn, unsigned* data, int size) { DelayThread(300); serverReply[0] = fn * 1000 + data[0] + size; return serverReply; }
static void server(void* a) {
    (void)a; sceSifSetRpcQueue(queue, GetThreadId());
    sceSifRegisterRpc(serverData, 0x1234, onRequest, serverBuf, 0, 0, queue);
    for (;;) { int r; while ((r = sceSifGetNextRequest(queue))) sceSifExecRequest(r); SleepThread(); }
}
static void onStream(int x) { (void)x; ++streamed; }

int _start(int argc, char** argv) {
    struct { unsigned attr, option; } mb = {0, 0}, mbp = {4, 0};
    struct { unsigned attr, option; void* entry; unsigned stack, prio; } th = {0x02000000, 0, receiver, 0x800, 20};
    struct { unsigned attr, option, block, count; } fp = {0, 0, 64, 2};
    struct { unsigned attr, option, size; } vp = {0, 0, 0x1000};
    unsigned clock[2] = {36864, 0};
    struct Msg* m; int ok = 1, t, a, b, c, v; char text[] = "one, two,,three";
    (void)argc; (void)argv;
#define CHECK(x) if (!(x)) { printf("FAILED line %d\n", __LINE__); ok = 0; }
    box = CreateMbx(&mb); box2 = CreateMbx(&mbp);
    CHECK(box > 0 && box2 > 0 && PollMbx(&m, box) == -424);
    t = CreateThread(&th); CHECK(t > 0); StartThread(t, 0); DelayThread(1000);
    m1.value = 5; m2.value = 7; SendMbx(box, &m1); SendMbx(box, &m2); DelayThread(1000);
    CHECK(got == 12 && order[0] == 5 && order[1] == 7);
    m1.prio = 9; m2.prio = 3; m3.prio = 5; SendMbx(box2, &m1); SendMbx(box2, &m2); SendMbx(box2, &m3);
    CHECK(PollMbx(&m, box2) == 0 && m == &m2); CHECK(PollMbx(&m, box2) == 0 && m == &m3); CHECK(PollMbx(&m, box2) == 0 && m == &m1);
    fpl = CreateFpl(&fp); a = AllocateFpl(fpl); b = pAllocateFpl(fpl); CHECK(a && b && a != b && pAllocateFpl(fpl) == -400);
    th.entry = poolWaiter; t = CreateThread(&th); StartThread(t, 0); DelayThread(1000); CHECK(!waited);
    CHECK(FreeFpl(fpl, a) == 0); DelayThread(1000); CHECK(waited == a); CHECK(FreeFpl(fpl, a + 4) != 0);
    v = CreateVpl(&vp); a = pAllocateVpl(v, 1000); b = pAllocateVpl(v, 2000); c = pAllocateVpl(v, 2000);
    CHECK(a > 0 && b > 0 && c == -400); CHECK(FreeVpl(v, a) == 0); CHECK(FreeVpl(v, b) == 0); CHECK(pAllocateVpl(v, 3500)); CHECK(DeleteVpl(v) == 0);
    a = CreateHeap(0x800, 1); b = AllocHeapMemory(a, 1000); c = AllocHeapMemory(a, 4000); CHECK(a && b && c);
    CHECK(FreeHeapMemory(a, b) == 0 && FreeHeapMemory(a, c) == 0 && HeapTotalFreeSize(a) > 0); DeleteHeap(a);
    CHECK(SetAlarm(clock, onAlarm, (void*)10) == 0); DelayThread(10000); CHECK(alarms == 30);
    CHECK(SetAlarm(clock, onAlarm, (void*)10) == 0 && CancelAlarm(onAlarm, (void*)10) == 0); DelayThread(5000); CHECK(alarms == 30);
    RegisterVblankHandler(0, 16, onVblank, (void*)1); DelayThread(50000); CHECK(vblanks >= 2 && vblanks <= 4);
    ReleaseVblankHandler(0, onVblank); a = vblanks; DelayThread(50000); CHECK(vblanks == a);
    sceCdCallback(onCd); CHECK(sceCdRead(3, 1, buf, 0) == 1);
    CHECK(!cdDone && sceCdSync(1) == 1 && sceCdRead(4, 1, buf, 0) == 0);                 // a read takes a moment, and only one at a time
    CHECK(sceCdSync(0) == 0 && cdDone == 1 && buf[0] == 3 && sceCdSync(1) == 0);
    { int s, now; CpuSuspendIntr(&s); DelayThread(200); CpuSuspendIntr(&now); CHECK(now == 0); CpuResumeIntr(s); CpuSuspendIntr(&now); CHECK(now != 0); CpuResumeIntr(now); }   // each thread has its own
    { int s; cdDone = 0; CHECK(sceCdRead(3, 1, buf, 0) == 1); CpuSuspendIntr(&s); for (t = 0; t < 20000; ++t) got = t; CHECK(!cdDone); CpuResumeIntr(s);
      DelayThread(100); CHECK(cdDone == 1); }                                          // not while interrupts are off
    sceCdStInit(16, 2, 0); sceCdStStart(10, 0); a = 1; CHECK(sceCdStRead(2, buf, 1, &a) == 2 && !a && buf[0] == 10 && buf[512] == 11);
    CHECK(strtok(text, ", ")[0] == 'o' && strtok(0, ", ")[1] == 'w' && strtok(0, ", ")[4] == 'e' && !strtok(0, ", "));
    CHECK(DelDrv("testdev") == -1 && AddDrv(&dev) == 0 && devOn);
    a = open("testdev7:/file", 1); CHECK(a > 0 && devPath == '/' && open("testdev:x", 1) == -2);
    CHECK(read(a, buf, 8) == 8 && buf[0] == 7 && buf[1] == 2 && lseek(a, 0, 0) == -48 && close(a) == 0 && read(a, buf, 8) == -9);
    CHECK(DelDrv("testdev") == 0 && !devOn && open("testdev:/file", 1) < 0);
    { volatile int tries = 0; int j = setjmp(jump); if (j < 3) { ++tries; longjmp(jump, j + 1); } CHECK(j == 3 && tries == 3); }
    CHECK(CpuInvokeInKmode(add3, 1, 2, 3) == 123 && GetThreadCurrentPriority() == 8);
    // A counter set up by hand: 1/16 of the clock, back to 0 at 2304 (1 ms), an interrupt each time.
    { static int one = 1; int t2 = AllocHardTimer(1, 32, 16), irq = GetHardTimerIntrCode(t2);
      CHECK(t2 > 0 && irq == 16); RegisterIntrHandler(irq, 1, onTick, &one); EnableIntr(irq);
      SetTimerCompare(t2, 2304); SetTimerMode(t2, 0x4058); DelayThread(20500); CHECK(ticks >= 19 && ticks <= 21);
      CHECK((unsigned)GetTimerCounter(t2) < 2304); SetTimerMode(t2, 0); DisableIntr(irq, 0); a = ticks; DelayThread(5000); CHECK(ticks == a); FreeHardTimer(t2); }
    dmac_ch_set_madr(4, 0x1234); CHECK(dmac_ch_get_madr(4) == 0x1234); CHECK(sceCdReadClock(buf) == 1 && (buf[1] >> 16 & 0xFF) >= 1);
    CHECK(padCommand(1, 5, 0x42, 0, 0, 0) == 1 && back[0] == 0xFF && back[1] == 0x41 && back[2] == 0x5A && back[3] == 0xF7 && back[4] == 0xBF);
    CHECK((padCommand(2, 5, 0x42, 0, 0, 0) & 0x32) == 0x20 && back[1] == 0x41);          // the second port is empty: only that one failed
    padCommand(1, 5, 0x43, 1, 0, 0); padCommand(1, 9, 0x45, 0, 0, 0); CHECK(back[1] == 0xF3 && back[3] == 3 && back[5] == 0);
    padCommand(1, 9, 0x44, 1, 3, 0); padCommand(1, 9, 0x4F, 0xFF, 0xFF, 3); padCommand(1, 9, 0x43, 0, 0, 0);
    CHECK(padCommand(1, 21, 0x42, 0, 0, 0) == 1 && back[1] == 0x79 && back[5] == 0x11 && back[8] == 0x44 && back[15] == 0xFF && back[16] == 0);
    { int ids[64], n = 0, i, drivers = 0;                                  /* the console's own modules are in the list, this one is the last */
      CHECK(GetModuleIdList(ids, 64, &n) == n && n == 24 && ReferModuleStatus(ids[n - 1], &status) == 0 && status.id == ids[n - 1] && status.name[0] == 't');
      for (i = 0; i < n; ++i) if (ReferModuleStatus(ids[i], &status) == 0 && status.name[0] == 'c' && status.name[1] == 'd' && status.name[2] == 'v' && status.name[3] == 'd') ++drivers;
      CHECK(drivers == 2);
      CHECK(GetModuleIdList(ids, 2, &n) == 2 && n == 24);
      CHECK(status.name[0] == 't' && (unsigned)_start >= status.text && (unsigned)_start < status.text + status.textSize && ReferModuleStatus(99, &status) == -202); }
    // What Sony's streaming driver does with the drive: its own callback, its own kind of read, the event flag.
    { int err = 9, bits = 0, flag = sceCdSC(-11, &err); static unsigned char toc[2064]; cdDone = 0;
      CHECK(flag > 0 && PollEventFlag(flag, 1, 0, &bits) == 0 && sceCdSC(-1, &err) == 0 && err == 0);
      sceCdstm0Cb(onStream); CHECK(sceCdSC(1, &err) == 1 && sceCdSC(-1, &err) == 1);
      CHECK(sceCdRE(6, 1, buf, 0) == 1 && PollEventFlag(flag, 1, 0, &bits) != 0 && sceCdDiskReady(1) == 6);
      CHECK(WaitEventFlag(flag, 1, 0, &bits) == 0); DelayThread(100); CHECK(streamed == 1 && !cdDone && buf[0] == 6);
      CHECK(sceCdNop() == 1); DelayThread(1000); CHECK(streamed == 2); sceCdSC(0, &err);
      CHECK(sceCdRead(6, 1, buf, 0) == 1 && sceCdSync(0) == 0); DelayThread(100); CHECK(streamed == 2 && cdDone == 1);
      CHECK(sceCdRead(0x7000000, 1, buf, 0) == 1 && sceCdSync(0) == 0 && sceCdGetError() == 0x30);
      CHECK(sceCdGetToc(toc) == 1 && toc[1] == 0x55); }
    th.entry = server; th.prio = 9; StartThread(CreateThread(&th), 0);
    printf(ok ? "libraries ok\n" : "libraries FAILED\n");
    return ok ? 0 : 2;
}
