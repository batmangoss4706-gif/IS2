// The IOP kernel libraries, written on the host. Function numbers are the
// import-table slots used by Sony's libraries (and PS2SDK).
#include "ps2core/iop_kernel.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ps2 {

namespace {
constexpr double kCyclesPerUsec = 36.864;
// IOP kernel error codes
constexpr int32_t KE_OK = 0, KE_ERROR = -1, KE_ILLEGAL_CONTEXT = -100, KE_CPUDI = -102, KE_NO_MEMORY = -400,
                  KE_UNKNOWN_THID = -407, KE_UNKNOWN_SEMID = -408, KE_UNKNOWN_EVFID = -409, KE_DORMANT = -413,
                  KE_NOT_DORMANT = -414, KE_SEMA_ZERO = -419, KE_SEMA_OVF = -420, KE_EVF_COND = -421,
                  KE_EVF_MULTI = -422, KE_EVF_ILPAT = -423;
}

// ---------------------------------------------------------------- printf

std::string IopKernel::format(uint32_t fmtAddr, const std::function<uint32_t()>& nextArg) {
    const std::string f = readString(fmtAddr, 1024);
    std::string out;
    for (size_t i = 0; i < f.size(); ++i) {
        if (f[i] != '%') { out += f[i]; continue; }
        std::string spec = "%";
        ++i;
        while (i < f.size() && std::strchr("-+ #0", f[i])) spec += f[i++];
        if (i < f.size() && f[i] == '*') { spec += std::to_string(static_cast<int32_t>(nextArg())); ++i; }
        while (i < f.size() && (std::isdigit(static_cast<unsigned char>(f[i])) || f[i] == '.')) spec += f[i++];
        while (i < f.size() && (f[i] == 'l' || f[i] == 'h')) ++i;
        if (i >= f.size()) break;
        const char c = f[i];
        char buf[512];
        switch (c) {
        case 'd': case 'i': std::snprintf(buf, sizeof buf, (spec + "d").c_str(), static_cast<int32_t>(nextArg())); out += buf; break;
        case 'u': case 'x': case 'X': case 'o': std::snprintf(buf, sizeof buf, (spec + c).c_str(), nextArg()); out += buf; break;
        case 'p': std::snprintf(buf, sizeof buf, "0x%08X", nextArg()); out += buf; break;
        case 'c': out += static_cast<char>(nextArg()); break;
        case 's': { const uint32_t a = nextArg(); const std::string str = a ? readString(a, 400) : "(null)";
                    std::snprintf(buf, sizeof buf, (spec + "s").c_str(), str.c_str()); out += buf; break; }
        case '%': out += '%'; break;
        default: out += spec; out += c; break;
        }
    }
    return out;
}

// ---------------------------------------------------------------- libraries

void IopKernel::libLoadcore(int fn) {
    switch (fn) {
    case 4: case 5: ret(0); break;                              // FlushIcache / FlushDcache
    case 6: registerExports(arg(0)); ret(KE_OK); break;         // RegisterLibraryEntries
    case 7: ret(KE_OK); break;                                  // ReleaseLibraryEntries
    case 10: registerExports(arg(0)); ret(KE_OK); break;        // RegisterNonAutoLinkEntries
    case 12: ret(0); break;                                     // QueryBootMode
    case 21: ret(0); break;                                     // SetCacheCtrl
    default: unknownCalls_.push_back(fn); ret(0); break;
    }
}

void IopKernel::libSysmem(int fn) {
    switch (fn) {
    case 4: ret(alloc(arg(1), static_cast<int>(arg(0)), arg(2) & 0x1FFFFF)); break;   // AllocSysMemory(type, size, addr)
    case 5: freeMem(arg(0)); ret(0); break;
    case 6: ret(2u * 1024 * 1024); break;                                             // QueryMemSize
    case 7: { uint32_t m = 0; for (const Block& b : blocks_) if (!b.used) m = std::max(m, b.size); ret(m); break; }
    case 8: { uint32_t m = 0; for (const Block& b : blocks_) if (!b.used) m += b.size; ret(m); break; }
    case 9: case 10: {                                                                // QueryBlockTopAddress / Size
        const uint32_t a = arg(0) & 0x1FFFFF;
        uint32_t r = 0;
        for (const Block& b : blocks_) if (a >= b.addr && a < b.addr + b.size) r = fn == 9 ? (b.addr | (b.used ? 0 : 0x80000000u)) : b.size;
        ret(r); break; }
    case 14: {                                                                        // Kprintf
        int n = 1;
        const std::string s = format(arg(0), [&] { return arg(n++); });
        if (log) log("[iop] " + s);
        ret(static_cast<uint32_t>(s.size())); break; }
    default: unknownCalls_.push_back(0x100 | fn); ret(0); break;
    }
}

void IopKernel::libStdio(int fn) {
    switch (fn) {
    case 4: {                                                                         // printf
        int n = 1;
        const std::string s = format(arg(0), [&] { return arg(n++); });
        if (log) log("[iop] " + s);
        ret(static_cast<uint32_t>(s.size())); break; }
    case 6: if (log) log(std::string(1, static_cast<char>(arg(0)))); ret(arg(0)); break;
    case 7: if (log) log("[iop] " + readString(arg(0)) + "\n"); ret(0); break;
    default: ret(0); break;
    }
}

