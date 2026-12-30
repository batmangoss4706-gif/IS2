// The IOP kernel libraries, written on the host. Function numbers are the
// import-table slots used by Sony's libraries (and PS2SDK).
#include "ps2core/iop_kernel.h"
#include <algorithm>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <utility>
#include <memory>

namespace ps2 {

namespace {
constexpr double kCyclesPerUsec = 36.864;
// IOP kernel error codes
constexpr int32_t KE_OK = 0, KE_ERROR = -1, KE_ILLEGAL_CONTEXT = -100, KE_CPUDI = -102, KE_NO_MEMORY = -400,
                  KE_UNKNOWN_THID = -407, KE_UNKNOWN_SEMID = -408, KE_UNKNOWN_EVFID = -409, KE_DORMANT = -413,
                  KE_NOT_DORMANT = -414, KE_SEMA_ZERO = -419, KE_SEMA_OVF = -420, KE_EVF_COND = -421,
                  KE_EVF_MULTI = -422, KE_EVF_ILPAT = -423, KE_ILLEGAL_ATTR = -401, KE_ILLEGAL_ENTRY = -402,
                  KE_ILLEGAL_PRIORITY = -403, KE_ILLEGAL_STACK = -404, KE_ILLEGAL_THID = -406, KE_SUSPEND = -415, KE_NOT_WAIT = -416, KE_NOT_SUSPEND = -417;
}

// ---------------------------------------------------------------- printf

std::string IopKernel::format(uint32_t fmtAddr, const std::function<uint32_t()>& nextArg) {
    const std::string f = readString(fmtAddr, 0x10000);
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
        case 'p': std::snprintf(buf, sizeof buf, "%x", nextArg()); out += buf; break;
        case 'c': out += static_cast<char>(nextArg()); break;
        case 's': { const uint32_t a = nextArg(); const std::string str = a ? readString(a, 0x20000) : "(null)";
                    const int len = std::snprintf(nullptr, 0, (spec + "s").c_str(), str.c_str());
                    std::string shown(static_cast<size_t>(std::max(len, 0)) + 1, '\0');
                    std::snprintf(shown.data(), shown.size(), (spec + "s").c_str(), str.c_str());
                    shown.pop_back(); out += shown; break; }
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
    case 7: case 8: case 9: case 11: case 13: case 14: case 15: case 16: case 17: case 20: ret(KE_OK); break;   // ReleaseLibraryEntries, (un)link, locks...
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
        print(s);
        ret(static_cast<uint32_t>(s.size())); break; }
    default: unknownCalls_.push_back(0x100 | fn); ret(0); break;
    }
}

void IopKernel::libStdio(int fn) {
    switch (fn) {
    case 4: {                                                                         // printf
        int n = 1;
        const std::string s = format(arg(0), [&] { return arg(n++); });
        print(s);
        ret(static_cast<uint32_t>(s.size())); break; }
    case 6: { const std::string c(1, static_cast<char>(arg(0))); if (console) console(c); else if (log) log(c); ret(arg(0)); break; }
    case 7: print(readString(arg(0), 0x100000) + "\n"); ret(0); break;
    case 9: {                                                                         // fdprintf
        int n = 2;
        const std::string s = format(arg(1), [&] { return arg(n++); });
        print(s);
        ret(static_cast<uint32_t>(s.size())); break; }
    case 11: print(std::string(1, static_cast<char>(arg(0)))); ret(arg(0)); break;    // fdputc
    case 12: print(readString(arg(0), 0x100000)); ret(0); break;                      // fdputs
    case 14: {                                                                        // vfdprintf
        uint32_t ap = arg(2);
        const std::string s = format(arg(1), [&] { const uint32_t v = cpu.read32(ap); ap += 4; return v; });
        print(s);
        ret(static_cast<uint32_t>(s.size())); break; }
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
        t.initPrio = static_cast<int>(cpu.read32(p + 16)); t.prio = 0;
        if (t.attr & 0x1CCFFFF7u) { ret(static_cast<uint32_t>(KE_ILLEGAL_ATTR)); break; }
        if (t.entry & 3) { ret(static_cast<uint32_t>(KE_ILLEGAL_ENTRY)); break; }
        if (t.initPrio < 1 || t.initPrio > 126) { ret(static_cast<uint32_t>(KE_ILLEGAL_PRIORITY)); break; }
        if (cpu.read32(p + 12) < 0x130) { ret(static_cast<uint32_t>(KE_ILLEGAL_STACK)); break; }
        if (cpu.read32(p + 12) > 0x200000) { ret(static_cast<uint32_t>(KE_NO_MEMORY)); break; }
        t.stackSize = (cpu.read32(p + 12) + 15) & ~15u;
        t.gp = cpu.gpr[28];
        t.stack = alloc(t.stackSize, 1);
        if (!t.stack) { ret(static_cast<uint32_t>(KE_NO_MEMORY)); break; }
        if (!(t.attr & 0x100000u)) fillStack(t.stack, t.stackSize);
        char buf[96];
        std::snprintf(buf, sizeof buf, "thread %d entry %05X", t.id, t.entry & 0x1FFFFF);
        t.name = buf;
        threads_[t.id] = t;
        ret(static_cast<uint32_t>(t.id)); break; }
    case 5: {                                                   // DeleteThread
        Thread* t = find(arg(0));
        if (!arg(0)) { ret(static_cast<uint32_t>(KE_ILLEGAL_THID)); break; }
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
        if (c) { c->state = fn == 9 ? TS::Dead : TS::Dormant; if (fn == 9) freeMem(c->stack); needResched_ = true; }
        break;
    case 10: case 11: {                                         // TerminateThread
        Thread* t = find(arg(0));
        if (!arg(0) || (t && t == c)) { ret(static_cast<uint32_t>(KE_ILLEGAL_THID)); break; }
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state == TS::Dormant) { ret(static_cast<uint32_t>(KE_DORMANT)); break; }
        dequeue(t->id);
        t->state = TS::Dormant; t->wait = Wait::None; t->suspended = false;
        ret(KE_OK); break; }
    case 12: case 13: ret(KE_OK); break;                        // Disable/EnableDispatchThread
    case 14: case 15: {                                         // ChangeThreadPriority(id, prio)
        Thread* t = find(arg(0));
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        t->prio = arg(1) ? static_cast<int>(arg(1)) : t->initPrio;
        t->readySeq = ++readySeq_;
        needResched_ = true;
        ret(KE_OK); break; }
    case 16: case 17: {                                         // RotateThreadReadyQueue(priority; 0 = the caller's)
        const int prio = arg(0) ? static_cast<int>(arg(0)) : c ? c->prio : 0;
        if (c && c->prio == prio) c->readySeq = ++readySeq_;
        else {                                                  // the first one waiting its turn goes to the back
            Thread* first = nullptr;
            for (auto& [id, t] : threads_) if (t.state == TS::Ready && t.prio == prio && (!first || t.readySeq < first->readySeq)) first = &t;
            if (first) first->readySeq = ++readySeq_;
        }
        needResched_ = true;
        ret(KE_OK); break; }
    case 18: case 19: {                                         // ReleaseWaitThread
        Thread* t = find(arg(0));
        if (!arg(0) || (t && t == c)) { ret(static_cast<uint32_t>(fn == 19 && !c ? KE_NOT_WAIT : KE_ILLEGAL_THID)); break; }
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state != TS::Waiting || t->wait == Wait::Rpc || t->wait == Wait::EeRpc) { ret(static_cast<uint32_t>(KE_NOT_WAIT)); break; }
        dequeue(t->id);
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
        uint32_t status = t->state == TS::Dormant ? 0x10 : t->state == TS::Waiting ? (t->suspended ? 12 : 4) : t->state == TS::Suspended ? 8 : 2;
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
        if (!arg(0) || (t && t == c)) { ret(static_cast<uint32_t>(KE_ILLEGAL_THID)); break; }
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state == TS::Dormant) { ret(static_cast<uint32_t>(KE_DORMANT)); break; }
        if (t->suspended) { ret(static_cast<uint32_t>(KE_SUSPEND)); break; }
        t->suspended = true;
        if (t->state == TS::Ready) { t->state = TS::Suspended; needResched_ = true; }
        ret(KE_OK); break; }
    case 31: case 32: {                                         // ResumeThread
        Thread* t = find(arg(0));
        if (!arg(0)) { ret(static_cast<uint32_t>(KE_ILLEGAL_THID)); break; }
        if (!t) { ret(static_cast<uint32_t>(KE_UNKNOWN_THID)); break; }
        if (t->state == TS::Dormant) { ret(static_cast<uint32_t>(KE_DORMANT)); break; }
        if (!t->suspended) { ret(static_cast<uint32_t>(KE_NOT_SUSPEND)); break; }
        t->suspended = false;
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
    case 21: ret(0x800); break;                                 // CheckThreadStack: room left
    case 35: case 36: {                                         // SetAlarm(iop_sys_clock_t*, callback, arg)
        const uint64_t wait = cpu.read32(arg(0)) | (static_cast<uint64_t>(cpu.read32(arg(0) + 4)) << 32);
        for (const Alarm& a : alarms_) if (a.func == arg(1) && a.arg == arg(2)) { ret(static_cast<uint32_t>(-104)); return; }   // KE_FOUND_HANDLER
        alarms_.push_back({arg(1), arg(2), cpu.gpr[28], cycles_ + std::max<uint64_t>(wait, 100)});
        ret(KE_OK); break; }
    case 37: case 38: {                                         // CancelAlarm(callback, arg)
        const size_t before = alarms_.size();
        const uint32_t f = arg(0), p = arg(1);
        alarms_.erase(std::remove_if(alarms_.begin(), alarms_.end(), [&](const Alarm& a) { return a.func == f && a.arg == p; }), alarms_.end());
        ret(alarms_.size() != before ? KE_OK : static_cast<uint32_t>(-105)); break; }   // KE_NOTFOUND_HANDLER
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
    case 42: ret(c ? static_cast<uint32_t>(c->prio) : 0); break;    // GetThreadCurrentPriority
    case 43: notePoll(); ret(static_cast<uint32_t>(cycles_)); break;   // GetSystemTimeLow
    case 44: ret(KE_OK); break;                                 // ReferSystemStatus
    case 46: ret(0x800); break;                                 // GetThreadStackFreeSize
    case 47: {                                                  // GetThreadmanIdList(type, list, size, *count): threads
        uint32_t n = 0;
        if (arg(0) == 1) for (const auto& [id, t] : threads_) {
            if (t.state == TS::Dead) continue;
            if (n < arg(2)) cpu.write32(arg(1) + n * 4, static_cast<uint32_t>(id));
            ++n;
        }
        if (arg(3)) cpu.write32(arg(3), n);
        ret(std::min(n, arg(2))); break; }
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
        enqueue(it->second.waiters, current_, it->second.attr);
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
        if (!(e.attr & 2) && !e.waiters.empty()) { ret(static_cast<uint32_t>(KE_EVF_MULTI)); break; }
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
        enqueue(e.waiters, current_, e.attr);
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
        if (arg(0) >= 64) { ret(static_cast<uint32_t>(-101)); break; }           // KE_ILLEGAL_INTRCODE
        if (const auto it = handlers_.find(irq); it != handlers_.end() && it->second.func) { ret(static_cast<uint32_t>(-104)); break; }   // KE_FOUND_HANDLER
        if ((irq == 0 || irq == 11) && !nextVblank_) nextVblank_ = (cycles_ / fieldCycles_ + 1) * fieldCycles_;     // the picture's start and end
        handlers_[irq] = Handler{arg(2), arg(3), cpu.gpr[28], static_cast<int>(arg(1)), false};
        ret(KE_OK); break; }
    case 5: {                                                   // ReleaseIntrHandler(irq)
        const auto it = handlers_.find(static_cast<int>(arg(0)));
        const bool there = it != handlers_.end() && it->second.func;
        if (it != handlers_.end()) handlers_.erase(it);
        ret(arg(0) >= 64 ? static_cast<uint32_t>(-101) : there ? KE_OK : static_cast<uint32_t>(-105)); break; }   // KE_NOTFOUND_HANDLER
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
    case 8: ret(intrEnabled_ ? KE_OK : static_cast<uint32_t>(KE_CPUDI)); intrEnabled_ = false; break;            // CpuDisableIntr
    case 9: intrEnabled_ = true; ret(KE_OK); break;             // CpuEnableIntr
    case 17: {                                                  // CpuSuspendIntr(int*)
        const bool was = intrEnabled_;
        if (arg(0)) cpu.write32(arg(0), was ? 1 : 0);
        intrEnabled_ = false;
        ret(was ? KE_OK : static_cast<uint32_t>(KE_CPUDI)); break; }
    case 18: intrEnabled_ = arg(0) != 0; ret(KE_OK); break;     // CpuResumeIntr(state)
    case 23: ret(inInterrupt_ ? 1 : 0); break;                  // QueryIntrContext
    case 24: ret(intrStackTop_); break;
    case 14: {                                                  // CpuInvokeInKmode(function, args...)
        const uint32_t a[4] = {arg(1), arg(2), arg(3), arg(4)};
        callOnThread(arg(0), a, cpu.gpr[28], nullptr);
        break; }
    case 15: case 16: ret(KE_OK); break;                        // Disable/EnableDispatchIntr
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
    case 35: {                                                  // strtok(s, separators)
        const std::string set = readString(a1, 256);
        uint32_t p = a0 ? a0 : strtokNext_;
        auto sep = [&](uint32_t at) { return set.find(static_cast<char>(cpu.read8(at))) != std::string::npos; };
        while (p && cpu.read8(p) && sep(p)) ++p;
        if (!p || !cpu.read8(p)) { strtokNext_ = 0; ret(0); break; }
        uint32_t e = p;
        while (cpu.read8(e) && !sep(e)) ++e;
        strtokNext_ = cpu.read8(e) ? e + 1 : 0;
        cpu.write8(e, 0);
        ret(p); break; }
    case 36: case 38: {                                         // strtol / strtoul(s, end*, base)
        const std::string s = readString(a0, 256);
        char* e = nullptr;
        const long v = fn == 36 ? std::strtol(s.c_str(), &e, static_cast<int>(a2)) : static_cast<long>(std::strtoul(s.c_str(), &e, static_cast<int>(a2)));
        if (a1) cpu.write32(a1, a0 + static_cast<uint32_t>(e - s.c_str()));
        ret(static_cast<uint32_t>(v)); break; }
    case 41: for (uint32_t i = 0; i < a2 / 4; ++i) cpu.write32(a0 + i * 4, a1); ret(a0); break;  // _wmemset
    case 40: for (uint32_t i = 0; i < a2 / 4; ++i) cpu.write32(a0 + i * 4, cpu.read32(a1 + i * 4)); ret(a0); break;
    case 4: {                                                   // setjmp(buffer)
        static constexpr int kept[12] = {31, 29, 30, 16, 17, 18, 19, 20, 21, 22, 23, 28};
        for (uint32_t i = 0; i < 12; ++i) cpu.write32(a0 + i * 4, cpu.gpr[kept[i]]);
        ret(0); break; }
    case 5: {                                                   // longjmp(buffer, value): goes on where setjmp returned
        static constexpr int kept[12] = {31, 29, 30, 16, 17, 18, 19, 20, 21, 22, 23, 28};
        const uint32_t value = a1;
        for (uint32_t i = 0; i < 12; ++i) cpu.gpr[kept[i]] = cpu.read32(a0 + i * 4);
        IopCpu::Context x = cpu.save();
        x.pc = x.gpr[31]; x.nextPc = x.pc + 4;
        cpu.restore(x);
        ret(value); break; }
    default: unknownCalls_.push_back(0x600 | fn); ret(0); break;
    }
}

