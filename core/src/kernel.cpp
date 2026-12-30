// High-level emulation of the PS2's EE kernel (the system software in the BIOS).
//
// Instead of running Sony's BIOS code, the syscalls games make are answered in
// C++. Interrupt handlers and custom syscalls that the game registers are real
// game code; the "kernel" calls into them through a trampoline and restores the
// CPU state when they return.
//
// Syscall numbers and behaviour follow the ps2tek documentation of the EE kernel.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ps2core/system.h"

namespace ps2 {

namespace {
uint64_t sext(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }
constexpr uint32_t kTrampolineInsn = 0x03FFFFCCu;   // SYSCALL with an all-ones code field
constexpr uint32_t kEqufBit = 1u << 10, kOvffBit = 1u << 11; // timer MODE status flags
}

void System::reportOnce(int32_t key, const std::string& message) {
    if (std::find(reportedSyscalls_.begin(), reportedSyscalls_.end(), key) != reportedSyscalls_.end()) return;
    reportedSyscalls_.push_back(key);
    emit(message);
}

void System::resetKernel(bool keepIop) {
    poll_ = {};
    semas_.clear();
    for (auto& v : intcHandlers_) v.clear();
    for (auto& v : dmacHandlers_) v.clear();
    nextHandlerId_ = 1;
    intcMask_ = intcStat_ = dmacMask_ = 0;
    heapEnd_ = 0;
    vsyncFlagPtr_ = vsyncCsrPtr_ = 0;
    statPoll_[0] = statPoll_[1] = StatPoll{};
    if (!keepIop) { stuckPictures_ = 0; stuckFor_ = stuckReports_ = stuckTold_ = 0; }
    userCalls_.clear();
    alarms_.clear();
    exec_ = ExecRequest{};
    for (Timer& t : timers_) t = Timer{};
    waitingOnSema_ = 0;
    iopReplies_.clear();
    lastRpcPayload_.clear();
    lastRpcPayloadDest_ = 0;
    alarmIrqs_ = 0;
    alarmRoutine_ = 0;
    for (Pad& p : pads_) p = Pad{};
    stopMotors();
    padStatBuf_ = 0; padFrame_ = 0;
    if (!keepIop) {                     // a new machine, not just a new program
        gsImr_ = 0x7F00; gsCsr_ = 0;
        std::memset(gsPriv_, 0, sizeof gsPriv_);
        std::memset(vifRegs_, 0, sizeof vifRegs_);
        cyclesInFrame_ = 0; vblanks_ = 0; vblankStartFired_ = false;
        // IOP side of the SIF: reset done, command system ready, boot finished.
        sifMscom_ = 0; sifMsflg_ = 0;
        sifSmflg_ = 0x10000 | 0x20000 | 0x40000;
        sifSmcom_ = 0x0001F000;         // where the IOP's command buffer would be
        sifKernelRegs_.clear();
        sifDmaId_ = 0;
        sifSeenCommands_.clear();
        sifSeenServices_.clear();
        eeCmdBuffer_ = 0;
        iopRebootDoneAt_ = 0;
        iopServices_.clear();
        if (iopk_) iopk_->reset();
        iopActive_ = false;
        iopCycleDebt_ = 0;
        bindRetries_.clear();
        memcards.reset();
        loggedRpcCalls_.clear(); rpcNotes_.clear(); rpcNotesDropped_ = 0;
        iopHeapNext_ = 0;
        nextModuleId_ = 0;
        cdLastError_ = 0; cdJobs_.clear(); drive_.head = 0;
        cdReads_ = 0;
        streamLsn_ = streamSize_ = 0;
        searchLogged_ = 0;
        eeFiles_.clear(); eeDirs_.clear();
        execLow_ = 0xFFFFFFFFu; execHigh_ = 0;
        resetDma();
        loadedModules_.clear();
    }
    dmacStat_ = 0;
    threads_.assign(2, Thread{});       // index 1 = main thread, running at priority 0
    threads_[1].used = true;
    threads_[1].status = kRun;
    currentThread_ = 1;
    idle_ = needResched_ = false;
    threadSeq_ = 0; rotateCurrent_ = false;
    bus_.write32(kThreadExitStub, 0x24030023u);      // li v1, 0x23 (ExitThread)
    bus_.write32(kThreadExitStub + 4, 0x0000000Cu);  // syscall
    bus_.write32(kThreadExitStub + 8, 0x1000FFFFu);  // b .
    bus_.write32(kThreadExitStub + 12, 0);
    bus_.write32(kIdleStub, 0x1000FFFFu);            // b .  (idle: wait for an interrupt)
    bus_.write32(kIdleStub + 4, 0);
    bus_.write32(kTrampoline, kTrampolineInsn);
    bus_.write32(kTrampoline + 4, 0);
    // Syscall table and stubs. A stub is "syscall (marked); jr ra; nop" so game code
    // that calls an original handler directly still reaches the built-in one.
    for (int32_t n = 0; n < 256; ++n) {
        bus_.write32(kSyscallTable + static_cast<uint32_t>(n) * 4, stubFor(n));
        bus_.write32(stubFor(n), 0x0000000Cu | (static_cast<uint32_t>(0x8000 | n) << 6));
        bus_.write32(stubFor(n) + 4, 0x03E00008u);   // jr ra
        bus_.write32(stubFor(n) + 8, 0);             // nop (delay slot)
        bus_.write32(stubFor(n) + 12, 0);
    }
}

// ---------------------------------------------------------------- calling game code

System::CpuState System::saveState() const {
    CpuState s;
    for (int i = 0; i < 32; ++i) { s.gpr[i] = cpu_.gpr[i]; s.fpr[i] = cpu_.fpr[i]; }
    s.hi = cpu_.hi; s.lo = cpu_.lo; s.pc = cpu_.pc; s.nextPc = cpu_.nextPc; s.sa = cpu_.sa;
    s.acc = cpu_.acc; s.fcr31 = cpu_.fcr31;
    s.status = cpu_.cop0[12]; s.epc = cpu_.cop0[14];
    return s;
}

void System::restoreState(const CpuState& s, bool keepV0) {
    const u128 v0 = cpu_.gpr[2];
    for (int i = 0; i < 32; ++i) { cpu_.gpr[i] = s.gpr[i]; cpu_.fpr[i] = s.fpr[i]; }
    cpu_.hi = s.hi; cpu_.lo = s.lo; cpu_.pc = s.pc; cpu_.nextPc = s.nextPc; cpu_.sa = s.sa;
    cpu_.acc = s.acc; cpu_.fcr31 = s.fcr31;
    if (keepV0) cpu_.gpr[2] = v0;
}

// Runs a game's interrupt handler. Like the console's kernel, on a stack of the kernel's own (a game's
// idle thread may have hardly any) and with the global pointer the handler was installed with (the
// interrupted thread's may be anything: Vice City's idle thread has none).
void System::startInterrupt(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t gp) {
    startInterrupt(fn, a0, a1);
    cpu_.gpr[28].lo = sext(gp);
}

void System::startInterrupt(uint32_t fn, uint32_t a0, uint32_t a1) {
    cpu_.gpr[4].lo = sext(a0);
    cpu_.gpr[5].lo = sext(a1);
    cpu_.gpr[6].lo = 0;
    cpu_.gpr[31].lo = sext(kTrampoline);
    cpu_.gpr[29].lo = sext(kInterruptStack - 0x20);
    cpu_.pc = fn;
    cpu_.nextPc = fn + 4;
}

void System::userFunctionReturned() {
    if (userCalls_.empty()) {
        cpu_.errorMessage = "returned into the kernel trampoline with nothing to return to";
        cpu_.requestStop(StopReason::Error);
        return;
    }
    UserCall& top = userCalls_.back();
    // An interrupt handler that returns a negative number stops the rest of the chain.
    if (!top.keepV0 && static_cast<int32_t>(cpu_.gpr[2].lo) < 0) top.pending.clear();
    if (!top.pending.empty()) {
        auto next = top.pending.front();
        top.pending.erase(top.pending.begin());
        restoreState(top.saved, false);
        startInterrupt(next.fn, top.cause, next.arg, next.gp);
        return;
    }
    CpuState saved = top.saved;
    bool keepV0 = top.keepV0;
    const bool wasInterrupt = top.isInterrupt;
    userCalls_.pop_back();
    restoreState(saved, keepV0 && !wasInterrupt);   // interrupted code gets every register back
    if (wasInterrupt) { cpu_.cop0[12] = saved.status; cpu_.cop0[14] = saved.epc; }
    if (userCalls_.empty() && needResched_) { needResched_ = false; schedule(); }
    deliverPendingIntc();
}

void System::raiseIntc(uint32_t cause) {
    ++intcRaised_[cause & 15];
    intcStat_ |= 1u << cause;
    deliverPendingIntc();
}

bool System::interruptsEnabled() const {
    const uint32_t status = cpu_.cop0[12];
    return (status & 1) && (status & (1u << 16)) && !(status & 6);   // IE, EIE, not in EXL/ERL
}

// Called just before the kernel acknowledges an event by itself.
void System::keepForPoll(int which, uint32_t bit) {
    StatPoll& p = statPoll_[which];
    const bool polling = p.at != ~0ull && p.thread == currentThread_ && !idle_ && now() - p.at < 4096;
    if (polling && !(p.seen & bit)) p.kept |= bit;      // its last look came before the event
}

uint32_t System::pollStat(int which, uint32_t value) {
    if (!userCalls_.empty()) return value;              // a handler looking, not the waiting loop
    StatPoll& p = statPoll_[which];
    if (p.thread == currentThread_) value |= p.kept;
    p = StatPoll{now(), currentThread_, value, 0};
    return value;
}

// Runs the game's handlers for the lowest pending, unmasked interrupt, if the CPU
// can take one now. Called whenever something changes that could allow delivery.
void System::deliverPendingIntc() {
    if (!userCalls_.empty() || !interruptsEnabled()) return;
    // In the middle of a load or store (a write to D_STAT or INTC_MASK that lets a waiting interrupt in):
    // the program's address and registers may not be up to date, and the block engine would carry on with
    // the next instruction as if nothing had happened, on the handler's registers. (Hulk: Ultimate
    // Destruction, Vice City.) The CPU stops after this instruction and the interrupt is taken then.
    if (ioDepth_) {
        if ((intcStat_ & intcMask_) || (dmacStat_ & dmacMask_ & 0xE3FF) || (alarmRoutine_ && ((intcStat_ >> 12) & 1))) cpu_.interruptSoon();
        return;
    }
    // Timer 3 drives the kernel's alarms (SetAlarm). Games that patch the alarm code
    // put their own interrupt routine in the kernel's entry for timer 3, at index 0x12C as
    // SetSyscall counts; the kernel calls it on every timer 3 interrupt, whatever the INTC mask says.
    if (intcStat_ & (1u << 12)) {
        const uint32_t alarmEntry = alarmRoutine_;
        if (alarmEntry) {
            intcStat_ &= ~(1u << 12);
            UserCall call;
            call.saved = saveState();
            call.cause = 12;
            call.isInterrupt = true;
            call.keepV0 = true;                         // its return value means nothing here
            userCalls_.push_back(call);
            if (++alarmIrqs_ <= 6) {
                char m[128];
                std::snprintf(m, sizeof m, "[kernel] alarm interrupt (timer 3 count=%04X comp=%04X mode=%04X) -> game routine\n",
                              timerCount(3) & 0xFFFF, timers_[3].comp, timers_[3].mode);
                emit(m);
            }
            startInterrupt(alarmEntry, 12, 0);
            cpu_.cop0[12] |= 2;                          // runs at exception level, as in the real kernel
            return;
        }
    }
    if (!alarms_.empty() && deliverAlarm()) return;
    auto switchedOn = [](const std::vector<Handler>& all) {
        std::vector<Handler> on;
        for (const Handler& h : all) if (h.enabled) on.push_back(h);
        return on;
    };
    uint32_t pending = intcStat_ & intcMask_;
    while (pending) {
        uint32_t cause = 0;
        while (!(pending & (1u << cause))) ++cause;
        pending &= ~(1u << cause);
        intcStat_ &= ~(1u << cause);                    // the kernel acknowledges before dispatching
        keepForPoll(0, 1u << cause);
        const std::vector<Handler> list = switchedOn(intcHandlers_[cause & 15]);
        if (list.empty()) continue;
        ++intcDelivered_[cause & 15];
        UserCall call;
        call.saved = saveState();
        call.cause = cause;
        call.isInterrupt = true;
        for (size_t i = 1; i < list.size(); ++i) call.pending.push_back({list[i].fn, list[i].arg, list[i].gp});
        userCalls_.push_back(call);
        startInterrupt(list[0].fn, cause, list[0].arg, list[0].gp);
        return;
    }
    // DMA channel interrupts, dispatched to AddDmacHandler handlers by channel.
    uint32_t dpending = dmacStat_ & dmacMask_ & 0xE3FF;   // channels + SIS/MEIS/BEIS
    while (dpending) {
        uint32_t ch = 0;
        while (!(dpending & (1u << ch))) ++ch;
        dpending &= ~(1u << ch);
        dmacStat_ &= ~(1u << ch);                       // acknowledged by the kernel
        keepForPoll(1, 1u << ch);
        const std::vector<Handler> list = switchedOn(dmacHandlers_[ch]);
        if (list.empty()) continue;
        UserCall call;
        call.saved = saveState();
        call.cause = ch;
        call.isInterrupt = true;
        for (size_t i = 1; i < list.size(); ++i) call.pending.push_back({list[i].fn, list[i].arg, list[i].gp});
        userCalls_.push_back(call);
        startInterrupt(list[0].fn, ch, list[0].arg, list[0].gp);
        return;
    }
}

// ---------------------------------------------------------------- hardware registers

bool System::ioRead(uint32_t addr, uint64_t& v) {
    ioReads_[ioReadPos_++ & 15] = addr;
    if (addr >= 0x10000000 && addr < 0x10002000 && (addr & 0x7FF) < 0x40) {   // timers
        const int i = static_cast<int>((addr - 0x10000000) >> 11);
        switch ((addr & 0x7FF) >> 4) {
        case 0: v = timerCount(i) & 0xFFFF; return true;
        case 1: v = timers_[i].mode; return true;
        case 2: v = timers_[i].comp; return true;
        default: v = timers_[i].hold; return true;
        }
    }
    if (addr >= 0x12000000 && addr < 0x12000800) { v = gsPriv_[(addr & 0x7F0) >> 4]; return true; }
    if ((addr >= 0x10003800 && addr < 0x10003A00) || (addr >= 0x10003C00 && addr < 0x10003E00)) {
        return vifRead(addr >= 0x10003C00, addr & 0x1F0, v);
    }
    if (int ch = dmaChannelFor(addr); ch >= 0) return dmaRead(ch, addr & 0xF0, v);
    if ((addr & 0xFFFFFF00u) == 0x10002000) {                                              // IPU registers
        v = ipu_.read(addr & ~7u); if (addr & 4) v >>= 32;
        if (ipuDumpLog_ && (addr & 0xF0) == 0x20)
            std::fprintf(ipuDumpLog_, "read BP=%08llx fed=%llu held=%zu d4 madr=%08x qwc=%u chcr=%08x vblank=%llu\n", (unsigned long long)v,
                         (unsigned long long)ipuFed_, ipu_.heldQwords(), dma_[4].madr, dma_[4].qwc, dma_[4].chcr, (unsigned long long)vblanks_);
        return true;
    }
    if (addr == 0x10007000 || addr == 0x10007008) {                                   // IPU output FIFO
        if (addr == 0x10007000) { if (!ipu_.outputQword(ipuOutBuf_)) std::memset(ipuOutBuf_, 0, 16); ipuSync(); }
        v = addr == 0x10007000 ? (ipuOutBuf_[0] | (static_cast<uint64_t>(ipuOutBuf_[1]) << 32))
                               : (ipuOutBuf_[2] | (static_cast<uint64_t>(ipuOutBuf_[3]) << 32));
        return true;
    }
    if (addr == 0x10005000 || addr == 0x10005008) {                                   // VIF1 FIFO: a picture read back from the GS
        if (addr == 0x10005000) { vuSync(kVsGifReset); gs_.readTransfer(gsReadBuf_, 1); }
        std::memcpy(&v, gsReadBuf_ + (addr & 8 ? 2 : 0), 8);
        return true;
    }
    if (addr >= 0x10004000 && addr < 0x10008000) { v = 0; return true; }   // FIFOs (no read-back)
    switch (addr) {
    case 0x1000E000: v = dmaCtrl_; return true;
    case 0x1000E020: v = dmaPcr_; return true;
    case 0x1000E030: v = dmaSqwc_; return true;
    case 0x1000E040: v = dmaRbsr_; return true;
    case 0x1000E050: v = dmaRbor_; return true;
    case 0x1000E060: v = dmaStadr_; return true;
    case 0x1000F520: v = dmaEnable_; return true;      // D_ENABLER
    case 0x10003000: case 0x10003010: v = 0; return true;   // GIF_CTRL / GIF_MODE
    case 0x10003020:                                    // GIF_STAT: idle, FIFO empty; is PATH3 masked, and by whom
        if (vuThreadOn_ && !vqPending_.empty()) vqPublish();
        v = (gifMode_ & 5) | (p3MaskShown_ ? 2 : 0);
        return true;
    case 0x12001080: vuSync(kVsSiglbl); v = gs_.signalId(); return true;  // SIGLBLID
    case 0x1000E010: toSprCheck(); v = pollStat(1, dmacStat_) | (dmacMask_ << 16); return true;   // D_STAT
    case 0x1000F200: v = sifMscom_; return true;       // SIF registers
    case 0x1000F210: v = sifSmcom_; return true;
    case 0x1000F220: v = sifMsflg_; return true;
    case 0x1000F230: v = sifSmflg_; return true;
    case 0x1000F000: v = pollStat(0, intcStat_); return true;       // INTC_STAT
    case 0x1000F010: v = intcMask_; return true;       // INTC_MASK
    case 0x12001000:                                     // GS_CSR (+ FIFO empty, revision/id)
        // With the one-frame slack, a read takes the events the VU1/GS threads have posted
        // so far instead of draining them: a game polling for FINISH sees it when it happens.
        if (vuLag_ && vuThreadOn_) { ++vuSyncs[kVsCsr]; applyVuEvents(); } else vuSync(kVsCsr);
        v = gsCsrWord(); return true;
    case 0x12001010: v = gsImr_; return true;          // GS_IMR
    default: return false;
    }
}

bool System::ioWrite(uint32_t addr, uint64_t v) {
    if (addr >= 0x10000000 && addr < 0x10002000 && (addr & 0x7FF) < 0x40) {   // timers
        const int i = static_cast<int>((addr - 0x10000000) >> 11);
        Timer& t = timers_[i];
        const uint32_t val = static_cast<uint32_t>(v);
        switch ((addr & 0x7FF) >> 4) {
        case 0: t.countAtStart = val & 0xFFFF; t.startCycle = now(); break;             // COUNT
        case 1: {                                                                       // MODE
            timerRebase(i);
            uint32_t flags = t.mode & (kEqufBit | kOvffBit) & ~(val & (kEqufBit | kOvffBit));  // write 1 to clear
            t.mode = (val & 0x3FF) | flags;
            break; }
        case 2: timerRebase(i); t.comp = val & 0xFFFF; break;                          // COMP
        default: t.hold = val & 0xFFFF; break;                                          // HOLD
        }
        timerSchedule(i);
        return true;
    }
    if (addr >= 0x12000000 && addr < 0x12000800) {
        gsPriv_[(addr & 0x7F0) >> 4] = v;
        if (gfxRec_) gfxEvent(3, &v, (addr & 0x7F0) >> 4, 8);
        return true;
    }
    if ((addr >= 0x10003800 && addr < 0x10003A00) || (addr >= 0x10003C00 && addr < 0x10003E00)) {
        vifWrite(addr >= 0x10003C00, addr & 0x1F0, static_cast<uint32_t>(v));
        return true;
    }
    if (int ch = dmaChannelFor(addr); ch >= 0) return dmaWrite(ch, addr & 0xF0, static_cast<uint32_t>(v));
    if ((addr & 0xFFFFFF00u) == 0x10002000) { ipuDumpCmd(addr, v); ipu_.write(addr, v); ipuSync(); return true; }   // IPU registers
    if (addr >= 0x10007010 && addr < 0x10007020) {                          // IPU input FIFO
        const uint32_t off = (addr & 0xF) >> 2;
        ipuInBuf_[off] = static_cast<uint32_t>(v);
        if (off < 3) ipuInBuf_[off + 1] = static_cast<uint32_t>(v >> 32);
        if (off >= 2) { ipuDumpQword(reinterpret_cast<const uint8_t*>(ipuInBuf_)); ipu_.inputQword(reinterpret_cast<const uint8_t*>(ipuInBuf_)); ipuSync(); }
        return true;
    }
    if (addr >= 0x10004000 && addr < 0x10007000) {                          // VIF0 / VIF1 / GIF FIFO
        const int f = static_cast<int>((addr - 0x10004000) >> 12);
        const uint32_t off = (addr & 0xF) >> 2;
        fifoBuf_[f][off] = static_cast<uint32_t>(v);
        if (off < 3) fifoBuf_[f][off + 1] = static_cast<uint32_t>(v >> 32);
        if (off >= 2) {                                                     // upper half written: quadword done
            if (f < 2) vifFeed(f, fifoBuf_[f], 4);
            else path3Data(reinterpret_cast<const uint64_t*>(fifoBuf_[f]), 1);
        }
        return true;
    }
    switch (addr) {
    case 0x1000E000:
        dmaOff_ = !(v & 1) && ((dmaCtrl_ & 1) || dmaOff_);                  // (it was on when the program began)
        dmaCtrl_ = static_cast<uint32_t>(v); dmaStallMoved();
        if (dmaHeld_) dmaLetGo();
        return true;   // (stall control may be off now)
    case 0x1000E020: dmaPcr_ = static_cast<uint32_t>(v); return true;
    case 0x1000E030: dmaSqwc_ = static_cast<uint32_t>(v); return true;
    case 0x1000E040: dmaRbsr_ = static_cast<uint32_t>(v); return true;
    case 0x1000E050: dmaRbor_ = static_cast<uint32_t>(v); return true;
    case 0x1000E060: dmaStadr_ = static_cast<uint32_t>(v) & 0x7FFFFFFF; dmaStallMoved(); return true;
    case 0x1000F590: dmaEnable_ = static_cast<uint32_t>(v); if (dmaHeld_) dmaLetGo(); return true;   // D_ENABLEW
    case 0x10003000: if (v & 1) { vuSync(kVsGifReset); gs_.gifReset(); } return true;  // GIF_CTRL
    case 0x10003010:                                                        // GIF_MODE: bit 0 masks PATH3
        if (gifMode_ == (v & 5)) return true;
        gifMode_ = static_cast<uint32_t>(v & 5);
        if (vuThreadOn_) vqPush(4, nullptr, gifMode_ & 1, 0);
        else { p3ModeMasked_ = gifMode_ & 1; if (!p3ModeMasked_ && !p3Masked_) path3Release(true); }
        return true;
    case 0x12001080: vuSync(kVsSiglbl); gs_.setSignalId(v); return true;
    case 0x1000E010:                                                        // D_STAT
        if (userCalls_.empty()) statPoll_[1].kept &= ~static_cast<uint32_t>(v);
        dmacStat_ &= ~(static_cast<uint32_t>(v) & 0xE3FF);                  // write 1: clear status
        dmacMask_ ^= (static_cast<uint32_t>(v) >> 16) & 0xE3FF;             // write 1: toggle mask
        deliverPendingIntc();
        return true;
    case 0x1000F200: sifMscom_ = static_cast<uint32_t>(v); return true;
    case 0x1000F220: sifMsflg_ |= static_cast<uint32_t>(v); return true;    // EE sets its own flags
    case 0x1000F230: sifSmflg_ &= ~static_cast<uint32_t>(v); return true;   // EE clears the IOP's flags
    case 0x1000F000:
        if (userCalls_.empty()) statPoll_[0].kept &= ~static_cast<uint32_t>(v);
        intcStat_ &= ~static_cast<uint32_t>(v);
        return true;   // write 1 to acknowledge
    case 0x1000F010:                                                        // write 1 to toggle
        intcMask_ ^= static_cast<uint32_t>(v) & 0x7FFF;
        deliverPendingIntc();
        return true;
    case 0x12001000: if (vuLag_ && vuThreadOn_) applyVuEvents(); gsCsr_ &= ~(v & 0x1F);   // write 1 to clear events
        if (v & 0x200) gsCsr_ = 0;                       // RESET: the count of fields starts again too
        return true;
    case 0x12001010: gsImr_ = v; return true;
    case 0x12001040: return true;                         // GS_BUSDIR: a picture is read back by what TRXDIR says
    default: return false;
    }
}

std::vector<int16_t> System::takeAudio() {
    std::vector<int16_t> out;
    if (iopk_) out.swap(iopk_->spu.output);
    return out;
}

std::string System::debugState() const {
    char buf[480];
    (void)waitingOnSema_;
    std::snprintf(buf, sizeof buf,
        "status=%08X ints_enabled=%d in_handler=%zu intc_stat=%04X intc_mask=%04X dmac_stat=%03X dmac_mask=%03X "
        "iop_replies_waiting=%zu ee_cmd_buffer=%08X sif0_handlers=%zu vblanks=%llu waiting_on_sema=%u",
        cpu_.cop0[12], interruptsEnabled() ? 1 : 0, userCalls_.size(), intcStat_, intcMask_, dmacStat_, dmacMask_,
        iopReplies_.size(), eeCmdBuffer_, dmacHandlers_[5].size(), static_cast<unsigned long long>(vblanks_),
        0u);
    std::string out = buf;
    for (int i = 0; i < 4; ++i) {
        const Timer& t = timers_[i];
        if (!(t.mode & 0x80)) continue;
        std::snprintf(buf, sizeof buf, " t%d[count=%04X mode=%04X comp=%04X]", i,
                      timerCount(i) & 0xFFFF, t.mode, t.comp);
        out += buf;
    }
    std::snprintf(buf, sizeof buf, " alarm_irqs=%u", alarmIrqs_);
    out += buf;
    for (int c = 9; c <= 12; ++c) {                         // timers: raised/delivered/handlers
        std::snprintf(buf, sizeof buf, " tim%d_intc=%llu/%llu/h%zu", c - 9, static_cast<unsigned long long>(intcRaised_[c]),
                      static_cast<unsigned long long>(intcDelivered_[c]), intcHandlers_[c].size());
        out += buf;
    }
    if (pollSkips && now()) {                               // time a thread spent asking again and again, which passed at once
        std::snprintf(buf, sizeof buf, " asking=%.1f%%(pc %08X)", 100.0 * static_cast<double>(pollSkipped) / static_cast<double>(now()), poll_.pc);
        out += buf;
    }
    if (iopActive_) out += " | " + iopk_->describe();
    std::snprintf(buf, sizeof buf, " thread=%u%s", currentThread_, idle_ ? "(idle)" : "");
    out += buf;
    for (uint32_t i = 1; i < threads_.size(); ++i) {
        const Thread& t = threads_[i];
        if (!t.used) continue;
        const char* st = t.status == kRun ? "run" : t.status == kReady ? "ready" : t.status == kDormant ? "dormant" :
                         t.waitType == kWaitSema ? "wait-sema" : t.waitType == kWaitSleep ? "sleep" : "wait";
        const bool live = i == currentThread_ && !idle_;
        const uint32_t sp = static_cast<uint32_t>(live ? cpu_.gpr[29].lo : t.ctx.gpr[29].lo);
        std::snprintf(buf, sizeof buf, " [%u:%s p%u%s%s pc=%08X ra=%08X sp=%08X]", i, st, t.priority,
                      t.waitType == kWaitSema ? " s" : "", t.waitType == kWaitSema ? std::to_string(t.waitId).c_str() : "",
                      live ? cpu_.pc : t.ctx.pc, static_cast<uint32_t>(live ? cpu_.gpr[31].lo : t.ctx.gpr[31].lo), sp);
        out += buf;
        // Return addresses saved on the stack (words that look like code addresses), newest first.
        std::string chain;
        for (uint32_t k = 0; k < 0x200 && chain.size() < 120; k += 4) {
            const uint8_t* p = const_cast<Bus&>(bus_).hostPointer(sp + k, 4);
            if (!p) break;
            uint32_t w; std::memcpy(&w, p, 4);
            if (w >= 0x00100008 && w < 0x00800000 && (w & 3) == 0) {
                uint32_t prev; const uint8_t* q = const_cast<Bus&>(bus_).hostPointer(w - 8, 4);
                if (q) { std::memcpy(&prev, q, 4); if ((prev >> 26) == 3 || (prev & 0xFC00003F) == 9) {
                    char c[12]; std::snprintf(c, sizeof c, " %08X", w); chain += c; } }
            }
        }
        if (!chain.empty()) out += " callers:" + chain;
    }
    if (!userCalls_.empty()) {
        std::snprintf(buf, sizeof buf, " handler_for_cause=%u saved_pc=%08X", userCalls_.back().cause, userCalls_.back().saved.pc);
        out += buf;
    }
    return out;
}

std::string System::stuckReport(uint64_t pictures, bool leaving) {
    // A picture can stay on the screen while the game hangs, so it has to be drawing as well.
    const uint64_t drawn = gs_.stats.packets;
    const bool alive = pictures != stuckPictures_ && drawn != stuckDrawn_;
    stuckPictures_ = pictures; stuckDrawn_ = drawn;
    if (alive && !leaving) { stuckFor_ = stuckTold_ = 0; return {}; }
    if (leaving) {                                  // the player gives up before the next report: that's the last chance
        if (alive || stuckFor_ < 2 || stuckFor_ == stuckTold_) return {};
    } else {
        if (++stuckFor_ != 4 && stuckFor_ != 15 && stuckFor_ != 60) return {};
        if (stuckReports_ >= 8) return {};
    }
    ++stuckReports_;
    stuckTold_ = stuckFor_;
    char b[160];
    std::snprintf(b, sizeof b, "[stuck] nothing new drawn and shown for %d s (%llu pictures so far); state for finding out why:\n", stuckFor_,
                  static_cast<unsigned long long>(pictures));
    return b + threadReport();
}

// What happens when a module has answered a call from the EE: the answer goes into its memory, and the packet
// that says so to its command handler. (From plain numbers, so that a save state can keep a call under way.)
IopKernel::Reply System::rpcReply(const std::vector<uint32_t>& w) {
    return [this, w](const std::vector<uint8_t>& r) {
        const uint32_t recv = w[5], recvSize = w[6], server = w[7], sid = w[8], fn = w[9];
        if (recv && recvSize)
            for (uint32_t i = 0; i < recvSize && i < r.size(); ++i) bus_.write8(recv + i, r[i]);
        noteRpcDone(w[10], recv, recvSize);
        if (rpcTracing() && recvSize && recvSize <= 64) {
            std::string l = "[rpc f" + std::to_string(vblanks_) + "]   reply " + std::to_string(sid & 0xFFFF) + "/" + std::to_string(fn) + ":";
            char b[16];
            for (size_t i = 0; i + 4 <= r.size() && i < recvSize; i += 4) {
                uint32_t v; std::memcpy(&v, &r[i], 4); std::snprintf(b, sizeof b, " %08X", v); l += b;
            }
            emit(l + "\n");
        }
        queueIopReply(0x80000008, {w[1], w[2], w[3], w[4], 0x8000000Au, server, 0, 0});
    };
}

size_t System::noteRpc(uint32_t sid, uint32_t fn, uint32_t sent, uint32_t wants) {
    RpcNote n{vblanks_, sid, fn, sent, wants, {}, {}, false};
    if (!lastRpcPayload_.empty()) std::memcpy(n.in, lastRpcPayload_.data(), std::min(lastRpcPayload_.size(), sizeof n.in));
    // The same call over and over (is a card there?) takes one line, not all of them.
    if (!rpcNotes_.empty() && rpcNotes_.back().sid == sid && rpcNotes_.back().fn == fn && rpcNotes_.back().answered) {
        rpcNotes_.pop_back();
        rpcNotes_.push_back(n);
        return rpcNotesDropped_ + rpcNotes_.size() - 1;
    }
    rpcNotes_.push_back(n);
    if (rpcNotes_.size() > 24) { rpcNotes_.pop_front(); ++rpcNotesDropped_; }
    return rpcNotesDropped_ + rpcNotes_.size() - 1;
}

void System::noteRpcDone(size_t note, uint32_t recv, uint32_t size) {
    if (note < rpcNotesDropped_ || note - rpcNotesDropped_ >= rpcNotes_.size()) return;
    RpcNote& n = rpcNotes_[note - rpcNotesDropped_];
    n.answered = true;
    for (uint32_t i = 0; i < 2 && recv && (i + 1) * 4 <= size; ++i)
        if (const uint8_t* p = bus_.hostPointer(recv + i * 4, 4)) std::memcpy(&n.out[i], p, 4);
}

std::string System::threadReport() {
    char b[160];
    std::string out;
    auto code = [&](const char* what, uint32_t at, uint32_t before, uint32_t after) {
        at &= ~3u;
        for (uint32_t a = at - before; a != at + after; a += 4) {
            if (((a - (at - before)) & 31) == 0) {
                std::snprintf(b, sizeof b, "%s%s %08X:", a == at - before ? "" : "\n", what, a);
                out += b;
            }
            const uint8_t* p = bus_.hostPointer(a, 4);
            uint32_t w = 0;
            if (p) std::memcpy(&w, p, 4);
            std::snprintf(b, sizeof b, p ? " %08x" : " --------", w);
            out += b;
        }
        out += "\n";
    };
    for (uint32_t i = 1; i < threads_.size(); ++i) {
        const Thread& t = threads_[i];
        if (!t.used) continue;
        if (t.status == kDormant) { std::snprintf(b, sizeof b, "thread %u isn't running (starts at %08X)\n", i, t.entry); out += b; continue; }
        const bool live = i == currentThread_ && !idle_;
        const auto& g = live ? cpu_.gpr : t.ctx.gpr;
        const uint32_t pc = live ? cpu_.pc : t.ctx.pc;
        std::snprintf(b, sizeof b, "thread %u%s pc=%08X", i, live ? " (running)" : "", pc);
        out += b;
        static const char* const names[32] = {"", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                              "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
        for (int r = 1; r < 32; ++r) { std::snprintf(b, sizeof b, " %s=%X", names[r], static_cast<uint32_t>(g[r].lo)); out += b; }
        out += "\n";
        code("  code", pc, 64, 64);
        code("  from", static_cast<uint32_t>(g[31].lo), 64, 32);
        // Its callers, from the return addresses on its stack.
        const uint32_t sp = static_cast<uint32_t>(g[29].lo);
        int shown = 0;
        for (uint32_t k = 0; k < 0x200 && shown < (live ? 6 : 4); k += 4) {
            const uint8_t* p = bus_.hostPointer(sp + k, 4);
            if (!p) break;
            uint32_t w, call; std::memcpy(&w, p, 4);
            if (w < 0x00100008 || w >= 0x02000000 || (w & 3)) continue;
            const uint8_t* q = bus_.hostPointer(w - 8, 4);
            if (!q) continue;
            std::memcpy(&call, q, 4);
            if ((call >> 26) != 3 && (call & 0xFC00003F) != 9) continue;
            code("  caller", w, 96, 32);
            ++shown;
        }
    }
    // The main thread in more detail: the functions it called last, and its stack.
    if (threads_.size() > 1 && threads_[1].used && threads_[1].status != kDormant) {
        const auto& g = currentThread_ == 1 && !idle_ ? cpu_.gpr : threads_[1].ctx.gpr;
        const uint32_t ra = static_cast<uint32_t>(g[31].lo) & ~3u;
        std::vector<uint32_t> told;
        for (uint32_t a = ra - 8; a >= ra - 128 && told.size() < 6; a -= 4) {
            const uint8_t* p = bus_.hostPointer(a, 4);
            uint32_t w = 0;
            if (p) std::memcpy(&w, p, 4);
            const uint32_t to = (a & 0xF0000000u) | (w & 0x3FFFFFF) << 2;
            if ((w >> 26) != 3 || std::find(told.begin(), told.end(), to) != told.end()) continue;
            told.push_back(to);
            code("  calls", to, 0, 256);
        }
        code("  stack", static_cast<uint32_t>(g[29].lo) - 64, 0, 256);
    }
    out += "the EE was at, oldest first (address<-caller/thread, * in a handler):";
    for (uint32_t i = 0; i < 32; ++i) {
        const Slice& t = trail_[(trailPos_ + i) & 31];
        std::snprintf(b, sizeof b, " %X<-%X/%u%s", t.pc, t.ra, t.thread, t.cause ? "*" : "");
        if (t.pc) out += b;
    }
    if (!userCalls_.empty()) {
        const CpuState& s = userCalls_.back().saved;
        std::snprintf(b, sizeof b, "\nin a handler for %u; interrupted at %08X (sp=%X gp=%X)", userCalls_.back().cause, s.pc,
                      static_cast<uint32_t>(s.gpr[29].lo), static_cast<uint32_t>(s.gpr[28].lo));
        out += b;
    }
    out += "\nregisters it read last:";
    std::vector<uint32_t> seen;
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t a = ioReads_[(ioReadPos_ - 1 - i) & 15];
        if (!a || std::find(seen.begin(), seen.end(), a) != seen.end()) continue;
        seen.push_back(a);
        std::snprintf(b, sizeof b, " %08X", a);
        out += b;
    }
    std::snprintf(b, sizeof b, "\nD_CTRL=%X D_ENABLE=%X INTC=%04X/%04X D_STAT=%04X/%04X CSR=%llX IMR=%llX\n", dmaCtrl_, dmaEnable_,
                  intcStat_, intcMask_, dmacStat_, dmacMask_, static_cast<unsigned long long>(gsCsr_), static_cast<unsigned long long>(gsImr_));
    out += b;
    for (int c = 0; c < 10; ++c) {
        std::snprintf(b, sizeof b, "D%d chcr=%08X madr=%08X qwc=%X tadr=%08X\n", c, dma_[c].chcr, dma_[c].madr, dma_[c].qwc, dma_[c].tadr);
        if (dma_[c].chcr || dma_[c].madr) out += b;
    }
    if (spMovePos_) {                                              // who moved what through the scratchpad last
        out += "scratchpad DMA, oldest first:\n";
        std::vector<uint32_t> from;
        for (uint32_t i = 0; i < 16; ++i) {
            const SpMove& m = spMoves_[(spMovePos_ + i) & 15];
            if (!m.ch) continue;
            std::snprintf(b, sizeof b, "  f%u D%u chcr=%X madr=%X qwc=%X tadr=%X sadr=%X enable=%X by %X<-%X\n", m.vblank, m.ch, m.chcr, m.madr, m.qwc,
                          m.tadr, m.sadr, m.enable, m.pc, m.ra);
            out += b;
            for (uint32_t a : {m.pc, m.ra}) if (std::find(from.begin(), from.end(), a & ~63u) == from.end()) from.push_back(a & ~63u);
        }
        for (size_t i = from.size() > 6 ? from.size() - 6 : 0; i < from.size(); ++i) code("  mover", from[i], 128, 320);
    }
    for (size_t i = 0; i < semas_.size(); ++i) {
        const Sema& s = semas_[i];
        if (!s.used) continue;
        bool waited = false;
        for (const Thread& t : threads_) if (t.used && t.status == kWait && t.waitType == kWaitSema && t.waitId == i + 1) waited = true;
        if (waited) { std::snprintf(b, sizeof b, "semaphore %zu count=%d max=%d is waited for\n", i + 1, s.count, s.max); out += b; }
    }
    out += "last calls to the IOP (frame: service/function sent>wanted: first words sent = answer):\n";
    for (const RpcNote& n : rpcNotes_) {
        std::snprintf(b, sizeof b, "  f%llu: %X/%u %u>%u: %X %X %X %X", static_cast<unsigned long long>(n.frame), n.sid, n.fn, n.sent, n.wants,
                      n.in[0], n.in[1], n.in[2], n.in[3]);
        out += b;
        if (n.answered) std::snprintf(b, sizeof b, " = %X %X\n", n.out[0], n.out[1]); else std::snprintf(b, sizeof b, " NOT ANSWERED\n");
        out += b;
    }
    if (iopk_) {
        std::snprintf(b, sizeof b, "controller: %llu exchanges by the game's own driver, port 1 %s, port 2 %s\n",
                      static_cast<unsigned long long>(iopk_->sio2.transfers), pads_[0].open ? "open" : "not open", pads_[1].open ? "open" : "not open");
        out += b;
    }
    return out;
}

// ---------------------------------------------------------------- SIF

uint32_t System::sifReg(uint32_t index) const {
    switch (index) {
    case 1: return sifMscom_;
    case 2: return sifSmcom_;
    case 3: return sifMsflg_;
    case 4: return sifSmflg_;
    default:
        for (const auto& r : sifKernelRegs_) if (r.first == index) return r.second;
        return 0;
    }
}

void System::setSifReg(uint32_t index, uint32_t value) {
    // Same rules as the hardware registers: the EE sets bits in its own flag
    // register (MSFLG) and can only clear bits in the IOP's (SMFLG).
    switch (index) {
    case 1: sifMscom_ = value; return;
    case 2: return;
    case 3: sifMsflg_ |= value; return;
    case 4: sifSmflg_ &= ~value; return;
    default:
        for (auto& r : sifKernelRegs_) if (r.first == index) { r.second = value; return; }
        sifKernelRegs_.push_back({index, value});
    }
}

// A SIF1 transfer (EE -> IOP). Sony's SIF command protocol puts a 16-byte header
// first: { u8 psize; u24 dsize; u32 dest; u32 cid; u32 opt }. Log each command
// type once so we can see which IOP services the game needs.
void System::sifDmaToIop(uint32_t src, uint32_t dest, uint32_t size, uint32_t attr) {
    (void)attr;
    // Payload for an RPC call: sent to the service's buffer just before the call packet.
    for (const auto& sv : iopServices_) {
        if (dest == sv.buffer && size <= 0x10000) {
            lastRpcPayload_.resize(size);
            for (uint32_t i = 0; i < size; ++i) lastRpcPayload_[i] = bus_.read8(src + i);
            lastRpcPayloadDest_ = dest;
            return;
        }
    }
    auto looksLikeCommand = [&] {
        if (size < 16 || size > 128) return false;
        const uint32_t w0 = bus_.read32(src), c = bus_.read32(src + 8);
        return (w0 & 0xFF) == size && ((c & 0xFFFFFF00u) == 0x80000000u || c < 0x100);
    };
    if (iopk_ && (dest & 0x1FFFFF) != (sifSmcom_ & 0x1FFFFF) && !looksLikeCommand()) {
        // Plain data for the IOP (e.g. an EE server's reply to an IOP module's call).
        if (rpcTracing()) {
            char b[96];
            std::snprintf(b, sizeof b, "[rpc f%llu] EE->IOP data %u bytes to %05X\n", static_cast<unsigned long long>(vblanks_), size, dest & 0x1FFFFF);
            emit(b);
        }
        static int dataLogged = 0;
        if (iopActive_ && dataLogged < 40 && size > 64) {
            ++dataLogged;
            char t[120];
            std::snprintf(t, sizeof t, "[sif] EE sends %u bytes of data to IOP 0x%05X\n", size, dest & 0x1FFFFF);
            emit(t);
        }
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t a = (dest + i) & 0x1FFFFF;
            bus_.iopRam[a] = bus_.read8(src + i);
        }
        return;
    }
    if (size < 16) return;
    const uint32_t cid = bus_.read32(src + 8);
    if (cid == 0x80000008 && iopActive_) {             // RPC_END for an IOP module's bind/call to the EE
        std::vector<uint32_t> words(std::min<uint32_t>(size, 64) / 4);
        for (size_t i = 0; i < words.size(); ++i) words[i] = bus_.read32(src + static_cast<uint32_t>(i) * 4);
        iopk_->rpcEndFromEe(words);
        return;
    }
    if ((cid & 0xFFFFFF00u) != 0x80000000u && (cid & 0xFFFFFF00u) != 0x00000000u) return;
    char buf[160];
    if (cid == 0x80000002 && bus_.read32(src + 12) == 0 && size >= 20) {
        // INIT_CMD: the EE tells the IOP where its command receive buffer is. The
        // IOP answers by setting software register 0 (SIF_SREG_RPCINIT).
        eeCmdBuffer_ = bus_.read32(src + 16);
        queueIopReply(0x80000001, {0, 1});              // SET_SREG: index 0, value 1
    }
    if (cid == 0x80000000 && size >= 20) {              // CHANGE_SADDR: a new program's receive buffer
        eeCmdBuffer_ = bus_.read32(src + 16);
        return;
    }
    if (cid == 0x8000000C && size >= 0x2C) {
        // Read IOP memory (sceSifGetOtherData): { header, rec_id, pkt_addr, rpc_id, receive, src, dest, size }.
        const uint32_t from = bus_.read32(src + 0x20) & 0x1FFFFF, to = bus_.read32(src + 0x24), n = bus_.read32(src + 0x28);
        for (uint32_t i = 0; i < n && from + i < bus_.iopRam.size(); ++i) bus_.write8(to + i, bus_.iopRam[from + i]);
        queueIopReply(0x80000008, {bus_.read32(src + 0x10), bus_.read32(src + 0x14), bus_.read32(src + 0x18),
                                   bus_.read32(src + 0x1C), 0x8000000Cu, 0, 0, 0});
        return;
    }
    if (cid == 0x80000009 && size >= 0x24) {
        // RPC bind: { header, rec_id, pkt_addr, rpc_id, client, sid }. Reply with
        // RPC_END { header, rec_id, pkt_addr, rpc_id, client, cid, server, buff, cbuff };
        // the game's handler stores server/buff in its client struct.
        const uint32_t sid = bus_.read32(src + 0x20);
        const IopKernel::Server* real = hleService(sid) ? nullptr : iopk_->findServer(sid);
        if (!hleService(sid) && (real || ++bindRetries_[sid] <= 64)) {
            // A service of a real IOP module: give the real server and buffer, or 0 if no
            // module has registered it yet (games bind again until it has). After many
            // tries nobody has, so it belongs to a driver we emulate at a high level and
            // the fake HLE answer below is used.
            if (real) {
                bool found = false;
                for (auto& sv : iopServices_) if (sv.sid == sid) { sv.server = real->sd; sv.buffer = real->buf; found = true; }
                if (!found) iopServices_.push_back({sid, real->sd, real->buf});
                if (std::find(sifSeenServices_.begin(), sifSeenServices_.end(), sid) == sifSeenServices_.end()) {
                    sifSeenServices_.push_back(sid);
                    std::snprintf(buf, sizeof buf, "[iop] game connected to IOP service 0x%08X (run by a real module)\n", sid);
                    emit(buf);
                }
            }
            queueIopReply(0x80000008, {bus_.read32(src + 0x10), bus_.read32(src + 0x14), bus_.read32(src + 0x18),
                                       bus_.read32(src + 0x1C), 0x80000009u, real ? real->sd : 0u, real ? real->buf : 0u,
                                       real ? real->cbuf : 0u});
            return;
        }
        const IopService& svc = iopService(sid);
        if (std::find(sifSeenServices_.begin(), sifSeenServices_.end(), sid) == sifSeenServices_.end()) {
            sifSeenServices_.push_back(sid);
            std::snprintf(buf, sizeof buf, "[iop] game connected to IOP service 0x%08X (%s)\n", sid, iopServiceName(sid));
            emit(buf);
        }
        queueIopReply(0x80000008, {bus_.read32(src + 0x10), bus_.read32(src + 0x14), bus_.read32(src + 0x18),
                                   bus_.read32(src + 0x1C), 0x80000009u, svc.server, svc.buffer, 0});
        return;
    }
    if (cid == 0x8000000A && size >= 0x38) {
        // RPC call: { header, rec_id, pkt_addr, rpc_id, client, rpc_number, send_size,
        // recv, recv_size, rmode, server }. No IOP modules exist yet: log the call,
        // zero the reply buffer, and report it finished.
        const uint32_t fn = bus_.read32(src + 0x20), sendSize = bus_.read32(src + 0x24);
        const uint32_t recv = bus_.read32(src + 0x28), recvSize = bus_.read32(src + 0x2C);
        const uint32_t server = bus_.read32(src + 0x34);
        uint32_t sid = 0;
        for (const auto& sv : iopServices_) if (sv.server == server) sid = sv.sid;
        if (rpcTracing()) {
            std::string line;
            char h[128];
            std::snprintf(h, sizeof h, "[rpc f%llu] 0x%08X fn %u send %u recv %u:", static_cast<unsigned long long>(vblanks_), sid, fn,
                          sendSize, recvSize);
            line = h;
            for (size_t i = 0; i + 4 <= lastRpcPayload_.size() && i < 32; i += 4) {
                uint32_t w; std::memcpy(&w, &lastRpcPayload_[i], 4);
                std::snprintf(h, sizeof h, " %08X", w); line += h;
            }
            emit(line + "\n");
        }
        const size_t note = noteRpc(sid, fn, sendSize, recvSize);
        if (iopActive_ && iopk_->serverByAddr(server)) {
            // Served by a real IOP module: its reply comes when the server function returns.
            std::vector<uint8_t> payload;
            if (lastRpcPayloadDest_ == iopk_->serverByAddr(server)->buf) payload = lastRpcPayload_;
            lastRpcPayload_.clear();
            lastRpcPayloadDest_ = 0;
            const std::vector<uint32_t> head = {bus_.read32(src + 0x10), bus_.read32(src + 0x14), bus_.read32(src + 0x18),
                                                bus_.read32(src + 0x1C)};
            const uint64_t key = (static_cast<uint64_t>(sid) << 32) | fn;
            if (std::find(loggedRpcCalls_.begin(), loggedRpcCalls_.end(), key) == loggedRpcCalls_.end()) {
                loggedRpcCalls_.push_back(key);
                std::snprintf(buf, sizeof buf, "[iop] call to 0x%08X function %u (%u bytes, wants %u back) goes to the real module",
                              sid, fn, sendSize, recvSize);
                std::string line = buf;
                for (size_t i = 0; i + 4 <= payload.size() && i < 32; i += 4) {
                    uint32_t w; std::memcpy(&w, &payload[i], 4);
                    std::snprintf(buf, sizeof buf, "%s%08X", i ? " " : ": ", w); line += buf;
                }
                emit(line + "\n");
            }
            const std::vector<uint32_t> what = {IopKernel::kEeCall, head[0], head[1], head[2], head[3], recv, recvSize, server, sid, fn, static_cast<uint32_t>(note)};
            iopk_->rpcCall(sid, fn, payload, recvSize, rpcReply(what), what);
            return;
        }
        const uint64_t key = (static_cast<uint64_t>(sid) << 32) | fn;
        const bool known = sid == 0x80000001 || sid == 0x80000006 || sid == 0x80000400 || sid == 0x80000901 || sid == 0x80000902 || sid == 0x80000903 || (sid & 0xFFFFFFF0u) == 0x80000590u ||
                           (sid == 0x80000003 && fn) || (sid == 0x046D046D && fn == 12) ||
                           ((sid == 0x80000100 || sid == 0x80000101 || sid == 0x8000010F || sid == 0x8000011F) && fn == 1);
        if (std::find(loggedRpcCalls_.begin(), loggedRpcCalls_.end(), key) == loggedRpcCalls_.end()) {
            loggedRpcCalls_.push_back(key);
            std::snprintf(buf, sizeof buf, "[iop] call to 0x%08X (%s) function %u: sends %u bytes, wants %u back%s\n",
                          sid, iopServiceName(sid), fn, sendSize, recvSize, known ? "" : " (not implemented yet)");
            emit(buf);
            // For calls we don't implement yet, show what was sent, to work out the protocol.
            uint32_t payloadBuf = 0;
            for (const auto& sv : iopServices_) if (sv.server == server) payloadBuf = sv.buffer;
            if (!known && payloadBuf == lastRpcPayloadDest_ && !lastRpcPayload_.empty()) {
                std::string line = "[iop]   data:";
                const size_t n = std::min<size_t>(lastRpcPayload_.size(), 48);
                for (size_t i = 0; i + 4 <= n; i += 4) {
                    uint32_t w; std::memcpy(&w, &lastRpcPayload_[i], 4);
                    char hex[12]; std::snprintf(hex, sizeof hex, " %08X", w); line += hex;
                }
                emit(line + "\n");
                for (size_t i = 0; i + 4 <= n; i += 4) {          // words that point at text in EE memory
                    uint32_t w; std::memcpy(&w, &lastRpcPayload_[i], 4);
                    if (w < 0x00100000 || w >= 0x02000000) continue;
                    std::string text;
                    for (uint32_t k = 0; k < 80; ++k) {
                        uint8_t c = bus_.read8(w + k);
                        if (!c) break;
                        if (c < 0x20 || c > 0x7E) { text.clear(); break; }
                        text += static_cast<char>(c);
                    }
                    if (text.size() >= 3) {
                        char head[48]; std::snprintf(head, sizeof head, "[iop]   word %zu -> 0x%08X: \"", i / 4, w);
                        emit(head + text + "\"\n");
                    } else {
                        // Not text: show the start of the block it points at (hex + printable chars).
                        for (uint32_t row = 0; row < 0x60; row += 16) {
                            char line[160];
                            int n2 = std::snprintf(line, sizeof line, "[iop]   word %zu -> %08X:", i / 4, w + row);
                            std::string ascii;
                            for (uint32_t k = 0; k < 16; k += 4) {
                                uint32_t x = bus_.read32(w + row + k);
                                n2 += std::snprintf(line + n2, sizeof line - n2, " %08X", x);
                                for (int b = 0; b < 4; ++b) {
                                    char c = static_cast<char>((x >> (8 * b)) & 0xFF);
                                    ascii += (c >= 0x20 && c <= 0x7E) ? c : '.';
                                }
                            }
                            emit(std::string(line) + "  " + ascii + "\n");
                        }
                    }
                }
                std::string text;                                  // text inside the payload itself
                for (uint8_t c : lastRpcPayload_) {
                    if (c >= 0x20 && c <= 0x7E) text += static_cast<char>(c);
                    else { if (text.size() >= 4) break; text.clear(); }
                }
                if (text.size() >= 4) emit("[iop]   text: \"" + text + "\"\n");
            }
        }
        uint32_t svcBuffer = 0;
        for (const auto& sv : iopServices_) if (sv.server == server) svcBuffer = sv.buffer;
        if (svcBuffer != lastRpcPayloadDest_) lastRpcPayload_.clear();
        if (const double takes = cdCommandSeconds(sid, fn); takes >= 0) {
            const uint64_t from = cdJobs_.empty() ? now() : std::max(now(), cdJobs_.back().due);
            cdJobs_.push_back({from + static_cast<uint64_t>(takes * 59.94 * kCyclesPerFrame), sid, fn, recv, recvSize, server,
                               {bus_.read32(src + 0x10), bus_.read32(src + 0x14), bus_.read32(src + 0x18), bus_.read32(src + 0x1C)},
                               std::move(lastRpcPayload_), note, false});
            lastRpcPayload_.clear();
            lastRpcPayloadDest_ = 0;
            return;
        }
        if (recv && recvSize && recvSize <= 0x10000)
            for (uint32_t i = 0; i < recvSize; i += 4) bus_.write32(recv + i, 0);
        iopRpcCall(sid, fn, recv, recvSize);
        noteRpcDone(note, recv, recvSize);
        lastRpcPayload_.clear();
        lastRpcPayloadDest_ = 0;
        queueIopReply(0x80000008, {bus_.read32(src + 0x10), bus_.read32(src + 0x14), bus_.read32(src + 0x18),
                                   bus_.read32(src + 0x1C), 0x8000000Au, server, 0, 0});
        return;
    }
    if (cid == 0x80000003 && size >= 24) {
        // RESET: { header, int size, int mode, char arg[80] } - reboot the IOP with
        // the given module image (usually an IOPRP image from the game disc).
        std::string image;
        const uint32_t len = std::min<uint32_t>(bus_.read32(src + 16), 79);
        for (uint32_t i = 0; i < len && 24 + i < size; ++i) {
            char c = static_cast<char>(bus_.read8(src + 24 + i));
            if (!c) break;
            image += c;
        }
        iopReboot(image);
        return;
    }
    if (cid == 0x80000001 && size >= 24) { if (iopk_) iopk_->setSreg(bus_.read32(src + 16), bus_.read32(src + 20)); return; }
    if (iopActive_ && !(cid & 0x80000000u)) {
        std::vector<uint32_t> words(std::min<uint32_t>(size, 128) / 4);
        for (size_t i = 0; i < words.size(); ++i) words[i] = bus_.read32(src + static_cast<uint32_t>(i) * 4);
        if (iopk_->commandFromEe(cid, words)) return;
    }
    if (std::find(sifSeenCommands_.begin(), sifSeenCommands_.end(), cid) != sifSeenCommands_.end()) return;
    sifSeenCommands_.push_back(cid);
    static const struct { uint32_t id; const char* name; } names[] = {
        {0x80000000, "change SADDR"}, {0x80000001, "set SREG"}, {0x80000002, "init command system"},
        {0x80000003, "reset IOP"}, {0x80000008, "RPC end"}, {0x80000009, "RPC bind (connect to an IOP service)"},
        {0x8000000A, "RPC call"}, {0x8000000C, "RPC read data"},
    };
    const char* name = "unknown";
    for (const auto& n : names) if (n.id == cid) name = n.name;
    std::snprintf(buf, sizeof buf, "[sif] EE -> IOP command 0x%08X (%s), the IOP isn't emulated yet\n", cid, name);
    emit(buf);
}