void IopKernel::libThbase(int fn) {
    Thread* c = cur();
    auto find = [&](uint32_t id) -> Thread* {
        if (id == 0) return c;
        auto it = threads_.find(static_cast<int>(id));
        return it == threads_.end() || it->second.state == TS::Dead ? nullptr : &it->second;
    };
    switch (fn) {
    case 4: {                                                   // CreateThread(iop_thread_t*)
        const uint32_t p = arg(0);
        Thread t;
        t.id = nextId_++;
        t.attr = cpu.read32(p); t.option = cpu.read32(p + 4); t.entry = cpu.read32(p + 8);
        t.stackSize = (cpu.read32(p + 12) + 15) & ~15u;
        t.initPrio = t.prio = static_cast<int>(cpu.read32(p + 16));
        t.gp = cpu.gpr[28];
        t.stack = alloc(t.stackSize, 1);
        if (!t.stack) { ret(static_cast<uint32_t>(KE_NO_MEMORY)); break; }
        char buf[96];
        std::snprintf(buf, sizeof buf, "thread %d entry %05X", t.id, t.entry & 0x1FFFFF);
        t.name = buf;
        threads_[t.id] = t;
        ret(static_cast<uint32_t>(t.id)); break; }
    case 5: {                                                   // DeleteThread
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state != TS::Dormant) { ret(static_cast<uint32_t>(KE_NOT_DORMANT)); break; }
        freeMem(t->stack);
        t->state = TS::Dead;
        ret(KE_OK); break; }
    case 6: case 7: {                                           // StartThread(id, arg) / StartThreadArgs(id, argc, argv)
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state != TS::Dormant) { ret(static_cast<uint32_t>(KE_NOT_DORMANT)); break; }
        startThread(*t, arg(1));
        if (fn == 7) t->ctx.gpr[5] = arg(2);
        ret(KE_OK); break; }
    case 8: case 9:                                             // ExitThread / ExitDeleteThread
        if (c) { c->state = fn == 9 ? TS::Dead : TS::Dormant; needResched_ = true; }
        break;
    case 10: case 11: {                                         // TerminateThread
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        for (auto& [id, s] : semas_) s.waiters.erase(std::remove(s.waiters.begin(), s.waiters.end(), t->id), s.waiters.end());
        for (auto& [id, e] : events_) e.waiters.erase(std::remove(e.waiters.begin(), e.waiters.end(), t->id), e.waiters.end());
        t->state = TS::Dormant; t->wait = Wait::None;
        ret(KE_OK); break; }
    case 12: case 13: ret(KE_OK); break;                        // Disable/EnableDispatchThread
    case 14: case 15: {                                         // ChangeThreadPriority(id, prio)
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        t->prio = arg(1) ? static_cast<int>(arg(1)) : t->initPrio;
        t->readySeq = ++readySeq_;
        needResched_ = true;
        ret(KE_OK); break; }
    case 16: case 17:                                           // RotateThreadReadyQueue
        if (c) c->readySeq = ++readySeq_;
        needResched_ = true;
        ret(KE_OK); break;
    case 18: case 19: {                                         // ReleaseWaitThread
        Thread* t = find(arg(0));
        if (!t || t->state != TS::Waiting) { ret(static_cast<uint32_t>(KE_ERROR)); break; }
        for (auto& [id, s] : semas_) s.waiters.erase(std::remove(s.waiters.begin(), s.waiters.end(), t->id), s.waiters.end());
        for (auto& [id, e] : events_) e.waiters.erase(std::remove(e.waiters.begin(), e.waiters.end(), t->id), e.waiters.end());
        makeReady(*t, static_cast<uint32_t>(-418));             // KE_RELEASE_WAIT
        ret(KE_OK); break; }
    case 20:                                                    // GetThreadId
        if (current_ > 0) ret(static_cast<uint32_t>(current_));
        else if (!intrStack_.empty() && intrStack_.front().thread > 0) ret(static_cast<uint32_t>(intrStack_.front().thread));
        else ret(static_cast<uint32_t>(KE_ILLEGAL_CONTEXT));
        break;
    case 22: case 23: {                                         // ReferThreadStatus(id, info)
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        const uint32_t p = arg(1);
        uint32_t status = t->state == TS::Dormant ? 0x10 : t->state == TS::Waiting ? 4 : t->state == TS::Suspended ? 8 : 2;
        if (t->id == current_) status = 1;
        const uint32_t waitType = t->wait == Wait::Sleep ? 1 : t->wait == Wait::Delay ? 2 : t->wait == Wait::Sema ? 3
                                : t->wait == Wait::Event ? 4 : t->wait == Wait::Mbx ? 5 : 0;
        const uint32_t vals[12] = {t->attr, t->option, status, t->entry, t->stack, t->stackSize, t->gp,
                                   static_cast<uint32_t>(t->initPrio), static_cast<uint32_t>(t->prio), waitType,
                                   static_cast<uint32_t>(t->waitId), t->wakeups};
        for (int i = 0; i < 12; ++i) cpu.write32(p + static_cast<uint32_t>(i) * 4, vals[i]);
        ret(KE_OK); break; }
    case 24:                                                    // SleepThread
        if (!c) { ret(static_cast<uint32_t>(KE_ILLEGAL_CONTEXT)); break; }
        ret(KE_OK);
        if (c->wakeups) --c->wakeups; else block(Wait::Sleep, 0);
        break;
    case 25: case 26: {                                         // WakeupThread
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state == TS::Dormant) { ret(static_cast<uint32_t>(KE_DORMANT)); break; }
        if (t->state == TS::Waiting && t->wait == Wait::Sleep) makeReady(*t, KE_OK);
        else ++t->wakeups;
        ret(KE_OK); break; }
    case 27: case 28: {                                         // CancelWakeupThread
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        ret(t->wakeups); t->wakeups = 0; break; }
    case 29: case 30: {                                         // SuspendThread
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state == TS::Ready) { t->state = TS::Suspended; needResched_ = true; }
        ret(KE_OK); break; }
    case 31: case 32: {                                         // ResumeThread
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state == TS::Suspended) makeReady(*t, t->ctx.gpr[2]);
        ret(KE_OK); break; }
    case 33: {                                                  // DelayThread(usec)
        if (!c) { ret(static_cast<uint32_t>(KE_ILLEGAL_CONTEXT)); break; }
        ret(KE_OK);
        c->wakeAt = cycles_ + static_cast<uint64_t>(std::max<uint32_t>(arg(0), 1) * kCyclesPerUsec);
        block(Wait::Delay, 0);
        break; }
    case 34: {                                                  // GetSystemTime(iop_sys_clock_t*)
        notePoll();
        cpu.write32(arg(0), static_cast<uint32_t>(cycles_));
        cpu.write32(arg(0) + 4, static_cast<uint32_t>(cycles_ >> 32));
        ret(KE_OK); break; }
    case 35: case 36: unknownCalls_.push_back(0x200 | fn); ret(KE_OK); break;   // SetAlarm (not yet)
    case 37: case 38: ret(KE_OK); break;
    case 39: {                                                  // USec2SysClock(usec, clk*)
        const uint64_t v = static_cast<uint64_t>(arg(0) * kCyclesPerUsec);
        cpu.write32(arg(1), static_cast<uint32_t>(v)); cpu.write32(arg(1) + 4, static_cast<uint32_t>(v >> 32));
        ret(KE_OK); break; }
    case 40: {                                                  // SysClock2USec(clk*, sec*, usec*)
        const uint64_t v = cpu.read32(arg(0)) | (static_cast<uint64_t>(cpu.read32(arg(0) + 4)) << 32);
        const uint64_t us = static_cast<uint64_t>(v / kCyclesPerUsec);
        cpu.write32(arg(1), static_cast<uint32_t>(us / 1000000)); cpu.write32(arg(2), static_cast<uint32_t>(us % 1000000));
        ret(KE_OK); break; }
    case 41: ret(0); break;
    default: unknownCalls_.push_back(0x200 | fn); ret(0); break;
    }
}

void IopKernel::libThsemap(int fn) {
    auto it = semas_.find(static_cast<int>(arg(0)));
    switch (fn) {
    case 4: {                                                   // CreateSema(iop_sema_t*)
        const uint32_t p = arg(0);
        Sema s{static_cast<int>(cpu.read32(p + 8)), static_cast<int>(cpu.read32(p + 12)), cpu.read32(p), cpu.read32(p + 4), {}};
        const int id = nextId_++;
        semas_[id] = s;
        ret(static_cast<uint32_t>(id)); break; }
    case 5:                                                     // DeleteSema
        if (it == semas_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_SEMID)); break; }
        for (int w : it->second.waiters) makeReady(threads_[w], static_cast<uint32_t>(-425));   // KE_WAIT_DELETE
        semas_.erase(it);
        ret(KE_OK); break;
    case 6: case 7: {                                           // SignalSema / iSignalSema
        if (it == semas_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_SEMID)); break; }
        Sema& s = it->second;
        if (!s.waiters.empty()) {
            const int w = s.waiters.front(); s.waiters.pop_front();
            makeReady(threads_[w], KE_OK);
        } else if (s.count < s.max || s.max <= 0) ++s.count;
        else { ret(static_cast<uint32_t>(KE_SEMA_OVF)); break; }
        ret(KE_OK); break; }
    case 8: {                                                   // WaitSema
        if (it == semas_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_SEMID)); break; }
        ret(KE_OK);
        if (it->second.count > 0) { --it->second.count; break; }
        if (!cur()) { ret(static_cast<uint32_t>(KE_ILLEGAL_CONTEXT)); break; }
        it->second.waiters.push_back(current_);
        block(Wait::Sema, it->first);
        break; }
    case 9:                                                     // PollSema
        if (it == semas_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_SEMID)); break; }
        if (it->second.count > 0) { --it->second.count; ret(KE_OK); } else ret(static_cast<uint32_t>(KE_SEMA_ZERO));
        break;
    case 11: case 12: {                                         // ReferSemaStatus(id, info)
        if (it == semas_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_SEMID)); break; }
        const uint32_t p = arg(1);
        const Sema& s = it->second;
        cpu.write32(p, s.attr); cpu.write32(p + 4, s.option); cpu.write32(p + 8, 0);
        cpu.write32(p + 12, static_cast<uint32_t>(s.max)); cpu.write32(p + 16, static_cast<uint32_t>(s.count));
        cpu.write32(p + 20, static_cast<uint32_t>(s.waiters.size()));
        ret(KE_OK); break; }
    default: unknownCalls_.push_back(0x300 | fn); ret(0); break;
    }
}