void IopKernel::libSifman(int fn) {
    switch (fn) {
    case 4: case 5: ret(0); break;                              // sceSifDma2Init / sceSifInit
    case 9: {                                                   // sceSifSetOneDma(source, destination, size, attributes)
        const uint32_t src = arg(0), size = (arg(2) + 3) & ~3u;
        if (uint8_t* ee = eeMemory ? eeMemory(arg(1), size) : nullptr) for (uint32_t b = 0; b < size; ++b) ee[b] = cpu.read8(src + b);
        ret(1); break; }
    case 7: case 32: {                                          // sceSifSetDma(SifDmaTransfer_t*, count[, called when done, argument])
        const uint32_t p = arg(0), n = arg(1);
        if (fn == 32 && arg(2)) {
            const uint32_t func = arg(2), data = arg(3), gp = cpu.gpr[28];
            defer(func, data, 0, 0, gp);
        }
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
    case 13: case 14: case 16: case 17: case 19: case 20: ret(0); break;   // nothing under way
    case 30: case 31: ret(0); break;
    default: unknownCalls_.push_back(0x800 | fn); ret(0); break;
    }
}

void IopKernel::libSifcmd(int fn) {
    switch (fn) {
    case 4: case 5: case 8: case 9: case 14: ret(0); break;     // init / buffers / sceSifInitRpc
    case 6: ret(sregs_[arg(0) & 31]); break;                    // sceSifGetSreg
    case 7: sregs_[arg(0) & 31] = arg(1); ret(arg(1)); break;   // sceSifSetSreg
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
        if (const Server* local = serverByAddr(server)) {       // from module to module, without the EE
            std::vector<uint8_t> payload(ssize);
            for (uint32_t i = 0; i < ssize; ++i) payload[i] = cpu.read8(send + i);
            Thread* c = cur();
            eeCalls_[cd] = EeCall{c ? c->id : 0, false, endf, endp, cpu.gpr[28]};
            ret(0);
            if (c && !(mode & 1)) block(Wait::EeRpc, static_cast<int>(cd));
            const std::vector<uint32_t> note = {kLocalCall, cd, recv, rsize, server};
            rpcCall(local->sid, fn2, payload, rsize, localReply(note), note);
            break;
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
        if (std::find(loopQueues_.begin(), loopQueues_.end(), q) == loopQueues_.end()) loopQueues_.push_back(q);
        if (!rpcQueues_[q].empty()) serveRpc(q, *c, cpu.save(), true);
        else block(Wait::Rpc, static_cast<int>(q));
        break; }
    // Servers that don't sit in sceSifRpcLoop: woken up by a request, they fetch and run it themselves.
    case 20: {                                                  // sceSifGetNextRequest(q) -> the server it is for, or 0
        const auto q = rpcQueues_.find(arg(0));
        ret(q != rpcQueues_.end() && !q->second.empty() ? q->second.front().sd : 0);
        break; }
    case 21: {                                                  // sceSifExecRequest(server)
        const Server* sv = serverByAddr(arg(0));
        if (!sv || rpcQueues_[sv->queue].empty()) { ret(0); break; }
        const Server server = *sv;
        const RpcRequest req = std::move(rpcQueues_[server.queue].front());
        rpcQueues_[server.queue].pop_front();
        for (size_t i = 0; i < req.payload.size(); ++i) cpu.write8(server.buf + static_cast<uint32_t>(i), req.payload[i]);
        std::vector<uint32_t> note = {kAfterRequest, req.recvSize};
        After done;
        if (!req.reply || !req.note.empty()) {
            note.insert(note.end(), req.note.begin(), req.note.end());
            done = makeAfter(note);
        } else {                                                // (a caller that can't be written down: no save state until it is through)
            note.clear();
            done = [this, req](uint32_t data) {
                std::vector<uint8_t> out(req.recvSize);
                if (data) for (uint32_t i = 0; i < req.recvSize; ++i) out[i] = cpu.read8(data + i);
                req.reply(out);
                ret(0);
            };
        }
        callOnThread(server.func, {req.fn, server.buf, static_cast<uint32_t>(req.payload.size()), 0}, cpu.gpr[28], done, note);
        break; }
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
    case 5: case 7: case 15: case 38:                           // standby / seek / stop / pause
        if (cdReason_) { ret(0); break; }
        ret(1);
        cdError_ = 0;
        cdStart(fn == 7 ? 4 : fn == 5 ? 5 : fn == 15 ? 6 : 7, fn == 7 ? drive.seconds(arg(0), 0, discType == 0x14) : 0.0002);
        break;
    case 6: case 62: case 76: case 114:                         // sceCdRead, Read0, ReadFull, RE (lsn, sectors, buf, mode)
        ret(cdRead(arg(0), arg(1), arg(2), arg(3)) ? 1 : 0);
        break;
    case 46:                                                    // sceCdNop
        if (cdReason_) { ret(0); break; }
        ret(1);
        cdStart(kCdNop, 0.0001);
        break;
    case 40: {                                                  // sceCdReadCDDA(lsn, sectors, buf, mode): whole sectors
        if (cdReason_ || discType == 0x14 || !readSectorAs) { ret(0); break; }
        const uint32_t layout = arg(3) > 0x1000 ? cpu.read8(arg(3) + 2) : 0, bytes = layout == 1 ? 2368 : layout == 2 ? 2448 : 2352;
        std::vector<uint8_t> one(bytes);
        bool ok = true;
        for (uint32_t i = 0; i < arg(1) && ok; ++i) {
            ok = readSectorAs(arg(0) + i, bytes, one.data());
            for (uint32_t k = 0; k < bytes && ok; ++k) cpu.write8(arg(2) + i * bytes + k, one[k]);
        }
        cdError_ = ok ? 0 : 0x30;
        ret(1);
        cdStart(2, drive.seconds(arg(0), std::min(arg(1), 0x8000u), false));
        break; }
    case 48: case 49: cdStreamCb_[fn - 48] = arg(0); cdStreamCbGp_[fn - 48] = cpu.gpr[28]; ret(0); break;   // sceCdstm0Cb / 1Cb
    case 47: if (!cdBlock_) cdBlock_ = alloc(1024); ret(alloc(0x3000)); break;      // sceGetFsvRbuf
    case 50: libCdSC(arg(0), arg(1)); break;                    // sceCdSC
    case 9: case 19: {                                          // sceCdGetToc(buffer) / GetToc2(buffer, status)
        const std::vector<uint8_t> toc = tableOfContents ? tableOfContents() : std::vector<uint8_t>();
        for (uint32_t i = 0; i < toc.size(); ++i) cpu.write8(arg(0) + i, toc[i]);
        if (fn == 19 && arg(1)) cpu.write32(arg(1), 0);
        ret(1);
        if (!cdReason_) cdStart(3, 0.0002);
        break; }
    case 14: { const bool was = tray && tray->asked(); if (arg(1)) cpu.write32(arg(1), was ? 1 : 0); ret(1); break; }   // sceCdTrayReq(what, *opened since)
    case 16: {                                                  // sceCdPosToInt(minute, second, sector as decimal digits)
        auto dec = [&](uint32_t a) { const uint32_t v = cpu.read8(a); return (v >> 4) * 10 + (v & 15); };
        ret((dec(arg(0)) * 60 + dec(arg(0) + 1)) * 75 + dec(arg(0) + 2) - 150); break; }
    case 17: {                                                  // sceCdIntToPos(sector, position)
        auto bcd = [](uint32_t v) { return static_cast<uint8_t>((v / 10) << 4 | v % 10); };
        const uint32_t v = arg(0) + 150, p = arg(1);
        cpu.write8(p, bcd(v / 4500)); cpu.write8(p + 1, bcd(v / 75 % 60)); cpu.write8(p + 2, bcd(v % 75));
        ret(p); break; }
    case 39: if (cdReason_) { cdBusyUntil_ = cycles_; cdError_ = 1; } ret(1); break;      // sceCdBreak: over at once, as aborted
    case 44: ret(cdReason_ == 1 ? 0 : cdReadBytes_); break;     // sceCdGetReadPos
    case 56: stSize_ = arg(0); ret(1); break;                   // sceCdStInit(sectors, parts, buffer)
    case 59: stLsn_ = arg(0); ret(1); break;                    // sceCdStStart(lsn, mode)
    case 58: case 77: stLsn_ = arg(0); ret(1); break;           // sceCdStSeek
    case 57: {                                                  // sceCdStRead(sectors, buffer, mode, error*)
        const uint32_t n = arg(0);
        const bool ok = n && readDisc(stLsn_, n, arg(1));
        if (ok) stLsn_ += n;
        if (arg(3)) cpu.write32(arg(3), ok || !n ? 0 : 0x32);
        ret(ok ? n : 0); break; }
    case 60: ret(stSize_); break;                               // sceCdStStat: everything is buffered
    case 61: case 67: case 68: ret(1); break;                   // sceCdStStop / Pause / Resume
    case 8: ret(cdError_); break;                               // sceCdGetError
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
    case 11:                                                    // sceCdSync(mode): wait for the end, or ask (1 = busy)
        if (!cdReason_) { ret(0); break; }
        if ((arg(0) & 1) || inInterrupt_ || !cur()) { ret(1); break; }
        cur()->wakeAt = cdBusyUntil_ + 200;                     // the callback comes first
        block(Wait::Delay, 0);
        ret(0); break;
    case 12: ret(tray ? tray->type(discType == 0x14) : discType); break;           // sceCdGetDiskType
    case 13:                                                    // sceCdDiskReady(0: wait, 1: ask, 8: the drive's own bits)
        if (arg(0) == 8) { ret(cdReason_ || !driveReady() ? 0 : 0x40); break; }
        if (!driveReady()) {                                    // the player is changing the disc
            ret(arg(0) == 0 && !inInterrupt_ && cur() ? 2 : 6);
            if (arg(0) == 0 && !inInterrupt_ && cur()) { cur()->wakeAt = cycles_ + static_cast<uint64_t>((tray->secondsLeft + 0.05) * 36864000); block(Wait::Delay, 0); }
            break;
        }
        if (!cdReason_ || arg(0) == 0) { ret(2); break; }
        ret(6); break;
    case 21: ret(cdReason_ ? 0 : 1); break;                     // sceCdCheckCmd: is the drive free?
    case 28: ret(tray ? tray->status(cdReason_ == 1) : cdReason_ == 1 ? 0x06 : 0x0A); break;          // sceCdStatus: reading, or spinning and ready
    case 37: { const uint32_t old = cdCallback_; cdCallback_ = arg(0); cdCallbackGp_ = cpu.gpr[28]; ret(old); break; }   // sceCdCallback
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
    case 24: {                                                  // sceCdReadClock(sceCdCLOCK*): Japan's time, two decimal digits per byte
        const std::time_t now = std::time(nullptr) + 9 * 3600;
        const std::tm* t = std::gmtime(&now);
        auto bcd = [](int v) { return static_cast<uint8_t>((v / 10) << 4 | v % 10); };
        const uint8_t out[8] = {0, bcd(t->tm_sec), bcd(t->tm_min), bcd(t->tm_hour), 0, bcd(t->tm_mday), bcd(t->tm_mon + 1), bcd(t->tm_year % 100)};
        for (uint32_t i = 0; i < 8; ++i) cpu.write8(arg(0) + i, out[i]);
        ret(1); break; }
    case 66: {                                                  // sceCdReadChain({ lsn, sectors, address }[], mode)
        if (cdReason_) { ret(0); break; }
        bool ok = true;
        const uint32_t p = arg(0);
        uint32_t all = 0;
        double takes = 0;
        for (uint32_t i = 0; i < 65 && ok; ++i) {
            const uint32_t lsn = cpu.read32(p + i * 12), n = cpu.read32(p + i * 12 + 4), to = cpu.read32(p + i * 12 + 8);
            if (lsn == 0xFFFFFFFFu || n == 0xFFFFFFFFu || to == 0xFFFFFFFFu) break;
            ok = readDisc(lsn, n, to & ~1u);
            all += n;
            takes += drive.seconds(lsn, std::min(n, 0x8000u), discType == 0x14);
        }
        cdError_ = ok ? 0 : 0x30;
        cdReadBytes_ = all * 2048;
        ret(1);
        cdStart(1, takes);
        break; }
    case 73: case 78: ret(0); break;                            // power-off callbacks: none before
    case 20: ret(0); break;                                     // video discs: can't be read
    case 90: ret(tray ? tray->status(false) : 0x0A); break;                                  // sceCdStatus2
    // Settings, tray, power and drive tricks: done. (Drivers try again until these say so.)
    case 22: case 23: case 25: case 26: case 27: case 29: case 30: case 31: case 32: case 33: case 34: case 41: case 43:
    case 35: case 36: case 42: case 53: case 70: case 109: case 110: case 112: case 115: case 116: case 120: case 125:
    case 45: case 51: case 52: case 54: case 55: case 63: case 64: case 65: case 69: case 71: case 72:
    case 74: case 79: case 80: case 81: case 82:
        for (int i = 0; i < 4; ++i) if (((fn == 41 || fn == 45 || fn == 52 || fn == 72 || fn == 74) && i == (fn == 74 || fn == 52 ? 0 : 1)) && arg(i) > 0x1000 && arg(i) < 0x200000) cpu.write32(arg(i), 0);
        ret(1); break;
    default: unknownCalls_.push_back(0xA00 | fn); ret(0); break;
    }
}

// "name3:rest" -> the registered driver "name", unit 3, and where "rest" starts.
const IopKernel::Device* IopKernel::findDevice(const std::string& path, uint32_t& unit, uint32_t& rest) const {
    size_t i = 0;
    while (i < path.size() && path[i] == ' ') ++i;
    const size_t colon = path.find(':', i);
    if (colon == std::string::npos) return nullptr;
    size_t end = colon;
    while (end > i && path[end - 1] >= '0' && path[end - 1] <= '9') --end;
    unit = 0;
    for (size_t k = end; k < colon; ++k) unit = unit * 10 + static_cast<uint32_t>(path[k] - '0');
    rest = static_cast<uint32_t>(colon + 1);
    const std::string name = path.substr(i, end - i);
    for (const Device& d : devices_) if (d.name == name) return &d;
    return nullptr;
}

// Calls a driver's operation; false if it doesn't have one.
bool IopKernel::callDevice(const Device& d, int op, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, After after, std::vector<uint32_t> note) {
    const uint32_t ops = cpu.read32(d.addr + 16);
    const uint32_t func = ops ? cpu.read32(ops + static_cast<uint32_t>(op) * 4) : 0;
    if (!func) return false;
    callOnThread(func, {a0, a1, a2, a3}, d.gp, std::move(after), std::move(note));
    return true;
}

// What is done with the result of module code that ran for a library call.
IopKernel::After IopKernel::makeAfter(const std::vector<uint32_t>& w) {
    if (w.size() >= 2 && w[0] == kAfterRequest) {                // a server function (sceSifExecRequest): size of the answer, what it is for
        const std::vector<uint32_t> what(w.begin() + 2, w.end());
        Reply reply;
        if (!what.empty()) reply = what[0] == kLocalCall ? localReply(what) : remakeReply ? remakeReply(what) : nullptr;
        return [this, size = w[1], reply](uint32_t data) {
            std::vector<uint8_t> out(size);
            if (data) for (uint32_t i = 0; i < size; ++i) out[i] = cpu.read8(data + i);
            if (reply) reply(out);
            ret(0);
        };
    }
    if (w.size() >= 4 && w[0] == kAfterPathCall)                 // open, remove, ...: the driver, its file, does it open one
        return [this, addr = w[1], file = w[2], opens = w[3] != 0](uint32_t r) {
            if (opens && static_cast<int32_t>(r) >= 0) {
                Device d{};
                for (const Device& o : devices_) if (o.addr == addr) d = o;
                const int fd = freeFd();
                deviceFiles_[fd] = DeviceFile{d, file};
                ret(static_cast<uint32_t>(fd));
            } else { freeMem(file); ret(!opens && static_cast<int32_t>(r) > 0 ? 0 : r); }     // ioman makes 0 of any success
        };
    if (w.size() >= 3 && w[0] == kAfterFileCall)                 // read, close, ...: the driver's file, does it close it
        return [this, file = w[1], closes = w[2] != 0](uint32_t r) { if (closes) freeMem(file); ret(r); };
    return nullptr;
}

void IopKernel::libIoman(int fn) {
    // Driver operations, in the order of the driver's table.
    enum { opInit, opDeinit, opFormat, opOpen, opClose, opRead, opWrite, opLseek, opIoctl, opRemove, opMkdir, opRmdir,
           opDopen, opDclose, opDread, opGetstat, opChstat };
    constexpr uint32_t kUnsupported = static_cast<uint32_t>(-48);
    if (fn == 20) {                                             // AddDrv({ name, type, version, description, operations })
        const Device d{readString(cpu.read32(arg(0)), 32), arg(0), cpu.gpr[28]};
        devices_.push_back(d);
        auto added = [this, d](uint32_t r) {
            const bool ok = static_cast<int32_t>(r) >= 0;
            if (!ok) devices_.erase(std::remove_if(devices_.begin(), devices_.end(), [&](const Device& o) { return o.addr == d.addr; }), devices_.end());
            if (log) log("[iop] device \"" + d.name + "\" " + (ok ? "registered\n" : "refused to start\n"));
            ret(ok ? 0 : static_cast<uint32_t>(-1));
        };
        if (!callDevice(d, opInit, d.addr, 0, 0, 0, added)) added(0);
        return;
    }
    if (fn == 21) {                                             // DelDrv(name)
        const std::string name = readString(arg(0), 32);
        for (size_t i = 0; i < devices_.size(); ++i) {
            if (devices_[i].name != name) continue;
            const Device d = devices_[i];
            devices_.erase(devices_.begin() + static_cast<long>(i));
            if (!callDevice(d, opDeinit, d.addr, 0, 0, 0, [this](uint32_t) { ret(0); })) ret(0);
            return;
        }
        ret(static_cast<uint32_t>(-1));
        return;
    }
    // Calls that name a path: open, remove, mkdir, rmdir, dopen, getstat, chstat, format.
    if (fn == 4 || (fn >= 10 && fn <= 13) || (fn >= 16 && fn <= 18)) {
        uint32_t unit = 0, rest = 0;
        if (const Device* found = findDevice(readString(arg(0), 256), unit, rest)) {
            const Device d = *found;
            const uint32_t file = alloc(16), path = arg(0) + rest, a1 = arg(1), a2 = arg(2);
            cpu.write32(file, fn == 4 ? a1 : 0); cpu.write32(file + 4, unit);
            cpu.write32(file + 8, d.addr); cpu.write32(file + 12, 0);
            const bool opens = fn == 4 || fn == 13;
            static constexpr int op[] = {opOpen, 0, 0, 0, 0, 0, opRemove, opMkdir, opRmdir, opDopen, 0, 0, opGetstat, opChstat, opFormat};
            const std::vector<uint32_t> note = {kAfterPathCall, d.addr, file, opens};
            const After done = makeAfter(note);
            if (!callDevice(d, op[fn - 4], file, path, a1, a2, done, note)) done(kUnsupported);
            return;
        }
    }
    // Calls on an open file: close, read, write, lseek, ioctl, dclose, dread.
    if ((fn >= 5 && fn <= 9) || fn == 14 || fn == 15) {
        if (auto it = deviceFiles_.find(static_cast<int>(arg(0))); it != deviceFiles_.end()) {
            const DeviceFile f = it->second;
            const bool closes = fn == 5 || fn == 14;
            if (closes) deviceFiles_.erase(it);
            const int op = fn == 14 ? opDclose : fn == 15 ? opDread : opClose + (fn - 5);
            const std::vector<uint32_t> note = {kAfterFileCall, f.file, closes};
            const After done = makeAfter(note);
            if (!callDevice(f.device, op, f.file, arg(1), arg(2), 0, done, note)) done(closes ? 0 : kUnsupported);
            return;
        }
    }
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
        const int fd = freeFd();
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
    case 7:                                                     // write: the console, or a read-only disc
        if (arg(0) == 1 || arg(0) == 2) { std::string s; for (uint32_t i = 0; i < std::min<uint32_t>(arg(2), 0x10000); ++i) s += static_cast<char>(cpu.read8(arg(1) + i)); print(s); ret(arg(2)); }
        else ret(static_cast<uint32_t>(-1));
        break;
    case 8: {                                                   // lseek(fd, off, whence)
        auto it = files_.find(static_cast<int>(arg(0)));
        if (it == files_.end()) { ret(static_cast<uint32_t>(-9)); break; }
        File& f = it->second;
        const int32_t off = static_cast<int32_t>(arg(1));
        int64_t p = arg(2) == 0 ? off : arg(2) == 1 ? static_cast<int64_t>(f.pos) + off : static_cast<int64_t>(f.size) + off;
        f.pos = static_cast<uint32_t>(std::clamp<int64_t>(p, 0, f.size));
        ret(f.pos); break; }
    case 16: {                                                  // getstat(name, { mode, attributes, size, times, size's upper half })
        uint32_t lsn = 0, size = 0;
        std::string path = readString(arg(0), 256);
        if (const size_t colon = path.find(':'); colon != std::string::npos) path = path.substr(colon + 1);
        if (!findFile || !findFile(path, lsn, size)) { ret(static_cast<uint32_t>(-2)); break; }
        for (uint32_t i = 0; i < 40; i += 4) cpu.write32(arg(1) + i, 0);
        cpu.write32(arg(1), 0x2000 | 0x124); cpu.write32(arg(1) + 8, size);
        ret(0); break; }                                        // (the disc's driver says 1; ioman makes 0 of any success)
    default: unknownCalls_.push_back(0xB00 | fn); ret(static_cast<uint32_t>(-1)); break;
    }
}

