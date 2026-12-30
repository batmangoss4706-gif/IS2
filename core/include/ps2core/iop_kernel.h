// Recreated IOP system software (no BIOS needed).
//
// On a real PS2 the IOP boots Sony's kernel from the BIOS: module loader, memory
// manager, threads, semaphores, interrupts, SIF (the link to the EE), CD and file
// access. Games then load their own IRX modules (sound drivers and so on) which
// call into those kernel libraries through import tables.
//
// Here the kernel libraries are written on the host. IRX modules from the game
// disc are loaded into IOP RAM, relocated and linked: each import of a kernel
// function becomes "jr ra; syscall N", and the syscall lands in IopKernel. Imports
// of libraries exported by other modules (e.g. libsd from LIBSD.IRX) are linked to
// the real code. Module code runs on the IopCpu interpreter.
#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "ps2core/disc.h"
#include "ps2core/iop.h"
#include "ps2core/sio2.h"
#include "ps2core/spu2.h"

namespace ps2 {

// What to do with the result of an interrupt handler on the IOP.
struct IopIntrAfter { enum Kind : uint32_t { Nothing, Timer, AlarmAgain } kind = Nothing; uint32_t timer = 0, func = 0, arg = 0, gp = 0; };

class Snap;

class IopKernel {
public:
    // Save states. quiet: nothing is under way that only exists as code of the emulator (a module starting,
    // say), which passes within a frame or two; a state can be made only then.
    bool quiet() const;
    void snapshot(Snap& s);
    explicit IopKernel(std::vector<uint8_t>& iopRam);
    void reset();

    // ---- hooks to the rest of the machine (set by System)
    // True for modules whose work the host does (by the name inside the module, lower case, and its version).
    std::function<bool(const std::string& name, uint32_t version)> hostProvides;
    uint32_t discType = 0x14;          // PS2 DVD (0x12: CD)
    std::function<void(const std::string&)> log;
    std::function<void(const std::string&)> console;       // what modules print, as it is (else it goes to the log)
    void print(const std::string& s) { if (console) console(s); else if (log) log("[iop] " + s); }
    std::function<uint8_t*(uint32_t eeAddr, uint32_t bytes)> eeMemory;     // EE RAM pointer
    std::function<bool(uint32_t lsn, uint32_t count, uint8_t* out)> readSectors;
    std::function<bool(uint32_t lsn, uint32_t bytes, uint8_t* out)> readSectorAs;       // one sector in another layout (CDs)
    std::function<std::vector<uint8_t>()> tableOfContents;
    DriveTiming drive;
    DiscTray* tray = nullptr;          // the drive's door, if there is somebody to open it
    bool driveReady() const { return !tray || tray->state == DiscTray::Ready; }
    std::function<bool(const std::string& path, uint32_t& lsn, uint32_t& size)> findFile;
    bool dualLayer = false; uint32_t layer1Start = 0;    // disc layout, for sceCdReadDvdDualInfo
    int admaLogged_ = 0;
    int dmaLogLimit = 24;
    std::function<void(const std::string&)> trace;   // --rpc-log details           // SPU2 DMAs listed in the log
    // A SIF packet for the EE's command buffer (header already filled in).
    std::function<void(const std::vector<uint32_t>& packet)> sendToEe;

    // ---- modules
    // Loads an IRX image and runs its start function. `done(result)` is called
    // when it returns (result >= 0: module id). Returns false if the image is bad.
    bool loadModule(const std::string& name, const std::vector<uint8_t>& image, const std::string& args,
                    std::function<void(int32_t id, int32_t startResult)> done);

    // Loads an IRX image that is already in IOP memory (LoadModuleBuffer).
    bool loadModuleAt(uint32_t addr, const std::string& args, std::function<void(int32_t, int32_t)> done);
    // Calls a module's entry point with argc = -1 (stop request); done(result).
    bool stopModule(int id, std::function<void(int32_t)> done);
    // Frees a module's memory and forgets its libraries, RPC servers and threads.
    bool unloadModule(int id);
    // Module id by its internal name (e.g. "Sound_Device_Library"), or -1.
    int findModule(const std::string& name) const;
    std::string argv0;                 // the first argument of the next module started, if it isn't its name
    // What the console itself has running. Nothing of it is loaded here, but games go through the list: Ratchet & Clank:
    // Up Your Arsenal counts the disc drivers to find out how much memory it may take for its menus.
    struct Resident { const char* name; uint32_t version; };
    static constexpr int kNumResidents = 23, kFirstResident = 0x1000;
    static const Resident kResidents[kNumResidents];
    int moduleCount() const { return static_cast<int>(modules_.size()); }