void IopKernel::checkEventWaiters(int id) {
    EventFlag& e = events_[id];
    for (auto w = e.waiters.begin(); w != e.waiters.end();) {
        Thread& t = threads_[*w];
        const bool orMode = t.evMode & 1;
        const bool ok = orMode ? (e.bits & t.evBits) != 0 : (e.bits & t.evBits) == t.evBits;
        if (!ok) { ++w; continue; }
        if (t.evResult) cpu.write32(t.evResult, e.bits);
        if (t.evMode & 0x10) e.bits = 0;
        makeReady(t, KE_OK);
        w = e.waiters.erase(w);
    }
}

void IopKernel::libThevent(int fn) {
    auto it = events_.find(static_cast<int>(arg(0)));
    switch (fn) {
    case 4: {                                                   // CreateEventFlag({attr, option, bits})
        const uint32_t p = arg(0);
        const int id = nextId_++;
        events_[id] = EventFlag{cpu.read32(p + 8), cpu.read32(p), cpu.read32(p + 4), {}};
        ret(static_cast<uint32_t>(id)); break; }
    case 5:
        if (it == events_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_EVFID)); break; }
        for (int w : it->second.waiters) makeReady(threads_[w], static_cast<uint32_t>(-425));
        events_.erase(it);
        ret(KE_OK); break;
    case 6: case 7:                                             // SetEventFlag
        if (it == events_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_EVFID)); break; }
        it->second.bits |= arg(1);
        checkEventWaiters(it->first);
        ret(KE_OK); break;
    case 8: case 9:                                             // ClearEventFlag (AND with pattern)
        if (it == events_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_EVFID)); break; }
        it->second.bits &= arg(1);
        ret(KE_OK); break;
    case 10: case 11: {                                         // WaitEventFlag / PollEventFlag(id, bits, mode, *res)
        if (it == events_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_EVFID)); break; }
        const uint32_t bits = arg(1), mode = arg(2), res = arg(3);
        if (!bits) { ret(static_cast<uint32_t>(KE_EVF_ILPAT)); break; }
        EventFlag& e = it->second;
        const bool ok = (mode & 1) ? (e.bits & bits) != 0 : (e.bits & bits) == bits;
        if (ok) {
            if (res) cpu.write32(res, e.bits);
            if (mode & 0x10) e.bits = 0;
            ret(KE_OK); break;
        }
        if (fn == 11) { ret(static_cast<uint32_t>(KE_EVF_COND)); break; }
        Thread* c = cur();
        if (!c) { ret(static_cast<uint32_t>(KE_ILLEGAL_CONTEXT)); break; }
        if (!(e.attr & 2) && !e.waiters.empty()) { ret(static_cast<uint32_t>(KE_EVF_MULTI)); break; }
        c->evBits = bits; c->evMode = mode; c->evResult = res;
        e.waiters.push_back(current_);
        ret(KE_OK);
        block(Wait::Event, it->first);
        break; }
    case 13: case 14: {                                         // ReferEventFlagStatus
        if (it == events_.end()) { ret(static_cast<uint32_t>(KE_UNKNOWN_EVFID)); break; }
        const uint32_t p = arg(1);
        cpu.write32(p, it->second.attr); cpu.write32(p + 4, it->second.option); cpu.write32(p + 8, 0);
        cpu.write32(p + 12, it->second.bits); cpu.write32(p + 16, static_cast<uint32_t>(it->second.waiters.size()));
        ret(KE_OK); break; }
    default: unknownCalls_.push_back(0x400 | fn); ret(0); break;
    }
}

void IopKernel::libIntrman(int fn) {
    switch (fn) {
    case 4: {                                                   // RegisterIntrHandler(irq, mode, handler, arg)
        const int irq = static_cast<int>(arg(0));
        handlers_[irq] = Handler{arg(2), arg(3), cpu.gpr[28], static_cast<int>(arg(1)), false};
        ret(KE_OK); break; }
    case 5: handlers_.erase(static_cast<int>(arg(0))); ret(KE_OK); break;
    case 6: {                                                   // EnableIntr(irq)
        const uint32_t irq = arg(0) & 0xFF;
        if (irq < 64) irqEnabled_ |= 1ull << irq;
        ret(KE_OK); break; }
    case 7: {                                                   // DisableIntr(irq, *res)
        const uint32_t irq = arg(0) & 0xFF;
        const bool was = irq < 64 && (irqEnabled_ & (1ull << irq));
        if (irq < 64) irqEnabled_ &= ~(1ull << irq);
        if (arg(1)) cpu.write32(arg(1), was ? irq : 0);
        ret(was ? KE_OK : static_cast<uint32_t>(-104)); break; }
    case 8: intrEnabled_ = false; ret(KE_OK); break;            // CpuDisableIntr
    case 9: intrEnabled_ = true; ret(KE_OK); break;             // CpuEnableIntr
    case 17: {                                                  // CpuSuspendIntr(int*)
        const bool was = intrEnabled_;
        if (arg(0)) cpu.write32(arg(0), was ? 1 : 0);
        intrEnabled_ = false;
        ret(was ? KE_OK : static_cast<uint32_t>(KE_CPUDI)); break; }
    case 18: intrEnabled_ = arg(0) != 0; ret(KE_OK); break;     // CpuResumeIntr(state)
    case 23: ret(inInterrupt_ ? 1 : 0); break;                  // QueryIntrContext
    case 24: ret(intrStackTop_); break;
    default: unknownCalls_.push_back(0x500 | fn); ret(0); break;
    }
}

