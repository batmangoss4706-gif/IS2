// Threads that wait by looking again and again.
//
// Some games have a thread go round a loop until something happens: take a lock, look, give the lock back, and once
// more. Shadow of the Colossus does so some 11,000 times a picture, with 33,000 calls to the kernel, for a third of the
// console's time and more than that of ours. Nothing can come of a round that ends with every register, every word of
// memory it touched and every semaphore as they were at its start: the next one will do exactly the same, until something
// from outside changes one of them. So one round is gone through step by step and written down; while everything stays
// as it was, the time up to the next event passes without any more of them.
//
// Often there is a counter in it, to give up after so many times. For that a second round is followed instruction by
// instruction, with a note of which registers and words hold the counter or something that far from it: they may only be
// moved, added to and compared. Then the rounds to come differ in nothing but the counter, up to the one in which a
// comparison would come out differently, and it is known what it will be after any number of them.
//
// (Loops of a single block without calls are dealt with in ee_fast.cpp, inside the slice.)
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include "ps2core/system.h"

namespace ps2 {

namespace {
constexpr uint32_t kMostSteps = 900;            // the longest rounds that are looked for, all in all
constexpr size_t kMostPlaces = 96;              // quadwords one may touch
constexpr int64_t kFar = 1ll << 40;

int32_t word(const uint8_t* at) { int32_t v; std::memcpy(&v, at, 4); return v; }
bool small(uint64_t v) { return v == static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }
}

// Is everything that no counter is in as it was when the round began?
bool System::pollSame() const {
    const PollLoop& p = poll_;
    if (cpu_.pc != p.pc || cpu_.nextPc != p.pc + 4 || currentThread_ != p.thread || idle_ || cpu_.vu0Live) return false;
    if (std::memcmp(p.fpr, cpu_.fpr, sizeof p.fpr) || std::memcmp(&p.hi, &cpu_.hi, sizeof p.hi) || std::memcmp(&p.lo, &cpu_.lo, sizeof p.lo) ||
        std::memcmp(&p.acc, &cpu_.acc, sizeof p.acc)) return false;
    if (p.sa != cpu_.sa || p.fcr31 != cpu_.fcr31 || p.status != cpu_.cop0[12]) return false;
    for (const auto& [id, count] : p.semas) if (id > semas_.size() || !semas_[id - 1].used || semas_[id - 1].count != count) return false;
    return true;
}

// And the counters as well?
bool System::pollHolds() const {
    if (!pollSame() || std::memcmp(poll_.gpr, cpu_.gpr, sizeof poll_.gpr)) return false;
    for (const PollLoop::Place& q : poll_.places) if (std::memcmp(q.at, q.was, 16)) return false;
    return true;
}

// What changed in this round, if all of it went up or down by the same amount: counters, perhaps.
bool System::pollCounters() {
    PollLoop& p = poll_;
    p.step = 0; p.regs = 0; p.words.clear();
    auto grew = [&](int32_t was, int32_t is) {
        const int64_t by = static_cast<int64_t>(is) - was;
        if (!by || by < -4096 || by > 4096 || (p.step && by != p.step)) return false;
        p.step = static_cast<int32_t>(by);
        return true;
    };
    for (int r = 1; r < 32; ++r) {
        const u128 &was = p.gpr[r], &is = cpu_.gpr[r];
        if (!std::memcmp(&was, &is, sizeof was)) continue;
        if (was.hi != is.hi || !small(was.lo) || !small(is.lo) || !grew(static_cast<int32_t>(was.lo), static_cast<int32_t>(is.lo))) return false;
        p.regs |= 1u << r;
    }
    for (const PollLoop::Place& q : p.places)
        for (int k = 0; k < 16; k += 4) {
            if (word(q.at + k) == word(q.was + k)) continue;
            if (!grew(word(q.was + k), word(q.at + k)) || p.words.size() >= 8) return false;
            p.words.push_back({q.addr + k, q.at + k});
        }
    return p.step != 0;
}

// Goes on for up to a few rounds, a step at a time as the interpreter does them. What it does is what the program does
// next anyway: if it turns out not to be such a loop, nothing is lost. Returns whether something asked to be dealt with
// before the program goes on.
bool System::pollTry() {
    PollLoop& p = poll_;
    p.proven = false;
    // Interrupts have to be possible where the time passes, or nothing would ever happen.
    if (cpu_.cycleRate8 < 8 || cpu_.nextPc != cpu_.pc + 4 || !interruptsEnabled() || idle_ || !userCalls_.empty() || cpu_.vu0Live) return false;
    auto begin = [&] {
        p.places.clear(); p.semas.clear();
        p.pc = cpu_.pc; p.thread = currentThread_;
        std::memcpy(p.gpr, cpu_.gpr, sizeof p.gpr); std::memcpy(p.fpr, cpu_.fpr, sizeof p.fpr);
        p.hi = cpu_.hi; p.lo = cpu_.lo; p.acc = cpu_.acc; p.sa = cpu_.sa; p.fcr31 = cpu_.fcr31; p.status = cpu_.cop0[12];
        p.length = cpu_.instructionCount; p.rest = 0; p.limit = kFar;
    };
    begin();
    p.step = 0; p.regs = 0; p.words.clear();

    bool counting = false;                                          // the second round, in which the counters are followed
    uint32_t regs = 0;                                              // where they are now
    std::vector<const uint8_t*> words;

    auto touch = [&](uint32_t addr) {                               // (never across two quadwords: they are aligned)
        if (!Bus::plainMemory(addr & ~15u, 16)) return false;       // reading a register can change something, or tell the time
        const uint8_t* at = bus_.lookAt(addr & ~15u, 16);
        if (!at) return false;
        for (const PollLoop::Place& q : p.places) if (q.at == at) return true;
        if (p.places.size() >= kMostPlaces) return false;
        PollLoop::Place q;
        q.at = at; q.addr = addr & ~15u; std::memcpy(q.was, at, 16);
        p.places.push_back(q);
        return true;
    };
    auto semaphore = [&](uint32_t id) -> const Sema* {
        if (!id || id > semas_.size() || !semas_[id - 1].used) return nullptr;
        for (const auto& s : p.semas) if (s.first == id) return &semas_[id - 1];
        p.semas.push_back({id, semas_[id - 1].count});
        return &semas_[id - 1];
    };
    // Whether the instruction at pc is one of those that may be in such a loop; what it touches is written down first.
    auto allowed = [&]() -> bool {
        const uint32_t pc = cpu_.pc;
        if (!touch(pc)) return false;                               // (the program itself could change, too)
        const uint32_t op = bus_.read32(pc), kind = op >> 26, rs = op >> 21 & 31;
        const uint32_t addr = static_cast<uint32_t>(cpu_.gpr[rs].lo) + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(op)));
        switch (kind) {
        case 0x00: {
            const uint32_t fn = op & 63;
            if (fn == 0x0D) return false;                           // BREAK
            if (fn != 0x0C) return true;
            // SYSCALL: only those that can neither wait nor wake anybody up now.
            const int32_t number = static_cast<int32_t>(cpu_.gpr[3].lo), n = std::abs(number);
            if (n > 255 || bus_.read32(kSyscallTable + static_cast<uint32_t>(n) * 4) != stubFor(n)) return false;
            if (pc >= kStubBase && pc < kStubBase + 256 * 16) return false;
            if (n == 0x2F) return true;                             // GetThreadId
            if (n < 0x42 || n > 0x46) return false;
            const uint32_t id = static_cast<uint32_t>(cpu_.gpr[4].lo);
            const Sema* s = semaphore(id);
            if (!s) return false;
            if (n >= 0x45) return true;                             // PollSema
            if (n == 0x44) return s->count > 0;                     // WaitSema: it is free
            for (const Thread& t : threads_) if (t.used && t.status == kWait && t.waitType == kWaitSema && t.waitId == id) return false;     // SignalSema: somebody waits
            return true; }
        case 0x1A: case 0x1B: case 0x1E:                            // LDL, LDR, LQ
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
        case 0x31: case 0x37:                                       // LWC1, LD
        case 0x1F: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x39: case 0x3F:   // and the same the other way
            return touch(addr);
        case 0x10:                                                  // COP0: interrupts off and on, and the register that says whether they are
            if (rs == 0x10) return (op & 63) == 0x38 || (op & 63) == 0x39;
            return rs == 0 && (op >> 11 & 31) == 12;
        case 0x11: return true;                                     // the FPU
        case 0x1C: return true;                                     // MMI
        case 0x33: return true;                                     // PREF
        default: return kind < 0x1A && kind != 0x12;                // arithmetic, jumps, branches; not VU0, nor our own hooks
        }
    };
    // The second round: where does the instruction at pc take the counters? False if to anywhere that isn't understood.
    auto follow = [&]() -> bool {
        const uint32_t op = bus_.read32(cpu_.pc), kind = op >> 26, fn = op & 63, rs = op >> 21 & 31, rt = op >> 16 & 31, rd = op >> 11 & 31;
        const int32_t imm = static_cast<int16_t>(op);
        const uint32_t addr = static_cast<uint32_t>(cpu_.gpr[rs].lo) + static_cast<uint32_t>(imm);
        auto has = [&](uint32_t r) { return r && (regs >> r & 1); };
        auto set = [&](uint32_t r, bool on) { if (r) regs = on ? regs | 1u << r : regs & ~(1u << r); return true; };
        // Whether it is at least that much has to come out the same: how many more rounds will it?
        auto test = [&](int64_t over) {
            if (over >= 0) { if (p.step < 0) p.limit = std::min<int64_t>(p.limit, over / -static_cast<int64_t>(p.step)); }
            else if (p.step > 0) p.limit = std::min<int64_t>(p.limit, (-1 - over) / p.step);
        };
        auto value = [&](int64_t v) {                               // it must stay an ordinary number of 32 bits
            if (v < INT32_MIN || v > INT32_MAX) return false;
            test(v - INT32_MIN); test(v - INT32_MAX - 1);
            return true;
        };
        const int64_t a = static_cast<int64_t>(cpu_.gpr[rs].lo), b = static_cast<int64_t>(cpu_.gpr[rt].lo);
        auto wordAt = [&](uint32_t size, bool& whole) -> bool {     // does the memory at addr have a counter in it?
            const uint32_t from = size == 16 ? addr & ~15u : addr & ~(size - 1);
            whole = false;
            const uint8_t* at = bus_.lookAt(from, size);
            for (const uint8_t* w : words) if (at + size > w && at < w + 4) { whole = size == 4; return true; }
            return false;
        };
        bool whole;
        switch (kind) {
        case 0x00:
            if (fn == 0x0C) { if (has(3) || has(4)) return false; return set(2, false); }          // SYSCALL
            if (fn == 0x08) return !has(rs);                                                       // JR
            if ((fn == 0x0A || fn == 0x0B) && has(rd)) return false;                               // MOVZ, MOVN
            if (has(rs) || has(rt)) {
                if (has(rs) && has(rt)) return false;
                if (fn == 0x25 && (has(rs) ? rt : rs) == 0) return set(rd, true);                  // OR with nothing: a move
                if (fn == 0x21 || fn == 0x2D) return value(a + b) && set(rd, true);                // ADDU, DADDU
                if ((fn == 0x23 || fn == 0x2F) && has(rs)) return value(a - b) && set(rd, true);   // SUBU, DSUBU
                if (fn == 0x2A) {                                                                  // SLT
                    test(has(rs) ? a - b : b - a - 1);
                    return set(rd, false);
                }
                return false;
            }
            return set(rd, false);
        case 0x01:
            if (has(rs)) { if (rt > 3) return false; test(a); }                                    // BLTZ, BGEZ and their likely forms
            return rt >= 0x10 && rt < 0x18 ? set(31, false) : true;
        case 0x02: return true;
        case 0x03: return set(31, false);
        case 0x04: case 0x05: case 0x14: case 0x15:                                                // BEQ, BNE
            if (has(rs) && has(rt)) return false;
            if (has(rs) || has(rt)) {
                const int64_t over = has(rs) ? a - b : b - a;
                if (!over) return false;                            // it won't be next time
                test(over > 0 ? over - 1 : over);
            }
            return true;
        case 0x06: case 0x07: case 0x16: case 0x17:                                                // BLEZ, BGTZ
            if (has(rs)) test(a - 1);
            return true;
        case 0x08: case 0x09: case 0x18: case 0x19:                                                // ADDI(U), DADDI(U)
            if (has(rs)) return value(a + imm) && set(rt, true);
            return set(rt, false);
        case 0x0A: if (has(rs)) test(a - imm); return set(rt, false);                              // SLTI
        case 0x0B: case 0x0C: case 0x0D: case 0x0E: if (has(rs)) return false; return set(rt, false);
        case 0x0F: return set(rt, false);
        case 0x10: return rs == 0 ? set(rt, false) : true;
        case 0x11:
            if (rs == 0 || rs == 2) return set(rt, false);
            return !((rs == 4 || rs == 6) && has(rt));
        case 0x1C: if (has(rs) || has(rt)) return false; return set(rd, false);
        case 0x23:                                                                                 // LW
            if (has(rs)) return false;
            if (wordAt(4, whole)) return whole && set(rt, true);
            return set(rt, false);
        case 0x20: case 0x24: if (has(rs) || wordAt(1, whole)) return false; return set(rt, false);
        case 0x21: case 0x25: if (has(rs) || wordAt(2, whole)) return false; return set(rt, false);
        case 0x27: if (has(rs) || wordAt(4, whole)) return false; return set(rt, false);
        case 0x37: if (has(rs) || wordAt(8, whole)) return false; return set(rt, false);
        case 0x1E: if (has(rs) || wordAt(16, whole)) return false; return set(rt, false);
        case 0x1A: case 0x1B: if (has(rs) || has(rt) || wordAt(8, whole)) return false; return true;
        case 0x22: case 0x26: if (has(rs) || has(rt) || wordAt(4, whole)) return false; return true;
        case 0x31: return !has(rs) && !wordAt(4, whole);                                           // LWC1
        case 0x2B: {                                                                               // SW
            if (has(rs)) return false;
            const uint8_t* at = bus_.lookAt(addr, 4);
            const auto it = std::find(words.begin(), words.end(), at);
            if (has(rt)) { if (it == words.end()) words.push_back(at); }
            else if (it != words.end()) words.erase(it);
            return words.size() < 16; }
        case 0x28: return !has(rs) && !has(rt) && !wordAt(1, whole);
        case 0x29: return !has(rs) && !has(rt) && !wordAt(2, whole);
        case 0x2A: case 0x2E: case 0x39: return !has(rs) && (kind == 0x39 || !has(rt)) && !wordAt(4, whole);
        case 0x2C: case 0x2D: case 0x3F: return !has(rs) && !has(rt) && !wordAt(8, whole);
        case 0x1F: return !has(rs) && !has(rt) && !wordAt(16, whole);
        case 0x33: return true;
        default: return false;
        }
    };
    // Are the counters where they were when the second round began, one step further, and everything else as it was?
    auto counted = [&]() -> bool {
        if (!pollSame() || regs != p.regs || words.size() != p.words.size()) return false;
        for (int r = 0; r < 32; ++r) {
            if (cpu_.gpr[r].hi != p.gpr[r].hi) return false;
            if (cpu_.gpr[r].lo != p.gpr[r].lo + (regs >> r & 1 ? static_cast<uint64_t>(static_cast<int64_t>(p.step)) : 0)) return false;
        }
        for (const auto& w : p.words) if (std::find(words.begin(), words.end(), w.second) == words.end()) return false;
        size_t seen = 0;
        for (const PollLoop::Place& q : p.places)
            for (int k = 0; k < 16; k += 4) {
                const bool one = std::find(words.begin(), words.end(), q.at + k) != words.end();
                seen += one;
                if (word(q.at + k) != word(q.was + k) + (one ? p.step : 0)) return false;
            }
        return seen == words.size();
    };
    // (Registers aren't touched between the steps, so the block engine can go on from any of them.)
    const bool blocks = cpu_.blockEngine;
    cpu_.blockEngine = false;
    bool asked = false;
    for (uint32_t i = 0; i < kMostSteps; ++i) {
        if (!allowed() || (counting && !follow())) break;
        cpu_.run(1);
        if ((asked = cpu_.stopAsked())) break;
        if (currentThread_ != p.thread || !userCalls_.empty() || halted_ || exec_.pending) break;
        if (cpu_.pc != p.pc) continue;
        if (!counting) {
            if (pollHolds()) { p.proven = true; p.length = cpu_.instructionCount - p.length; break; }
            if (!pollSame() || !pollCounters()) { p.step = 0; p.regs = 0; p.words.clear(); continue; }
            counting = true;
            regs = p.regs; words.clear();
            for (const auto& w : p.words) words.push_back(w.second);
            begin();
        } else {
            if (!counted() || p.limit < 2) break;
            // Everything is written down as it is now, a round later.
            std::memcpy(p.gpr, cpu_.gpr, sizeof p.gpr);
            for (PollLoop::Place& q : p.places) std::memcpy(q.was, q.at, 16);
            --p.limit;
            p.length = cpu_.instructionCount - p.length;
            p.proven = true;
            break;
        }
    }
    cpu_.blockEngine = blocks;
    return asked;
}