void IopKernel::libTimrman(int fn) {
    auto timer = [&](uint32_t id) -> HwTimer* { return id >= 1 && id <= 6 && timers_[id - 1].used ? &timers_[id - 1] : nullptr; };
    switch (fn) {
    case 4: {                                                   // AllocHardTimer(source, size, prescale)
        // The console's own choice: the first free counter with that clock, size and prescaler.
        static constexpr struct { uint32_t sources, size, prescale; } kinds[6] = {{0xB, 16, 1}, {0xD, 16, 1}, {1, 16, 8}, {5, 32, 1}, {1, 32, 256}, {1, 32, 256}};
        int found = -1;
        for (int i : {2, 5, 4, 3, 0, 1})
            if (found < 0 && !timers_[i].used && (kinds[i].sources & arg(0)) && kinds[i].size == arg(1) && kinds[i].prescale >= arg(2)) found = i;
        for (int i = 0; i < 6 && found < 0; ++i) if (!timers_[i].used) found = i;
        if (found < 0) { ret(static_cast<uint32_t>(-150)); break; }
        timers_[found] = HwTimer{true, false, arg(0), std::max<uint32_t>(arg(2), 1), 0, 0, 0, 0, 0, 1};
        counters_[found] = RootCounter{};
        ret(static_cast<uint32_t>(found + 1)); break; }
    case 5: ret(timer(arg(0)) ? 0 : static_cast<uint32_t>(-151)); break;
    case 6: if (HwTimer* t = timer(arg(0))) *t = HwTimer{}; if (arg(0) >= 1 && arg(0) <= 6) counters_[arg(0) - 1] = RootCounter{}; ret(0); break;
    // The counter's registers: SetTimerMode, GetTimerStatus, SetTimerCounter, SetTimerCompare, GetTimerCompare.
    case 7: if (timer(arg(0))) counterWrite(static_cast<int>(arg(0)) - 1, 1, arg(1)); ret(0); break;
    case 8: ret(timer(arg(0)) ? counterRead(static_cast<int>(arg(0)) - 1, 1) : 0); break;
    case 9: if (timer(arg(0))) counterWrite(static_cast<int>(arg(0)) - 1, 0, arg(1)); ret(0); break;
    case 11: if (timer(arg(0))) counterWrite(static_cast<int>(arg(0)) - 1, 2, arg(1)); ret(0); break;
    case 12: ret(timer(arg(0)) ? counters_[arg(0) - 1].target : 0); break;
    case 13: case 14: case 15: ret(0); break;                   // hold registers
    case 17: ret(timer(arg(0)) ? counters_[arg(0) - 1].mode : static_cast<uint32_t>(-151)); break;
    case 21: ret(0); break;                                     // SetOverflowHandler: 32 bits don't run over
    case 10: {                                                  // GetTimerCounter
        HwTimer* t = timer(arg(0));
        if (t && counters_[arg(0) - 1].on) { ret(counterRead(static_cast<int>(arg(0)) - 1, 0)); break; }
        ret(t ? static_cast<uint32_t>(cycles_ / t->prescale) : 0); break; }
    case 16: {                                                  // GetHardTimerIntrCode
        static constexpr uint32_t irq[6] = {4, 5, 6, 14, 15, 16};
        ret(timer(arg(0)) ? irq[arg(0) - 1] : static_cast<uint32_t>(-151)); break; }
    case 20: {                                                  // SetTimerHandler(id, compare, handler, arg)
        HwTimer* t = timer(arg(0));
        if (!t) { ret(static_cast<uint32_t>(-151)); break; }
        t->compare = arg(1); t->handler = arg(2); t->arg = arg(3); t->gp = cpu.gpr[28];
        ret(0); break; }
    case 22: {                                                  // SetupHardTimer(id, source, mode, prescale)
        HwTimer* t = timer(arg(0));
        if (!t) { ret(static_cast<uint32_t>(-151)); break; }
        t->source = arg(1); t->prescale = std::max<uint32_t>(arg(3), 1); t->unit = 1;
        ret(0); break; }
    case 23: {                                                  // StartHardTimer
        HwTimer* t = timer(arg(0));
        if (!t) { ret(static_cast<uint32_t>(-151)); break; }
        t->running = true;
        // source 1 = system clock; HLINE (4) ticks at ~15.7 kHz
        const uint64_t unit = t->source == 4 ? 2350 : 1;
        if (t->unit != unit) {                                  // (once, however often it is started)
            t->prescale = static_cast<uint32_t>(std::max<uint64_t>(t->prescale / std::max<uint32_t>(t->unit, 1), 1) * unit);
            t->unit = static_cast<uint32_t>(unit);
        }
        t->next = cycles_ + static_cast<uint64_t>(std::max<uint32_t>(t->compare, 1)) * t->prescale;
        ret(0); break; }
    case 24: if (HwTimer* t = timer(arg(0))) t->running = false; ret(0); break;
    default: unknownCalls_.push_back(0xC00 | fn); ret(0); break;
    }
}