void IopKernel::libSysclib(int fn) {
    const uint32_t a0 = arg(0), a1 = arg(1), a2 = arg(2);
    switch (fn) {
    case 6: ret(static_cast<uint32_t>(std::toupper(static_cast<int>(a0 & 0xFF)))); break;
    case 7: ret(static_cast<uint32_t>(std::tolower(static_cast<int>(a0 & 0xFF)))); break;
    case 8: case 9: ret(ctypeTable_); break;                    // look_ctype_table / get_ctype_table
    case 10: { uint32_t r = 0; for (uint32_t i = 0; i < a2; ++i) if (cpu.read8(a0 + i) == (a1 & 0xFF)) { r = a0 + i; break; } ret(r); break; }
    case 11: case 15: {                                         // memcmp / bcmp
        int r = 0;
        for (uint32_t i = 0; i < a2 && !r; ++i) r = static_cast<int>(cpu.read8(a0 + i)) - cpu.read8(a1 + i);
        ret(static_cast<uint32_t>(r)); break; }
    case 12: case 13: {                                         // memcpy / memmove
        if (a2) { std::vector<uint8_t> t(a2); for (uint32_t i = 0; i < a2; ++i) t[i] = cpu.read8(a1 + i);
                  for (uint32_t i = 0; i < a2; ++i) cpu.write8(a0 + i, t[i]); }
        ret(a0); break; }
    case 14: for (uint32_t i = 0; i < a2; ++i) cpu.write8(a0 + i, static_cast<uint8_t>(a1)); ret(a0); break;
    case 16: {                                                  // bcopy(src, dst, n)
        std::vector<uint8_t> t(a2); for (uint32_t i = 0; i < a2; ++i) t[i] = cpu.read8(a0 + i);
        for (uint32_t i = 0; i < a2; ++i) cpu.write8(a1 + i, t[i]);
        ret(0); break; }
    case 17: for (uint32_t i = 0; i < a1; ++i) cpu.write8(a0 + i, 0); ret(0); break;   // bzero
    case 19: {                                                  // sprintf(buf, fmt, ...)
        int n = 2;
        const std::string s = format(a1, [&] { return arg(n++); });
        for (size_t i = 0; i < s.size(); ++i) cpu.write8(a0 + static_cast<uint32_t>(i), static_cast<uint8_t>(s[i]));
        cpu.write8(a0 + static_cast<uint32_t>(s.size()), 0);
        ret(static_cast<uint32_t>(s.size())); break; }
    case 42: {                                                  // vsprintf(buf, fmt, va_list)
        uint32_t ap = a2;
        const std::string s = format(a1, [&] { const uint32_t v = cpu.read32(ap); ap += 4; return v; });
        for (size_t i = 0; i < s.size(); ++i) cpu.write8(a0 + static_cast<uint32_t>(i), static_cast<uint8_t>(s[i]));
        cpu.write8(a0 + static_cast<uint32_t>(s.size()), 0);
        ret(static_cast<uint32_t>(s.size())); break; }
    case 20: {                                                  // strcat
        const std::string s = readString(a0, 4096) + readString(a1, 4096);
        for (size_t i = 0; i <= s.size(); ++i) cpu.write8(a0 + static_cast<uint32_t>(i), i < s.size() ? static_cast<uint8_t>(s[i]) : 0);
        ret(a0); break; }
    case 28: {                                                  // strncat
        std::string b = readString(a1, 4096); if (b.size() > a2) b.resize(a2);
        const std::string s = readString(a0, 4096) + b;
        for (size_t i = 0; i <= s.size(); ++i) cpu.write8(a0 + static_cast<uint32_t>(i), i < s.size() ? static_cast<uint8_t>(s[i]) : 0);
        ret(a0); break; }
    case 21: case 25: case 32: case 26: {                       // strchr / index / strrchr / rindex
        const bool rev = fn == 32 || fn == 26;
        const std::string s = readString(a0, 4096);
        const char c = static_cast<char>(a1);
        size_t p = c == 0 ? s.size() : rev ? s.rfind(c) : s.find(c);
        ret(p == std::string::npos ? 0 : a0 + static_cast<uint32_t>(p)); break; }
    case 22: case 29: {                                         // strcmp / strncmp
        uint32_t n = fn == 29 ? a2 : 0xFFFFFFFFu;
        int r = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t x = cpu.read8(a0 + i), y = cpu.read8(a1 + i);
            if (x != y) { r = x - y; break; }
            if (!x) break;
        }
        ret(static_cast<uint32_t>(r)); break; }
    case 23: {                                                  // strcpy
        const std::string s = readString(a1, 4096);
        for (size_t i = 0; i <= s.size(); ++i) cpu.write8(a0 + static_cast<uint32_t>(i), i < s.size() ? static_cast<uint8_t>(s[i]) : 0);
        ret(a0); break; }
    case 30: {                                                  // strncpy
        const std::string s = readString(a1, a2);
        for (uint32_t i = 0; i < a2; ++i) cpu.write8(a0 + i, i < s.size() ? static_cast<uint8_t>(s[i]) : 0);
        ret(a0); break; }
    case 27: ret(static_cast<uint32_t>(readString(a0, 65536).size())); break;
    case 24: case 33: case 31: {                                // strcspn / strspn / strpbrk
        const std::string s = readString(a0, 4096), set = readString(a1, 256);
        const size_t p = fn == 33 ? s.find_first_not_of(set) : s.find_first_of(set);
        if (fn == 31) ret(p == std::string::npos ? 0 : a0 + static_cast<uint32_t>(p));
        else ret(static_cast<uint32_t>(p == std::string::npos ? s.size() : p));
        break; }
    case 34: {                                                  // strstr
        const std::string s = readString(a0, 65536), n = readString(a1, 4096);
        const size_t p = s.find(n);
        ret(p == std::string::npos ? 0 : a0 + static_cast<uint32_t>(p)); break; }
    case 36: case 38: {                                         // strtol / strtoul(s, end*, base)
        const std::string s = readString(a0, 256);
        char* e = nullptr;
        const long v = fn == 36 ? std::strtol(s.c_str(), &e, static_cast<int>(a2)) : static_cast<long>(std::strtoul(s.c_str(), &e, static_cast<int>(a2)));
        if (a1) cpu.write32(a1, a0 + static_cast<uint32_t>(e - s.c_str()));
        ret(static_cast<uint32_t>(v)); break; }
    case 41: for (uint32_t i = 0; i < a2 / 4; ++i) cpu.write32(a0 + i * 4, a1); ret(a0); break;  // _wmemset
    case 40: for (uint32_t i = 0; i < a2 / 4; ++i) cpu.write32(a0 + i * 4, cpu.read32(a1 + i * 4)); ret(a0); break;
    default: unknownCalls_.push_back(0x600 | fn); ret(0); break;
    }
}

void IopKernel::libSifman(int fn) {
    switch (fn) {
    case 4: case 5: ret(0); break;                              // sceSifDma2Init / sceSifInit
    case 7: {                                                   // sceSifSetDma(SifDmaTransfer_t*, count)
        const uint32_t p = arg(0), n = arg(1);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t src = cpu.read32(p + i * 16), dst = cpu.read32(p + i * 16 + 4);
            const uint32_t size = (cpu.read32(p + i * 16 + 8) + 3) & ~3u;
            uint8_t* ee = eeMemory ? eeMemory(dst, size) : nullptr;
            if (!ee) continue;
            for (uint32_t b = 0; b < size; ++b) ee[b] = cpu.read8(src + b);
        }
        ret(1); break; }
    case 8: ret(static_cast<uint32_t>(-1)); break;              // sceSifDmaStat: finished
    case 10: case 11: ret(0); break;
    case 21: case 23: ret(0x10000); break;                      // MS / SM flags
    case 22: case 24: ret(0); break;
    case 29: ret(1); break;                                     // sceSifCheckInit
    case 30: case 31: case 32: ret(0); break;
    default: unknownCalls_.push_back(0x800 | fn); ret(0); break;
    }
}