    // ---- SIF RPC (EE side asks)
    struct Server { uint32_t sd, sid, func, buf, cfunc, cbuf, queue; };
    const Server* findServer(uint32_t sid) const;
    const Server* serverByAddr(uint32_t sd) const;
    // An RPC call from the EE. `reply(recvData)` runs when the server returns.
    // `note` says what the reply does, for a save state made meanwhile: remakeReply (or, for the calls between
    // modules, whose note starts with kLocalCall, the kernel itself) makes the function again from it.
    using Reply = std::function<void(const std::vector<uint8_t>&)>;
    static constexpr uint32_t kLocalCall = 1, kEeCall = 2;
    void rpcCall(uint32_t sid, uint32_t fn, const std::vector<uint8_t>& payload, uint32_t recvSize, Reply reply,
                 std::vector<uint32_t> note = {});
    std::function<Reply(const std::vector<uint32_t>& note)> remakeReply;
    // A SIF command from the EE (custom ids); false if no handler is registered.
    bool commandFromEe(uint32_t cid, const std::vector<uint32_t>& packet);
    // RPC_END from the EE, finishing a bind or call that an IOP module made to an EE server.
    void rpcEndFromEe(const std::vector<uint32_t>& packet);

    // Runs the IOP for `cycles` IOP clock cycles (36.864 MHz).
    void run(uint64_t cycles);
    uint64_t cycles() const { return cycles_; }
    void raiseIrq(int irq);          // 0-31 INTC sources, 32+ DMA channels

    IopCpu cpu;
    std::string describe() const;    // thread states, for diagnostics

    // IOP memory for the EE's "IOP memory" service (sceSifAllocIopHeap etc.).
    uint32_t allocMemory(uint32_t size, int type = 0, uint32_t at = 0) { return alloc(size, type, at); }
    void freeMemory(uint32_t addr) { freeMem(addr); }
    uint32_t maxFreeMemory() const { uint32_t m = 0; for (const Block& b : blocks_) if (!b.used) m = std::max(m, b.size); return m; }
    uint32_t totalFreeMemory() const { uint32_t m = 0; for (const Block& b : blocks_) if (!b.used) m += b.size; return m; }
    uint8_t* ram(uint32_t addr, uint32_t bytes) { return cpu.hostPointer(addr, bytes); }
    Spu2 spu;                        // the sound chip, clocked from the IOP's cycles
    Sio2 sio2;                       // the controller port, for games with their own controller drivers

private:
    std::vector<uint8_t>& ramVec_;
    uint64_t cycles_ = 0;
    // A thread that does nothing but watch the clock (MC3's AUDVAG has one, forever) is
    // given the time in bigger steps instead of being run for all of it.
    int pollThread_ = -1, pollStreak_ = 0;
    uint64_t pollLast_ = 0, pollSkipTo_ = 0;
    void notePoll();

    // memory manager
    struct Block { uint32_t addr, size; bool used; };
    std::vector<Block> blocks_;
    uint32_t alloc(uint32_t size, int type = 0, uint32_t at = 0);
    void freeMem(uint32_t addr);