void IopKernel::libVblank(int fn) {
    switch (fn) {
    case 4: case 5: case 6: case 7: {                           // WaitVblank*: until the next picture
        Thread* c = cur();
        ret(0);
        if (!c) break;
        const uint64_t frame = fieldCycles_;
        c->wakeAt = (cycles_ / frame + 1) * frame;
        block(Wait::Delay, 0);
        break; }
    case 8:                                                     // RegisterVblankHandler(start/end, priority, handler, arg)
        vblankHandlers_.push_back({arg(0), arg(2), arg(3), cpu.gpr[28]});
        if (!nextVblank_) nextVblank_ = (cycles_ / fieldCycles_ + 1) * fieldCycles_;
        ret(KE_OK); break;
    case 9: {                                                   // ReleaseVblankHandler(start/end, handler)
        const uint32_t e = arg(0), f = arg(1);
        vblankHandlers_.erase(std::remove_if(vblankHandlers_.begin(), vblankHandlers_.end(),
                              [&](const VblankHandler& h) { return h.atEnd == e && h.func == f; }), vblankHandlers_.end());
        ret(KE_OK); break; }
    default: unknownCalls_.push_back(0xD00 | fn); ret(0); break;
    }
}

// Message boxes: threads pass each other the address of a message { next, priority, ... }.
void IopKernel::libThmsgbx(int fn) {
    constexpr uint32_t kUnknown = static_cast<uint32_t>(-410), kNoMessage = static_cast<uint32_t>(-424);
    const uint32_t id = fn == 8 || fn == 9 ? arg(1) : arg(0);
    auto it = boxes_.find(static_cast<int>(id));
    if (fn == 4) {                                              // CreateMbx({ attr, option })
        const int n = nextId_++;
        boxes_[n] = Mailbox{cpu.read32(arg(0)), cpu.read32(arg(0) + 4), {}, {}};
        ret(static_cast<uint32_t>(n));
        return;
    }
    if (fn > 12 || fn < 4 || fn == 10) { unknownCalls_.push_back(0xE00 | static_cast<uint64_t>(fn)); ret(0); return; }
    if (it == boxes_.end()) { ret(kUnknown); return; }
    Mailbox& box = it->second;
    switch (fn) {
    case 5:                                                     // DeleteMbx
        for (int w : box.waiters) makeReady(threads_[w], static_cast<uint32_t>(-425));
        boxes_.erase(it);
        ret(KE_OK); break;
    case 6: case 7: {                                           // SendMbx / iSendMbx(id, message)
        const uint32_t msg = arg(1);
        ret(KE_OK);
        if (!box.waiters.empty()) {
            Thread& t = threads_[box.waiters.front()]; box.waiters.pop_front();
            if (t.evResult) cpu.write32(t.evResult, msg);
            makeReady(t, KE_OK);
            break;
        }
        auto at = box.messages.end();
        if (box.attr & 4) {                                     // by priority, lowest number first
            const uint8_t p = cpu.read8(msg + 4);
            at = std::find_if(box.messages.begin(), box.messages.end(), [&](uint32_t m) { return cpu.read8(m + 4) > p; });
        }
        box.messages.insert(at, msg);
        for (size_t i = 0; i < box.messages.size(); ++i)        // the real kernel links them in a ring
            cpu.write32(box.messages[i], box.messages[(i + 1) % box.messages.size()]);
        break; }
    case 8: case 9: {                                           // ReceiveMbx / PollMbx(message**, id)
        const uint32_t out = arg(0);
        if (!box.messages.empty()) {
            if (out) cpu.write32(out, box.messages.front());
            box.messages.pop_front();
            ret(KE_OK); break;
        }
        if (fn == 9) { ret(kNoMessage); break; }
        Thread* c = cur();
        if (!c) { ret(static_cast<uint32_t>(KE_ILLEGAL_CONTEXT)); break; }
        ret(KE_OK);
        c->evResult = out;
        enqueue(box.waiters, current_, box.attr);
        block(Wait::Mbx, it->first);
        break; }
    default: {                                                  // ReferMbxStatus(id, info)
        const uint32_t p = arg(1);
        const uint32_t v[7] = {box.attr, box.option, static_cast<uint32_t>(box.waiters.size()), static_cast<uint32_t>(box.messages.size()),
                               box.messages.empty() ? 0 : box.messages.front(), 0, 0};
        for (uint32_t i = 0; i < 7; ++i) cpu.write32(p + i * 4, v[i]);
        ret(KE_OK); break; }
    }
}