void IopKernel::libSifcmd(int fn) {
    switch (fn) {
    case 4: case 5: case 8: case 9: case 14: ret(0); break;     // init / buffers / sceSifInitRpc
    case 6: ret(0); break;                                      // sceSifGetSreg
    case 7: ret(0); break;
    case 10: cmdHandlers_[arg(0)] = CmdHandler{arg(1), arg(2), cpu.gpr[28]}; ret(0); break;   // sceSifAddCmdHandler
    case 11: cmdHandlers_.erase(arg(0)); ret(0); break;
    case 12: case 13: case 28: case 29: {                       // sceSifSendCmd(cid, pkt, psize, src, dst, size)
        const uint32_t cid = arg(0), pkt = arg(1), psize = arg(2) & 0xFF;
        const uint32_t src = arg(3), dst = arg(4), size = arg(5);
        if (size && dst && eeMemory) {
            if (uint8_t* ee = eeMemory(dst, size)) for (uint32_t b = 0; b < size; ++b) ee[b] = cpu.read8(src + b);
        }
        std::vector<uint32_t> words(std::max<uint32_t>(psize, 16) / 4);
        for (size_t i = 0; i < words.size(); ++i) words[i] = cpu.read32(pkt + static_cast<uint32_t>(i) * 4);
        words[0] = psize | (size << 8);
        words[1] = dst;
        words[2] = cid;
        if (sendToEe) sendToEe(words);
        ret(1); break; }
    case 17: {                                                  // sceSifRegisterRpc(sd, sid, func, buf, cfunc, cbuf, qd)
        Server s{arg(0), arg(1), arg(2), arg(3), arg(4), arg(5), arg(6)};
        servers_.erase(std::remove_if(servers_.begin(), servers_.end(), [&](const Server& o) { return o.sid == s.sid; }), servers_.end());
        servers_.push_back(s);
        cpu.write32(s.sd + 0, s.sid);                           // keep the struct looking registered
        if (log) {
            char buf[120];
            std::snprintf(buf, sizeof buf, "[iop] RPC server 0x%08X is up\n", s.sid);
            log(buf);
        }
        ret(0); break; }
    case 15: {                                                  // sceSifBindRpc(client, sid, mode)
        const uint32_t cd = arg(0), sid = arg(1);
        if (const Server* sv = findServer(sid)) {               // a server on the IOP itself
            cpu.write32(cd + 36, sv->sd); cpu.write32(cd + 20, sv->buf); cpu.write32(cd + 24, sv->cbuf);
            ret(0); break;
        }
        // A server on the EE: send RPC_BIND and wait for the EE's RPC_END.
        if (log) {
            char buf[100];
            std::snprintf(buf, sizeof buf, "[iop] binds to EE RPC server 0x%08X\n", sid);
            log(buf);
        }
        cpu.write32(cd + 36, 0);
        const uint32_t id = ++nextRpcId_;
        cpu.write32(cd + 8, id);
        if (sendToEe) sendToEe({0, 0, 0x80000009u, 0, 0, 0, id, cd, sid});
        Thread* c = cur();
        eeCalls_[cd] = EeCall{c ? c->id : 0, true, 0, 0, cpu.gpr[28]};
        ret(0);
        if (c && !(arg(2) & 1)) block(Wait::EeRpc, static_cast<int>(cd));
        break; }
    case 16: {                                                  // sceSifCallRpc(cd, fn, mode, send, ssize, recv, rsize, endf, endp)
        const uint32_t cd = arg(0), fn2 = arg(1), mode = arg(2), send = arg(3), ssize = arg(4);
        const uint32_t recv = arg(5), rsize = arg(6), endf = arg(7), endp = arg(8);
        const uint32_t server = cpu.read32(cd + 36), buf = cpu.read32(cd + 20);
        if (const Server* local = serverByAddr(server)) {       // IOP -> IOP: not expected; answer empty
            (void)local; ret(0); break;
        }
        if (ssize && buf && eeMemory)
            if (uint8_t* ee = eeMemory(buf, ssize)) for (uint32_t i = 0; i < ssize; ++i) ee[i] = cpu.read8(send + i);
        const uint32_t id = ++nextRpcId_;
        cpu.write32(cd + 8, id);
        cpu.write32(cd + 16, fn2);
        if (log && loggedEeCalls_ < 40) {
            ++loggedEeCalls_;
            char b2[160];
            std::snprintf(b2, sizeof b2, "[iop] calls EE server %08X fn %u (%u bytes to %08X, %u back, mode %u)\n",
                          server, fn2, ssize, buf, rsize, mode);
            log(b2);
        }
        // rmode 1: the EE answers with an RPC_END command (rmode 0 would DMA the end packet
        // straight to pkt_addr with no notice); we always want the command.
        if (sendToEe) sendToEe({0, 0, 0x8000000Au, 0, 0, 0, id, cd, fn2, ssize, recv, rsize, 1, server});
        Thread* c = cur();
        eeCalls_[cd] = EeCall{c ? c->id : 0, false, endf, endp, cpu.gpr[28]};
        ret(0);
        if (c && !(mode & 1)) block(Wait::EeRpc, static_cast<int>(cd));
        break; }
    case 18: ret(eeCalls_.count(arg(0)) ? 1 : 0); break;       // sceSifCheckStatRpc: 1 while busy
    case 19: queueThread_[arg(0)] = static_cast<int>(arg(1)); ret(0); break;   // sceSifSetRpcQueue(q, thid)
    case 22: {                                                  // sceSifRpcLoop(q)
        const uint32_t q = arg(0);
        Thread* c = cur();
        if (!c) { ret(0); break; }
        queueThread_[q] = c->id;
        if (!rpcQueues_[q].empty()) serveRpc(q, *c, cpu.save(), true);
        else block(Wait::Rpc, static_cast<int>(q));
        break; }
    case 20: ret(0); break;                                     // sceSifGetNextRequest (none outside RpcLoop)
    case 23: {                                                  // sceSifGetOtherData(rd, src(EE), dst(IOP), size, mode)
        const uint32_t src = arg(1), dst = arg(2), size = arg(3);
        if (uint8_t* ee = eeMemory ? eeMemory(src, size) : nullptr)
            for (uint32_t b = 0; b < size; ++b) cpu.write8(dst + b, ee[b]);
        ret(0); break; }
    case 24: {                                                  // sceSifRemoveRpc(sd, q)
        const uint32_t sd = arg(0);
        servers_.erase(std::remove_if(servers_.begin(), servers_.end(), [&](const Server& o) { return o.sd == sd; }), servers_.end());
        ret(0); break; }
    case 25: ret(0); break;
    default: unknownCalls_.push_back(0x900 | fn); ret(0); break;
    }
}