    // threads
    enum class TS { Dormant, Ready, Waiting, Suspended, Dead };
    enum class Wait { None, Sema, Sleep, Delay, Event, Rpc, Mbx, EeRpc };
    struct Thread {
        int id = 0;
        uint32_t attr = 0, option = 0, entry = 0, stack = 0, stackSize = 0, gp = 0;
        int prio = 0, initPrio = 0;
        TS state = TS::Dormant;
        bool suspended = false;                         // also while it waits: it then isn't ready when the wait ends
        Wait wait = Wait::None;
        int waitId = 0;
        uint32_t wakeups = 0;
        bool intr = true;                               // interrupts on or off while it runs (part of its processor state)
        uint64_t wakeAt = 0;
        uint32_t evBits = 0, evMode = 0, evResult = 0;
        uint64_t readySeq = 0;
        IopCpu::Context ctx{};
        std::string name;
        template <class S> void fields(S& s) {
            s.io(id, attr, option, entry, stack, stackSize, gp, prio, initPrio, state, suspended, wait, waitId, wakeups, intr, wakeAt, evBits, evMode, evResult, readySeq, ctx, name);
        }
    };
    std::map<int, Thread> threads_;
    int current_ = -1;              // running thread, -1 = idle
    int nextId_ = 1;
    uint64_t readySeq_ = 0;
    bool needResched_ = false;
    Thread* cur() { auto it = threads_.find(current_); return it == threads_.end() ? nullptr : &it->second; }
    void makeReady(Thread& t, uint32_t ret);
    bool wantsVblank() const { return !vblankHandlers_.empty() || handlers_.count(0) || handlers_.count(11); }
    void enqueue(std::deque<int>& waiters, int thread, uint32_t attr);
    void dequeue(int thread);
    void block(Wait w, int id);
    void schedule();
    void startThread(Thread& t, uint32_t arg);

    struct Sema { int count, max; uint32_t attr, option; std::deque<int> waiters; template <class S> void fields(S& s) { s.io(count, max, attr, option, waiters); } };
    std::map<int, Sema> semas_;
    static constexpr int kSio2Sema = -20;       // whose turn it is on the controller port
    struct EventFlag { uint32_t bits, attr, option; std::deque<int> waiters; template <class S> void fields(S& s) { s.io(bits, attr, option, waiters); } };
    std::map<int, EventFlag> events_;
    struct Mailbox { uint32_t attr, option; std::deque<uint32_t> messages; std::deque<int> waiters; template <class S> void fields(S& s) { s.io(attr, option, messages, waiters); } };
    std::map<int, Mailbox> boxes_;
    // Memory pools: fixed-size blocks (thfpool), any size (thvpool), and heaps (heaplib).
    struct Pool {
        uint32_t attr = 0, option = 0, block = 0, size = 0;     // block: fixed block size, 0 = any size
        bool grows = false;
        std::vector<std::pair<uint32_t, uint32_t>> areas;       // memory it hands out: { address, bytes }
        std::map<uint32_t, uint32_t> used;                      // address -> bytes
        std::deque<std::pair<int, uint32_t>> waiters;           // thread, bytes wanted
        uint32_t take(uint32_t bytes);
        uint32_t freeBytes() const;
        template <class S> void fields(S& s) { s.io(attr, option, block, size, grows, areas, used, waiters); }
    };
    std::map<uint32_t, Pool> pools_;                            // by id, or by address for heaps
    bool giveBack(Pool& p, uint32_t addr);
    // Alarms and vertical blank handlers: code called at a given time, in interrupt context.
    struct Alarm { uint32_t func, arg, gp; uint64_t at; };
    std::vector<Alarm> alarms_;
    struct VblankHandler { uint32_t atEnd, func, arg, gp; };
    std::vector<VblankHandler> vblankHandlers_;
    uint64_t nextVblank_ = 0;
    uint32_t fieldCycles_ = 614400;         // from one picture to the next: 1/60 s, or 1/50 with the European one
public:
    void setFieldCycles(uint32_t n) { fieldCycles_ = n >= 700000 ? 737280 : 614400; }
private:
    bool timedCalls();
    uint64_t nextTimedCall() const;
    // disc: read-finished callback, streaming
    uint32_t cdCallback_ = 0, cdCallbackGp_ = 0, stLsn_ = 0, stSize_ = 0;
    // The drive takes its time: a command is under way until cdBusyUntil_, then the callback runs.
    uint64_t cdBusyUntil_ = 0;
    static constexpr int kCdNop = 100;
    int cdReason_ = 0;                                          // SCECdFuncRead (1) and so on; 0: idle
    uint32_t cdError_ = 0, cdStreamFlag_ = 0, cdReadBytes_ = 0;
    uint32_t cdStreamCb_[2] = {}, cdStreamCbGp_[2] = {};        // the streaming driver's own callbacks
    int cdEvents_ = 0; uint32_t cdBlock_ = 0;                   // event flag and memory handed out through sceCdSC
    void cdStart(int reason, double seconds);
    bool cdRead(uint32_t lsn, uint32_t n, uint32_t buf, uint32_t mode);
    void libCdSC(uint32_t code, uint32_t param);
    void setEventBits(int id, uint32_t bits);
    void cdEvent();
    bool readDisc(uint32_t lsn, uint32_t n, uint32_t buf);
    uint32_t strtokNext_ = 0;
    void checkEventWaiters(int id);