uint32_t IopKernel::Pool::take(uint32_t bytes) {
    bytes = block ? block : (bytes + 15) & ~7u;       // 8 bytes of bookkeeping, as in the real ones
    for (const auto& [base, n] : areas) {
        uint32_t at = base;
        for (auto u = used.lower_bound(base); ; ++u) {
            const uint32_t end = u == used.end() || u->first >= base + n ? base + n : u->first;
            if (end - at >= bytes) { used[at] = bytes; return at; }
            if (end == base + n) break;
            at = u->first + u->second;
        }
    }
    return 0;
}

uint32_t IopKernel::Pool::freeBytes() const {
    uint32_t n = 0;
    for (const auto& a : areas) n += a.second;
    for (const auto& u : used) n -= u.second;
    return n;
}

bool IopKernel::giveBack(Pool& p, uint32_t addr) {
    if (!p.used.erase(addr & 0x1FFFFF)) return false;
    while (!p.waiters.empty()) {
        const auto [id, bytes] = p.waiters.front();
        const uint32_t at = p.take(bytes);
        if (!at) break;
        p.waiters.pop_front();
        makeReady(threads_[id], at);                            // the wait returns the address
    }
    return true;
}

void IopKernel::libPool(int fn, bool fixedSize) {
    constexpr uint32_t kIllegal = static_cast<uint32_t>(-427);  // not a block of this pool
    const uint32_t unknown = static_cast<uint32_t>(fixedSize ? -412 : -411);
    if (fn == 4) {                                              // Create({ attr, option, (block size, blocks) or size })
        const uint32_t p = arg(0);
        Pool pool;
        pool.attr = cpu.read32(p); pool.option = cpu.read32(p + 4);
        if (pool.attr & ~0x201u) { ret(static_cast<uint32_t>(KE_ILLEGAL_ATTR)); return; }
        pool.block = fixedSize ? (cpu.read32(p + 8) + 3) & ~3u : 0;
        pool.size = fixedSize ? pool.block * cpu.read32(p + 12) : (cpu.read32(p + 8) + 7) & ~7u;
        const uint32_t base = pool.size ? alloc(pool.size, pool.attr & 0x200 ? 1 : 0) : 0;
        if (!base) { ret(static_cast<uint32_t>(KE_NO_MEMORY)); return; }
        if (!fixedSize) pool.size -= std::min(pool.size, 40u);   // its own bookkeeping
        pool.areas.push_back({base, pool.size});
        const int id = nextId_++;
        pools_[static_cast<uint32_t>(id)] = pool;
        ret(static_cast<uint32_t>(id));
        return;
    }
    if (fn > 12 || fn < 4 || fn == 10) { unknownCalls_.push_back(0x1300 | static_cast<uint64_t>(fn)); ret(0); return; }
    auto it = pools_.find(arg(0));
    if (it == pools_.end()) { ret(unknown); return; }
    Pool& pool = it->second;
    const uint32_t bytes = fixedSize ? pool.block : arg(1);
    switch (fn) {
    case 5:                                                     // Delete
        for (const auto& w : pool.waiters) makeReady(threads_[w.first], static_cast<uint32_t>(-425));
        for (const auto& a : pool.areas) freeMem(a.first);
        pools_.erase(it);
        ret(KE_OK); break;
    case 6: case 7: case 8: {                                   // Allocate (waits) / pAllocate / ipAllocate
        // Errors are negative numbers, not 0.
        if (!fixedSize && static_cast<int32_t>(bytes) > static_cast<int32_t>(pool.size)) { ret(kIllegal); break; }
        const bool sound = fixedSize || static_cast<int32_t>((bytes + 15) & ~7u) > 0;
        const uint32_t at = sound && pool.waiters.empty() ? pool.take(bytes) : 0;
        if (at || fn != 6 || !cur() || !sound) { ret(at ? at : static_cast<uint32_t>(KE_NO_MEMORY)); break; }
        auto place = pool.waiters.end();
        if (pool.attr & 1) place = std::find_if(pool.waiters.begin(), pool.waiters.end(), [&](const auto& w) { return threads_[w.first].prio > cur()->prio; });
        pool.waiters.insert(place, {current_, bytes});
        block(Wait::Mbx, static_cast<int>(it->first));
        break; }
    case 9: ret(giveBack(pool, arg(1)) ? KE_OK : kIllegal); break;
    default: {                                                  // ReferStatus
        const uint32_t p = arg(1), spare = pool.freeBytes(), waiting = static_cast<uint32_t>(pool.waiters.size());
        cpu.write32(p, pool.attr); cpu.write32(p + 4, pool.option);
        if (fixedSize) { cpu.write32(p + 8, pool.block); cpu.write32(p + 12, pool.size / std::max<uint32_t>(pool.block, 1));
                         cpu.write32(p + 16, spare / std::max<uint32_t>(pool.block, 1)); cpu.write32(p + 20, waiting); }
        else { cpu.write32(p + 8, pool.size); cpu.write32(p + 12, spare); cpu.write32(p + 16, waiting); }
        ret(KE_OK); break; }
    }
}

