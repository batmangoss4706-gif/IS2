#include <cstring>
// EE kernel threads, high-level emulated.
//
// The PS2 kernel runs the highest-priority ready thread (lower number = higher
// priority) and only switches at kernel calls or after interrupts: when a thread
// waits, sleeps, exits, yields or makes a higher-priority thread ready. There is no
// time slicing. When nothing is runnable the CPU idles until an interrupt handler
// wakes something up.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include "ps2core/system.h"

namespace ps2 {

namespace {
uint64_t sext(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }
}

uint32_t System::threadCount() const {
    uint32_t n = 0;
    for (const auto& t : threads_) n += t.used;
    return n;
}

void System::makeReady(uint32_t id) {
    Thread& t = threads_[id];
    t.waitType = kWaitNone;
    t.waitId = 0;
    t.status = kReady;
    t.seq = ++threadSeq_;
}

void System::switchTo(uint32_t id) {
    if (vblankCount() >= schedLogFrom && vblankCount() <= schedLogTo && schedLogged_ < 3000 && id != currentThread_) {
        ++schedLogged_;
        char b[160];
        std::snprintf(b, sizeof b, "[sched f%llu+%07llu] %u%s (pc %08X ra %08X) -> %u (pc %08X)\n", (unsigned long long)vblankCount(), (unsigned long long)cyclesInFrame_,
                      idle_ ? 0 : currentThread_, idle_ ? "(idle)" : "", cpu_.pc, static_cast<uint32_t>(cpu_.gpr[31].lo), id,
                      threads_[id].ctx.pc);
        if (currentThread_ < threads_.size() && threads_[currentThread_].status == kWait) {
            const Thread& t = threads_[currentThread_];
            std::snprintf(b + std::strlen(b) - 1, 60, " [%u waits type %u id %u]\n", currentThread_, t.waitType, t.waitId);
        }
        if (onLog) onLog(b);
    }
    if (!idle_ && currentThread_ < threads_.size() && threads_[currentThread_].used &&
        threads_[currentThread_].status == kRun) {
        // Preempted: back to the ready queue (behind threads already waiting there).
        threads_[currentThread_].ctx = saveState();
        makeReady(currentThread_);
    }
    idle_ = false;
    currentThread_ = id;
    threads_[id].status = kRun;
    restoreState(threads_[id].ctx, false);
}

void System::enterIdle() {
    idle_ = true;
    cpu_.pc = kIdleStub;
    cpu_.nextPc = kIdleStub + 4;
    cpu_.cop0[12] = (cpu_.cop0[12] | 0x10001u) & ~6u;   // interrupts on while idle
}

// Picks the best runnable thread and switches to it if it isn't already running.
void System::schedule() {
    if (!inThreadContext()) { needResched_ = true; return; }
    if (rotateCurrent_) {                           // an interrupt handler sent it to the back of its queue
        rotateCurrent_ = false;
        if (!idle_ && threads_[currentThread_].used && threads_[currentThread_].status == kRun) {
            threads_[currentThread_].ctx = saveState();
            makeReady(currentThread_);
            idle_ = true;
        }
    }
    uint32_t best = 0;
    auto better = [&](uint32_t a, uint32_t b) {     // is thread a preferred over b?
        const Thread& x = threads_[a];
        const Thread& y = threads_[b];
        if (x.priority != y.priority) return x.priority < y.priority;
        const bool xRun = x.status == kRun, yRun = y.status == kRun;
        if (xRun != yRun) return xRun;              // the running thread keeps ties
        return x.seq < y.seq;
    };
    for (uint32_t i = 1; i < threads_.size(); ++i) {
        const Thread& t = threads_[i];
        if (!t.used || t.suspended) continue;
        const bool runnable = t.status == kReady || (t.status == kRun && i == currentThread_ && !idle_);
        if (!runnable) continue;
        if (!best || better(i, best)) best = i;
    }
    if (!best) { enterIdle(); return; }
    if (best == currentThread_ && !idle_ && threads_[best].status == kRun) return;
    switchTo(best);
}

// The current thread stops (waits, sleeps or ends). Its v0 must already hold the
// value the kernel call returns when it resumes.
void System::blockCurrent(uint32_t waitType, uint32_t waitId) {
    Thread& t = threads_[currentThread_];
    t.ctx = saveState();
    t.status = kWait;
    t.saysSuspended = false;
    t.waitType = waitType;
    t.waitId = waitId;
    t.seq = ++threadSeq_;
    schedule();
}

// Thread syscalls. Returns true if `num` was a thread call.
bool System::threadSyscall(EE& ee, int32_t num) {
    auto arg = [&](int i) { return static_cast<uint32_t>(ee.gpr[4 + i].lo); };
    auto ret = [&](uint32_t v) { ee.gpr[2].lo = sext(v); };
    auto valid = [&](uint32_t id) { return id > 0 && id < threads_.size() && threads_[id].used; };
    auto resolve = [&](uint32_t id) { return id == 0 ? currentThread_ : id; };

    switch (num) {
    case 0x20: {                                        // CreateThread(ThreadParam*)
        // { status, func, stack, stack_size, gp_reg, initial_priority, current_priority, attr, option }
        const uint32_t p = arg(0);
        uint32_t id = 0;
        for (uint32_t i = 2; i < threads_.size(); ++i) if (!threads_[i].used) { id = i; break; }
        if (!id) {
            if (threads_.size() >= 256) { ret(0xFFFFFFFFu); return true; }
            threads_.push_back(Thread{});
            id = static_cast<uint32_t>(threads_.size() - 1);
        }
        if (bus_.read32(p + 20) > 0x7F) { ret(0xFFFFFFFFu); return true; }      // no such priority
        Thread t;
        t.used = true;
        t.status = kDormant;
        t.entry = bus_.read32(p + 4);
        t.stack = bus_.read32(p + 8);
        t.stackSize = bus_.read32(p + 12);
        t.gp = bus_.read32(p + 16);
        t.initPriority = t.priority = bus_.read32(p + 20) & 0x7F;
        threads_[id] = t;
        ret(id);
        return true; }
    case 0x21: {                                        // DeleteThread(id): only dormant threads
        const uint32_t id = arg(0);
        if (!valid(id) || id == currentThread_ || threads_[id].status != kDormant) { ret(0xFFFFFFFFu); return true; }
        threads_[id] = Thread{};
        ret(id);
        return true; }
    case 0x22: {                                        // StartThread(id, arg)
        const uint32_t id = arg(0);
        if (!valid(id) || threads_[id].status != kDormant) { ret(0xFFFFFFFFu); return true; }
        Thread& t = threads_[id];
        t.ctx = CpuState{};
        t.ctx.gpr[4].lo = sext(arg(1));                 // a0 = argument
        t.ctx.gpr[28].lo = sext(t.gp);
        t.ctx.gpr[29].lo = sext((t.stack + t.stackSize - 0x2A0) & ~15u);   // like the kernel, leave a small frame
        t.ctx.gpr[31].lo = sext(kThreadExitStub);      // returning from the entry function exits the thread
        t.ctx.pc = t.entry;
        t.ctx.nextPc = t.entry + 4;
        t.priority = t.initPriority;
        t.wakeupCount = 0;
        t.suspended = false;
        makeReady(id);
        ret(id);
        schedule();
        return true; }
    case 0x23: case 0x24: {                             // ExitThread / ExitDeleteThread
        Thread& t = threads_[currentThread_];
        t.status = kDormant;
        t.priority = t.initPriority;
        t.wakeupCount = 0;
        if (num == 0x24 && currentThread_ != 1) t = Thread{};
        idle_ = true;                                   // nothing to save; pick the next thread
        schedule();
        return true; }
    case 0x25: case 0x26: {                             // TerminateThread / iTerminateThread(id)
        const uint32_t id = arg(0);
        if (!valid(id) || (id == currentThread_ && !idle_) || threads_[id].status == kDormant) { ret(0xFFFFFFFFu); return true; }
        threads_[id].status = kDormant;
        threads_[id].waitType = kWaitNone;
        threads_[id].waitId = 0;
        threads_[id].wakeupCount = 0;
        threads_[id].suspended = false;
        threads_[id].priority = threads_[id].initPriority;
        ret(id);
        return true; }
    case 0x29: case 0x2A: {                             // ChangeThreadPriority / iChangeThreadPriority(id, prio)
        const uint32_t id = resolve(arg(0));
        if (!valid(id)) { ret(0xFFFFFFFFu); return true; }
        const uint32_t old = threads_[id].priority;
        threads_[id].priority = arg(1) & 0x7F;
        if (threads_[id].status == kReady) threads_[id].seq = ++threadSeq_;      // to the back of its new queue
        ret(old);
        if (num == 0x29) schedule(); else needResched_ = true;
        return true; }
    case 0x2B: case 0x2C: {                             // RotateThreadReadyQueue / iRotate...(prio)
        const uint32_t prio = arg(0) & 0x7F;
        ret(prio);
        // The first of that priority goes to the back: the running thread, or the first one waiting.
        if (!idle_ && threads_[currentThread_].status == kRun && threads_[currentThread_].priority == prio) rotateCurrent_ = true;
        else {
            Thread* first = nullptr;
            for (Thread& t : threads_)
                if (t.used && !t.suspended && t.status == kReady && t.priority == prio && (!first || t.seq < first->seq)) first = &t;
            if (first) first->seq = ++threadSeq_;
        }
        if (num == 0x2B) schedule(); else needResched_ = true;
        return true; }
    case 0x2D: case 0x2E: {                             // ReleaseWaitThread / iReleaseWaitThread(id)
        const uint32_t id = arg(0);
        if (!valid(id) || threads_[id].status != kWait) { ret(0xFFFFFFFFu); return true; }
        threads_[id].ctx.gpr[2].lo = sext(0xFFFFFE5Eu); // the wait returns KE_RELEASE_WAIT (-418)
        makeReady(id);
        ret(id);
        if (num == 0x2D) schedule(); else needResched_ = true;
        return true; }
    case 0x2F:                                          // GetThreadId
        ret(idle_ ? 0 : currentThread_);                // while idle the kernel's idle thread (0) runs
        return true;
    case 0x30: case 0x31: {                             // ReferThreadStatus / iReferThreadStatus(id, ThreadStatus*)
        const uint32_t id = resolve(arg(0));
        if (!valid(id)) { ret(0xFFFFFFFFu); return true; }
        const Thread& t = threads_[id];
        const uint32_t status = t.suspended ? (t.status == kWait ? 12u : 8u) : t.saysSuspended ? 8u : t.status;
        if (uint32_t p = arg(1)) {
            // { status, func, stack, stack_size, gp_reg, initial_priority, current_priority, attr, option, waitType, waitId, wakeupCount }
            const uint32_t f[12] = {status, t.entry, t.stack, t.stackSize, t.gp, t.initPriority, t.priority,
                                    0, 0, t.waitType, t.waitId, static_cast<uint32_t>(t.wakeupCount)};
            for (int i = 0; i < 12; ++i) bus_.write32(p + i * 4, f[i]);
        }
        ret(status);                                    // (not the id: games wait until this says "dormant")
        return true; }
    case 0x32: {                                        // SleepThread
        Thread& t = threads_[currentThread_];
        ret(currentThread_);
        if (t.wakeupCount > 0) { --t.wakeupCount; return true; }
        blockCurrent(kWaitSleep, 0);
        return true; }
    case 0x33: case 0x34: {                             // WakeupThread / iWakeupThread(id)
        const uint32_t id = arg(0);
        // Waking yourself is an error, but when the CPU is idle the last thread to run
        // may be asleep (an interrupt handler then wakes it, e.g. a SIF RPC server).
        if (!valid(id) || (id == currentThread_ && !idle_ && threads_[id].status != kWait) || threads_[id].status == kDormant) { ret(0xFFFFFFFFu); return true; }
        Thread& t = threads_[id];
        if (t.status == kWait && t.waitType == kWaitSleep) makeReady(id);
        else ++t.wakeupCount;
        ret(id);
        if (num == 0x33) schedule(); else needResched_ = true;
        return true; }
    case 0x35: case 0x36: {                             // CancelWakeupThread / iCancelWakeupThread(id)
        const uint32_t id = resolve(arg(0));
        if (!valid(id)) { ret(0xFFFFFFFFu); return true; }
        ret(static_cast<uint32_t>(threads_[id].wakeupCount));
        threads_[id].wakeupCount = 0;
        return true; }
    case 0x37: case 0x38: {                             // SuspendThread / iSuspendThread(id)
        const uint32_t id = arg(0);
        if (!valid(id) || threads_[id].status == kDormant || threads_[id].suspended) { ret(0xFFFFFFFFu); return true; }
        ret(id);
        if (id == currentThread_ && !idle_ && threads_[id].status == kRun) {
            // Itself: the kernel only notes it. The thread runs on, and its next wait clears the note.
            threads_[id].saysSuspended = true;
            return true;
        }
        threads_[id].suspended = true;
        if (num == 0x37) schedule(); else needResched_ = true;
        return true; }
    case 0x39: case 0x3A: {                             // ResumeThread / iResumeThread(id)
        const uint32_t id = arg(0);
        if (!valid(id) || !threads_[id].suspended) { ret(0xFFFFFFFFu); return true; }
        threads_[id].suspended = false;
        ret(id);
        if (num == 0x39) schedule(); else needResched_ = true;
        return true; }
    default:
        return false;
    }
}

} // namespace ps2