    // interrupts
    struct Handler { uint32_t func, arg, gp; int mode; bool enabled; };
    std::map<int, Handler> handlers_;
    uint64_t irqEnabled_ = 0;          // interrupt lines unmasked with EnableIntr (independent of handlers)
    uint64_t pendingIrqs_ = 0;
    bool intrEnabled_ = true;       // CpuSuspendIntr / CpuResumeIntr, for the code running now
    bool inInterrupt_ = false;
    struct Interrupted { IopCpu::Context ctx; int thread; };
    std::vector<Interrupted> intrStack_;
    // Handlers to call in interrupt context as soon as that is possible, in order. (Plain data, as is what
    // happens after a handler: save states have to keep both.)
    struct Deferred { uint32_t func, a0, a1, a2, gp; bool command = false; std::vector<uint32_t> packet = {};   // command: a SIF packet, handed over in cmdPacketBuf_
                      template <class S> void fields(S& s) { s.io(func, a0, a1, a2, gp, command, packet); } };
    std::deque<Deferred> deferredCalls_;
    void defer(uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t gp) { deferredCalls_.push_back({func, a0, a1, a2, gp}); }
    using IntrAfter = IopIntrAfter;
    void dispatchInterrupts();
    void callInInterrupt(uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t gp,
                         IntrAfter after = {});
    IntrAfter intrAfter_;
    void afterInterrupt(const IntrAfter& a, uint32_t result);

    // hardware timers (timrman)
    struct HwTimer { bool used, running; uint32_t source, prescale, compare, handler, arg, gp; uint64_t next; uint32_t unit; };
    HwTimer timers_[6] = {};
    // The six hardware counters themselves, for drivers that set them up by hand
    // (SetTimerMode/SetTimerCompare with their own interrupt handler, or the registers).
    struct RootCounter { uint32_t start = 0, mode = 0, target = 0; uint64_t since = 0, due = ~0ull; bool on = false; };
    RootCounter counters_[6];
    double counterRate(int i) const;                             // counts per IOP cycle
    uint32_t counterValue(int i) const;
    void counterSchedule(int i);
    void counterWrite(int i, int reg, uint32_t v);
    uint32_t counterRead(int i, int reg);
    void counterEvents();
    void timerEvents();

    // libraries
    struct Library { std::string name; std::vector<uint32_t> funcs; bool host; template <class S> void fields(S& s) { s.io(name, funcs, host); } };
    std::vector<Library> libs_;
    int hostLibIndex(const std::string& name) const;
    void linkImports(uint32_t textStart, uint32_t textSize, const std::string& module);
    void registerExports(uint32_t table);

    // modules
    struct Module { int id; std::string name, internalName; uint32_t text, size, entry, gp, argBlock; uint32_t version = 0, textSize = 0, dataSize = 0, bssSize = 0, record = 0;
                    template <class S> void fields(S& s) { s.io(id, name, internalName, text, size, entry, gp, argBlock, version, textSize, dataSize, bssSize, record); } };
    std::vector<Module> modules_;
    int nextModuleId_ = 2, forcedModuleId_ = 0;
    struct LoadedModule { std::string name; std::vector<uint8_t> image; template <class S> void fields(S& s) { s.io(name, image); } };
    std::map<int, LoadedModule> loadedModules_;                 // LoadModule done, StartModule still to come
    bool moduleImage(const std::string& path, std::string& name, std::vector<uint8_t>& image);
    void fillStack(uint32_t at, uint32_t size);
    void startModuleFor(const std::string& name, const std::vector<uint8_t>& image, const std::string& args, uint32_t result);
    std::map<int, std::function<void(int32_t, int32_t)>> pendingModuleDone_;   // start thread -> callback