// The game asked for an IOP reboot. The IOP's "ready" flags drop, and come back
// after a short, plausible delay; the game then sets up SIF commands again.
void System::iopReboot(const std::string& image) {
    char buf[200];
    std::snprintf(buf, sizeof buf, "[iop] IOP reboot requested%s%s\n", image.empty() ? "" : " with image: ",
                  image.c_str());
    emit(buf);
    sifSmflg_ = 0;
    eeCmdBuffer_ = 0;                  // the EE re-sends INIT_CMD after the reboot
    iopReplies_.clear();
    iopRebootDoneAt_ = now() + 2 * kCyclesPerFrame;
    if (iopk_) iopk_->reset();          // modules loaded before the reboot are gone
    for (Pad& p : pads_) p = Pad{};     // PADMAN too: the game may use its buffers for something else now
    padStatBuf_ = 0;
    realPadman_ = false;
    iopActive_ = false;
    iopServices_.erase(std::remove_if(iopServices_.begin(), iopServices_.end(),
                                      [](const IopService& s) { return s.server < 0x00200000u; }), iopServices_.end());
    bindRetries_.clear();
}

void System::iopTick() {
    if (tray_.state != DiscTray::Ready) trayTick();
    if (iopRebootDoneAt_ && now() >= iopRebootDoneAt_) {
        iopRebootDoneAt_ = 0;
        sifSmflg_ |= 0x10000 | 0x20000 | 0x40000;      // SIFINIT | CMDINIT | BOOTEND
        emit("[iop] IOP reboot finished (modules from the image aren't run yet)\n");
    }
}