void IopKernel::libHeaplib(int fn) {
    if (fn == 4) {                                              // CreateHeap(bytes, flags: 1 = grows) -> heap
        Pool pool;
        pool.size = (arg(0) + 7) & ~7u;
        pool.grows = arg(1) & 1;
        const uint32_t base = pool.size ? alloc(pool.size, arg(1) & 2 ? 1 : 0) : 0;
        if (!base) { ret(0); return; }
        pool.areas.push_back({base, pool.size});
        pool.used[base] = 16;                                   // its header: keeps the heap's address its own
        pools_[base] = pool;
        ret(base);
        return;
    }
    auto it = pools_.find(arg(0) & 0x1FFFFF);
    if (it == pools_.end() || fn > 8) { if (fn > 8) unknownCalls_.push_back(0x1200 | static_cast<uint64_t>(fn)); ret(fn == 7 ? static_cast<uint32_t>(-4) : 0); return; }
    Pool& pool = it->second;
    switch (fn) {
    case 5:                                                     // DeleteHeap
        for (const auto& a : pool.areas) freeMem(a.first);
        pools_.erase(it);
        ret(0); break;
    case 6: {                                                   // AllocHeapMemory(heap, bytes)
        uint32_t at = pool.take(arg(1));
        if (!at && pool.grows) {
            const uint32_t n = std::max(pool.size, (arg(1) + 31) & ~7u), base = alloc(n);
            if (base) { pool.areas.push_back({base, n}); at = pool.take(arg(1)); }
        }
        ret(at); break; }
    case 7: ret(giveBack(pool, arg(1)) ? 0 : static_cast<uint32_t>(-1)); break;   // FreeHeapMemory
    default: ret(pool.freeBytes()); break;                      // HeapTotalFreeSize
    }
}

bool IopKernel::readDisc(uint32_t lsn, uint32_t n, uint32_t buf) {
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
    return ok;
}

// A disc command begins. Its data is there at once, but it is only reported as done a while
// later, as on the console: drivers note that they started something after the call returns, and
// would miss a callback that came before that.
void IopKernel::cdStart(int reason, double seconds) {
    cdBusyUntil_ = cycles_ + std::max<uint64_t>(1000, static_cast<uint64_t>(seconds * 36864000.0));
    cdReason_ = reason;
    if (auto e = events_.find(cdEvents_); e != events_.end()) e->second.bits &= ~1u;
}

// The command is through: whoever waits for it gets to know, by the callback set with
// sceCdCallback or, while a streaming driver has the drive, by that driver's own.
void IopKernel::cdEvent() {
    if (!cdReason_ || cycles_ < cdBusyUntil_) return;
    const int reason = std::exchange(cdReason_, 0);
    setEventBits(cdEvents_, 0x29);
    auto call = [this](uint32_t f, uint32_t gp, uint32_t arg) {
        if (f) defer(f, arg, 0, 0, gp);
    };
    if (cdStreamFlag_ == 1 || cdStreamFlag_ == 2) call(cdStreamCb_[cdStreamFlag_ - 1], cdStreamCbGp_[cdStreamFlag_ - 1], 0);
    else if (reason != kCdNop) call(cdCallback_, cdCallbackGp_, static_cast<uint32_t>(reason));
}

void IopKernel::setEventBits(int id, uint32_t bits) {
    auto it = events_.find(id);
    if (it == events_.end()) return;
    it->second.bits |= bits;
    checkEventWaiters(id);
}

// sceCdRead and its variants: `mode` points at { tries, spin, sector layout }.
bool IopKernel::cdRead(uint32_t lsn, uint32_t n, uint32_t buf, uint32_t mode) {
    if (cdReason_) return false;                                // still busy: drivers ask again
    ++cdReads_;
    if (log && cdReads_ <= 12) {
        char b[160];
        std::snprintf(b, sizeof b, "[iop] sceCdRead(lsn %u, %u sectors) into IOP 0x%05X\n", lsn, n, buf & 0x1FFFFF);
        log(b);
    }
    const uint32_t layout = mode > 0x1000 && discType != 0x14 ? cpu.read8(mode + 2) : 0;
    bool ok = true;
    if ((layout == 1 || layout == 2) && readSectorAs) {
        const uint32_t bytes = layout == 1 ? 2328 : 2340;
        std::vector<uint8_t> one(bytes);
        for (uint32_t i = 0; i < n && ok; ++i) {
            ok = readSectorAs(lsn + i, bytes, one.data());
            for (uint32_t k = 0; k < bytes && ok; ++k) cpu.write8(buf + i * bytes + k, one[k]);
        }
    } else if (n) ok = readDisc(lsn, n, buf);
    cdError_ = ok ? 0 : driveReady() ? 0x30 : 0x13;              // (not ready)
    cdReadBytes_ = ok ? n * 2048 : 0;
    cdStart(1, drive.seconds(lsn, std::min(n, 0x8000u), discType == 0x14));
    return true;
}

// The drive library's back door, for Sony's own streaming and file modules (which games carry on
// their discs: CDVDSTM.IRX).
void IopKernel::libCdSC(uint32_t code, uint32_t param) {
    auto block = [&] { if (!cdBlock_) cdBlock_ = alloc(1024); return cdBlock_; };
    auto put = [&](uint32_t v) { if (param) cpu.write32(param, v); };
    switch (code) {
    case 0xFFFFFFFFu: put(cdError_); ret(cdStreamFlag_); break;                 // the last error; who streams
    case 0: case 1: case 2: put(cdError_); cdStreamFlag_ = code; ret(code); break;  // nobody / an IOP module / the EE streams
    case 0xFFFFFFFEu: if (param) cdError_ = cpu.read32(param) & 0xFF; ret(cdError_); break;
    case 0xFFFFFFFDu: case 0xFFFFFFFCu: ret(0); break;                          // no second read, no key
    case 0xFFFFFFF8u: ret(1); break;                                            // spin speed
    case 0xFFFFFFF7u: ret(0x0230); break;                                       // library version
    case 0xFFFFFFF6u: ret(param ? cpu.read32(param) : 0); break;                // the EE is at work
    case 0xFFFFFFE7u: case 0xFFFFFFF5u:                                         // the event flag set when a command is through
        if (!events_.count(cdEvents_)) { cdEvents_ = nextId_++; events_[cdEvents_] = EventFlag{cdReason_ ? 0x28u : 0x29u, 2, 0, {}}; }
        ret(static_cast<uint32_t>(cdEvents_)); break;
    case 0xFFFFFFF4u: case 0xFFFFFFF3u: ret(1); break;                          // the right kind of disc
    case 0xFFFFFFF2u: put(block()); ret(0xFF); break;
    case 0xFFFFFFF1u: ret(15000); break;                                        // time-outs, in ms
    case 0xFFFFFFF0u: put(block() + 1020); ret(0xFF); break;
    case 0xFFFFFFEFu: ret(5000); break;
    case 0xFFFFFFEEu: ret(0); break;
    case 0xFFFFFFEAu: ret(dualLayer ? 1 : 0); break;
    case 0xFFFFFFE9u: ret(param ? cpu.read32(param) : 0); break;                // sector numbers are the same for both layers here
    default: ret(0); break;
    }
}

uint64_t IopKernel::nextTimedCall() const {
    uint64_t next = ~0ull;
    for (const Alarm& a : alarms_) next = std::min(next, a.at);
    if (wantsVblank()) next = std::min(next, nextVblank_);
    return next;
}

// Alarms and vertical blank handlers that are due.
bool IopKernel::timedCalls() {
    for (size_t i = 0; i < alarms_.size(); ++i) {
        const Alarm a = alarms_[i];
        if (cycles_ < a.at) continue;
        alarms_.erase(alarms_.begin() + static_cast<long>(i));
        callInInterrupt(a.func, a.arg, 0, 0, a.gp, {IntrAfter::AlarmAgain, 0, a.func, a.arg, a.gp});
        return true;
    }
    if (wantsVblank() && cycles_ >= nextVblank_) {
        nextVblank_ = (cycles_ / fieldCycles_ + 1) * fieldCycles_;
        raiseIrq(0); raiseIrq(11);
        for (const VblankHandler& h : vblankHandlers_)
            defer(h.func, h.arg, 0, 0, h.gp);
    }
    return false;
}