void IopKernel::libCdvdman(int fn) {
    switch (fn) {
    case 4: ret(1); break;                                      // sceCdInit
    case 5: case 7: case 15: case 38: ret(1); break;            // standby / seek / stop / pause
    case 6: case 62: {                                          // sceCdRead(lsn, sectors, buf, mode)
        const uint32_t lsn = arg(0), n = arg(1), buf = arg(2);
        ++cdReads_;
        if (log && cdReads_ <= 12) {
            char b[160];
            std::snprintf(b, sizeof b, "[iop] sceCdRead(lsn %u, %u sectors) into IOP 0x%05X\n", lsn, n, buf & 0x1FFFFF);
            log(b);
        }
        uint8_t* dst = cpu.hostPointer(buf, n * 2048);
        bool ok = false;
        if (dst && readSectors) ok = readSectors(lsn, n, dst);
        else if (readSectors) {
            std::vector<uint8_t> tmp(n * 2048);
            ok = readSectors(lsn, n, tmp.data());
            for (uint32_t i = 0; ok && i < tmp.size(); ++i) cpu.write8(buf + i, tmp[i]);
        }
        if (!ok && log) {
            char b[120];
            std::snprintf(b, sizeof b, "[cd] READ FAILED: sceCdRead(lsn %u, %u sectors)\n", lsn, n);
            log(b);
        }
        ret(ok ? 1 : 0); break; }
    case 8: ret(0); break;                                      // sceCdGetError
    case 10: {                                                  // sceCdSearchFile(sceCdlFILE*, name)
        std::string name = readString(arg(1), 256);
        uint32_t lsn = 0, size = 0;
        const bool found = findFile && findFile(name, lsn, size);
        if (log && searchLogged_ < 40) {
            ++searchLogged_;
            char b[300];
            std::snprintf(b, sizeof b, "[iop] sceCdSearchFile(\"%s\") -> %s (lsn %u, %u bytes)\n", name.c_str(), found ? "found" : "NOT FOUND", lsn, size);
            log(b);
        }
        if (!found) { ret(0); break; }
        const uint32_t fp = arg(0);
        cpu.write32(fp, lsn); cpu.write32(fp + 4, size);
        const size_t slash = name.find_last_of("\\/");
        const std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
        for (uint32_t i = 0; i < 16; ++i) cpu.write8(fp + 8 + i, i < base.size() ? static_cast<uint8_t>(base[i]) : 0);
        ret(1); break; }
    case 11: ret(0); break;                                     // sceCdSync: done
    case 12: ret(0x14); break;                                  // sceCdGetDiskType: PS2 DVD
    case 13: ret(2); break;                                     // sceCdDiskReady: ready
    case 21: ret(1); break;                                     // sceCdCheckCmd
    case 28: ret(0x0A); break;                                  // sceCdStatus: spinning, ready
    case 37: ret(0); break;                                     // sceCdCallback
    case 75: ret(1); break;                                     // sceCdMmode
    case 83: {                                                  // sceCdReadDvdDualInfo(int* on_dual, u32* layer1_start)
        if (arg(0)) cpu.write32(arg(0), dualLayer ? 1 : 0);
        if (arg(1)) cpu.write32(arg(1), layer1Start);
        ret(1); break; }
    case 84: {                                                  // sceCdLayerSearchFile(sceCdlFILE*, name, layer): either layer
        std::string name = readString(arg(1), 256);
        uint32_t lsn = 0, size = 0;
        if (!findFile || !findFile(name, lsn, size)) { ret(0); break; }
        const uint32_t fp = arg(0);
        cpu.write32(fp, lsn); cpu.write32(fp + 4, size);
        ret(1); break; }
    default: unknownCalls_.push_back(0xA00 | fn); ret(0); break;
    }
}

void IopKernel::libIoman(int fn) {
    switch (fn) {
    case 4: {                                                   // open(name, flags)
        std::string name = readString(arg(0), 256);
        uint32_t lsn = 0, size = 0;
        std::string path = name;
        const size_t colon = path.find(':');
        if (colon != std::string::npos) path = path.substr(colon + 1);
        if (!findFile || !findFile(path, lsn, size)) {
            if (log) log("[iop] open(\"" + name + "\") failed\n");
            ret(static_cast<uint32_t>(-2)); break;
        }
        const int fd = nextFd_++;
        files_[fd] = File{lsn, size, 0};
        if (log && fileReads_ < 1000) log("[iop] open(\"" + name + "\") ok\n");
        ret(static_cast<uint32_t>(fd)); break; }
    case 5: files_.erase(static_cast<int>(arg(0))); ret(0); break;
    case 6: {                                                   // read(fd, buf, n)
        auto it = files_.find(static_cast<int>(arg(0)));
        if (it == files_.end()) { ret(static_cast<uint32_t>(-9)); break; }
        File& f = it->second;
        ++fileReads_;
        const uint32_t n = std::min(arg(2), f.size - std::min(f.pos, f.size));
        const uint32_t first = f.pos / 2048, last = (f.pos + n + 2047) / 2048;
        std::vector<uint8_t> tmp((last - first) * 2048);
        if (n && readSectors && readSectors(f.lsn + first, last - first, tmp.data()))
            for (uint32_t i = 0; i < n; ++i) cpu.write8(arg(1) + i, tmp[f.pos - first * 2048 + i]);
        else if (n && log) {
            char b[120];
            std::snprintf(b, sizeof b, "[cd] READ FAILED: file read at lsn %u (%u bytes)\n", f.lsn + first, n);
            log(b);
        }
        f.pos += n;
        ret(n); break; }
    case 7: ret(static_cast<uint32_t>(-1)); break;              // write: read-only disc
    case 8: {                                                   // lseek(fd, off, whence)
        auto it = files_.find(static_cast<int>(arg(0)));
        if (it == files_.end()) { ret(static_cast<uint32_t>(-9)); break; }
        File& f = it->second;
        const int32_t off = static_cast<int32_t>(arg(1));
        int64_t p = arg(2) == 0 ? off : arg(2) == 1 ? static_cast<int64_t>(f.pos) + off : static_cast<int64_t>(f.size) + off;
        f.pos = static_cast<uint32_t>(std::clamp<int64_t>(p, 0, f.size));
        ret(f.pos); break; }
    default: unknownCalls_.push_back(0xB00 | fn); ret(static_cast<uint32_t>(-1)); break;
    }
}

void IopKernel::libTimrman(int fn) {
    auto timer = [&](uint32_t id) -> HwTimer* { return id >= 1 && id <= 6 && timers_[id - 1].used ? &timers_[id - 1] : nullptr; };
    switch (fn) {
    case 4: {                                                   // AllocHardTimer(source, size, prescale)
        int found = -1;
        for (int i = 0; i < 6; ++i) if (!timers_[i].used) { found = i; break; }
        if (found < 0) { ret(static_cast<uint32_t>(-150)); break; }
        timers_[found] = HwTimer{true, false, arg(0), std::max<uint32_t>(arg(2), 1), 0, 0, 0, 0, 0};
        ret(static_cast<uint32_t>(found + 1)); break; }
    case 5: ret(timer(arg(0)) ? 0 : static_cast<uint32_t>(-151)); break;
    case 6: if (HwTimer* t = timer(arg(0))) *t = HwTimer{}; ret(0); break;
    case 10: {                                                  // GetTimerCounter
        HwTimer* t = timer(arg(0));
        ret(t ? static_cast<uint32_t>(cycles_ / t->prescale) : 0); break; }
    case 16: ret(arg(0) + 64); break;                           // GetHardTimerIntrCode (unused path)
    case 20: {                                                  // SetTimerHandler(id, compare, handler, arg)
        HwTimer* t = timer(arg(0));
        if (!t) { ret(static_cast<uint32_t>(-151)); break; }
        t->compare = arg(1); t->handler = arg(2); t->arg = arg(3); t->gp = cpu.gpr[28];
        ret(0); break; }
    case 22: {                                                  // SetupHardTimer(id, source, mode, prescale)
        HwTimer* t = timer(arg(0));
        if (!t) { ret(static_cast<uint32_t>(-151)); break; }
        t->source = arg(1); t->prescale = std::max<uint32_t>(arg(3), 1);
        ret(0); break; }
    case 23: {                                                  // StartHardTimer
        HwTimer* t = timer(arg(0));
        if (!t) { ret(static_cast<uint32_t>(-151)); break; }
        t->running = true;
        // source 1 = system clock; HLINE (4) ticks at ~15.7 kHz
        const uint64_t unit = t->source == 4 ? 2350 : 1;
        t->prescale = static_cast<uint32_t>(std::max<uint64_t>(t->prescale, 1) * unit);
        t->next = cycles_ + static_cast<uint64_t>(std::max<uint32_t>(t->compare, 1)) * t->prescale;
        ret(0); break; }
    case 24: if (HwTimer* t = timer(arg(0))) t->running = false; ret(0); break;
    default: unknownCalls_.push_back(0xC00 | fn); ret(0); break;
    }
}