// ---- the recreated IOP

// Modules that drive hardware we emulate at a high level (controllers, memory cards,
// the disc, network, USB...) are answered by the HLE code; every other IRX from the
// game disc (sound drivers, game-specific helpers) runs for real on the IOP.
bool System::runsOnIop(const std::string& path) {
    std::string up;
    for (char c : path) up += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (up.rfind("ROM0:", 0) == 0 || up.rfind("ROM1:", 0) == 0) return false;   // BIOS modules: not on the disc
    const size_t slash = up.find_last_of("\\/:");
    const std::string base = slash == std::string::npos ? up : up.substr(slash + 1);
    static const char* const kHle[] = {
        "SIO2MAN", "MCMAN", "MCSERV", "XMCMAN", "XMCSERV",
        "CDVDMAN", "CDVDFSV", "DEV9", "SMAP", "ENT_", "NETCNF", "EZNETCNF", "NETMAN", "PS2IP", "INET",
        "IOPRP", "DNAS", "USBD", "USBKB", "USBMOUSE", "LGDEVW", "LGAUD", "MODEM", "ATAD", "HDD", "PFS",
        "FILEIO", "IOMAN", "SIOR", "RMMAN", "SECRMAN", "EESYNC", "UDNL",
    };
    for (const char* m : kHle) if (base.rfind(m, 0) == 0) return false;
    // Games name their modules as they like (.IRX, .MOD, .BIN...), but not the other files below.
    return base.find(".IMG") == std::string::npos && base.find(".ELF") == std::string::npos;
}