    // SIF
    std::vector<Server> servers_;
    struct RpcRequest { uint32_t sd, fn; std::vector<uint8_t> payload; uint32_t recvSize;
                        Reply reply; std::vector<uint32_t> note = {};
                        template <class S> void fields(S& s) { s.io(sd, fn, payload, recvSize, note); } };
    std::map<uint32_t, std::deque<RpcRequest>> rpcQueues_;    // by queue address
    std::map<uint32_t, int> queueThread_;                      // queue -> serving thread
    struct Serving { RpcRequest req; IopCpu::Context loop; template <class S> void fields(S& s) { s.io(req, loop); } };
    std::map<int, Serving> serving_;                           // thread -> request in progress
    std::vector<uint32_t> loopQueues_;                         // served by sceSifRpcLoop; others fetch requests themselves
    Reply localReply(const std::vector<uint32_t>& note);
    void serveRpc(uint32_t queue, Thread& t, const IopCpu::Context& loop, bool running);
    uint32_t cmdPacketBuf_ = 0;
    struct EeCall { int thread; bool bind; uint32_t endFunc, endParam, gp; };
    std::map<uint32_t, EeCall> eeCalls_;                       // by client struct address
    uint32_t nextRpcId_ = 0;
    int loggedEeCalls_ = 0;
    struct CmdHandler { uint32_t func, data, gp; };
    std::map<uint32_t, CmdHandler> cmdHandlers_;
    uint32_t sregs_[32] = {};                                  // sceSifGetSreg / SetSreg
public:
    void setSreg(uint32_t index, uint32_t value) { sregs_[index & 31] = value; }   // the EE's "set SREG" command
private:

    // files
    struct File { uint32_t lsn, size, pos; };
    std::map<int, File> files_;
    int freeFd() const { int fd = 2; while (files_.count(fd) || deviceFiles_.count(fd)) ++fd; return fd; }   // the lowest free one; 0 and 1 are the console's text
    // Device drivers that modules register (ioman AddDrv): their open/read/... are IOP code.
    struct Device { std::string name; uint32_t addr, gp; template <class S> void fields(S& s) { s.io(name, addr, gp); } };
    std::vector<Device> devices_;
    struct DeviceFile { Device device; uint32_t file; template <class S> void fields(S& s) { s.io(device, file); } };        // file: the driver's { mode, unit, device, private }
    std::map<int, DeviceFile> deviceFiles_;
    const Device* findDevice(const std::string& path, uint32_t& unit, uint32_t& rest) const;
    using After = std::function<void(uint32_t)>;
    bool callDevice(const Device& d, int op, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, After after, std::vector<uint32_t> note = {});
    // Runs IOP code on the calling thread; `after` gets its result and sets what the library call returns.
    // note: what `after` does, in numbers, so that it can be made again from a save state (makeAfter).
    enum : uint32_t { kAfterRequest = 1, kAfterPathCall = 2, kAfterFileCall = 3 };
    void callOnThread(uint32_t func, const uint32_t (&args)[4], uint32_t gp, After after, std::vector<uint32_t> note = {});
    After makeAfter(const std::vector<uint32_t>& note);
    struct NestedCall { IopCpu::Context back; After after; std::vector<uint32_t> note = {}; template <class S> void fields(S& s) { s.io(back, note); } };
    std::map<int, std::vector<NestedCall>> nested_;             // by thread; -100: interrupt handlers
    int nestedKey() const { return inInterrupt_ ? -100 : current_; }

    // special syscall codes (internal stubs)
    enum : uint32_t {
        kThreadExit = 0xF0001, kIntrReturn = 0xF0002, kModuleReturn = 0xF0003, kRpcReturn = 0xF0004, kCallReturn = 0xF0005,
    };
    uint32_t stubAddr(uint32_t code) const;
    uint32_t stubBase_ = 0, intrStackTop_ = 0;

