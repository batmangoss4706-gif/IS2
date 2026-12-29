// Emotion Engine (R5900) CPU interpreter.
//
// This is the "no JIT" path: every instruction is decoded and executed in
// plain C++, which iOS allows without any special entitlement. It is also the
// reference that a future static recompiler will be checked against.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "ps2core/bus.h"

namespace ps2 {

class Snap;
struct EeFast;                                         // translated code (ee_fast.cpp)
struct u128 { uint64_t lo = 0, hi = 0; };

enum class StopReason { None, Budget, Present, Exit, Error, Breakpoint, VBlank };

class EE {
public:
    explicit EE(Bus& bus);

    void reset(uint32_t entry);

    // Library routines recognised by their exact code are replaced by native versions
    // (same results, registers and cycle count). Returns how many were installed.
    std::function<void(const std::string&)> onNote;      // one-line messages for the log
    int logfNotes_ = 0;
    int installLibHooks(uint32_t lo, uint32_t hi, std::string* report = nullptr);

    // Runs until `maxInstructions` have executed or something stops the CPU.
    StopReason run(uint64_t maxInstructions);

    // Where the time of the last look at INTC_STAT is kept (System): a loop that waits for a bit in it is taken to look
    // on while its rounds are left out.
    uint64_t* statLook = nullptr;

    // Requested by syscall handlers to end the current run() early.
    void requestStop(StopReason r) { stop_ = r; }
    bool stopAsked() const { return stop_ != StopReason::None; }
    // Come back after this instruction to take an interrupt (unless there is another reason to stop already).
    void interruptSoon() { if (stop_ == StopReason::None) stop_ = StopReason::Budget; }

    // Address of the instruction currently executing (valid inside onSyscall).
    uint32_t currentPc() const { return curPc_; }

    // Called after anything that may enable interrupts (EI, ERET, writing Status),
    // so pending interrupts are taken immediately, as on real hardware.
    std::function<void()> onInterruptEnable;

    // Called for every SYSCALL. Arguments are in gpr[4..7], number in gpr[3] (v1).
    std::function<void(EE&)> onSyscall;

    // Registers (public so the HLE layer and tests can inspect them).
    u128 gpr[32];
    u128 hi, lo;               // hi/lo hold HI/LO (lo 64 bits) and HI1/LO1 (hi 64 bits)
    uint32_t pc = 0, nextPc = 0;
    uint64_t sa = 0;           // shift amount register
    uint32_t cop0[32] = {};
    float    fpr[32] = {};
    float    acc = 0.f;        // FPU accumulator
    uint32_t fcr31 = 0;

    uint64_t countZero_ = 0;                 // when COP0's Count was 0
    uint32_t perfCount(int n) const;
    void perfWrite(uint32_t op, uint32_t v);
    uint64_t perfBase_[2] = {}, perfStart_ = 0;
    uint64_t instructionCount = 0;           // EE cycles
    // Cycles each instruction takes, in eighths (8 = 1 cycle). Real R5900 code averages
    // well above one cycle per instruction (cache misses, stalls); a higher rate gives
    // games less EE work per frame, like PCSX2's "EE cycle rate" setting.
    uint32_t cycleRate8 = 8;
    uint32_t cycleFrac8_ = 0;

    // VU0, used in "macro mode" through COP2 instructions.
    struct VU0 {
        float vf[32][4] = {};      // vf0 is always (0, 0, 0, 1)
        uint16_t vi[16] = {};      // vi0 is always 0
        float acc[4] = {};
        float q = 0.f, i = 0.f;
        uint32_t r = 0x3F800000u;  // random register (23-bit mantissa)
        uint32_t status = 0, mac = 0, clip = 0;
        uint32_t cmsar0 = 0, cmsar1 = 0, tpc = 0;
    } vu0;
    // Whether anything the game runs looks at VU0's MAC/status flags. Until such code turns up
    // the block engine doesn't work them out (most games never read them).
    bool vu0FlagsRead = false;
    bool vu0StatusRead = false;                     // the EE has looked at VU0's status register, bits that stay included
    // Runs a VU0 microprogram (VCALLMS/VCALLMSR) starting at byte address pc, sharing vu0's registers.
    std::function<void(uint32_t pc)> onVu0Micro;
    // A VU0 program that waits for the EE (they hand each other data through VU0's registers, as Ratchet &
    // Clank does) goes on running beside it: vu0Live. Every COP2 instruction then first lets VU0 catch up.
    enum Vu0Sync { CatchUp, UntilEnd, UntilEndOrMbit, Stop };
    std::function<void(Vu0Sync)> onVu0Sync;
    bool vu0Live = false;
    bool vu0Shared = false;                          // there was one: translated code looks at vu0Live
    void vu0Meet(Vu0Sync how) { syncCount(); if (vu0Live && onVu0Sync) onVu0Sync(how); }
    // While it runs, the registers that count are the ones it works on: moves to and from COP2 go straight there.
    float (*vu0LiveVf)[4] = nullptr; uint16_t* vu0LiveVi = nullptr;
    float* vu0Vf(uint32_t r) { return vu0Live ? vu0LiveVf[r] : vu0.vf[r]; }
    std::function<void(bool toMicro)> onVu0Registers;    // all of them at once, for the special ones
    // It only goes round a loop that waits for an integer register to change: nothing to catch up on until then.
    bool vu0Parked = false;
    std::function<void(uint32_t pc)> onVu1Micro;     // the same for VU1, started by writing CMSAR1
    std::function<bool()> dmaCondition;              // BC0T/BC0F: all DMA channels chosen in D_PCR are done
    // Reports things the emulator can't do yet (e.g. VU microprograms) without stopping.
    std::function<void(const std::string&)> onNotice;