// Services the HLE code answers itself; anything else belongs to a module on the IOP.
bool System::hleService(uint32_t sid) const {
    switch (sid) {
    case 0x80000100: case 0x80000101: case 0x8000010F: case 0x8000011F:
        return !realPadman_;
    case 0x80000001: case 0x80000003: case 0x80000006:
    case 0x80000400: case 0x046D046D:
        return true;
    default:
        return (sid & 0xFFFFFFF0u) == 0x80000590u;      // CD/DVD services
    }
}

// Loads an IRX (from the disc, or already in IOP memory) and runs its start
// function to completion, so the loader RPC can reply with the result.
bool System::runIopUntil(const bool& done, const char* what) {
    iopActive_ = true;
    for (int i = 0; i < 400 && !done; ++i) iopk_->run(36864000 / 100);   // up to 4 IOP seconds
    if (!done) emit(std::string("[iop] ") + what + " didn't finish\n");
    return done;
}

void System::setupIopKernel() {
    memcards.eeMemory = [this](uint32_t addr, uint32_t n) { return bus_.hostPointer(addr, n); };
    memcards.log = [this](const std::string& s) { emit(s); };
    iopk_ = std::make_unique<IopKernel>(bus_.iopRam);
    iopk_->remakeReply = [this](const std::vector<uint32_t>& note) { return rpcReply(note); };
    iopk_->dmaLogLimit = spuDmaLogLimit;
    iopk_->trace = [this](const std::string& m) { if (rpcTracing()) emit("[rpc f" + std::to_string(vblanks_) + "] " + m + "\n"); };
    iopk_->log = [this](const std::string& s) { emit(s); };
    iopk_->eeMemory = [this](uint32_t addr, uint32_t n) { dmaWatch("IOP access", addr, n, 0); return bus_.hostPointer(addr & 0x1FFFFFFF, n); };
    iopk_->readSectors = [this](uint32_t lsn, uint32_t n, uint8_t* out) { return disc_ && disc_->readSectors(lsn, n, out); };
    iopk_->readSectorAs = [this](uint32_t lsn, uint32_t bytes, uint8_t* out) { return disc_ && disc_->readAs(lsn, bytes, out); };
    iopk_->tableOfContents = [this] {
        return disc_ ? disc_->tableOfContents(iso_ && iso_->dualLayer(), iso_ ? iso_->layer1Start() : 0) : std::vector<uint8_t>();
    };
    iopk_->discType = disc_ && !disc_->isDvd() ? 0x12 : 0x14;
    iopk_->tray = &tray_;
    if (const char* real = std::getenv("PS2_DISC_REAL"); real && *real == '1') drive_.likeConsole = true;    // for tests
    if (const char* own = std::getenv("PS2_REAL_PADMAN"); own && *own == '1') padDriver_ = 1;            // for tests
    iopk_->drive.likeConsole = drive_.likeConsole;
    iopk_->setFieldCycles(static_cast<uint32_t>(cyclesPerFrame() / 8));
    iopk_->dualLayer = iso_ && iso_->dualLayer();
    iopk_->sio2.readPad = [this](int port, uint32_t& buttons, uint32_t& sticks) {
        buttons = padButtons(port);
        sticks = padSticks(port);
        return padThere(port);
    };
    iopk_->sio2.readPresses = [this](int port, uint8_t* out) { padPresses(port, out); };
    iopk_->sio2.motors = [this](int port, uint32_t v) { padMotors[port].store(v, std::memory_order_relaxed); };
    iopk_->sio2.cardFile = [this](int slot) { return memcards.rawFile(slot); };
    memcards.onInsert = [this](int slot) { if (iopk_) iopk_->sio2.cards[slot & 1].renew(); };
    // Games may load their drivers under any file name, or from memory: go by the name inside.
    iopk_->hostProvides = [this](const std::string& name, uint32_t version) {
        static const char* const kBuiltIn[] = {
            "sio2man", "mtapman", "mcman", "xmcman", "mcserv", "cdvd_driver", "cdvd_ee_driver", "dev9", "usb_driver", "usbd",
            "secrman", "rmman", "dbcman", "io/file_manager", "iox/file_manager", "fileio", "loadmodulebyee", "atad", "hdd", "pfs", "ps2ip",
            "smap", "netman", "inet", "syncee", "rebootbyee",
        };
        // The built-in controller driver does what versions 4.x do. Any other runs as it is on the disc,
        // so that the library in the game finds what it expects.
        if (name.rfind("padman", 0) == 0 || name.rfind("xpadman", 0) == 0) {
            realPadman_ = padDriver_ == 1 || (version >> 8) != 4;
            return !realPadman_;
        }
        for (const char* m : kBuiltIn) if (name.rfind(m, 0) == 0) return true;
        return false;
    };
    iopk_->layer1Start = iso_ ? iso_->layer1Start() : 0;
    iopk_->findFile = [this](const std::string& path, uint32_t& lsn, uint32_t& size) {
        DiscFile f;
        if (!iso_ || !iso_->find(path, &f) || f.isDirectory) return false;
        lsn = f.lba; size = f.size;
        return true;
    };
    iopk_->sendToEe = [this](const std::vector<uint32_t>& p) {
        if (p.size() < 4) return;
        if (rpcTracing()) {
            std::string l = "[rpc f" + std::to_string(vblanks_) + "] IOP->EE cmd";
            char b[16];
            for (size_t i = 2; i < p.size() && i < 12; ++i) { std::snprintf(b, sizeof b, " %08X", p[i]); l += b; }
            emit(l + "\n");
        }
        // As the module made it, the header's fourth word (free for its own use) too: RAD's sound driver
        // (The Incredible Hulk) says there what the message is, and the game waited for it for ever.
        iopReplies_.push_back(p);
        if (!(p[0] & 0xFF)) iopReplies_.back()[0] = static_cast<uint32_t>(p.size() * 4);
    };
}