// So much time passes in the loop, unless something has changed.
bool System::pollLeap(uint64_t slice) {
    PollLoop& p = poll_;
    // (Now and then it does run: an interrupt shouldn't find it at the same place of its round for ever, with a lock in
    // its hand, say.)
    const int64_t rounds = static_cast<int64_t>((p.rest + slice) / std::max<uint64_t>(p.length, 1));
    if (p.run >= 64 || (p.step && rounds >= p.limit) || !userCalls_.empty() || !pollHolds()) return false;
    if (p.step) {
        const uint32_t by = static_cast<uint32_t>(p.step) * static_cast<uint32_t>(rounds);
        for (int r = 1; r < 32; ++r)
            if (p.regs >> r & 1)
                p.gpr[r].lo = cpu_.gpr[r].lo = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(cpu_.gpr[r].lo) + by)));
        for (const auto& [addr, at] : p.words) bus_.write32(addr, static_cast<uint32_t>(word(at)) + by);
        for (PollLoop::Place& q : p.places) std::memcpy(q.was, q.at, 16);
        p.limit -= rounds;
    }
    p.rest = (p.rest + slice) % std::max<uint64_t>(p.length, 1);
    cpu_.instructionCount += slice;
    ++p.run; ++pollSkips; pollSkipped += slice;
    return true;
}