    // Optional call trace (JAL/JALR): a ring of (call site, target) for diagnostics.
    bool traceCalls = false;
    struct CallRecord { uint32_t site, target; };
    CallRecord callRing[256] = {};
    uint32_t callRingPos = 0;
    // Optional: counts of calls per target function (set by the profiler for a frame window).
    std::unordered_map<uint32_t, uint64_t>* callCounts = nullptr;
    // Optional: functions whose calls are reported to onWatchedCall (diagnostics).
    std::unordered_map<uint32_t, int> watchedCalls;
    uint32_t watchSite_ = 0, watchTarget_ = 0xFFFFFFFFu;
    struct WatchRet { uint32_t ra, target; };
    WatchRet watchRets_[16]; int watchRetCount_ = 0;
    std::function<void(uint32_t target, uint64_t v0)> onWatchedReturn;
    std::function<void(uint32_t site, uint32_t target, int strArg)> onWatchedCall;
    void noteCall(uint32_t site, uint32_t target) {
        callRing[callRingPos++ & 255] = {site, target};
        if (callCounts) ++(*callCounts)[target];
        if (!watchedCalls.empty() && watchedCalls.count(target)) {
            watchSite_ = site; watchTarget_ = target;     // reported on arrival, after the delay slot set the arguments
        }
    }
    std::string errorMessage;

    Bus& bus;

    // Block engine: code is decoded once per block and run from the decoded form
    // (no fetch/decode per instruction). Results are identical to the interpreter;
    // off, or while call tracing/watching is active, the interpreter runs.
    bool blockEngine = true;
    struct BlockStats { uint64_t compiled = 0, invalidated = 0, blockRuns = 0, stepRuns = 0, loopsSkipped = 0, itersSkipped = 0, instrInBlocks = 0, stepOp[64] = {}; } blockStats;
    void flushBlocks();                          // drop all translated code
    void forgetBlocks();                         // the same from inside a running block: after this instruction
    // Test hook: runs exactly one block (or one interpreter step where no block can
    // start) and returns how many instructions it executed.
    uint32_t runOneBlock();
    ~EE();
    void snapshot(Snap& s);                      // save states (savestate.cpp); between two runs only

private:
    void execOp(uint32_t op);
    void execSpecial(uint32_t op);
    void execRegimm(uint32_t op);
    void execMmi(uint32_t op);
    void execCop0(uint32_t op);
    void execCop1(uint32_t op);
    void execCop2(uint32_t op);
    void cop2Move(uint32_t rs, uint32_t rt, uint32_t rd, uint32_t op);
    void vu0Macro(uint32_t op);
    void vuNotice(uint32_t key, const char* what);
    uint32_t vuNoticed_ = 0;
    void branch(bool taken, uint32_t op, bool likely);
    void fail(const char* what, uint32_t op);
    void hleCall(uint32_t id);
    uint64_t nativeStricmp();
    void nativeListFind();

    uint32_t curPc_ = 0;
    StopReason stop_ = StopReason::None;

    // ---- block engine (ee_fast.cpp)
    friend struct EeFastAccess;
    friend struct EeFast;
    void step();
    void stepOnce();
    void execGeneric(uint32_t op);
    void runFast(int64_t instructions);
    void invalidatePage(uint32_t page);
    void account(uint64_t n);
    void syncCount();
public:
    bool diagnosticsOn() const { return traceCalls || callCounts || !watchedCalls.empty() || watchRetCount_ || bus.watchHi; }
private:
    std::shared_ptr<EeFast> fast_;
    void stepSlow();
    int64_t native_ = 0;              // instructions native library routines counted themselves
    int64_t left_ = 0, counted_ = 0;  // instructions left in the current run; the same when instructionCount was last updated
    uint32_t fJump_ = 0;
    u128 fSink_;                      // takes writes to r0
public:
    bool oneBlock_ = false;           // runOneBlock() is running
    int64_t ranTo_ = 0;               // instructions ever run, once the current run is over
};

} // namespace ps2