// Loads one of the game's own IOP modules and runs its start function to completion.
bool System::loadIopModule(const std::string& path, const std::string& args, int32_t* id, int32_t* result) {
    DiscFile f;
    std::vector<uint8_t> image;
    if (!iso_ || !iso_->find(path, &f) || !iso_->readFile(f, &image)) {
        emit("[iop] couldn't read " + path + " from the disc\n");
        return false;
    }
    std::string shown;
    for (char c : args) shown += c ? c : ' ';
    emit("[iop] game loads IOP module " + path + (shown.empty() ? "" : " with \"" + shown + "\"") + " (runs for real)\n");
    bool done = false;
    const size_t slash = path.find_last_of("\\/:");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    if (name.size() > 2 && name.substr(name.size() - 2) == ";1") name.resize(name.size() - 2);
    iopk_->argv0 = path;
    if (!iopk_->loadModule(name, image, args, [&](int32_t i, int32_t r) { done = true; *id = i; *result = r; })) return false;
    return runIopUntil(done, "module start");
}

const System::IopService& System::iopService(uint32_t sid) {
    for (const auto& sv : iopServices_) if (sv.sid == sid) return sv;
    // Made-up IOP addresses: they only need to be nonzero and distinct per service.
    const uint32_t n = static_cast<uint32_t>(iopServices_.size());
    iopServices_.push_back({sid, 0x01F00000u + n * 0x100, 0x01E00000u + n * 0x1000});   // outside IOP RAM, never real
    return iopServices_.back();
}

void System::padPresses(int port, uint8_t out[12]) const {
    static constexpr int order[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};      // right left up down, shapes, L1 R1 L2 R2
    const uint32_t buttons = padButtons(port);
    for (int i = 0; i < 12; ++i) {
        const uint8_t v = padPressure[port][order[i]].load(std::memory_order_relaxed);
        out[i] = !(buttons >> order[i] & 1) ? 0 : v ? v : 0xFF;
    }
}

// High-level versions of the IOP services games use during start-up.
// Controllers: like PADMAN on the IOP, write each open port's state into its EE
// buffer once per frame (two 128-byte halves, the newer one has the larger frame).
void System::padUpdate() {
    ++padFrame_;
    for (int port = 0; port < 2; ++port) {
        Pad& p = pads_[port];
        const uint32_t buttons = padButtons(port);
        for (const uint32_t area : p.tapArea) if (area) {                 // a multitap's slots: nothing there
            const uint32_t block = p.old ? 64 : 128, base = area + ((padFrame_ & 1) ? block : 0);
            for (uint32_t i = 0; i < block; i += 4) bus_.write32(base + i, 0);
            bus_.write32(base + (p.old ? 0 : 88), padFrame_);
        }
        if (!p.open || !p.area) continue;
        const uint32_t block = p.old ? 64 : 128, base = p.area + ((padFrame_ & 1) ? block : 0);
        for (uint32_t i = 0; i < block; i += 4) bus_.write32(base + i, 0);
        const bool connected = padThere(port);
        if (!connected) p.analog = p.pressure = false;                    // whatever is plugged in next starts afresh
        uint8_t data[32];
        std::memset(data, 0xFF, sizeof data);
        const uint8_t mode = !p.analog ? 0x41 : p.pressure ? 0x79 : 0x73;
        data[0] = 0; data[1] = mode;
        data[2] = static_cast<uint8_t>(~buttons); data[3] = static_cast<uint8_t>(~buttons >> 8);
        const uint32_t sticks = padSticks(port);
        for (int i = 0; i < 4; ++i) data[4 + i] = static_cast<uint8_t>(sticks >> (8 * i));
        padPresses(port, data + 8);
        const uint32_t length = 2 + (mode & 0xF) * 2;
        if (p.old) {                                                     // { frame, state, request state, ok, -, data[32], length, ... }
            for (int i = 0; i < 32; ++i) bus_.write8(base + 8 + i, data[i]);
            bus_.write32(base, padFrame_);
            bus_.write8(base + 4, connected ? 6 : 0);                     // STABLE / DISCONNECTED
            bus_.write8(base + 6, 1);
            bus_.write32(base + 40, connected ? length : 0);
            bus_.write8(base + 45, 2); bus_.write8(base + 46, 3);         // can be configured; DualShock 2
            continue;
        }
        // Byte for byte what PADMAN 4.21 leaves here for a DualShock 2 (compared with the driver itself).
        // Crash Twinsanity sets the controller up again and again without the list of pressure buttons.
        for (int i = 0; i < 20; ++i) bus_.write8(base + i, data[i]);
        bus_.write32(base + 88, padFrame_);
        bus_.write8(base + 114, 1);                                       // currentTask
        if (!connected) continue;
        for (int i = 0; i < 6; ++i) bus_.write8(base + 40 + i, p.align[i]);
        bus_.write8(base + 46, 6);
        bus_.write32(base + 48, 0x0A000201);                              // motor 0: function, second function, size, current
        bus_.write32(base + 52, 0x14010101);                              // motor 1
        bus_.write32(base + 64, 0x00010002);                              // both at once
        bus_.write16(base + 80, 4); bus_.write16(base + 82, 7);           // modes: digital, DualShock
        bus_.write32(base + 96, 32);                                      // length
        bus_.write8(base + 100, 2);                                       // modeConfig: 2 = modes can be changed (DualShock); 1 would mean a fixed-mode pad
        bus_.write8(base + 101, mode);                                    // modeCurId
        bus_.write8(base + 102, 3);                                       // model: DualShock 2
        bus_.write8(base + 103, 1);                                       // buttonDataReady
        bus_.write8(base + 104, 2);                                       // nrOfModes
        bus_.write8(base + 105, p.analog ? 1 : 0);                        // modeCurOffs
        bus_.write8(base + 106, 2);                                       // actuators
        bus_.write8(base + 107, 1);                                       // combinations of them
        bus_.write8(base + 108, p.pressure ? 1 : 0);
        bus_.write8(base + 109, p.analog ? 1 : 0);
        bus_.write8(base + 110, p.lock);
        bus_.write8(base + 112, 6);                                       // state: STABLE (request state 0: COMPLETE)
        if (p.analog) { bus_.write16(base + 121, 0xFFFF); bus_.write8(base + 123, 3); }   // values a poll can report: 18
    }
    if (padStatBuf_) {
        const uint32_t base = padStatBuf_ + ((padFrame_ & 1) ? 128 : 0);
        bus_.write32(base, padFrame_);
        bus_.write32(base + 4, pads_[0].open ? 1 : 0);
        bus_.write32(base + 8, pads_[1].open && padThere(1) ? 1 : 0);
    }
}