void IopKernel::libVblank(int fn) {
    switch (fn) {
    case 4: case 5: case 6: case 7: {                           // WaitVblank*: until the next 1/60 s
        Thread* c = cur();
        ret(0);
        if (!c) break;
        const uint64_t frame = 614400;
        c->wakeAt = (cycles_ / frame + 1) * frame;
        block(Wait::Delay, 0);
        break; }
    default: unknownCalls_.push_back(0xD00 | fn); ret(0); break;
    }
}

void IopKernel::libThmsgbx(int fn) { unknownCalls_.push_back(0xE00 | fn); ret(0); }
void IopKernel::libModload(int fn) { unknownCalls_.push_back(0xF00 | fn); ret(static_cast<uint32_t>(-1)); }
void IopKernel::libDmacman(int fn) { unknownCalls_.push_back(0x1000 | fn); ret(0); }

// ---------------------------------------------------------------- SIF RPC

const IopKernel::Server* IopKernel::findServer(uint32_t sid) const {
    for (const Server& s : servers_) if (s.sid == sid) return &s;
    return nullptr;
}

const IopKernel::Server* IopKernel::serverByAddr(uint32_t sd) const {
    for (const Server& s : servers_) if (s.sd == sd) return &s;
    return nullptr;
}

void IopKernel::rpcCall(uint32_t sid, uint32_t fn, const std::vector<uint8_t>& payload, uint32_t recvSize,
                        std::function<void(const std::vector<uint8_t>&)> reply) {
    const Server* s = findServer(sid);
    if (!s) { if (reply) reply(std::vector<uint8_t>(recvSize)); return; }
    rpcQueues_[s->queue].push_back(RpcRequest{s->sd, fn, payload, recvSize, std::move(reply)});
    auto qt = queueThread_.find(s->queue);
    if (qt == queueThread_.end()) return;
    auto t = threads_.find(qt->second);
    if (t == threads_.end()) return;
    if (t->second.state == TS::Waiting && t->second.wait == Wait::Rpc && serving_.find(t->first) == serving_.end())
        serveRpc(s->queue, t->second, t->second.ctx, false);
}

// Starts the server function `func(fn, buf, size)` on the queue's thread; it
// returns through kRpcReturn with the reply data pointer in v0.
void IopKernel::serveRpc(uint32_t queue, Thread& t, const IopCpu::Context& loop, bool running) {
    auto& q = rpcQueues_[queue];
    if (q.empty()) return;
    RpcRequest req = std::move(q.front());
    q.pop_front();
    const Server* s = serverByAddr(req.sd);
    if (!s) { if (req.reply) req.reply(std::vector<uint8_t>(req.recvSize)); return; }
    for (size_t i = 0; i < req.payload.size(); ++i) cpu.write8(s->buf + static_cast<uint32_t>(i), req.payload[i]);
    IopCpu::Context c = loop;
    c.gpr[4] = req.fn;
    c.gpr[5] = s->buf;
    c.gpr[6] = static_cast<uint32_t>(req.payload.size());
    c.gpr[29] = (loop.gpr[29] - 64) & ~7u;
    c.gpr[31] = stubAddr(kRpcReturn);
    c.pc = s->func; c.nextPc = s->func + 4;
    c.pendReg = 0; c.prevWasBranch = false;
    serving_[t.id] = Serving{std::move(req), loop};
    if (running) cpu.restore(c);
    else { t.ctx = c; makeReady(t, c.gpr[2]); }
}

bool IopKernel::commandFromEe(uint32_t cid, const std::vector<uint32_t>& packet) {
    auto it = cmdHandlers_.find(cid);
    if (it == cmdHandlers_.end() || !it->second.func) return false;
    for (size_t i = 0; i < packet.size() && i < 32; ++i) cpu.write32(cmdPacketBuf_ + static_cast<uint32_t>(i) * 4, packet[i]);
    const CmdHandler h = it->second;
    deferredCalls_.push_back([this, h] { callInInterrupt(h.func, cmdPacketBuf_, h.data, 0, h.gp, nullptr); });
    return true;
}

void IopKernel::rpcEndFromEe(const std::vector<uint32_t>& p) {
    // { hdr[4], rec_id, pkt_addr, rpc_id, client, cid, server, buff, cbuff }
    if (p.size() < 12) return;
    const uint32_t cd = p[7], cid = p[8];
    auto it = eeCalls_.find(cd);
    if (it == eeCalls_.end()) return;
    const EeCall call = it->second;
    eeCalls_.erase(it);
    if (log && cid != 0x80000009u && loggedEeCalls_ < 40) {
        ++loggedEeCalls_;
        log("[iop] EE finished a call\n");
    }
    if (log && cid == 0x80000009u) {
        char buf[120];
        std::snprintf(buf, sizeof buf, "[iop] EE answered the bind: server %08X\n", p[9]);
        log(buf);
    }
    if (cid == 0x80000009u) {
        cpu.write32(cd + 36, p[9]); cpu.write32(cd + 20, p[10]); cpu.write32(cd + 24, p[11]);
    }
    auto t = threads_.find(call.thread);
    if (t != threads_.end() && t->second.state == TS::Waiting && t->second.wait == Wait::EeRpc &&
        t->second.waitId == static_cast<int>(cd))
        makeReady(t->second, 0);
    else if (call.endFunc) {
        const EeCall c2 = call;
        deferredCalls_.push_back([this, c2] { callInInterrupt(c2.endFunc, c2.endParam, 0, 0, c2.gp, nullptr); });
    }
}

// ---------------------------------------------------------------- hardware

uint32_t IopKernel::hwRead32(uint32_t addr, int size) {
    addr &= 0x1FFFFFFF;
    if (addr >= 0x1F900000 && addr < 0x1F900800) {
        uint32_t v = spu.read16(addr - 0x1F900000);
        if (size == 4) v |= static_cast<uint32_t>(spu.read16(addr - 0x1F900000 + 2)) << 16;
        return v;
    }
    auto dmaReg = [&](uint32_t base, int ch) -> int { return addr >= base && addr < base + 16 ? static_cast<int>((addr - base) / 4) : -1; (void)ch; };
    for (int ch = 0; ch < 2; ++ch) {
        const int r = dmaReg(ch ? 0x1F801500 : 0x1F8010C0, ch);
        if (r < 0) continue;
        const uint32_t sh = (addr & 3) * 8;                  // 16/8-bit reads of a register's upper part
        if (r == 0 && admaBytes_[ch] && dmaDoneAt_[ch]) {
            // AutoDMA moves data as the core plays it: MADR shows how far it has got
            // (libsd's sceSdBlockTransStatus reads it to tell drivers the play position).
            const uint64_t cps = 36864000 / 48000;
            const uint64_t played = cycles_ > admaPlayStart_[ch] ? (cycles_ - admaPlayStart_[ch]) / cps : 0;
            const uint32_t done = static_cast<uint32_t>(std::min<uint64_t>(admaBytes_[ch], (played / 256 + 1) * 1024));
            return ((dmaRegs_[ch][0] & 0xFF000000u) | ((dmaRegs_[ch][0] + done) & 0xFFFFFF)) >> sh;
        }
        return dmaRegs_[ch][r] >> sh;
    }
    if (addr == 0x1F8010F0) return dpcr_;
    if (addr == 0x1F8010F4) return dicr_;
    if (addr == 0x1F801570) return dpcr2_;
    if (addr == 0x1F801574) return dicr2_;
    if (addr == 0x1F801450) return 0;                           // IOP config
    if (std::find(unknownHw_.begin(), unknownHw_.end(), addr) == unknownHw_.end() && unknownHw_.size() < 64) {
        unknownHw_.push_back(addr);
        if (log) { char buf[96]; std::snprintf(buf, sizeof buf, "[iop] read of hardware 0x%08X\n", addr); log(buf); }
    }
    return 0;
}