// A module file on the disc: its name without the folders, and its contents.
bool IopKernel::moduleImage(const std::string& path, std::string& name, std::vector<uint8_t>& image) {
    const size_t colon = path.find(':'), slash = path.find_last_of("\\/:");
    name = slash == std::string::npos ? path : path.substr(slash + 1);
    if (const size_t semi = name.find(';'); semi != std::string::npos) name.resize(semi);
    uint32_t lsn = 0, size = 0;
    if (findFile && readSectors && findFile(colon == std::string::npos ? path : path.substr(colon + 1), lsn, size) && size) {
        image.resize((size + 2047) / 2048 * 2048);
        if (!readSectors(lsn, static_cast<uint32_t>(image.size() / 2048), image.data())) image.clear();
    }
    if (image.empty() && log) log("[iop] couldn't load " + path + "\n");
    return !image.empty();
}

// Starts a module for the calling thread, which waits until its start function is through.
void IopKernel::startModuleFor(const std::string& name, const std::vector<uint8_t>& image, const std::string& args, uint32_t result) {
    Thread* c = cur();
    const int thread = c ? c->id : -1;
    auto finished = std::make_shared<std::pair<bool, uint32_t>>(false, 0);
    const bool ok = loadModule(name, image, args, [this, thread, result, finished](int32_t id, int32_t r) {
        if (result) cpu.write32(result, static_cast<uint32_t>(r));
        *finished = {true, static_cast<uint32_t>(id)};
        auto t = threads_.find(thread);
        if (t != threads_.end() && t->second.state == TS::Waiting && t->second.wait == Wait::EeRpc && t->second.waitId == -7)
            makeReady(t->second, static_cast<uint32_t>(id));
    });
    if (!ok) { ret(static_cast<uint32_t>(-201)); return; }      // KE_ILLEGAL_OBJECT
    ret(finished->second);
    if (!finished->first) block(Wait::EeRpc, -7);
}

// Loading modules from a module: in one go (LoadStartModule) or in two steps.
void IopKernel::libModload(int fn) {
    auto bytes = [&](uint32_t n, uint32_t at) { std::string a; for (uint32_t i = 0; at && i < std::min<uint32_t>(n, 252); ++i) a += static_cast<char>(cpu.read8(at + i)); return a; };
    std::string name;
    std::vector<uint8_t> image;
    switch (fn) {
    case 5: case 6: {                                           // LoadModuleAddress / LoadModule(path): started later
        const std::string path = readString(arg(0), 256);
        const int id = nextModuleId_;
        if (path.rfind("rom", 0) != 0 && !moduleImage(path, name, image)) { ret(static_cast<uint32_t>(-203)); break; }   // KE_NOFILE
        ++nextModuleId_;
        loadedModules_[id] = LoadedModule{name, std::move(image)};
        ret(static_cast<uint32_t>(id)); break; }
    case 9: case 10: {                                          // LoadModuleBufferAddress / LoadModuleBuffer(file in memory)
        const uint32_t at = arg(0) & 0x1FFFFF;
        const uint32_t n = std::min<uint32_t>(0x200000 - at, 512 * 1024);
        const uint8_t* p = cpu.hostPointer(at, n);
        if (!p || std::memcmp(p, "\x7F" "ELF", 4) != 0) { ret(static_cast<uint32_t>(-201)); break; }
        const int id = nextModuleId_++;
        loadedModules_[id] = LoadedModule{"module in memory", std::vector<uint8_t>(p, p + n)};
        ret(static_cast<uint32_t>(id)); break; }
    case 7: {                                                   // LoadStartModule(path, argument bytes, arguments, result*)
        const std::string path = readString(arg(0), 256), args = bytes(arg(1), arg(2));
        const uint32_t result = arg(3);
        if (path.rfind("rom", 0) == 0) { if (result) cpu.write32(result, 0); ret(static_cast<uint32_t>(nextModuleId_++)); break; }
        if (!cur() || !moduleImage(path, name, image)) { ret(static_cast<uint32_t>(-203)); break; }
        argv0 = path;
        startModuleFor(name, image, args, result);
        break; }
    case 8: {                                                   // StartModule(id, name, argument bytes, arguments, result*)
        const int id = static_cast<int>(arg(0));
        auto it = loadedModules_.find(id);
        const std::string args = bytes(arg(2), arg(3));
        const uint32_t result = arg(4);
        if (it == loadedModules_.end()) { ret(static_cast<uint32_t>(-202)); break; }   // KE_UNKNOWN_MODULE
        const LoadedModule m = std::move(it->second);
        loadedModules_.erase(it);
        if (m.image.empty()) { if (result) cpu.write32(result, 0); ret(static_cast<uint32_t>(id)); break; }   // the console's own: built in
        forcedModuleId_ = id;
        if (arg(1)) argv0 = readString(arg(1), 252);
        startModuleFor(m.name, m.image, args, result);
        forcedModuleId_ = 0; argv0.clear();
        break; }
    case 15: ret(0); break;                                     // IsIllegalBootDevice
    case 16: case 18: {                                         // GetModuleIdList(ids, room, count*), GetModuleIdListByName(name, ids, room, count*)
        const std::string wanted = fn == 18 && arg(0) ? readString(arg(0), 64) : std::string();
        const uint32_t list = arg(fn == 18 ? 1 : 0), room = arg(fn == 18 ? 2 : 1), count = arg(fn == 18 ? 3 : 2);
        uint32_t n = 0, all = 0;
        auto add = [&](const std::string& named, int id) {
            if (!wanted.empty() && named != wanted) return;
            ++all;
            if (list && n < room) cpu.write32(list + 4 * n++, static_cast<uint32_t>(id));
        };
        for (int i = 0; i < kNumResidents; ++i) add(kResidents[i].name, kFirstResident + i);
        for (const Module& m : modules_) add(m.internalName, m.id);
        if (count) cpu.write32(count, all);
        ret(n); break; }
    case 17: {                                                  // ReferModuleStatus(id, status*)
        const Module* m = nullptr;
        Module own{};
        if (const int k = static_cast<int>(arg(0)) - kFirstResident; k >= 0 && k < kNumResidents) {
            own.id = kFirstResident + k; own.internalName = kResidents[k].name; own.version = kResidents[k].version; m = &own;
        }
        for (const Module& x : modules_) if (x.id == static_cast<int>(arg(0))) m = &x;
        if (!m) { ret(static_cast<uint32_t>(-202)); break; }
        const uint32_t p = arg(1);
        for (uint32_t i = 0; i < 56; ++i) cpu.write8(p + i, i < 55 && i < m->internalName.size() ? static_cast<uint8_t>(m->internalName[i]) : 0);
        const uint32_t v[] = {m->version, static_cast<uint32_t>(m->id), m->entry, m->gp, m->text, m->textSize, m->dataSize, m->bssSize, 0, 0};
        for (uint32_t i = 0; i < 10; ++i) cpu.write32(p + 56 + 4 * i, v[i]);
        ret(KE_OK); break; }
    case 22: { const int id = findModule(readString(arg(0), 64)); ret(id < 0 ? static_cast<uint32_t>(-202) : static_cast<uint32_t>(id)); break; }
    case 28: ret(alloc(arg(1), static_cast<int>(arg(0)), arg(2) & 0x1FFFFF)); break;   // AllocLoadMemory
    case 29: freeMem(arg(0)); ret(0); break;
    default: unknownCalls_.push_back(0xF00 | static_cast<uint64_t>(fn)); ret(static_cast<uint32_t>(-1)); break;
    }
}

// ---------------------------------------------------------------- sio2man: the controller port

void IopKernel::sio2Release() {
    Sema& s = semas_[kSio2Sema];
    sio2Auto_ = false;
    if (!s.waiters.empty()) {
        const int w = s.waiters.front(); s.waiters.pop_front();
        makeReady(threads_[w], KE_OK);
    } else s.count = 1;
}