bool System::iopRpcCall(uint32_t sid, uint32_t fn, uint32_t recv, uint32_t recvSize) {
    auto payload32 = [&](size_t off) -> uint32_t {
        if (off + 4 > lastRpcPayload_.size()) return 0;
        uint32_t v; std::memcpy(&v, &lastRpcPayload_[off], 4); return v;
    };
    auto payloadString = [&](size_t off) {
        std::string out;
        for (size_t i = off; i < lastRpcPayload_.size() && lastRpcPayload_[i]; ++i) out += static_cast<char>(lastRpcPayload_[i]);
        return out;
    };
    auto reply32 = [&](uint32_t off, uint32_t v) { if (recv && off + 4 <= recvSize) bus_.write32(recv + off, v); };

    switch (sid) {
    case 0x80000003:                                    // IOP heap
        if (fn == 1 && iopk_) {                         // alloc(size) -> address, from the IOP kernel's memory
            reply32(0, iopk_->allocMemory(payload32(0)));
            return true;
        }
        if (fn == 2 && iopk_) { iopk_->freeMemory(payload32(0)); reply32(0, 0); return true; }
        if (fn == 3 && iopk_) {                         // load a file into it: { address; char path[252] }
            DiscFile f;
            std::vector<uint8_t> data;
            const uint32_t at = payload32(0) & 0x1FFFFF;
            const bool ok = iso_ && iso_->find(payloadString(4), &f) && iso_->readFile(f, &data, 2u << 20) && at + data.size() <= bus_.iopRam.size();
            if (ok) std::copy(data.begin(), data.end(), bus_.iopRam.begin() + at);
            else emit("[iop] couldn't load " + payloadString(4) + " into IOP memory\n");
            reply32(0, ok ? 0 : static_cast<uint32_t>(-1));
            return true;
        }
        if (fn == 4 && iopk_) {                         // AllocSysMemory: { size, where (lowest / highest / at the address), address }
            const uint32_t at = iopk_->allocMemory(payload32(0), static_cast<int>(payload32(4)), payload32(8) & 0x1FFFFF);
            if (!at) emit("[iop] no room for " + std::to_string(payload32(0)) + " bytes of IOP memory\n");
            reply32(0, at);
            return true;
        }
        if (fn == 5 && iopk_) { iopk_->freeMemory(payload32(0)); reply32(0, 0); return true; }
        if (fn == 6 && iopk_) { reply32(0, iopk_->maxFreeMemory()); return true; }   // QueryMaxFreeMemSize
        if (fn == 7 && iopk_) { reply32(0, iopk_->totalFreeMemory()); return true; } // QueryTotalFreeMemSize
        if (fn == 1) {                                  // alloc(size) -> address
            uint32_t size = (payload32(0) + 63) & ~63u;
            if (!iopHeapNext_) iopHeapNext_ = 0x00100000;
            uint32_t addr = (iopHeapNext_ + size <= 0x001F0000) ? iopHeapNext_ : 0;
            if (addr) iopHeapNext_ += size;
            reply32(0, addr);
            return true;
        }
        if (fn == 2) { reply32(0, 0); return true; }    // free
        return false;
    case 0x80000006:                                    // module loader
        if (fn == 0 || fn == 4) {                       // load module: { int arg_len; int modres; char path[252]; char args[252] }
            std::string path = payloadString(8);
            if (runsOnIop(path)) {
                std::string args;
                const uint32_t argLen = std::min<uint32_t>(payload32(0), 252);
                for (uint32_t i = 0; i < argLen && 260 + i < lastRpcPayload_.size(); ++i) args += static_cast<char>(lastRpcPayload_[260 + i]);
                int32_t id = 0, result = 0;
                if (loadIopModule(path, args, &id, &result)) {
                    reply32(0, static_cast<uint32_t>(id));
                    reply32(4, static_cast<uint32_t>(result));
                    return true;
                }
            }
            if (!path.empty() && std::find(loadedModules_.begin(), loadedModules_.end(), path) == loadedModules_.end()) {
                loadedModules_.push_back(path);
                emit("[iop] game loads IOP module " + path + "\n");
            }
            reply32(0, 0x100 + ++nextModuleId_);        // module id (> 0 means success; apart from real ones)
            reply32(4, 0);                              // module's start result: stays resident
            return true;
        }
        if (fn == 1 || fn == 5) {                       // load a program: { entry; gp; char path[252]; char section[252] } -> { entry, gp }
            uint32_t entry = 0, gp = 0;
            loadElfForGame(payloadString(8), &entry, &gp);
            reply32(0, entry); reply32(4, gp);          // entry 0: couldn't load it
            return true;
        }
        if (fn == 2 || fn == 3) {                       // write / read IOP memory: { address; size kind; value }
            const uint32_t at = payload32(0) & 0x1FFFFF, kind = payload32(4), n = kind == 0 ? 1 : kind == 1 ? 2 : 4;
            uint32_t v = fn == 2 ? payload32(8) : 0;
            if (at + n <= bus_.iopRam.size()) { if (fn == 2) std::memcpy(&bus_.iopRam[at], &v, n); else std::memcpy(&v, &bus_.iopRam[at], n); }
            reply32(0, fn == 2 ? 0 : v);
            return true;
        }
        if (fn == 6) {                                  // load from IOP memory: { void* ptr; int arg_len; char path[252]; char args[252] }
            std::string args;
            const uint32_t argLen = std::min<uint32_t>(payload32(4), 252);
            for (uint32_t i = 0; i < argLen && 260 + i < lastRpcPayload_.size(); ++i) args += static_cast<char>(lastRpcPayload_[260 + i]);
            bool done = false;
            int32_t id = 0, result = 0;
            char buf6[96];
            std::string shown;
            for (char c : args) shown += c >= 0x20 && c < 0x7F ? c : ' ';
            std::snprintf(buf6, sizeof buf6, "[iop] game loads an IOP module from IOP memory 0x%05X with \"", payload32(0));
            emit(buf6 + shown + "\" (runs for real)\n");
            if (iopk_->loadModuleAt(payload32(0), args, [&](int32_t i, int32_t r) { done = true; id = i; result = r; }) &&
                runIopUntil(done, "module start")) {
                reply32(0, static_cast<uint32_t>(id));
                reply32(4, static_cast<uint32_t>(result));
            } else reply32(0, static_cast<uint32_t>(-200));   // KE_LINKERR-ish: couldn't load
            return true;
        }
        if (fn == 7) {                                  // stop module: { int id; int arg_len; ... }
            const int id = static_cast<int>(payload32(0));
            bool done = false;
            int32_t result = 0;
            if (iopk_->stopModule(id, [&](int32_t r) { done = true; result = r; }) && runIopUntil(done, "module stop")) {
                reply32(0, static_cast<uint32_t>(id));
                reply32(4, static_cast<uint32_t>(result));
            } else { reply32(0, static_cast<uint32_t>(id)); reply32(4, 1); }   // HLE module: "stopped, removable"
            return true;
        }
        if (fn == 8) {                                  // unload module: { int id }
            iopk_->unloadModule(static_cast<int>(payload32(0)));
            reply32(0, payload32(0));
            return true;
        }
        if (fn == 9) {                                  // search module by name: { ...; char name[] at 8 }
            const int id = iopk_->findModule(payloadString(8));
            reply32(0, static_cast<uint32_t>(id >= 0 ? id : -202));   // KE_UNKNOWN_MODULE
            return true;
        }
        if (fn == 255) {
            // Init replies with the IOP loader's 4-character version. The EE library
            // accepts its own version (e.g. "2800") or "...." (any version), so "...."
            // works whatever SDK the game was built with.
            reply32(0, 0x2E2E2E2Eu);
            return true;
        }
        return false;
    case 0x80000001: {                                  // file I/O (FILEIO): files on the disc
        // Init replies with the module's 4-character version; the EE library refuses
        // to open files unless it matches its own ("2800"...) or is "....".
        if (fn == 255) { reply32(0, 0x2E2E2E2Eu); reply32(4, 0x2E2E2E2Eu); return true; }
        // Two packet layouts exist. The ps2sdk one starts with the arguments. Retail SCE
        // libraries ("2800") start with a 3-word header { semaphore, result address, 4 }:
        // the IOP writes the result to EE memory and the EE waits on that semaphore.
        const uint32_t hdrSema = payload32(0), hdrAddr = payload32(4);
        // The result may be wanted anywhere in the EE's memory: a stack in the scratchpad
        // (Crash Twinsanity) or an uncached address too.
        const uint32_t hdrTop = hdrAddr >> 28;
        const bool eeMemory = (hdrAddr & 0xFFFFC000u) == 0x70000000u ||
                              ((hdrTop == 0 || hdrTop == 2 || hdrTop == 3 || hdrTop == 8 || hdrTop == 0xA) &&
                               (hdrAddr & 0x0FFFFFFFu) >= 0x1000 && (hdrAddr & 0x0FFFFFFFu) < 0x02000000);
        // (ps2sdk's requests are the shorter ones: a write of 4 bytes would look like Sony's header.)
        static constexpr size_t kShort[5] = {0, 4, 16, 32, 12};
        const bool sce = (fn > 4 || lastRpcPayload_.size() > kShort[fn]) && (payload32(8) == 4 || payload32(8) == 8) && hdrSema && hdrSema <= semas_.size() && semas_[hdrSema - 1].used && eeMemory;
        const size_t h = sce ? 12 : 0;
        auto result = [&](int64_t v) {
            // Sony's library gets two answers: this one says that the request was accepted (0 means refused,
            // whatever the result), the result itself goes to the address in the request.
            reply32(0, sce ? 1 : static_cast<uint32_t>(v));
            if (!sce) return;
            bus_.write32(hdrAddr, static_cast<uint32_t>(v));
            if (payload32(8) == 8) bus_.write32(hdrAddr + 4, static_cast<uint32_t>(v >> 32));
            Sema& sm = semas_[hdrSema - 1];
            uint32_t waiter = 0;
            for (uint32_t i = 1; i < threads_.size(); ++i) {
                const Thread& t = threads_[i];
                if (t.used && t.status == kWait && t.waitType == kWaitSema && t.waitId == hdrSema &&
                    (!waiter || t.seq < threads_[waiter].seq)) waiter = i;
            }
            if (waiter) makeReady(waiter);
            else if (sm.max <= 0 || sm.count < sm.max) ++sm.count;
        };
        auto arg = [&](size_t i) { return payload32(h + 4 * i); };
        // A path among the arguments, from word `i` on (some versions put a word more before it).
        auto pathFrom = [&](size_t i, size_t last) {
            for (size_t k = i; k < last; ++k) {
                const std::string s = payloadString(h + 4 * k);
                const size_t colon = s.find(':');
                if (colon != std::string::npos && colon >= 2 && std::all_of(s.begin(), s.end(), [](char c) { return c >= 0x20 && c < 0x7F; })) return s;
            }
            return payloadString(h + 4 * i);
        };
        auto say = [&](const std::string& what) { if (fileLogged_ < 80) { ++fileLogged_; emit("[file] " + what + "\n"); } };
        // What a disc file is like: { mode, attributes, size, three times, upper half of the size }.
        auto writeStat = [&](uint32_t to, const DiscFile& f) {
            for (uint32_t i = 0; i < 40; i += 4) bus_.write32(to + i, 0);
            bus_.write32(to, f.isDirectory ? 0x116Du : 0x2124u);           // readable; folders can be entered
            bus_.write32(to + 8, f.size);
            for (uint32_t i = 0; i < 24; ++i) bus_.write8(to + 12 + i, f.date[i & 7]);   // made, read, changed
        };
        auto onDisc = [&](std::string path, DiscFile& f) {
            for (char& ch : path) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (path.compare(0, 5, "cdrom") != 0 || !iso_) return false;
            const std::string rest = path.substr(path.find(':') + 1);
            if (rest.find_first_not_of("\\/.;1") == std::string::npos) { f = iso_->root(); f.isDirectory = true; return true; }
            return iso_->find(path, &f);
        };
        switch (fn) {
        case 0: {                                       // open(mode, name[256])
            const std::string name = sce ? pathFrom(2, 4) : payloadString(4);
            std::string lower = name;
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            DiscFile f;
            if (std::string rom = romFile(lower); !rom.empty()) {
                const int fd = freeEeFd();
                eeFiles_[fd] = EeFile{0, static_cast<uint32_t>(rom.size()), 0, rom};
                emit("[file] open(\"" + name + "\") ok\n");
                result(fd);
                return true;
            }
            const bool cd = lower.compare(0, 5, "cdrom") == 0;
            if (!cd || !iso_ || !iso_->find(name, &f) || f.isDirectory || (arg(0) & 3) == 2) {
                if (fileLogged_ < 80) { ++fileLogged_; emit("[file] open(\"" + name + "\") failed\n"); }
                result(-2);                             // ENOENT
                return true;
            }
            const int fd = freeEeFd();
            eeFiles_[fd] = EeFile{f.lba, f.size, 0, {}};
            if (fileLogged_ < 80) { ++fileLogged_; emit("[file] open(\"" + name + "\") ok\n"); }
            result(fd);
            return true; }
        case 1:                                         // close(fd)
            result(eeFiles_.erase(static_cast<int>(arg(0))) ? 0 : -9);
            return true;
        case 2: {                                       // read(fd, ptr, size, read_data)
            auto it = eeFiles_.find(static_cast<int>(arg(0)));
            if (it == eeFiles_.end()) { result(-9); return true; }
            EeFile& ef = it->second;
            const uint32_t ptr = arg(1), rd = sce ? 0 : arg(3);
            const uint32_t size = std::min(arg(2), ef.size - std::min(ef.pos, ef.size));
            uint32_t done = 0;
            if (!ef.data.empty()) for (; done < size; ++done) bus_.write8(ptr + done, static_cast<uint8_t>(ef.data[ef.pos + done]));
            std::vector<uint8_t> sector(Disc::kSectorSize);
            while (done < size && disc_) {
                const uint32_t off = ef.pos + done, lba = ef.lba + off / Disc::kSectorSize, in = off % Disc::kSectorSize;
                if (!disc_->readSectors(lba, 1, sector.data())) break;
                const uint32_t n = std::min(size - done, Disc::kSectorSize - in);
                dmaWatch("file read", ptr + done, n, lba);
                if (uint8_t* p = bus_.hostPointer(ptr + done, n)) std::memcpy(p, sector.data() + in, n);
                else for (uint32_t k = 0; k < n; ++k) bus_.write8(ptr + done + k, sector[in + k]);
                done += n;
            }
            ef.pos += done;
            if (rd) for (uint32_t k = 0; k < 16; k += 4) bus_.write32(rd + k, 0);   // nothing left for the EE to fix up
            result(static_cast<int32_t>(done));
            return true; }
        case 4: {                                       // lseek(fd, offset, whence)
            auto it = eeFiles_.find(static_cast<int>(arg(0)));
            if (it == eeFiles_.end()) { result(-9); return true; }
            EeFile& ef = it->second;
            const int64_t base = arg(2) == 1 ? ef.pos : arg(2) == 2 ? ef.size : 0;
            const int64_t np = base + static_cast<int32_t>(arg(1));
            ef.pos = static_cast<uint32_t>(std::max<int64_t>(0, np));
            result(static_cast<int32_t>(ef.pos));
            return true; }
        case 3:                                         // write(fd, ptr, size): text to the console
            if (arg(0) == 1 || arg(0) == 2) {
                std::string text;
                for (uint32_t i = 0; i < std::min<uint32_t>(arg(2), 1u << 20); ++i) text += static_cast<char>(bus_.read8(arg(1) + i));
                consoleText(text);
            }
            result(arg(0) == 1 || arg(0) == 2 ? static_cast<int32_t>(arg(2)) : -9);
            return true;
        case 19: {                                      // lseek64(fd, -, 64-bit offset, whence)
            auto it = eeFiles_.find(static_cast<int>(arg(0)));
            if (it == eeFiles_.end()) { result(-9); return true; }
            EeFile& ef = it->second;
            const uint32_t lo = arg(sce ? 1 : 2), whence = arg(sce ? 3 : 4);
            const int64_t base = whence == 1 ? ef.pos : whence == 2 ? ef.size : 0;
            const int64_t off = static_cast<int64_t>(static_cast<uint64_t>(arg(sce ? 2 : 3)) << 32 | lo);
            ef.pos = static_cast<uint32_t>(std::clamp<int64_t>(base + off, 0, ef.size));
            result(ef.pos);
            return true; }
        case 12: {                                      // getstat(buffer, name)
            const std::string name = pathFrom(1, 3);
            DiscFile f;
            const bool ok = onDisc(name, f);
            say("getstat(\"" + name + (ok ? "\") ok" : "\") failed"));
            if (ok && arg(0)) {
                writeStat(arg(0), f);
                if (sce) for (uint32_t i = 40; i < 64; i += 4) bus_.write32(arg(0) + i, 0);
            }
            result(ok ? 0 : -2);                        // (the disc's driver says 1, IOMAN makes 0 of any success; Shadow of the Colossus checks)
            return true; }
        case 9: {                                       // dopen(name)
            const std::string name = pathFrom(0, 3);
            DiscFile f;
            const bool ok = onDisc(name, f) && f.isDirectory;
            say("dopen(\"" + name + (ok ? "\") ok" : "\") failed"));
            if (!ok) { result(-2); return true; }
            const int fd = freeEeFd();
            eeDirs_[fd] = EeDir{iso_->list(f), 0};
            result(fd);
            return true; }
        case 10:                                        // dclose(fd)
            result(eeDirs_.erase(static_cast<int>(arg(0))) ? 0 : -9);
            return true;
        case 11: {                                      // dread(fd, { stat, name[256], - }): 0 at the end
            auto it = eeDirs_.find(static_cast<int>(arg(0)));
            if (it == eeDirs_.end()) { result(-9); return true; }
            EeDir& d = it->second;
            if (d.next >= d.files.size()) { result(0); return true; }
            const DiscFile& f = d.files[d.next++];
            const uint32_t to = arg(1), nameAt = to + (sce ? 64 : 40);      // Sony's stat ends with six words more
            if (to) {
                writeStat(to, f);
                for (uint32_t i = 40; i < nameAt - to; i += 4) bus_.write32(to + i, 0);
                for (uint32_t i = 0; i < 256; ++i) bus_.write8(nameAt + i, i < 255 && i < f.name.size() ? static_cast<uint8_t>(f.name[i]) : 0);
            }
            result(1);                                  // one more
            return true; }
        default:
            if (std::find(fileCallsLogged_.begin(), fileCallsLogged_.end(), fn) == fileCallsLogged_.end()) {
                fileCallsLogged_.push_back(fn);
                say("call " + std::to_string(fn) + " isn't possible on a disc (\"" + pathFrom(0, 4) + "\")");
            }
            result(-1);                                 // write / ioctl / ... on a read-only disc
            return true;
        }
    }
    case 0x80000100:                                    // controllers (PADMAN.IRX): command in the first word
    case 0x80000101: case 0x8000010F: case 0x8000011F: {
        if (fn != 1) return false;
        // The console's own PADMAN (rom0:PADMAN) has other command numbers and a smaller state block.
        const bool old = (payload32(0) & 0xFFFFFFF0u) == 0x80000100u;
        static const uint8_t kOldCommands[16] = {0x01, 0, 0x82, 0x83, 0x84, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0};
        const uint32_t cmd = old ? kOldCommands[payload32(0) & 15] : payload32(0), port = payload32(4) & 1;
        auto result = [&](uint32_t v) { reply32(12, v); reply32(16, v); reply32(20, v); };
        // Slots 1 to 3 of a port are a multitap's. A game for four players opens them all (Ratchet & Clank):
        // each has a buffer of its own, where nothing is plugged in. Slot 0 is the controller.
        if (payload32(8) != 0 && ((cmd >= 0x06 && cmd <= 0x0B) || cmd == 0x01 || cmd == 0x0E || (cmd >= 0x82 && cmd <= 0x84))) {
            const uint32_t slot = payload32(8);
            if (slot > 3) { result(0); return true; }
            if (cmd == 0x01) {
                pads_[port].tapArea[slot - 1] = payload32(16) & (old ? 0x01FFFFF0u : 0x01FFFFC0u);
                pads_[port].old = old;
                reply32(12, 1);
                reply32(20, 0x00009000 + port * 0x100 + slot * 0x40);
                padUpdate();
            } else {
                if (cmd == 0x0E) pads_[port].tapArea[slot - 1] = 0;
                result(cmd == 0x0E ? 1 : 0);
            }
            return true;
        }
        switch (cmd) {
        case 0x01:                                      // open port: pad data goes to the given EE buffer
            pads_[port].open = true;
            pads_[port].area = payload32(16) & (old ? 0x01FFFFF0u : 0x01FFFFC0u);
            pads_[port].old = old;
            pads_[port].analog = false; pads_[port].pressure = false;
            reply32(12, 1);
            reply32(20, 0x00009000 + port * 0x100);     // IOP-side buffer (not used by the EE)
            padUpdate();
            return true;
        case 0x06:                                      // set main mode (digital / analog)
            pads_[port].analog = payload32(12) == 1;
            if (!pads_[port].analog) pads_[port].pressure = false;
            pads_[port].lock = static_cast<uint8_t>(payload32(16));
            result(1);
            return true;
        case 0x07: {                                    // the motors: what goes into the bytes of a poll that drive them
            uint32_t v = 0;
            for (int i = 0; i < 6; ++i) {
                const uint8_t to = pads_[port].align[i], b = static_cast<uint8_t>(payload32(12 + (i & 4)) >> (8 * (i & 3)));
                if (to == 0) v |= (b & 1u) << 8; else if (to == 1) v |= b;
            }
            padMotors[port].store(padThere(port) ? v : 0, std::memory_order_relaxed);
            result(1);
            return true; }
        case 0x08:                                      // which byte of a poll drives which motor
            for (int i = 0; i < 6; ++i) pads_[port].align[i] = static_cast<uint8_t>(payload32(12 + (i & 4)) >> (8 * (i & 3)));
            result(1);
            return true;
        case 0x09: result(0x3FFFF); return true;        // button mask: all buttons, pressure-sensitive
        case 0x0A:                                      // button info: pressure mode on/off
            pads_[port].pressure = payload32(12) != 0;
            result(1);
            return true;
        case 0x82: result(payload32(12) == 0xFFFFFFFFu ? 2 : 1); return true;   // motors: two, both plain
        case 0x83: result(0); return true;              // combinations of motors
        case 0x84: {                                    // modes: { port, slot, what, index }
            const uint32_t what = payload32(12), index = payload32(16), now = pads_[port].analog ? 7 : 4;
            result(what == 1 || what == 2 ? now : what == 3 ? (pads_[port].analog ? 1 : 0)
                 : index == 0xFFFFFFFFu ? 2 : index == 0 ? 4 : index == 1 ? 7 : 0);
            return true; }
        case 0x0C: result(2); return true;              // ports
        case 0x0D: result(1); return true;              // slots per port
        case 0x0E: pads_[port].open = false; padMotors[port].store(0, std::memory_order_relaxed); result(1); return true;   // close
        case 0x0F:                                      // end: nothing is written to the EE any more
            for (Pad& p : pads_) p = Pad{};
            stopMotors();
            padStatBuf_ = 0;
            result(1);
            return true;
        case 0x10:                                      // init: status buffer for open slots
            padStatBuf_ = payload32(16) & 0x01FFFFC0u;
            result(1);
            return true;
        case 0x12: reply32(12, 0x0400); return true;    // padman version: libpad 4.0 checks for major 4
        default: result(1); return true;                // actuators, vref...
        }
    }
    case 0x80000901: case 0x80000902: case 0x80000903:  // multitap: open port, close port, is one there? { port, answer }
        reply32(0, payload32(0));
        reply32(4, sid == 0x80000903 ? 0 : 1);
        return true;
    case 0x80000400: {                                  // memory cards (MCSERV.IRX)
        std::vector<uint8_t> out(recvSize);
        if (!memcards.call(fn, lastRpcPayload_, out)) return false;
        fn = MemoryCards::commandNumber(fn);
        if (fn != 1 && mcLogged_ < 400) {               // every card operation except the constant "is a card there?" polls
            ++mcLogged_;
            int32_t res = 0;
            if (out.size() >= 4) std::memcpy(&res, out.data(), 4);
            std::string name;
            if (fn == 2 || fn == 0x0C || fn == 0x0D || fn == 0x0F)
                for (size_t i = 20; i < lastRpcPayload_.size() && i < 120 && lastRpcPayload_[i]; ++i) name += static_cast<char>(lastRpcPayload_[i]);
            uint32_t w[8] = {};
            for (int k = 0; k < 8 && (k + 1) * 4 <= static_cast<int>(lastRpcPayload_.size()); ++k) std::memcpy(&w[k], &lastRpcPayload_[k * 4], 4);
            char b[300];
            std::snprintf(b, sizeof b, "[mc] f%llu fn %02X (%X %X %X %X %X %X) \"%s\" -> %d\n", static_cast<unsigned long long>(vblanks_), fn,
                          w[0], w[1], w[2], w[3], w[4], w[5], name.c_str(), res);
            emit(b);
        }
        if (recv) for (uint32_t i = 0; i < recvSize; ++i) bus_.write8(recv + i, out[i]);
        return true; }
    case 0x046D046D:                                    // Logitech wheel driver (LGDEVW.IRX); 0x046D is Logitech's USB id
        if (fn == 12) {                                 // lgDevInit: reply carries the driver version
            reply32(4, 0x010B2400);                     // version the game's library checks for; no wheel attached
            return true;
        }
        return false;
    default:
        return cdService(sid, fn, recv, recvSize);
    }
}