    // syscall dispatch
    bool syscall(uint32_t code);
    void callHost(int lib, int fn);
    void callHostLib(int lib, int fn);
    std::vector<uint64_t> reportedCalls_;
    std::vector<std::string> missingLibs_;      // imported libraries nobody provides (stubbed)
    void runModuleThread(const std::string& label, uint32_t entry, uint32_t gp, uint32_t argc, uint32_t argv, uint32_t record,
                         int moduleId, std::function<void(int32_t, int32_t)> done);
    uint32_t arg(int i);
    void ret(uint32_t v) { cpu.gpr[2] = v; }
    std::string readString(uint32_t addr, size_t max = 512);
    std::string format(uint32_t fmtAddr, const std::function<uint32_t()>& nextArg);
    uint32_t ctypeTable_ = 0;

    // hardware: SPU2 registers + sound RAM, IOP DMA channels 4 and 7
    uint64_t spuCycles_ = 0;
    int dmaLogged_ = 0, searchLogged_ = 0;
    uint64_t timerFires_ = 0, cdReads_ = 0, fileReads_ = 0, intrCalls_ = 0;         // IOP cycles already turned into SPU2 samples
    uint32_t dmaRegs_[2][4] = {};       // ch4, ch7: MADR, BCR, CHCR, TADR
    uint32_t dpcr_ = 0, dicr_ = 0, dpcr2_ = 0, dicr2_ = 0;
    uint64_t dmaDoneAt_[2] = {};
    uint32_t dmaEndMadr_[2] = {};       // MADR once the running transfer is done
    uint64_t admaPlayStart_[2] = {};    // AutoDMA: cycle at which this transfer's first sample plays
    uint32_t admaBytes_[2] = {};        // AutoDMA: size of the running transfer (0: none)
    std::vector<uint32_t> unknownHw_;
    uint32_t hwRead32(uint32_t addr, int size);
    void hwWrite32(uint32_t addr, uint32_t value, int size);
    void startSpuDma(int core);
    void hardwareEvents();
    std::vector<uint64_t> unknownCalls_;

    // libraries implemented on the host
    void libLoadcore(int fn); void libSysmem(int fn); void libThbase(int fn); void libThsemap(int fn);
    void libThevent(int fn); void libIntrman(int fn); void libSysclib(int fn); void libStdio(int fn);
    void libSifman(int fn); void libSifcmd(int fn); void libCdvdman(int fn); void libIoman(int fn);
    void libTimrman(int fn); void libVblank(int fn); void libThmsgbx(int fn); void libModload(int fn);
    void libDmacman(int fn);
    void libPool(int fn, bool fixedSize); void libHeaplib(int fn);
    void libLibsd(int fn);
    void libSio2man(int fn);
    void sio2Release();
    bool sio2Auto_ = false;                     // old drivers don't give the port back themselves
    uint32_t sio2Slots_[4] = {}, sio2SlotsGp_ = 0;                // multitap callbacks: change slot, slot counts, update
    uint32_t sio2Dma_[2][4] = {};               // DMA channels 11 (to the port) and 12 (from it)
    void sio2OutDma();

    // built-in libsd state (only for games without their own LIBSD.IRX)
    bool hostLibsdUsed_ = false;
    struct SdState {
        uint32_t transHandler[2] = {}, transArg[2] = {}, transGp[2] = {};
        uint32_t transCallback[2] = {}, irqCallback = 0, spu2Handler = 0, spu2Arg = 0, spu2Gp = 0;
        bool voiceTransPending[2] = {};
        // block (AutoDMA) streams: 16-bit PCM from IOP memory into each core's input
        bool blockOn[2] = {}, blockLoop[2] = {};
        uint32_t blockAddr[2] = {}, blockSize[2] = {}, blockPos[2] = {};
        uint32_t blockIrqPending = 0;
    } sd_;
    void sdEvents();
    void sdHooks();                             // connects them to the sound chip, once
    void sdCallTransHandler(int core);
    void sdSetReg(uint32_t off, uint16_t v) { spu.write16(off, v); }
    uint16_t sdReg(uint32_t off) { return spu.read16(off); }
};

} // namespace ps2