void IopKernel::libSio2man(int fn) {
    if (fn >= 27 && fn <= 45) fn -= 23;                        // the same functions listed twice
    if (fn >= 4 && fn <= 22) {                                  // the registers one by one
        static constexpr uint8_t reg[] = {0x68, 0x68, 0x6C, 0x40, 0x40, 0x44, 0x44, 0x70, 0x00, 0x00, 0x74, 0x78, 0x78, 0x7C, 0x7C, 0x60, 0x64, 0x80, 0x80};
        const uint32_t at = 0x1F808200u + reg[fn - 4] + (fn >= 7 && fn <= 10 ? (arg(0) & 3) * 8 : fn == 12 || fn == 13 ? (arg(0) & 15) * 4 : 0);
        switch (fn) {
        case 4: case 15: case 17: case 19: case 21: hwWrite32(at, arg(0), 4); ret(0); break;
        case 7: case 9: case 12: hwWrite32(at, arg(1), 4); ret(0); break;
        default: ret(hwRead32(at, 4)); break;
        }
        return;
    }
    switch (fn) {
    case 23 + 0x40: case 24 + 0x40:                             // the old versions of the next ones
    case 23: case 24: case 46: case 47: case 48: case 49: case 50: case 61: case 63: {   // take the port
        Sema& s = semas_[kSio2Sema];
        ret(KE_OK);
        sio2Auto_ = fn > 0x40;
        if (s.count > 0) { s.count = 0; break; }
        if (!cur()) { ret(static_cast<uint32_t>(KE_ILLEGAL_CONTEXT)); break; }
        s.waiters.push_back(current_);
        block(Wait::Sema, kSio2Sema);
        break; }
    case 26: case 52: case 62: sio2Release(); ret(0); break;    // give it back
    case 25: case 51: {                                         // transfer { status, port settings, commands, ..., sizes, buffers, DMA }
        const uint32_t p = arg(0);
        auto word = [&](uint32_t i) { return cpu.read32(p + 4 * i); };
        for (uint32_t i = 0; i < 4; ++i) { sio2.ctrl1[i] = word(1 + i); sio2.ctrl2[i] = word(5 + i); }
        for (uint32_t i = 0; i < 16; ++i) sio2.send3[i] = word(10 + i);
        sio2.clearFifos();
        const uint32_t sent = std::min<uint32_t>(word(27), 4096), wanted = std::min<uint32_t>(word(28), 4096), from = word(29), to = word(30);
        const uint32_t inDma = word(31), inBytes = std::min<uint32_t>(word(32) * word(33) * 4, 4096);
        const uint32_t outDma = word(34), outBytes = std::min<uint32_t>(word(35) * word(36) * 4, 4096);
        for (uint32_t i = 0; i < sent; ++i) sio2.push(cpu.read8(from + i));
        if (inDma) sio2.blocksIn(word(32) * 4);
        if (inDma) for (uint32_t i = 0; i < inBytes; ++i) sio2.push(cpu.read8(inDma + i));
        sio2.transfer();
        if (outDma && word(35)) for (uint32_t i = 0; i < outBytes; ++i) cpu.write8(outDma + i, sio2.inBlocks(i, word(35) * 4));
        cpu.write32(p, sio2.recv1); cpu.write32(p + 36, sio2.recv2); cpu.write32(p + 104, sio2.recv3);
        for (uint32_t i = 0; i < wanted; ++i) cpu.write8(to + i, sio2.pop());
        if (log && sio2.transfers == 1) log("[pad] the game talks to the controller with its own driver\n");
        if (sio2Auto_) sio2Release();
        ret(1); break; }
    // Multitap: a driver for it may put its own functions in; without one, one slot per port.
    case 53: case 54: case 55: case 56: sio2Slots_[fn - 53] = arg(0); sio2SlotsGp_ = cpu.gpr[28]; ret(0); break;
    case 57: case 58: case 59: case 60: {
        if (const uint32_t f = sio2Slots_[fn - 57]) { const uint32_t a[4] = {arg(0), 0, 0, 0}; callOnThread(f, a, sio2SlotsGp_, nullptr); break; }
        if (fn == 57) {                                         // change slot { wanted[4], ok[4] }: -1 = leave
            uint32_t all = 1;
            for (uint32_t i = 0; i < 4; ++i) { const uint32_t ok = cpu.read32(arg(0) + 4 * i) + 1 < 2; cpu.write32(arg(0) + 16 + 4 * i, ok); all &= ok; }
            ret(all);
        } else ret(fn == 60 ? 0 : 1);
        break; }
    default: unknownCalls_.push_back(0x1500 | static_cast<uint64_t>(fn)); ret(0); break;
    }
}

// The DMA controller's registers, by channel (0-6 at 0x1F801080, 7-14 at 0x1F801500).
void IopKernel::libDmacman(int fn) {
    const uint32_t ch = arg(0), at = (ch < 7 ? 0x1F801080u + ch * 16 : 0x1F801500u + (ch - 7) * 16);
    auto start = [&] { hwWrite32(at + 8, hwRead32(at + 8, 4) | 0x01000000u, 4); };
    if (fn >= 4 && fn <= 11) {                                  // set/get MADR, BCR, CHCR, TADR
        const uint32_t reg = at + static_cast<uint32_t>((fn - 4) / 2) * 4;
        if (ch > 14) { ret(0); return; }
        if (fn & 1) ret(hwRead32(reg, 4)); else { hwWrite32(reg, arg(1), 4); ret(0); }
        return;
    }
    switch (fn) {
    case 14: hwWrite32(0x1F8010F0, arg(0), 4); ret(0); break;
    case 15: ret(hwRead32(0x1F8010F0, 4)); break;
    case 16: hwWrite32(0x1F801570, arg(0), 4); ret(0); break;
    case 17: ret(hwRead32(0x1F801570, 4)); break;
    case 20: hwWrite32(0x1F8010F4, arg(0), 4); ret(0); break;
    case 21: ret(hwRead32(0x1F8010F4, 4)); break;
    case 22: hwWrite32(0x1F801574, arg(0), 4); ret(0); break;
    case 23: ret(hwRead32(0x1F801574, 4)); break;
    case 28:                                                    // sceSetSliceDMA(channel, address, block words, blocks, direction)
        if (ch > 12) { ret(0); break; }
        hwWrite32(at, arg(1) & 0xFFFFFF, 4);
        hwWrite32(at + 4, (arg(2) & 0xFFFF) | arg(3) << 16, 4);
        hwWrite32(at + 8, (arg(4) & 1) | 0x200 | (arg(4) & 1 ? 0 : 0x40000000u), 4);
        ret(1); break;
    case 32: if (ch < 15) start(); ret(0); break;               // sceStartDMA
    case 33: case 34: case 35: ret(0); break;                   // priority, enable, disable: always enabled
    default: unknownCalls_.push_back(0x1000 | fn); ret(0); break;
    }
}

// ---------------------------------------------------------------- SIF RPC

const IopKernel::Server* IopKernel::findServer(uint32_t sid) const {
    for (const Server& s : servers_) if (s.sid == sid) return &s;
    return nullptr;
}

const IopKernel::Server* IopKernel::serverByAddr(uint32_t sd) const {
    for (const Server& s : servers_) if (s.sd == sd) return &s;
    return nullptr;
}

// The answer to a call from one module to another.
IopKernel::Reply IopKernel::localReply(const std::vector<uint32_t>& note) {
    const uint32_t cd = note[1], recv = note[2], rsize = note[3], server = note[4];
    return [this, cd, recv, rsize, server](const std::vector<uint8_t>& r) {
        for (uint32_t i = 0; recv && i < rsize && i < r.size(); ++i) cpu.write8(recv + i, r[i]);
        rpcEndFromEe({0, 0, 0, 0, 0, 0, 0, cd, 0x8000000Au, server, 0, 0});
    };
}

void IopKernel::rpcCall(uint32_t sid, uint32_t fn, const std::vector<uint8_t>& payload, uint32_t recvSize,
                        Reply reply, std::vector<uint32_t> note) {
    const Server* s = findServer(sid);
    if (!s) { if (reply) reply(std::vector<uint8_t>(recvSize)); return; }
    rpcQueues_[s->queue].push_back(RpcRequest{s->sd, fn, payload, recvSize, std::move(reply), std::move(note)});
    auto qt = queueThread_.find(s->queue);
    if (qt == queueThread_.end()) return;
    auto t = threads_.find(qt->second);
    if (t == threads_.end()) return;
    if (t->second.state == TS::Waiting && t->second.wait == Wait::Rpc && serving_.find(t->first) == serving_.end())
        serveRpc(s->queue, t->second, t->second.ctx, false);
    else if (std::find(loopQueues_.begin(), loopQueues_.end(), s->queue) == loopQueues_.end()) {      // it fetches its requests itself
        if (t->second.state == TS::Waiting && t->second.wait == Wait::Sleep) makeReady(t->second, 0);
        else ++t->second.wakeups;
    }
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
    const CmdHandler h = it->second;
    deferredCalls_.push_back({h.func, 0, h.data, 0, h.gp, true, packet});       // (several in a row: each one's packet is there when its handler runs)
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
        defer(call.endFunc, call.endParam, 0, 0, call.gp);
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
    if (addr >= 0x1F808200 && addr < 0x1F808284) return sio2.read(addr - 0x1F808200);
    if (addr >= 0x1F801540 && addr < 0x1F801560) return sio2Dma_[(addr >> 4) & 1][(addr >> 2) & 3];
    if ((addr >= 0x1F801100 && addr < 0x1F801130) || (addr >= 0x1F801480 && addr < 0x1F8014B0))
        return counterRead(addr < 0x1F801400 ? (addr >> 4) & 3 : 3 + ((addr >> 4) & 3), (addr >> 2) & 3);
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
    if ((addr >= 0x1F801100 && addr < 0x1F801130) || (addr >= 0x1F801480 && addr < 0x1F8014B0)) {
        counterWrite(addr < 0x1F801400 ? (addr >> 4) & 3 : 3 + ((addr >> 4) & 3), (addr >> 2) & 3, value);
        return;
    }
    if (addr >= 0x1F808200 && addr < 0x1F808284) {              // the controller port, for drivers with their own sio2man
        if (sio2.write(addr - 0x1F808200, value)) { sio2OutDma(); raiseIrq(17); }
        return;
    }
    if (addr >= 0x1F801540 && addr < 0x1F801560) {
        const int ch = (addr >> 4) & 1;                         // 0x1F80154x: channel 11 (to the port), 0x1F80155x: 12 (from it)
        const uint32_t shift = (addr & 3) * 8, mask = size >= 4 ? 0xFFFFFFFFu : (size == 2 ? 0xFFFFu : 0xFFu) << shift;
        uint32_t& r = sio2Dma_[ch][(addr >> 2) & 3];
        r = (r & ~mask) | ((value << shift) & mask);
        if (ch == 0 && ((addr >> 2) & 3) == 2 && (r & 0x01000000u)) {
            const uint32_t n = std::min<uint32_t>((sio2Dma_[0][1] & 0xFFFF) * (sio2Dma_[0][1] >> 16) * 4, 4096);
            sio2.blocksIn((sio2Dma_[0][1] & 0xFFFF) * 4);
            for (uint32_t i = 0; i < n; ++i) sio2.push(cpu.read8((sio2Dma_[0][0] & 0x1FFFFF) + i));
            r &= ~0x01000000u;
            raiseIrq(32 + 11);
        }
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

// The controller port's answers, when a driver asked for them by DMA.
void IopKernel::sio2OutDma() {
    uint32_t* d = sio2Dma_[1];
    if (!(d[2] & 0x01000000u)) return;
    const uint32_t n = std::min<uint32_t>((d[1] & 0xFFFF) * (d[1] >> 16) * 4, 4096);
    for (uint32_t i = 0; i < n; ++i) cpu.write8((d[0] & 0x1FFFFF) + i, sio2.inBlocks(i, (d[1] & 0xFFFF) * 4));
    d[2] &= ~0x01000000u;
    raiseIrq(32 + 12);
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