const char* System::iopServiceName(uint32_t sid) {
    switch (sid) {
    case 0x80000001: return "file I/O";
    case 0x80000003: return "IOP memory";
    case 0x80000006: return "module loader";
    case 0x80000100: case 0x80000101: case 0x8000010F: case 0x8000011F: return "controllers";
    case 0x80000400: return "memory cards";
    case 0x80000900: case 0x80000901: case 0x80000902: case 0x80000903: return "multitap";
    case 0x80000592: return "CD/DVD init";
    case 0x80000593: return "CD/DVD commands";
    case 0x80000595: return "CD/DVD reads";
    case 0x80000596: return "CD/DVD power button";
    case 0x80000597: return "CD/DVD file search";
    case 0x8000059A: return "CD/DVD drive ready";
    case 0x80000701: return "sound (libsd)";
    case 0x046D046D: return "Logitech wheel";
    default: return (sid & 0xFFFFFFF0u) == 0x80000590u ? "CD/DVD" : "unknown";
    }
}

void System::queueIopReply(uint32_t cid, const std::vector<uint32_t>& payload) {
    std::vector<uint32_t> pkt;
    const uint32_t psize = 16 + static_cast<uint32_t>(payload.size()) * 4;
    pkt.push_back(psize & 0xFF);                        // psize (8 bits) | dsize (24 bits) = 0
    pkt.push_back(0);                                   // dest
    pkt.push_back(cid);
    pkt.push_back(0);                                   // opt
    pkt.insert(pkt.end(), payload.begin(), payload.end());
    iopReplies_.push_back(pkt);
}

// Carries out the drive commands that are due and answers them.
void System::finishCdJobs() {
    while (!cdJobs_.empty() && now() >= cdJobs_.front().due) {
        CdJob j = std::move(cdJobs_.front());
        cdJobs_.pop_front();
        std::swap(lastRpcPayload_, j.payload);                  // (another call's may be waiting there)
        if (j.recv && j.recvSize && j.recvSize <= 0x10000)
            for (uint32_t i = 0; i < j.recvSize; i += 4) bus_.write32(j.recv + i, 0);
        iopRpcCall(j.sid, j.fn, j.recv, j.recvSize);
        std::swap(lastRpcPayload_, j.payload);
        if (j.aborted) cdLastError_ = 1;
        noteRpcDone(j.note, j.recv, j.recvSize);
        queueIopReply(0x80000008, {j.head[0], j.head[1], j.head[2], j.head[3], 0x8000000Au, j.server, 0, 0});
    }
}

// Delivers the next IOP reply once the EE has handled the previous one: its SIF0 interrupt bit was acknowledged and
// the channel switched on again (SifSetDChain), which the game's handler does when it has copied the packet out of the
// one buffer there is. Between those two it is still copying: a second packet written over the first then was the first
// one's end, and whoever waited for it did so for ever (Hulk: Ultimate Destruction, in the middle of a mission).
// (A handler that never switches it on is through when no call into the game is left.)
// Called between CPU slices, never mid-syscall.
void System::processIopReplies() {
    if (!cdJobs_.empty()) finishCdJobs();
    if (iopReplies_.empty() || !eeCmdBuffer_ || (dmacStat_ & (1u << 5))) return;
    if (!sif0Ready_ && !userCalls_.empty()) { ++sif0Held; return; }
    sif0Ready_ = false;
    const std::vector<uint32_t> pkt = iopReplies_.front();
    iopReplies_.erase(iopReplies_.begin());
    for (size_t i = 0; i < pkt.size(); ++i) bus_.write32(eeCmdBuffer_ + static_cast<uint32_t>(i) * 4, pkt[i]);
    dmacStat_ |= 1u << 5;                               // SIF0 transfer complete
    deliverPendingIntc();
}

// ---------------------------------------------------------------- syscalls

void System::kernelCall(EE& ee, int32_t n) {
    const int32_t num = std::abs(n);   // negative numbers are the interrupt-safe ("i") variants

    // A syscall whose table entry the game replaced (SetSyscall or a direct patch).
    if (num < 256) {
        const uint32_t entry = bus_.read32(kSyscallTable + static_cast<uint32_t>(num) * 4);
        if (entry != stubFor(num) && entry != 0) {
            // Syscall 8 in the alarm patch never returns: it drops back into the alarm
            // routine that called the game's callback. No return frame for it.
            if (num == 8) {
                cpu_.pc = entry;
                cpu_.nextPc = entry + 4;
                return;
            }
            UserCall call;
            call.saved = saveState();
            call.keepV0 = true;
            userCalls_.push_back(call);
            cpu_.gpr[31].lo = sext(kTrampoline);
            cpu_.pc = entry;
            cpu_.nextPc = entry + 4;
            return;
        }
    }
    builtinSyscall(ee, n);
}

