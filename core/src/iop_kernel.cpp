// Recreated IOP kernel: modules, threads, synchronisation, interrupts, memory.
// The host-implemented libraries are in iop_libs.cpp.
#include <cctype>
#include <cstdlib>
#include "ps2core/iop_kernel.h"
#include <algorithm>
#include <utility>
#include <cstdio>
#include <cstring>

namespace ps2 {

namespace {
constexpr uint32_t kRamSize = 2u * 1024 * 1024;
constexpr uint32_t kStubArea = 0x1000;       // internal syscall stubs
constexpr uint32_t kIntrStackTop = 0x8000;   // interrupt handlers' stack (0x4000 bytes)
constexpr uint32_t kHeapStart = 0x10000;
constexpr uint32_t kSyscallOp = 0x0000000C;

const char* const kHostLibs[] = {
    "loadcore", "sysmem", "thbase", "thsemap", "thevent", "intrman", "sysclib", "stdio",
    "sifman", "sifcmd", "cdvdman", "ioman", "timrman", "vblank", "thmsgbx", "modload", "dmacman",
    "libsd",     // used only when no module on the IOP exports it (games that load rom0:LIBSD)
    "heaplib", "thfpool", "thvpool", "sio2man",
};
constexpr int kNumHostLibs = sizeof(kHostLibs) / sizeof(kHostLibs[0]);
}

IopKernel::IopKernel(std::vector<uint8_t>& iopRam) : cpu(iopRam), ramVec_(iopRam) { reset(); }

void IopKernel::reset() {
    cpu.reset();
    cycles_ = 0;
    blocks_.clear();
    blocks_.push_back({kHeapStart, kRamSize - kHeapStart, false});
    threads_.clear(); current_ = -1; nextId_ = 1; readySeq_ = 0; needResched_ = false;
    semas_.clear(); events_.clear(); boxes_.clear(); pools_.clear(); alarms_.clear(); vblankHandlers_.clear(); nextVblank_ = 0;
    cdBusyUntil_ = 0; cdReason_ = 0; cdError_ = cdStreamFlag_ = cdReadBytes_ = 0; cdEvents_ = 0; cdBlock_ = 0; drive.head = 0;
    for (int i = 0; i < 2; ++i) cdStreamCb_[i] = cdStreamCbGp_[i] = 0;
    loopQueues_.clear();
    cdCallback_ = stLsn_ = stSize_ = strtokNext_ = 0;
    handlers_.clear(); irqEnabled_ = 0; pendingIrqs_ = 0; intrEnabled_ = true; inInterrupt_ = false; intrStack_.clear();
    deferredCalls_.clear();
    for (HwTimer& t : timers_) t = HwTimer{};
    for (RootCounter& c : counters_) c = RootCounter{};
    loadedModules_.clear(); forcedModuleId_ = 0;
    libs_.clear();
    for (int i = 0; i < kNumHostLibs; ++i) libs_.push_back({kHostLibs[i], {}, true});
    modules_.clear(); nextModuleId_ = 2;
    servers_.clear(); eeCalls_.clear(); nextRpcId_ = 0; loggedEeCalls_ = 0; rpcQueues_.clear(); queueThread_.clear(); serving_.clear(); cmdHandlers_.clear(); std::fill(std::begin(sregs_), std::end(sregs_), 0u);
    files_.clear(); devices_.clear(); deviceFiles_.clear(); nested_.clear();
    unknownCalls_.clear(); reportedCalls_.clear(); missingLibs_.clear();
    hostLibsdUsed_ = false; sd_ = SdState{};
    std::fill(ramVec_.begin(), ramVec_.end(), 0);
    stubBase_ = kStubArea;
    intrStackTop_ = kIntrStackTop;
    for (uint32_t code : {kThreadExit, kIntrReturn, kModuleReturn, kRpcReturn, kCallReturn}) {
        cpu.write32(stubAddr(code), kSyscallOp | (code << 6));
        cpu.write32(stubAddr(code) + 4, 0);
    }
    cpu.onSyscall = [this](uint32_t code) { return syscall(code); };
    cpu.ioRead = [this](uint32_t a, int size) { return hwRead32(a, size); };
    cpu.ioWrite = [this](uint32_t a, uint32_t v, int size) { hwWrite32(a, v, size); };
    pendingModuleDone_.clear();
    sio2.reset(); sio2Auto_ = false; semas_[kSio2Sema] = Sema{1, 1, 0, 0, {}};
    std::memset(sio2Slots_, 0, sizeof sio2Slots_); std::memset(sio2Dma_, 0, sizeof sio2Dma_);
    spu.reset();
    spu.onIrq = [this] { raiseIrq(9); };                    // SPU2 interrupt
    spuCycles_ = 0; timerFires_ = cdReads_ = fileReads_ = intrCalls_ = 0;
    std::memset(dmaRegs_, 0, sizeof dmaRegs_);
    dpcr_ = dicr_ = dpcr2_ = dicr2_ = 0;
    dmaDoneAt_[0] = dmaDoneAt_[1] = 0;
    admaBytes_[0] = admaBytes_[1] = 0;
    unknownHw_.clear();
    // fixed areas: SIF command packet buffer, ctype table (sysclib look_ctype_table)
    cmdPacketBuf_ = 0x2000;
    ctypeTable_ = 0x2100;
    for (int c = 0; c < 256; ++c) {
        uint8_t f = 0;                                          // _U 1 _L 2 _N 4 _S 8 _P 16 _C 32 _X 64 _B 128
        if (c >= 'A' && c <= 'Z') f |= 1;
        if (c >= 'a' && c <= 'z') f |= 2;
        if (c >= '0' && c <= '9') f |= 4;
        if (c == ' ' || (c >= 9 && c <= 13)) f |= 8;
        if (c > 32 && c < 127 && !(f & 7)) f |= 16;
        if (c < 32 || c == 127) f |= 32;
        if ((c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')) f |= 64;
        if (c == ' ') f |= 128;
        cpu.write8(ctypeTable_ + static_cast<uint32_t>(c), f);
    }
}

uint32_t IopKernel::stubAddr(uint32_t code) const { return stubBase_ + (code & 0xFF) * 8; }

// ---------------------------------------------------------------- memory

uint32_t IopKernel::alloc(uint32_t size, int type, uint32_t at) {
    size = (size + 255) & ~255u;
    if (!size) size = 256;
    auto split = [&](size_t i, uint32_t start) {
        Block b = blocks_[i];
        std::vector<Block> parts;
        if (start > b.addr) parts.push_back({b.addr, start - b.addr, false});
        parts.push_back({start, size, true});
        if (start + size < b.addr + b.size) parts.push_back({start + size, b.addr + b.size - start - size, false});
        blocks_.erase(blocks_.begin() + static_cast<long>(i));
        blocks_.insert(blocks_.begin() + static_cast<long>(i), parts.begin(), parts.end());
        return start;
    };
    if (type == 2) {                                            // at a given address
        for (size_t i = 0; i < blocks_.size(); ++i) {
            const Block& b = blocks_[i];
            if (!b.used && at >= b.addr && at + size <= b.addr + b.size) return split(i, at & ~255u);
        }
        return 0;
    }
    if (type == 1) {                                            // highest
        for (size_t i = blocks_.size(); i-- > 0;)
            if (!blocks_[i].used && blocks_[i].size >= size) return split(i, blocks_[i].addr + blocks_[i].size - size);
        return 0;
    }
    for (size_t i = 0; i < blocks_.size(); ++i)                 // lowest
        if (!blocks_[i].used && blocks_[i].size >= size) return split(i, blocks_[i].addr);
    return 0;
}

void IopKernel::freeMem(uint32_t addr) {
    addr &= 0x1FFFFF;
    for (size_t i = 0; i < blocks_.size(); ++i) {
        if (blocks_[i].addr != addr || !blocks_[i].used) continue;
        blocks_[i].used = false;
        if (i + 1 < blocks_.size() && !blocks_[i + 1].used) { blocks_[i].size += blocks_[i + 1].size; blocks_.erase(blocks_.begin() + static_cast<long>(i) + 1); }
        if (i > 0 && !blocks_[i - 1].used) { blocks_[i - 1].size += blocks_[i].size; blocks_.erase(blocks_.begin() + static_cast<long>(i)); }
        return;
    }
}

// ---------------------------------------------------------------- threads

void IopKernel::makeReady(Thread& t, uint32_t retVal) {
    t.state = t.suspended ? TS::Suspended : TS::Ready;
    t.wait = Wait::None;
    t.ctx.gpr[2] = retVal;
    t.readySeq = ++readySeq_;
    Thread* c = cur();
    if (!c || c->state != TS::Ready || t.prio < c->prio) needResched_ = true;
}

// Queues for something: in order of arrival, or (attribute 1) the most important thread first.
void IopKernel::enqueue(std::deque<int>& waiters, int thread, uint32_t attr) {
    auto at = waiters.end();
    if (attr & 1) at = std::find_if(waiters.begin(), waiters.end(), [&](int w) { return threads_[w].prio > threads_[thread].prio; });
    waiters.insert(at, thread);
}

// Takes a thread out of whatever queue it waits in.
void IopKernel::dequeue(int thread) {
    auto drop = [&](std::deque<int>& w) { w.erase(std::remove(w.begin(), w.end(), thread), w.end()); };
    for (auto& [id, s] : semas_) drop(s.waiters);
    for (auto& [id, e] : events_) drop(e.waiters);
    for (auto& [id, m] : boxes_) drop(m.waiters);
    for (auto& [id, p] : pools_) p.waiters.erase(std::remove_if(p.waiters.begin(), p.waiters.end(), [&](const auto& w) { return w.first == thread; }), p.waiters.end());
}

void IopKernel::block(Wait w, int id) {
    Thread* t = cur();
    if (!t) return;
    t->state = TS::Waiting;
    t->wait = w;
    t->waitId = id;
    needResched_ = true;
}

void IopKernel::startThread(Thread& t, uint32_t arg) {
    std::memset(&t.ctx, 0, sizeof t.ctx);
    t.ctx.gpr[4] = arg;
    t.ctx.gpr[28] = t.gp;
    t.ctx.gpr[29] = (t.stack + t.stackSize - 16) & ~15u;
    t.ctx.gpr[31] = stubAddr(kThreadExit);
    t.ctx.pc = t.entry;
    t.ctx.nextPc = t.entry + 4;
    t.prio = t.initPrio;
    t.wakeups = 0;
    t.suspended = false;
    t.intr = true;
    makeReady(t, 0);
    t.ctx.gpr[2] = 0;
}

// Picks the highest-priority ready thread (lowest number; FIFO among equals) and
// switches to it. The running thread counts as ready unless it blocked.
void IopKernel::schedule() {
    needResched_ = false;
    if (inInterrupt_) { needResched_ = true; return; }          // after the handler returns
    Thread* c = cur();
    Thread* best = nullptr;
    for (auto& [id, t] : threads_) {
        if (t.state != TS::Ready) continue;
        if (!best || t.prio < best->prio || (t.prio == best->prio && t.readySeq < best->readySeq)) best = &t;
    }
    // Keep running the current thread if nothing better is ready.
    if (c && c->state == TS::Ready && (!best || best == c || best->prio >= c->prio)) return;
    if (c && (c->state == TS::Ready || c->state == TS::Waiting || c->state == TS::Suspended)) {
        c->ctx = cpu.save();
        c->intr = intrEnabled_;                                // (a thread may go to sleep with interrupts off: the others have theirs on)
        if (c->state == TS::Ready) c->readySeq = ++readySeq_;  // preempted: back of its queue
    }
    if (!best) { current_ = -1; intrEnabled_ = true; cpu.stop(); return; }      // idle: nothing may run
    current_ = best->id;
    intrEnabled_ = best->intr;
    cpu.restore(best->ctx);
}

// ---------------------------------------------------------------- run loop

void IopKernel::notePoll() {
    static const bool off = std::getenv("PS2_IOP_POLL") && *std::getenv("PS2_IOP_POLL") == '0';     // for comparisons
    if (off) return;
    const bool again = current_ == pollThread_ && !inInterrupt_ && cycles_ - pollLast_ < 3000;
    pollStreak_ = again ? pollStreak_ + 1 : 0;
    pollThread_ = inInterrupt_ ? -1 : current_;
    pollLast_ = cycles_;
    if (pollStreak_ < 8) return;
    // Nothing else may be waiting for the CPU, or skipping would hold it up.
    for (const auto& [id, t] : threads_) if (id != current_ && t.state == TS::Ready) return;
    pollSkipTo_ = cycles_ + 4000;                              // about 0.1 ms
    pollLast_ = pollSkipTo_;
    cpu.stop();
}

void IopKernel::run(uint64_t cycles) {
    const uint64_t end = cycles_ + cycles;
    while (cycles_ < end) {
        timerEvents();
        counterEvents();
        hardwareEvents();
        while (cycles_ - spuCycles_ >= 768) { spu.tick(); spuCycles_ += 768; }   // 36.864 MHz / 48 kHz
        sdEvents();
        // wake delayed threads
        if (intrEnabled_) for (auto& [id, t] : threads_)          // (by the system timer's interrupt)
            if (t.state == TS::Waiting && t.wait == Wait::Delay && cycles_ >= t.wakeAt) makeReady(t, 0);
        cdEvent();
        while (!deferredCalls_.empty() && !inInterrupt_ && intrEnabled_) {
            const Deferred d = std::move(deferredCalls_.front()); deferredCalls_.pop_front();
            for (size_t i = 0; i < d.packet.size() && i < 32; ++i) cpu.write32(cmdPacketBuf_ + static_cast<uint32_t>(i) * 4, d.packet[i]);
            callInInterrupt(d.func, d.command ? cmdPacketBuf_ : d.a0, d.a1, d.a2, d.gp);
        }
        if (!inInterrupt_ && intrEnabled_ && (!alarms_.empty() || wantsVblank())) timedCalls();
        dispatchInterrupts();
        if (needResched_) schedule();
        const bool polling = current_ == pollThread_ && cycles_ < pollSkipTo_;
        if ((current_ < 0 || polling) && !inInterrupt_) {
            // Idle: jump to the next timed event.
            uint64_t next = polling ? std::min(end, pollSkipTo_) : end;
            for (const auto& [id, t] : threads_)
                if (t.state == TS::Waiting && t.wait == Wait::Delay) next = std::min(next, t.wakeAt);
            for (const HwTimer& t : timers_) if (t.used && t.running) next = std::min(next, t.next);
            for (const RootCounter& c : counters_) next = std::min(next, c.due);
            for (uint64_t d : dmaDoneAt_) if (d) next = std::min(next, d);
            if (cdReason_) next = std::min(next, cdBusyUntil_);
            next = std::min(next, spuCycles_ + 768);
            if (intrEnabled_ && (!alarms_.empty() || wantsVblank())) next = std::min(next, nextTimedCall());
            cycles_ = std::max(cycles_ + 1, std::min(next, end));
            continue;
        }
        uint64_t slice = std::min<uint64_t>(end - cycles_, 2000);
        for (const HwTimer& t : timers_) if (t.used && t.running && t.next > cycles_) slice = std::min(slice, t.next - cycles_);
        for (const RootCounter& c : counters_) if (c.due > cycles_) slice = std::min(slice, c.due - cycles_);
        if (cdReason_ && cdBusyUntil_ > cycles_) slice = std::min(slice, cdBusyUntil_ - cycles_);
        if (!slice) slice = 1;
        const uint64_t n = cpu.run(slice);
        cycles_ += n ? n : 1;
        if (needResched_) schedule();
    }
}

void IopKernel::raiseIrq(int irq) {
    if (irq >= 0 && irq < 64) pendingIrqs_ |= 1ull << irq;
}

void IopKernel::dispatchInterrupts() {
    if (inInterrupt_ || !intrEnabled_ || !pendingIrqs_) return;
    for (int irq = 0; irq < 64; ++irq) {
        if (!(pendingIrqs_ & (1ull << irq))) continue;
        pendingIrqs_ &= ~(1ull << irq);
        auto it = handlers_.find(irq);
        if (it == handlers_.end() || !(irqEnabled_ & (1ull << irq)) || !it->second.func) continue;
        const Handler h = it->second;
        ++intrCalls_;
        callInInterrupt(h.func, h.arg, 0, 0, h.gp);
        return;                                                 // one at a time
    }
}

// Runs IOP code `func(a0, a1, a2)` as an interrupt handler on the interrupt stack;
// the interrupted thread resumes when it returns.
void IopKernel::callInInterrupt(uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t gp,
                                IntrAfter after) {
    intrStack_.push_back({cpu.save(), current_});
    inInterrupt_ = true;
    intrAfter_ = after;
    IopCpu::Context c{};
    c.gpr[4] = a0; c.gpr[5] = a1; c.gpr[6] = a2;
    c.gpr[28] = gp;
    c.gpr[29] = intrStackTop_ - 32;
    c.gpr[31] = stubAddr(kIntrReturn);
    c.pc = func; c.nextPc = func + 4;
    cpu.restore(c);
    if (current_ < 0) current_ = -2;                            // running a handler while idle
}

void IopKernel::callOnThread(uint32_t func, const uint32_t (&args)[4], uint32_t gp, After after, std::vector<uint32_t> note) {
    const IopCpu::Context back = cpu.save();
    nested_[nestedKey()].push_back({back, std::move(after), std::move(note)});
    IopCpu::Context c = back;
    for (int i = 0; i < 4; ++i) c.gpr[4 + i] = args[i];
    c.gpr[28] = gp;
    c.gpr[29] = back.gpr[29] - 32;                              // room for its register arguments
    c.gpr[31] = stubAddr(kCallReturn);
    c.pc = func; c.nextPc = func + 4;
    cpu.restore(c);
}

// ---------------------------------------------------------------- timers

void IopKernel::timerEvents() {
    for (HwTimer& t : timers_) {
        if (!t.used || !t.running || cycles_ < t.next || !t.handler) continue;
        if (inInterrupt_ || !intrEnabled_) return;
        ++timerFires_;
        callInInterrupt(t.handler, t.arg, 0, 0, t.gp, {IntrAfter::Timer, static_cast<uint32_t>(&t - timers_)});
        return;
    }
}

// What a handler's result is for.
void IopKernel::afterInterrupt(const IntrAfter& a, uint32_t result) {
    if (a.kind == IntrAfter::Timer) {                           // the next compare value; 0 stops the timer
        HwTimer& t = timers_[a.timer % 6];
        if (result) { t.compare = result; t.next = cycles_ + static_cast<uint64_t>(result) * std::max<uint32_t>(1, t.prescale); }
        else t.running = false;
    } else if (a.kind == IntrAfter::AlarmAgain) {               // how long to wait until the next time, or 0
        if (result) alarms_.push_back({a.func, a.arg, a.gp, cycles_ + std::max<uint32_t>(result, 100)});
    }
}

// Hardware counters 0-5 (0-2: 16 bits at 0x1F801100, 3-5: 32 bits at 0x1F801480).
double IopKernel::counterRate(int i) const {
    const uint32_t m = counters_[i].mode;
    switch (i) {
    case 0: return m & 0x100 ? 13500000.0 / 36864000.0 : 1.0;   // the pixel clock
    case 1: case 3: return m & 0x100 ? 15734.0 / 36864000.0 : 1.0;   // lines of the picture
    case 2: return m & 0x200 ? 1.0 / 8 : 1.0;
    default: { static const double d[4] = {1.0, 1.0 / 8, 1.0 / 16, 1.0 / 256}; return d[(m >> 13) & 3]; }
    }
}

uint32_t IopKernel::counterValue(int i) const {
    const RootCounter& c = counters_[i];
    if (!c.on) return 0;
    const uint64_t v = c.start + static_cast<uint64_t>(static_cast<double>(cycles_ - c.since) * counterRate(i));
    return i < 3 ? static_cast<uint32_t>(v & 0xFFFF) : static_cast<uint32_t>(v);
}

// When it next reaches its target or runs over (only if somebody could notice).
void IopKernel::counterSchedule(int i) {
    RootCounter& c = counters_[i];
    c.due = ~0ull;
    if (!c.on || !(c.mode & 0x38)) return;
    const uint64_t full = i < 3 ? 0x10000ull : 0x100000000ull, v = counterValue(i);
    const uint64_t target = c.target ? c.target : full;
    uint64_t to = full;
    if ((c.mode & 0x18) && v < target) to = std::min(full, target);
    c.due = cycles_ + std::max<uint64_t>(1, static_cast<uint64_t>(static_cast<double>(to - v) / counterRate(i) + 0.999));
}

void IopKernel::counterWrite(int i, int reg, uint32_t v) {
    RootCounter& c = counters_[i];
    if (i < 3) v &= 0xFFFF;
    if (reg == 0) { c.start = v; c.since = cycles_; }
    else if (reg == 1) { c.mode = (v & 0x63FF) | 0x400; c.start = 0; c.since = cycles_; c.on = true; }   // starts from 0
    else if (reg == 2) { c.start = counterValue(i); c.since = cycles_; c.target = v; }
    counterSchedule(i);
    cpu.stop();                                                 // the run loop plans around it
}

uint32_t IopKernel::counterRead(int i, int reg) {
    RootCounter& c = counters_[i];
    if (reg == 0) { notePoll(); return counterValue(i); }
    if (reg == 2) return c.target;
    const uint32_t m = c.mode;
    c.mode &= ~0x1800u;                                         // reading clears "reached" and "ran over"
    return m;
}

void IopKernel::counterEvents() {
    static constexpr int irq[6] = {4, 5, 6, 14, 15, 16};
    for (int i = 0; i < 6; ++i) {
        RootCounter& c = counters_[i];
        if (cycles_ < c.due) continue;
        const uint64_t full = i < 3 ? 0x10000ull : 0x100000000ull, target = c.target ? c.target : full;
        const uint64_t v = c.start + static_cast<uint64_t>(static_cast<double>(cycles_ - c.since) * counterRate(i) + 1e-6);
        const bool hit = v >= target && v < target + full / 2 && !(c.start >= target), over = v >= full;
        bool ask = false;
        if (hit) { c.mode |= 0x800; ask |= (c.mode & 0x10) != 0; }
        if (over) { c.mode |= 0x1000; ask |= (c.mode & 0x20) != 0; }
        if (hit && (c.mode & 8)) c.start = static_cast<uint32_t>(v - target < target ? v - target : 0);   // back to 0 at the target
        else c.start = static_cast<uint32_t>(over ? v - full : v);
        c.since = cycles_;
        if (ask) {
            raiseIrq(irq[i]);
            if (!(c.mode & 0x40)) c.mode &= ~0x30u;             // once only
        }
        counterSchedule(i);
    }
}

// ---------------------------------------------------------------- modules

int IopKernel::hostLibIndex(const std::string& name) const {
    for (int i = 0; i < kNumHostLibs; ++i) if (name == kHostLibs[i]) return i;
    return -1;
}

// Every import table in a module's text: { 0x41E00000, 0, version, name[8], stubs..., 0 }
// with each stub "jr ra; addiu zero, zero, index".
void IopKernel::linkImports(uint32_t text, uint32_t size, const std::string& module) {
    for (uint32_t a = text; a + 20 <= text + size; a += 4) {
        if (cpu.read32(a) != 0x41E00000u || cpu.read32(a + 4) != 0) continue;
        char nameBuf[9] = {};
        for (int i = 0; i < 8; ++i) nameBuf[i] = static_cast<char>(cpu.read8(a + 12 + i));
        const std::string lib(nameBuf);
        const int host = hostLibIndex(lib);
        const Library* modLib = nullptr;
        for (const Library& l : libs_) if (!l.host && l.name == lib) modLib = &l;
        for (uint32_t s = a + 20;; s += 8) {
            const uint32_t w0 = cpu.read32(s), w1 = cpu.read32(s + 4);
            if (w0 != 0x03E00008u || (w1 & 0xFFFF0000u) != 0x24000000u) break;
            uint32_t idx = w1 & 0xFFFF;
            // sio2man 1.x: two functions fewer in the middle, and the port is given back by itself.
            if (host >= 0 && !modLib && lib == "sio2man" && (cpu.read32(a + 8) & 0xFFFF) < 0x200)
                idx = idx >= 49 ? idx + 2 : idx == 23 || idx == 24 ? idx + 0x40 : idx;
            // A library a loaded module exports wins over the host version (a game's own
            // LIBSD.IRX instead of ours); host-only kernel libraries are never exported.
            if (modLib && idx < modLib->funcs.size() && modLib->funcs[idx]) {
                cpu.write32(s, 0x08000000u | ((modLib->funcs[idx] >> 2) & 0x03FFFFFF));   // j func
                cpu.write32(s + 4, 0);
            } else if (host >= 0) {
                cpu.write32(s + 4, kSyscallOp | ((static_cast<uint32_t>(host + 1) << 8 | idx) << 6));
                if (lib == "libsd" && log && !hostLibsdUsed_) { hostLibsdUsed_ = true; log("[iop] " + module + " uses the built-in libsd\n"); }
            } else {
                // Nobody provides it (a driver we emulate at a high level, or a library
                // not written yet): make it a host call that returns 0 and is reported once.
                auto m = std::find(missingLibs_.begin(), missingLibs_.end(), lib);
                if (m == missingLibs_.end()) { missingLibs_.push_back(lib); m = missingLibs_.end() - 1; }
                const uint32_t libCode = 0x400u + static_cast<uint32_t>(m - missingLibs_.begin());
                cpu.write32(s + 4, kSyscallOp | ((libCode << 8 | (idx & 0xFF)) << 6));
                if (log) {
                    char buf[160];
                    std::snprintf(buf, sizeof buf, "[iop] %s imports %s #%u, which nothing provides (returns 0)\n", module.c_str(), lib.c_str(), idx);
                    log(buf);
                }
            }
        }
    }
}

// RegisterLibraryEntries: { 0x41C00000, 0, version, name[8], funcs..., 0 }
void IopKernel::registerExports(uint32_t table) {
    char nameBuf[9] = {};
    for (int i = 0; i < 8; ++i) nameBuf[i] = static_cast<char>(cpu.read8(table + 12 + i));
    Library lib{nameBuf, {}, false};
    for (uint32_t a = table + 20; lib.funcs.size() < 512; a += 4) {
        const uint32_t f = cpu.read32(a);
        if (!f) break;
        lib.funcs.push_back(f);
    }
    for (Library& l : libs_) if (!l.host && l.name == lib.name) { l = lib; return; }
    libs_.push_back(lib);
    if (log) log("[iop] library " + lib.name + " registered (" + std::to_string(lib.funcs.size()) + " functions)\n");
}

bool IopKernel::loadModule(const std::string& name, const std::vector<uint8_t>& img, const std::string& args,
                           std::function<void(int32_t, int32_t)> done) {
    auto rd32 = [&](size_t o) { uint32_t v = 0; if (o + 4 <= img.size()) std::memcpy(&v, &img[o], 4); return v; };
    auto rd16 = [&](size_t o) { uint16_t v = 0; if (o + 2 <= img.size()) std::memcpy(&v, &img[o], 2); return v; };
    if (img.size() < 52 || rd32(0) != 0x464C457Fu || rd16(16) != 0xFF80) {
        if (log) log("[iop] " + name + " isn't an IRX module\n");
        return false;
    }
    const uint32_t phoff = rd32(28), shoff = rd32(32);
    const uint16_t shentsize = rd16(46), shnum = rd16(48);
    // program header 0: .iopmod info; program header 1: the loadable image
    const uint32_t modinfoOff = rd32(phoff + 4);
    const uint32_t entryRel = rd32(modinfoOff + 4), gpRel = rd32(modinfoOff + 8);
    const uint32_t textSize = rd32(modinfoOff + 12), dataSize = rd32(modinfoOff + 16), bssSize = rd32(modinfoOff + 20);
    std::string internal;
    for (uint32_t i = 0; i < 64 && modinfoOff + 26 + i < img.size() && img[modinfoOff + 26 + i]; ++i)
        internal += static_cast<char>(img[modinfoOff + 26 + i]);
    std::string lower = internal;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (hostProvides && hostProvides(lower, rd16(modinfoOff + 24))) {                  // a driver for hardware we stand in for
        const int id = forcedModuleId_ ? std::exchange(forcedModuleId_, 0) : nextModuleId_++;
        modules_.push_back({id, name, internal, 0, 0, 0, 0, 0});
        if (log) log("[iop] " + name + " (" + internal + ") is built in\n");
        if (done) done(id, 0);
        return true;
    }
    const uint32_t loadOff = rd32(phoff + 32 + 4), fileSz = rd32(phoff + 32 + 16), memSz = rd32(phoff + 32 + 20);
    const uint32_t total = std::max(memSz, textSize + dataSize + bssSize);
    const uint32_t base = alloc(total + 16);
    if (!base) { if (log) log("[iop] out of IOP memory loading " + name + "\n"); return false; }
    uint8_t* dst = cpu.hostPointer(base, total);
    std::memset(dst, 0, total);
    std::memcpy(dst, &img[loadOff], std::min<size_t>(fileSz, img.size() - loadOff));

    // relocations (as loadcore does)
    for (uint32_t s = 0; s < shnum; ++s) {
        const uint32_t sh = shoff + s * shentsize;
        if (rd32(sh + 4) != 9) continue;                        // SHT_REL
        const uint32_t off = rd32(sh + 16), size = rd32(sh + 20), ent = rd32(sh + 36) ? rd32(sh + 36) : 8;
        const uint32_t n = size / ent;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t roff = rd32(off + i * ent), type = rd32(off + i * ent + 4) & 0xFF;
            const uint32_t at = base + roff;
            uint32_t w = cpu.read32(at);
            switch (type) {
            case 1: { const uint32_t v = base + static_cast<uint32_t>(static_cast<int16_t>(w)); w = (w & 0xFFFF0000u) | (v & 0xFFFF); break; }
            case 2: w += base; break;
            case 4: { const uint32_t v = base + ((roff & 0xF0000000u) | ((w & 0x3FFFFFF) << 2)); w = (w & 0xFC000000u) | ((v << 4) >> 6); break; }
            case 5: {
                const uint32_t lo = cpu.read32(base + rd32(off + (i + 1) * ent));
                const uint32_t v = base + static_cast<uint32_t>(static_cast<int16_t>(lo)) + (w << 16);
                w = (w & 0xFFFF0000u) | ((((v >> 15) + 1) >> 1) & 0xFFFF);
                break; }
            case 6: { const uint32_t v = (base + w) & 0xFFFF; w = (w & 0xFFFF0000u) | v; break; }
            case 250: {                                         // R_MIPSSCE_MHI16: a chain of HI16s
                const uint32_t v = ((((base + rd32(off + (i + 1) * ent)) >> 15) + 1) >> 1) & 0xFFFF;
                uint32_t p = at;
                for (int guard = 0; guard < 4096; ++guard) {
                    uint32_t x = cpu.read32(p);
                    const int32_t step = static_cast<int32_t>(static_cast<int16_t>(x & 0xFFFF)) << 2;
                    cpu.write32(p, (x & 0xFFFF0000u) | v);
                    if (!step) break;
                    p += static_cast<uint32_t>(step);
                }
                ++i;
                continue; }
            default: continue;
            }
            cpu.write32(at, w);
        }
    }
    const int id = forcedModuleId_ ? std::exchange(forcedModuleId_, 0) : nextModuleId_++;
    linkImports(base, textSize, name);
    if (log) {
        char buf[200];
        std::snprintf(buf, sizeof buf, "[iop] loaded %s (%s) at 0x%05X (%u bytes), starting it\n", name.c_str(),
                      internal.c_str(), base, total);
        log(buf);
    }

    // argv: what it was asked for by, then args split on NULs. The name's length counts: they all lie one behind the
    // other, and a module that finds numbers among them (Ratchet & Clank's) needs them where the console has them.
    std::vector<std::string> argv{argv0.empty() ? name : std::exchange(argv0, std::string())};
    for (size_t p = 0; p < args.size();) {
        size_t e = args.find('\0', p);
        if (e == std::string::npos) e = args.size();
        argv.push_back(args.substr(p, e - p));               // (an empty one too: some modules get binary data, whole and in one piece)
        p = e + 1;
    }
    uint32_t strBytes = 0;
    for (const auto& a : argv) strBytes += static_cast<uint32_t>(a.size()) + 1;
    const uint32_t recordAt = (strBytes + 4 * static_cast<uint32_t>(argv.size() + 1) + 3) & ~3u;
    const uint32_t argBlock = alloc(recordAt + 48 + static_cast<uint32_t>(internal.size()) + 1);
    uint32_t sp = argBlock + 4 * static_cast<uint32_t>(argv.size() + 1);
    for (size_t i = 0; i < argv.size(); ++i) {
        cpu.write32(argBlock + static_cast<uint32_t>(i) * 4, sp);
        for (char c : argv[i]) cpu.write8(sp++, static_cast<uint8_t>(c));
        cpu.write8(sp++, 0);
    }
    // The module's record, which its start function gets as the fourth argument: { next, name, version | flags << 16,
    // id | flags << 16, entry, gp, text start, text size, data size, bss size }.
    const uint32_t record = argBlock + recordAt;
    {
        const uint32_t w[12] = {0, record + 48, static_cast<uint32_t>(rd16(modinfoOff + 24)) | 2u << 16, static_cast<uint32_t>(id), base + entryRel, base + gpRel, base,
                                textSize, dataSize, bssSize, 0, 0};
        for (uint32_t i = 0; i < 12; ++i) cpu.write32(record + i * 4, w[i]);
        for (uint32_t i = 0; i <= internal.size(); ++i) cpu.write8(record + 48 + i, i < internal.size() ? static_cast<uint8_t>(internal[i]) : 0);
    }
    modules_.push_back({id, name, internal, base, total, base + entryRel, base + gpRel, argBlock,
                        rd16(modinfoOff + 24), textSize, dataSize, bssSize, record});
    runModuleThread(name + " start", base + entryRel, base + gpRel, static_cast<uint32_t>(argv.size()), argBlock, record, id,
                    std::move(done));
    return true;
}

// Runs a module's entry point on a thread of its own at high priority; kModuleReturn
// reports the result.
// The console's kernel makes every new stack all ones. Code that reads a variable before it has written it gets that
// (Ratchet & Clank: Up Your Arsenal does, and with 0 instead it had no memory for its menus).
void IopKernel::fillStack(uint32_t at, uint32_t size) {
    if (uint8_t* p = at ? cpu.hostPointer(at, size) : nullptr) std::memset(p, 0xFF, size);
}

void IopKernel::runModuleThread(const std::string& label, uint32_t entry, uint32_t gp, uint32_t argc, uint32_t argv, uint32_t record,
                                int moduleId, std::function<void(int32_t, int32_t)> done) {
    Thread t;
    t.id = nextId_++;
    t.name = label;
    t.entry = entry;
    t.gp = gp;
    t.stackSize = 0x4000;
    t.stack = alloc(t.stackSize, 1);
    fillStack(t.stack, t.stackSize);
    t.initPrio = 8;
    threads_[t.id] = t;
    Thread& th = threads_[t.id];
    startThread(th, argc);
    th.ctx.gpr[5] = argv;
    th.ctx.gpr[7] = record;
    th.ctx.gpr[31] = stubAddr(kModuleReturn);
    th.option = static_cast<uint32_t>(moduleId);
    pendingModuleDone_[th.id] = std::move(done);
}

bool IopKernel::loadModuleAt(uint32_t addr, const std::string& args, std::function<void(int32_t, int32_t)> done) {
    addr &= 0x1FFFFF;
    const uint8_t* p = cpu.hostPointer(addr, 52);
    if (!p) return false;
    // Size the image from its ELF headers (section headers come last in IRX files).
    uint32_t shoff, shentsize = 0, shnum = 0;
    std::memcpy(&shoff, p + 32, 4);
    std::memcpy(&shentsize, p + 46, 2); shentsize &= 0xFFFF;
    std::memcpy(&shnum, p + 48, 2); shnum &= 0xFFFF;
    uint32_t size = shoff + shentsize * shnum;
    for (uint32_t i = 0; i < shnum; ++i) {
        const uint8_t* sh = cpu.hostPointer(addr + shoff + i * shentsize, 40);
        if (!sh) break;
        uint32_t off, sz, type;
        std::memcpy(&type, sh + 4, 4); std::memcpy(&off, sh + 16, 4); std::memcpy(&sz, sh + 20, 4);
        if (type != 8) size = std::max(size, off + sz);                 // not NOBITS
    }
    size = std::min<uint32_t>(size, 0x200000 - addr);
    const uint8_t* img = cpu.hostPointer(addr, size);
    if (!img) return false;
    std::vector<uint8_t> copy(img, img + size);
    char name[32];
    std::snprintf(name, sizeof name, "module@%05X", addr);
    argv0 = "LBbyEE";                                       // the loader's word for "from memory, by the EE"
    return loadModule(name, copy, args, std::move(done));
}

bool IopKernel::stopModule(int id, std::function<void(int32_t)> done) {
    for (const Module& m : modules_) {
        if (m.id != id) continue;
        if (!m.size) { if (done) done(1); return true; }          // built in: "stopped"
        runModuleThread(m.name + " stop", m.entry, m.gp, static_cast<uint32_t>(-1), m.argBlock, m.record, id,
                        [done](int32_t, int32_t r) { if (done) done(r); });
        return true;
    }
    return false;
}

bool IopKernel::unloadModule(int id) {
    for (size_t i = 0; i < modules_.size(); ++i) {
        const Module m = modules_[i];
        if (m.id != id) continue;
        if (!m.size) { modules_.erase(modules_.begin() + static_cast<long>(i)); return true; }
        auto inside = [&](uint32_t a) { a &= 0x1FFFFF; return a >= m.text && a < m.text + m.size; };
        servers_.erase(std::remove_if(servers_.begin(), servers_.end(), [&](const Server& s) { return inside(s.sd) || inside(s.func); }), servers_.end());
        libs_.erase(std::remove_if(libs_.begin(), libs_.end(), [&](const Library& l) { return !l.host && !l.funcs.empty() && inside(l.funcs[0]); }), libs_.end());
        for (auto& [tid, t] : threads_) if (inside(t.entry) && t.state != TS::Dead && tid != current_) { t.state = TS::Dead; freeMem(t.stack); }
        for (auto it = handlers_.begin(); it != handlers_.end();) it = inside(it->second.func) ? handlers_.erase(it) : std::next(it);
        for (HwTimer& t : timers_) if (t.used && inside(t.handler)) t = HwTimer{};
        freeMem(m.text);
        freeMem(m.argBlock);
        if (log) log("[iop] unloaded " + m.name + "\n");
        modules_.erase(modules_.begin() + static_cast<long>(i));
        return true;
    }
    return false;
}

// The names and versions as the 3.x kernels have them.
const IopKernel::Resident IopKernel::kResidents[kNumResidents] = {
    {"System_Memory_Manager", 0x318}, {"Module_Manager", 0x310}, {"Exception_Manager", 0x310}, {"Interrupt_Manager", 0x310},
    {"ssbus_service", 0x310}, {"dmacman", 0x310}, {"Timer_Manager", 0x310}, {"System_C_lib", 0x310}, {"Heap_lib", 0x310},
    {"Multi_Thread_Manager", 0x318}, {"Vblank_service", 0x310}, {"IO/File_Manager", 0x310}, {"Moldule_File_loader", 0x314},
    {"ROM_file_driver", 0x310}, {"Stdio", 0x308}, {"IOP_SIF_manager", 0x310}, {"IOP_SIF_rpc_interface", 0x318},
    {"LoadModuleByEE", 0x310}, {"cdvd_driver", 0x30C}, {"cdvd_ee_driver", 0x310}, {"FILEIO_service", 0x310},
    {"secrman_for_cex", 0x310}, {"SyncEE", 0x308},
};

int IopKernel::findModule(const std::string& name) const {
    for (const Module& m : modules_) if (m.internalName == name || m.name == name) return m.id;
    for (int i = 0; i < kNumResidents; ++i) if (name == kResidents[i].name) return kFirstResident + i;
    return -1;
}

// ---------------------------------------------------------------- syscalls

uint32_t IopKernel::arg(int i) {
    if (i < 4) return cpu.gpr[4 + i];
    return cpu.read32(cpu.gpr[29] + 16 + static_cast<uint32_t>(i - 4) * 4);
}

std::string IopKernel::readString(uint32_t addr, size_t max) {
    std::string s;
    for (size_t i = 0; i < max; ++i) {
        const char c = static_cast<char>(cpu.read8(addr + static_cast<uint32_t>(i)));
        if (!c) break;
        s += c;
    }
    return s;
}

bool IopKernel::syscall(uint32_t code) {
    switch (code) {
    case kThreadExit: {
        if (Thread* t = cur()) { t->state = TS::Dormant; needResched_ = true; }
        schedule();
        return true; }
    case kIntrReturn: {
        const uint32_t r = cpu.gpr[2];
        if (intrStack_.empty()) {
            if (log) {
                char buf[160];
                std::snprintf(buf, sizeof buf, "[iop] BUG: interrupt return outside a handler (thread %d, sp=%08X)\n", current_, cpu.gpr[29]);
                log(buf);
            }
            if (Thread* t = cur()) t->state = TS::Dormant;
            needResched_ = true;
            schedule();
            return true;
        }
        const Interrupted back = intrStack_.back();
        intrStack_.pop_back();
        inInterrupt_ = !intrStack_.empty();
        intrEnabled_ = true;                                    // as before it (or it couldn't have come)
        cpu.restore(back.ctx);
        current_ = back.thread;
        if (current_ == -2) current_ = -1;
        afterInterrupt(std::exchange(intrAfter_, IntrAfter{}), r);
        if (current_ == -1) { needResched_ = true; cpu.stop(); }
        return true; }
    case kCallReturn: {
        const uint32_t r = cpu.gpr[2];
        auto it = nested_.find(nestedKey());
        if (it == nested_.end() || it->second.empty()) return true;
        NestedCall n = std::move(it->second.back());
        it->second.pop_back();
        if (it->second.empty()) nested_.erase(it);
        cpu.restore(n.back);
        if (n.after) n.after(r); else ret(r);
        if (needResched_) schedule();
        return true; }
    case kModuleReturn: {
        Thread* t = cur();
        if (!t) return true;
        const int32_t result = static_cast<int32_t>(cpu.gpr[2]);
        const int id = static_cast<int>(t->option);
        auto it = pendingModuleDone_.find(t->id);
        if (it != pendingModuleDone_.end()) {
            auto done = std::move(it->second);
            pendingModuleDone_.erase(it);
            if (log) {
                char buf[120];
                std::snprintf(buf, sizeof buf, "[iop] module start returned %d (%s)\n", result,
                              (result & 3) == 1 ? "unloads itself" : "stays resident");
                log(buf);
            }
            if (done) done(id, result);
        }
        t->state = TS::Dead;
        freeMem(t->stack);
        needResched_ = true;
        schedule();
        return true; }
    case kRpcReturn: {
        Thread* t = cur();
        if (!t) return true;
        auto it = serving_.find(t->id);
        if (it == serving_.end()) return true;
        Serving sv = std::move(it->second);
        serving_.erase(it);
        const uint32_t rdata = cpu.gpr[2];
        std::vector<uint8_t> out(sv.req.recvSize);
        if (rdata) for (uint32_t i = 0; i < sv.req.recvSize; ++i) out[i] = cpu.read8(rdata + i);
        cpu.restore(sv.loop);                                   // back inside sceSifRpcLoop
        if (sv.req.reply) sv.req.reply(out);
        const Server* server = serverByAddr(sv.req.sd);
        const uint32_t q = server ? server->queue : 0;
        if (q && !rpcQueues_[q].empty()) serveRpc(q, *t, sv.loop, true);
        else block(Wait::Rpc, static_cast<int>(q));
        if (needResched_) schedule();
        return true; }
    default:
        break;
    }
    const int lib = static_cast<int>((code >> 8) & 0xFFF) - 1;
    const int fn = static_cast<int>(code & 0xFF);
    if (lib >= 0x3FF && lib - 0x3FF < static_cast<int>(missingLibs_.size())) {   // stubbed import
        // The card is who it says it is (SecrAuthCard; asked by drivers for memory cards, see rawcard.h).
        if (fn == 6 && missingLibs_[static_cast<size_t>(lib - 0x3FF)] == "secrman") { ret(1); return true; }
        const uint64_t key = (1ull << 40) | static_cast<uint64_t>(lib) << 8 | static_cast<uint64_t>(fn);
        if (std::find(reportedCalls_.begin(), reportedCalls_.end(), key) == reportedCalls_.end()) {
            reportedCalls_.push_back(key);
            if (log) {
                char buf[140];
                std::snprintf(buf, sizeof buf, "[iop] called %s #%d, which nothing provides (returned 0)\n",
                              missingLibs_[static_cast<size_t>(lib - 0x3FF)].c_str(), fn);
                log(buf);
            }
        }
        ret(0);
        return true;
    }
    if (lib < 0 || lib >= kNumHostLibs) return false;
    callHost(lib, fn);
    if (needResched_) schedule();
    return true;
}

void IopKernel::callHost(int lib, int fn) {
    const size_t before = unknownCalls_.size();
    callHostLib(lib, fn);
    if (unknownCalls_.size() != before) {
        unknownCalls_.resize(before);
        const uint64_t key = static_cast<uint64_t>(lib) << 8 | static_cast<uint64_t>(fn);
        if (std::find(reportedCalls_.begin(), reportedCalls_.end(), key) == reportedCalls_.end()) {
            reportedCalls_.push_back(key);
            if (log) {
                char buf[120];
                std::snprintf(buf, sizeof buf, "[iop] %s function #%d isn't recreated yet (called from 0x%05X)\n",
                              kHostLibs[lib], fn, cpu.gpr[31] & 0x1FFFFF);
                log(buf);
            }
        }
    }
}

void IopKernel::callHostLib(int lib, int fn) {
    switch (lib) {
    case 0: libLoadcore(fn); break;
    case 1: libSysmem(fn); break;
    case 2: libThbase(fn); break;
    case 3: libThsemap(fn); break;
    case 4: libThevent(fn); break;
    case 5: libIntrman(fn); break;
    case 6: libSysclib(fn); break;
    case 7: libStdio(fn); break;
    case 8: libSifman(fn); break;
    case 9: libSifcmd(fn); break;
    case 10: libCdvdman(fn); break;
    case 11: libIoman(fn); break;
    case 12: libTimrman(fn); break;
    case 13: libVblank(fn); break;
    case 14: libThmsgbx(fn); break;
    case 15: libModload(fn); break;
    case 16: libDmacman(fn); break;
    case 17: libLibsd(fn); break;
    case 18: libHeaplib(fn); break;
    case 19: libPool(fn, true); break;
    case 20: libPool(fn, false); break;
    case 21: libSio2man(fn); break;
    default: ret(0); break;
    }
}

// ---------------------------------------------------------------- diagnostics

std::string IopKernel::describe() const {
    std::string out = "iop threads:";
    char buf[160];
    for (const auto& [id, t] : threads_) {
        if (t.state == TS::Dead) continue;
        const char* st = t.state == TS::Ready ? "ready" : t.state == TS::Waiting ? "wait" : t.state == TS::Dormant ? "dormant" : "susp";
        const char* w = "";
        switch (t.wait) {
        case Wait::Sema: w = "-sema"; break; case Wait::Sleep: w = "-sleep"; break; case Wait::Delay: w = "-delay"; break;
        case Wait::Event: w = "-event"; break; case Wait::EeRpc: w = "-eerpc"; break; case Wait::Rpc: w = "-rpc"; break; case Wait::Mbx: w = "-mbx"; break; default: break;
        }
        std::snprintf(buf, sizeof buf, " [%d%s %s%s p%d pc=%05X]", id, id == current_ ? "*" : "", st, w, t.prio, t.ctx.pc & 0x1FFFFF);
        out += buf;
    }
    std::snprintf(buf, sizeof buf, " cycles=%llu instr=%llu timer_ticks=%llu intr=%llu cd_reads=%llu file_reads=%llu"
                  " | spu: keyons=%llu dma_bytes=%llu irqs=%llu voices_on=%d",
                  static_cast<unsigned long long>(cycles_), static_cast<unsigned long long>(cpu.instructions),
                  static_cast<unsigned long long>(timerFires_), static_cast<unsigned long long>(intrCalls_),
                  static_cast<unsigned long long>(cdReads_), static_cast<unsigned long long>(fileReads_),
                  static_cast<unsigned long long>(spu.keyOns), static_cast<unsigned long long>(spu.dmaBytes),
                  static_cast<unsigned long long>(spu.irqsRaised), spu.activeVoices());
    out += buf;
    out += spu.describe();
    std::snprintf(buf, sizeof buf, " | intr %s:", intrEnabled_ ? "on" : "OFF");
    out += buf;
    for (const auto& [irq, h] : handlers_) {
        std::snprintf(buf, sizeof buf, " %d%s", irq, (irqEnabled_ & (1ull << irq)) ? "" : "(off)");
        out += buf;
    }
    for (const HwTimer& t : timers_)
        if (t.used) {
            std::snprintf(buf, sizeof buf, " [timer src%u pre%u cmp%u %s]", t.source, t.prescale, t.compare, t.running ? "on" : "off");
            out += buf;
        }
    return out;
}

} // namespace ps2