// Before a slice: can it be left out (true)? Otherwise, now and then, is there such a loop here?
bool System::pollSkip(uint64_t& slice) {
    PollLoop& p = poll_;
    if (!pollSkipping || cpu_.diagnosticsOn()) return false;
    if (p.proven && pollLeap(slice)) return true;
    if (p.proven) {
        if (!userCalls_.empty()) { slice = std::min<uint64_t>(slice, 2000); return false; }   // an interrupt: that will be over soon
        p.proven = false;                                           // something has changed: the program goes on
        p.wait = 0; p.run = 0;
        p.calls = syscalls_; p.cycles = cpu_.instructionCount;
        return false;
    }
    // Worth a look at once after a slice that did little but call the kernel, else every now and then; less and less
    // often if it is never such a loop.
    const uint64_t calls = syscalls_ - p.calls, cycles = cpu_.instructionCount - p.cycles;
    p.calls = syscalls_; p.cycles = cpu_.instructionCount;
    const bool busy = calls >= 8 && calls * 256 > cycles;
    if (busy) p.wait = std::min(p.wait, 2u);
    if (p.wait) { --p.wait; return false; }
    if (!busy && ++p.quiet < 24) return false;
    p.quiet = 0;
    if (slice < 2 * kMostSteps) return false;                       // an event is close
    const uint64_t from = cpu_.instructionCount;
    const bool asked = pollTry();
    slice -= std::min<uint64_t>(slice - 1, cpu_.instructionCount - from);
    if (p.proven) { p.fails = 0; p.run = 0; return pollLeap(slice); }
    p.fails = std::min(p.fails + 1, 7u); p.wait = (1u << p.fails) - 1;
    return asked;
}

} // namespace ps2