void System::builtinSyscall(EE& ee, int32_t n) {
    auto arg = [&](int i) { return static_cast<uint32_t>(ee.gpr[4 + i].lo); };
    auto ret = [&](uint32_t v) { ee.gpr[2].lo = sext(v); };
    const int32_t num = std::abs(n);

    if (threadSyscall(ee, num)) return;

    auto sema = [&](uint32_t id) -> Sema* {
        if (id == 0 || id > semas_.size() || !semas_[id - 1].used) return nullptr;
        return &semas_[id - 1];
    };
    auto handlerList = [&](bool dmac, uint32_t cause) -> std::vector<Handler>& {
        return (dmac ? dmacHandlers_ : intcHandlers_)[cause & 15];
    };

    switch (num) {
    case 0x04:                                          // Exit
        ee.requestStop(StopReason::Exit);
        break;

    case 0x02:                                          // SetGsCrt(interlaced, mode, frame)
        // The picture signal starts afresh, with the first field. Games count on it: Budokai Tenkaichi 3 picks the
        // picture its movies are written to by the field right after this; the wrong one, and it is the one shown.
        gsCrt_[0] = arg(0); gsCrt_[1] = arg(1); gsCrt_[2] = arg(2);
        if (iopk_) iopk_->setFieldCycles(static_cast<uint32_t>(cyclesPerFrame() / 8));
        gsCsr_ &= ~(1ull << 13);
        break;

    // ---- other programs
    case 0x06: requestLoadExec(arg(0), arg(1), arg(2)); break;     // LoadExecPS2(path, argc, argv)
    case 0x07: requestExec(arg(0), arg(1), arg(2), arg(3)); break; // ExecPS2(entry, gp, argc, argv)
    case 0x7B:                                          // ExecOSD: back to the console's menu
        ee.requestStop(StopReason::Exit);
        break;

    // ---- alarms, in display lines (newer libraries bring their own version; see deliverPendingIntc)
    case 0x18: case 0x1E: case 0xFC: case 0xFE: ret(setAlarm(arg(0), arg(1), arg(2))); break;
    case 0x19: case 0x1F: case 0xFD: case 0xFF: ret(releaseAlarm(arg(0))); break;

    // ---- interrupts
    case 0x10: case 0x12: {                             // AddIntcHandler / AddDmacHandler(cause, fn, next, arg, flag)
        auto& list = handlerList(num == 0x12, arg(0));
        Handler h{nextHandlerId_++, arg(1), arg(3), static_cast<uint32_t>(ee.gpr[28].lo)};
        // next: 0 = first, -1 = last, else in front of that handler
        const uint32_t next = arg(2);
        list.insert(next == 0 ? list.begin() : std::find_if(list.begin(), list.end(), [&](const Handler& x) { return x.id == next; }), h);
        ret(h.id);
        break; }
    case 0x11: case 0x13: {                             // RemoveIntcHandler / RemoveDmacHandler(cause, id)
        auto& list = handlerList(num == 0x13, arg(0));
        auto it = std::find_if(list.begin(), list.end(), [&](const Handler& h) { return h.id == arg(1); });
        if (it == list.end()) { ret(0xFFFFFFFFu); break; }
        list.erase(it);
        ret(0);
        break; }
    case 0x1A: case 0x1B: case 0x1C: case 0x1D:       // the same four, for use in interrupt handlers
    case 0x14: case 0x15: case 0x16: case 0x17: {     // _EnableIntc / _DisableIntc / _EnableDmac / _DisableDmac
        const int which = num >= 0x1A ? num - 0x1A : num - 0x14;
        uint32_t& mask = which < 2 ? intcMask_ : dmacMask_;
        uint32_t bit = 1u << (arg(0) & 31);
        bool enable = !(which & 1);
        bool changed = enable ? !(mask & bit) : (mask & bit) != 0;
        if (enable) mask |= bit; else mask &= ~bit;
        ret(changed ? 1 : 0);
        if (enable) deliverPendingIntc();
        break; }

    case 0x5C: case 0x5D: case 0x5E: case 0x5F: {       // Enable / Disable one IntcHandler / DmacHandler(cause, id)
        bool found = false;
        for (Handler& h : handlerList(num >= 0x5E, arg(0))) if (h.id == arg(1)) { h.enabled = !(num & 1); found = true; }
        ret(found ? 1 : 0);
        if (found && !(num & 1)) deliverPendingIntc();
        break; }
    case 0x0D: case 0x0E: case 0x0F: ret(0); break;     // SetVTLBRefillHandler, SetVCommonHandler...: only for crashes
    case 0x27: case 0x28: ret(0); break;
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: case 0x80: ret(0); break;   // fine adjustment of the picture's position
    case 0x4B:                                          // GetOsdConfigParam(ptr): English, 4:3, default settings
        bus_.write32(arg(0), 1u << 16);                 // language field: 1 = English
        break;
    case 0x4A:                                          // SetOsdConfigParam
        break;
    case 0x6E: ret(arg(1)); break;                      // SetOsdConfigParam2(data, size, offset)
    case 0x6F:                                          // GetOsdConfigParam2(data, size, offset)
        for (uint32_t i = 0; i < std::min<uint32_t>(arg(1), 128); ++i) bus_.write8(arg(0) + i, 0);
        ret(arg(1));
        break;

    // ---- SIF
    case 0x6B:                                          // SifStopDma
        ret(0);
        break;
    case 0x76:                                          // SifDmaStat: report every transfer as finished
        ret(0xFFFFFFFFu);
        break;
    case 0x77: {                                        // SifSetDma(SifDmaTransfer* list, int count): {src, dest, size, attr}
        uint32_t list = arg(0), count = arg(1);
        for (uint32_t i = 0; i < count && i < 32; ++i) {
            uint32_t e = list + i * 16;
            sifDmaToIop(bus_.read32(e), bus_.read32(e + 4), bus_.read32(e + 8), bus_.read32(e + 12));
        }
        ret(++sifDmaId_);
        break; }
    case 0x78:                                          // SifSetDChain: ready for the next packet
        sif0Ready_ = true;
        break;
    case 0x79:                                          // SifSetReg(index, value)
        setSifReg(arg(0), arg(1));
        ret(0);
        break;
    case 0x7A:                                          // SifGetReg(index)
        ret(sifReg(arg(0)));
        break;

    // ---- start-up, heap
    case 0x3C: {                                        // InitMainThread(gp, stack, stack_size, args, root)
        uint32_t stack = arg(1), size = arg(2);
        uint32_t base = (stack == 0xFFFFFFFFu) ? Bus::kRamSize - size : stack;
        stackBase_ = base;
        // Hand the program its arguments: { int argc; char* argv[16]; char payload[256]; }
        if (uint32_t args = arg(3)) {
            uint32_t argc = 0, payload = args + 4 + 16 * 4, used = 0;
            for (const std::string& a : bootArgs_) {
                if (argc == 16 || used + a.size() + 1 > 256) break;
                bus_.write32(args + 4 + argc * 4, payload + used);
                for (char c : a) bus_.write8(payload + used++, static_cast<uint8_t>(c));
                bus_.write8(payload + used++, 0);
                ++argc;
            }
            bus_.write32(args, argc);
        }
        ret(base + size);
        break; }
    case 0x3D: {                                        // InitHeap(start, size)
        uint32_t start = arg(0), size = arg(1);
        heapEnd_ = size == 0xFFFFFFFFu ? stackBase_ : start + size;
        ret(heapEnd_);
        break; }
    case 0x3E:                                          // EndOfHeap
        ret(heapEnd_);
        break;

    // ---- semaphores. Ids start at 1. There are no threads yet, so a wait that
    // would block just returns (and is reported once).
    case 0x40: {                                        // CreateSema(SemaParam*): {count, max_count, init_count, wait_threads, attr, option}
        uint32_t p = arg(0);
        Sema s;
        s.used = true;
        s.max = static_cast<int32_t>(bus_.read32(p + 4));
        s.init = static_cast<int32_t>(bus_.read32(p + 8));
        s.attr = bus_.read32(p + 16);
        s.option = bus_.read32(p + 20);
        s.count = s.init;
        auto free = std::find_if(semas_.begin(), semas_.end(), [](const Sema& x) { return !x.used; });
        size_t idx;
        if (free != semas_.end()) { idx = free - semas_.begin(); *free = s; }
        else { if (semas_.size() >= 256) { ret(0xFFFFFFFFu); break; } semas_.push_back(s); idx = semas_.size() - 1; }
        ret(static_cast<uint32_t>(idx + 1));
        break; }
    case 0x41: case 0x49:                               // DeleteSema / iDeleteSema: waiting threads are released with an error
        if (Sema* s = sema(arg(0))) {
            s->used = false;
            for (uint32_t i = 1; i < threads_.size(); ++i) {
                Thread& t = threads_[i];
                if (t.used && t.status == kWait && t.waitType == kWaitSema && t.waitId == arg(0)) {
                    t.ctx.gpr[2].lo = sext(0xFFFFFE57u);   // KE_WAIT_DELETE
                    makeReady(i);
                }
            }
            ret(arg(0));
            if (num == 0x41) schedule(); else needResched_ = true;
        } else ret(0xFFFFFFFFu);
        break;
    case 0x42: case 0x43:                               // SignalSema / iSignalSema
        if (Sema* s = sema(arg(0))) {
            uint32_t waiter = 0;                        // first thread that started waiting
            for (uint32_t i = 1; i < threads_.size(); ++i) {
                const Thread& t = threads_[i];
                if (t.used && t.status == kWait && t.waitType == kWaitSema && t.waitId == arg(0) &&
                    (!waiter || t.seq < threads_[waiter].seq)) waiter = i;
            }
            if (waiter) makeReady(waiter);              // its WaitSema returns the semaphore id
            else if (s->max <= 0 || s->count < s->max) ++s->count;
            ret(arg(0));
            if (num == 0x42) schedule(); else needResched_ = true;
        } else ret(0xFFFFFFFFu);
        break;
    case 0x44:                                          // WaitSema
        if (Sema* s = sema(arg(0))) {
            ret(arg(0));
            if (s->count > 0) { --s->count; break; }
            if (!inThreadContext()) { ret(0xFFFFFFFFu); break; }   // can't block inside a handler
            waitingOnSema_ = arg(0);
            blockCurrent(kWaitSema, arg(0));
        } else ret(0xFFFFFFFFu);
        break;
    case 0x45: case 0x46:                               // PollSema / iPollSema
        if (Sema* s = sema(arg(0)); s && s->count > 0) { --s->count; ret(arg(0)); } else ret(0xFFFFFFFFu);
        break;
    case 0x47: case 0x48:                               // ReferSemaStatus / iReferSemaStatus(id, SemaParam*)
        if (Sema* s = sema(arg(0))) {
            uint32_t p = arg(1);
            bus_.write32(p, static_cast<uint32_t>(s->count));
            bus_.write32(p + 4, static_cast<uint32_t>(s->max));
            bus_.write32(p + 8, static_cast<uint32_t>(s->init));
            uint32_t waiting = 0;
            for (const Thread& t : threads_)
                if (t.used && t.status == kWait && t.waitType == kWaitSema && t.waitId == arg(0)) ++waiting;
            bus_.write32(p + 12, waiting);
            bus_.write32(p + 16, s->attr);
            bus_.write32(p + 20, s->option);
            ret(arg(0));
        } else ret(0xFFFFFFFFu);
        break;

    // ---- cache, GS, misc
    case 0x64: case 0x68:                               // FlushCache / iFlushCache
        ret(0);
        break;
    case 0x60: case 0x61: case 0x62: case 0x66: case 0x6A:   // KSeg0, EnableCache, DisableCache, CpuConfig
        ret(0);
        break;
    case 0x63: case 0x67:                               // GetCop0 / iGetCop0(register)
        ret(static_cast<uint32_t>(ee.cop0[arg(0) & 31]));
        break;
    case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: case 0x82:   // TLB: memory is mapped as at start-up
        ret(0);
        break;
    case 0x5A: {                                        // Copy(dest, src, bytes)
        for (uint32_t i = 0; i < std::min<uint32_t>(arg(2), Bus::kRamSize); i += 4) bus_.write32(arg(0) + i, bus_.read32(arg(1) + i));
        ret(arg(0));
        break; }
    case 0x5B:                                          // GetEntryAddress(syscall)
        ret(bus_.read32(kSyscallTable + (arg(0) & 0xFF) * 4));
        break;
    case 0x85: case 0x86:                               // SetMemoryMode / GetMemoryMode: normal
        ret(0);
        break;
    case 0x70:                                          // GsGetIMR
        ee.gpr[2].lo = gsImr_;
        break;
    case 0x71:                                          // GsPutIMR
        gsImr_ = ee.gpr[4].lo;
        break;
    case 0x73:                                          // SetVSyncFlag(int* flag, u64* csr)
        vsyncFlagPtr_ = arg(0);
        vsyncCsrPtr_ = arg(1);
        break;
    case 0x74: {                                        // SetSyscall(index, address)
        // Sony's library also patches the kernel's own code this way, with an index far outside the table
        // (a jump instruction, not a handler). That code isn't here: nothing to patch. Its timer 3 routine,
        // just past the table, is the exception: without it no alarm goes off (Kingdom Hearts sleeps for good).
        const uint32_t index = arg(0), fn = arg(1);
        if (index == 0x12C) alarmRoutine_ = fn;
        if (index > 0xFF) {
            char m[112];
            std::snprintf(m, sizeof m, "[kernel] game patches the kernel at syscall index 0x%X: 0x%08X\n", index, fn);
            emit(m);
            break;
        }
        bus_.write32(kSyscallTable + index * 4, fn ? fn : stubFor(static_cast<int32_t>(index)));
        char buf[96];
        std::snprintf(buf, sizeof buf, "[kernel] game installed its own syscall 0x%X at 0x%08X\n", index, fn);
        emit(buf);
        break; }
    case 0x7C: {                                        // Deci2Call(function, param): development-kit link
        // Retail consoles have no dev-kit link: opening a channel fails, so games
        // skip their debug sends. kputs (0x10) text is copied into our log.
        const uint32_t function = arg(0), param = arg(1);
        if (function == 0x10 && param) {
            uint32_t str = bus_.read32(param);
            std::string text;
            for (uint32_t k = 0; k < 512; ++k) {
                uint8_t c = bus_.read8(str + k);
                if (!c) break;
                text += static_cast<char>(c);
            }
            if (!text.empty()) emit("[tty] " + text + (text.back() == '\n' ? "" : "\n"));
            ret(0);
        } else {
            ret(0xFFFFFFFFu);
        }
        break; }
    case 0x7E:                                          // MachineType: retail
        ret(0);
        break;
    case 0x7F:                                          // GetMemorySize
        ret(Bus::kRamSize);
        break;
    case 0x83: {                                        // FindAddress(start, end, value): first word equal to value
        uint32_t start = arg(0) & ~3u, end = arg(1), value = arg(2), found = 0;
        if (end > start && end - start <= Bus::kRamSize) {
            for (uint32_t a = start; a < end; a += 4) {
                const uint8_t* p = bus_.hostPointer(a, 4);
                if (!p) continue;                       // skip hardware registers
                uint32_t w; std::memcpy(&w, p, 4);
                if (w == value) { found = a; break; }
            }
        }
        ret(found);
        break; }

    default: {
        char buf[80];
        std::snprintf(buf, sizeof buf, "[kernel] syscall 0x%X not emulated yet, returning 0\n",
                      static_cast<unsigned>(static_cast<uint32_t>(n)));
        reportOnce(n, buf);
        ret(0);
        break; }
    }
}

} // namespace ps2