void IopKernel::hwWrite32(uint32_t addr, uint32_t value, int size) {
    addr &= 0x1FFFFFFF;
    if (addr >= 0x1F900000 && addr < 0x1F900800) {
        spu.write16(addr - 0x1F900000, static_cast<uint16_t>(value));
        if (size == 4) spu.write16(addr - 0x1F900000 + 2, static_cast<uint16_t>(value >> 16));
        return;
    }
    for (int ch = 0; ch < 2; ++ch) {
        const uint32_t base = ch ? 0x1F801500 : 0x1F8010C0;
        if (addr < base || addr >= base + 16) continue;
        const int r = static_cast<int>((addr - base) / 4);
        // 16-bit writes are common: libsd sets BCR as block size (low half) and block
        // count (high half) separately, so merge partial writes into the register.
        const uint32_t shift = ((addr - base) & 3) * 8;
        const uint32_t mask = size >= 4 ? 0xFFFFFFFFu : (size == 2 ? 0xFFFFu : 0xFFu) << shift;
        dmaRegs_[ch][r] = (dmaRegs_[ch][r] & ~mask) | ((value << shift) & mask);
        if (r == 2 && (dmaRegs_[ch][2] & 0x01000000)) startSpuDma(ch);
        return;
    }
    if (addr == 0x1F8010F0) { dpcr_ = value; return; }
    if (addr == 0x1F8010F4) { dicr_ = value & ~(value & 0x7F000000u); return; }
    if (addr == 0x1F801570) { dpcr2_ = value; return; }
    if (addr == 0x1F801574) { dicr2_ = value & ~(value & 0x7F000000u); return; }
    if (std::find(unknownHw_.begin(), unknownHw_.end(), addr | 1) == unknownHw_.end() && unknownHw_.size() < 64) {
        unknownHw_.push_back(addr | 1);
        if (log) { char buf[96]; std::snprintf(buf, sizeof buf, "[iop] write of hardware 0x%08X = 0x%X\n", addr, value); log(buf); }
    }
}

// SPU2 DMA: core 0 on IOP channel 4, core 1 on channel 7. Data moves between IOP RAM
// and sound RAM at the core's transfer address (TSA); the channel finishes a little
// later with an interrupt (36 / 40), as libsd expects.
void IopKernel::startSpuDma(int core) {
    const uint32_t madr = dmaRegs_[core][0] & 0x1FFFFC, bcr = dmaRegs_[core][1], chcr = dmaRegs_[core][2];
    const uint32_t words = std::max<uint32_t>(bcr & 0xFFFF, 1) * std::max<uint32_t>(bcr >> 16, 1);
    const uint32_t tsa = spu.transferAddress(core);
    std::vector<uint8_t>& ram = spu.ram();
    const bool toSpu = chcr & 1;
    if (trace) {
        char b[120];
        std::snprintf(b, sizeof b, "IOP SPU2 DMA core %d start madr %06X bcr %08X chcr %08X adma %d queued %zu", core, madr, bcr, chcr,
                      spu.admaActive(core) ? 1 : 0, spu.admaQueued(core));
        trace(b);
    }
    if (toSpu && spu.admaActive(core)) {
        // AutoDMA: the data is streamed sound for the core's input. The transfer runs at
        // the playback rate, so it finishes about when the queued samples have played.
        std::vector<uint8_t> buf(words * 4);
        for (uint32_t i = 0; i < buf.size(); ++i) buf[i] = cpu.read8(madr + i);
        const size_t before = spu.admaQueued(core);
        spu.admaWrite(core, buf.data(), static_cast<uint32_t>(buf.size()));
        if (log && admaLogged_ < 4) {
            ++admaLogged_;
            char b[160];
            std::snprintf(b, sizeof b, "[spu2] core %d AutoDMA stream: %u bytes (IOP 0x%05X)\n", core, words * 4, madr);
            log(b);
        }
        const uint64_t samplesAhead = before + buf.size() / 4;
        const uint64_t cyclesPerSample = 36864000 / 48000;
        admaPlayStart_[core] = cycles_ + before * cyclesPerSample;
        admaBytes_[core] = static_cast<uint32_t>(buf.size());
        dmaEndMadr_[core] = dmaRegs_[core][0] + static_cast<uint32_t>(buf.size());
        dmaDoneAt_[core] = cycles_ + std::max<uint64_t>(64, (samplesAhead > 256 ? samplesAhead - 256 : 1) * cyclesPerSample);
        return;
    }
    for (uint32_t i = 0; i < words * 4; ++i) {
        const uint32_t s = (tsa + i) & (static_cast<uint32_t>(ram.size()) - 1);
        if (toSpu) ram[s] = cpu.read8(madr + i);
        else cpu.write8(madr + i, ram[s]);
    }
    if (log && dmaLogged_ < dmaLogLimit) {
        ++dmaLogged_;
        char b[160];
        std::snprintf(b, sizeof b, "[spu2] core %d DMA %s sound RAM 0x%06X, %u bytes (IOP 0x%05X, bcr %08X chcr %08X)\n", core,
                      toSpu ? "to" : "from", tsa, words * 4, madr, bcr, chcr);
        log(b);
    }
    admaBytes_[core] = 0;
    dmaEndMadr_[core] = dmaRegs_[core][0] + words * 4;
    spu.setTransferAddress(core, tsa + words * 4);
    if (toSpu) spu.dmaWrote(core, tsa, words * 4);
    dmaDoneAt_[core] = cycles_ + std::max<uint64_t>(words / 4, 64);
}

void IopKernel::hardwareEvents() {
    for (int core = 0; core < 2; ++core) {
        if (!dmaDoneAt_[core] || cycles_ < dmaDoneAt_[core]) continue;
        dmaDoneAt_[core] = 0;
        if (trace) trace("IOP SPU2 DMA core " + std::to_string(core) + " done" + (admaBytes_[core] ? " (AutoDMA)" : ""));
        dmaRegs_[core][2] &= ~0x01000000u;
        dmaRegs_[core][0] = dmaEndMadr_[core];                  // MADR ends past the data, the block count at 0
        dmaRegs_[core][1] &= 0xFFFFu;
        admaBytes_[core] = 0;
        spu.dmaFinished(core);
        raiseIrq(core ? 40 : 36);
    }
}

} // namespace ps2
