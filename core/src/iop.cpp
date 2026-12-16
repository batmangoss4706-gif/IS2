// IOP R3000A interpreter (see iop.h).
#include "ps2core/iop.h"
#include <cstring>

namespace ps2 {

namespace {
enum : uint32_t { kSR = 12, kCause = 13, kEPC = 14, kPRId = 15, kBadVAddr = 8 };
inline int32_t simm(uint32_t op) { return static_cast<int16_t>(op & 0xFFFF); }
}

void IopCpu::reset() {
    std::memset(gpr, 0, sizeof gpr);
    std::memset(cop0, 0, sizeof cop0);
    std::memset(scratch_, 0, sizeof scratch_);
    cop0[kPRId] = 0x1F;                    // IOP
    cop0[kSR] = 0;
    hi = lo = 0;
    pc = 0xBFC00000; nextPc = pc + 4;
    loadReg_ = pendReg_ = wroteReg_ = 0;
    branchTaken_ = inDelaySlot_ = false;
    irq_ = stopRequested_ = false;
    instructions = 0;
}

uint8_t* IopCpu::hostPointer(uint32_t vaddr, uint32_t bytes) {
    const uint32_t phys = vaddr & 0x1FFFFFFF;
    if (phys < 0x00800000) {
        const uint32_t off = phys & 0x1FFFFF;
        if (off + bytes <= ram_.size()) return ram_.data() + off;
        return nullptr;
    }
    if (phys >= 0x1F800000 && phys + bytes <= 0x1F800400) return scratch_ + (phys - 0x1F800000);
    return nullptr;
}

uint32_t IopCpu::load(uint32_t vaddr, int size) {
    if (vaddr >= 0xFFFE0000u) return 0;                         // cache control
    if (const uint8_t* p = hostPointer(vaddr, static_cast<uint32_t>(size))) {
        uint32_t v = 0;
        std::memcpy(&v, p, size);
        return v;
    }
    const uint32_t phys = vaddr & 0x1FFFFFFF;
    if (phys >= 0x1FC00000) return 0;                           // no BIOS
    return ioRead ? ioRead(phys, size) : 0;
}

void IopCpu::store(uint32_t vaddr, uint32_t value, int size) {
    if (cop0[kSR] & 0x10000) return;                            // cache isolated: writes go nowhere
    if (vaddr >= 0xFFFE0000u) return;
    if (uint8_t* p = hostPointer(vaddr, static_cast<uint32_t>(size))) {
        std::memcpy(p, &value, size);
        return;
    }
    const uint32_t phys = vaddr & 0x1FFFFFFF;
    if (phys >= 0x1FC00000) return;
    if (ioWrite) ioWrite(phys, value, size);
}

void IopCpu::exception(uint32_t code) {
    // `pc` is already the following instruction; the faulting one is at pc - 4,
    // or the branch before it when it sat in a delay slot.
    const uint32_t faultPc = nextPcAtFault_;
    cop0[kCause] = (cop0[kCause] & ~0x8000007Cu) | (code << 2);
    if (inDelaySlot_) { cop0[kEPC] = faultPc - 4; cop0[kCause] |= 0x80000000u; }
    else cop0[kEPC] = faultPc;
    cop0[kSR] = (cop0[kSR] & ~0x3Fu) | ((cop0[kSR] << 2) & 0x3Fu);
    const uint32_t vec = (cop0[kSR] & (1u << 22)) ? 0xBFC00180u : 0x80000080u;
    pc = vec; nextPc = vec + 4;
    branchTaken_ = false;
}

__attribute__((always_inline)) inline void IopCpu::step() {
    // Interrupts are taken between instructions.
    if (irq_) cop0[kCause] |= 0x400; else cop0[kCause] &= ~0x400u;
    if (irq_ && (cop0[kSR] & 1) && (cop0[kSR] & 0x400)) {
        nextPcAtFault_ = pc;
        inDelaySlot_ = branchTaken_ || prevWasBranch_;
        // apply the pending load first, as the interrupted instruction never ran
        if (pendReg_) { gpr[pendReg_] = pendValue_; pendReg_ = 0; }
        exception(0);
        prevWasBranch_ = false;
        return;
    }

    const uint32_t curPc = pc;
    uint32_t op;
    if (const uint32_t phys = curPc & 0x1FFFFFFFu; phys < 0x00800000u && (phys & 0x1FFFFF) + 4 <= ram_.size())
        std::memcpy(&op, ram_.data() + (phys & 0x1FFFFF), 4);       // code in RAM (the usual case)
    else op = load(curPc, 4);
    inDelaySlot_ = prevWasBranch_;
    nextPcAtFault_ = curPc;
    pc = nextPc;
    nextPc = pc + 4;
    branchTaken_ = false;
    bool isBranch = false;
    loadReg_ = 0; wroteReg_ = 0;

    const int rs = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31, sa = (op >> 6) & 31;
    const uint32_t S = gpr[rs], T = gpr[rt];
    bool raised = false;
    auto raise = [&](uint32_t code) { exception(code); raised = true; };

    switch (op >> 26) {
    case 0x00:                                                      // SPECIAL
        switch (op & 0x3F) {
        case 0x00: setReg(rd, T << sa); break;                      // SLL
        case 0x02: setReg(rd, T >> sa); break;                      // SRL
        case 0x03: setReg(rd, static_cast<uint32_t>(static_cast<int32_t>(T) >> sa)); break;
        case 0x04: setReg(rd, T << (S & 31)); break;
        case 0x06: setReg(rd, T >> (S & 31)); break;
        case 0x07: setReg(rd, static_cast<uint32_t>(static_cast<int32_t>(T) >> (S & 31))); break;
        case 0x08: isBranch = true; branch(S); break;               // JR
        case 0x09: isBranch = true; setReg(rd, curPc + 8); branch(S); break;   // JALR
        case 0x0C:                                                  // SYSCALL
            if (onSyscall && onSyscall((op >> 6) & 0xFFFFF)) break;
            raise(8); break;
        case 0x0D: raise(9); break;                                 // BREAK
        case 0x10: setReg(rd, hi); break;
        case 0x11: hi = S; break;
        case 0x12: setReg(rd, lo); break;
        case 0x13: lo = S; break;
        case 0x18: { const int64_t r = static_cast<int64_t>(static_cast<int32_t>(S)) * static_cast<int32_t>(T);
                     lo = static_cast<uint32_t>(r); hi = static_cast<uint32_t>(r >> 32); break; }
        case 0x19: { const uint64_t r = static_cast<uint64_t>(S) * T;
                     lo = static_cast<uint32_t>(r); hi = static_cast<uint32_t>(r >> 32); break; }
        case 0x1A: {                                                // DIV
            const int32_t a = static_cast<int32_t>(S), b = static_cast<int32_t>(T);
            if (b == 0) { lo = a >= 0 ? 0xFFFFFFFFu : 1; hi = S; }
            else if (a == INT32_MIN && b == -1) { lo = 0x80000000u; hi = 0; }
            else { lo = static_cast<uint32_t>(a / b); hi = static_cast<uint32_t>(a % b); }
            break; }
        case 0x1B:                                                  // DIVU
            if (T == 0) { lo = 0xFFFFFFFFu; hi = S; } else { lo = S / T; hi = S % T; }
            break;
        case 0x20: {                                                // ADD
            const uint32_t r = S + T;
            if (~(S ^ T) & (S ^ r) & 0x80000000u) raise(12); else setReg(rd, r);
            break; }
        case 0x21: setReg(rd, S + T); break;
        case 0x22: {                                                // SUB
            const uint32_t r = S - T;
            if ((S ^ T) & (S ^ r) & 0x80000000u) raise(12); else setReg(rd, r);
            break; }
        case 0x23: setReg(rd, S - T); break;
        case 0x24: setReg(rd, S & T); break;
        case 0x25: setReg(rd, S | T); break;
        case 0x26: setReg(rd, S ^ T); break;
        case 0x27: setReg(rd, ~(S | T)); break;
        case 0x2A: setReg(rd, static_cast<int32_t>(S) < static_cast<int32_t>(T) ? 1 : 0); break;
        case 0x2B: setReg(rd, S < T ? 1 : 0); break;
        default: raise(10); break;
        }
        break;
    case 0x01: {                                                    // REGIMM
        isBranch = true;
        const bool lt = static_cast<int32_t>(S) < 0;
        const bool take = (rt & 1) ? !lt : lt;
        if ((rt & 0x1E) == 0x10) setReg(31, curPc + 8);             // BLTZAL / BGEZAL
        if (take) branch(pc + (simm(op) << 2));
        break; }
    case 0x02: isBranch = true; branch((pc & 0xF0000000u) | ((op & 0x3FFFFFF) << 2)); break;   // J
    case 0x03: isBranch = true; setReg(31, curPc + 8); branch((pc & 0xF0000000u) | ((op & 0x3FFFFFF) << 2)); break;
    case 0x04: isBranch = true; if (S == T) branch(pc + (simm(op) << 2)); break;
    case 0x05: isBranch = true; if (S != T) branch(pc + (simm(op) << 2)); break;
    case 0x06: isBranch = true; if (static_cast<int32_t>(S) <= 0) branch(pc + (simm(op) << 2)); break;
    case 0x07: isBranch = true; if (static_cast<int32_t>(S) > 0) branch(pc + (simm(op) << 2)); break;
    case 0x08: {                                                    // ADDI
        const uint32_t imm = static_cast<uint32_t>(simm(op)), r = S + imm;
        if (~(S ^ imm) & (S ^ r) & 0x80000000u) raise(12); else setReg(rt, r);
        break; }
    case 0x09: setReg(rt, S + static_cast<uint32_t>(simm(op))); break;
    case 0x0A: setReg(rt, static_cast<int32_t>(S) < simm(op) ? 1 : 0); break;
    case 0x0B: setReg(rt, S < static_cast<uint32_t>(simm(op)) ? 1 : 0); break;
    case 0x0C: setReg(rt, S & (op & 0xFFFF)); break;
    case 0x0D: setReg(rt, S | (op & 0xFFFF)); break;
    case 0x0E: setReg(rt, S ^ (op & 0xFFFF)); break;
    case 0x0F: setReg(rt, (op & 0xFFFF) << 16); break;
    case 0x10:                                                      // COP0
        switch (rs) {
        case 0x00: delayedLoad(rt, cop0[rd]); break;                // MFC0 (has a load delay)
        case 0x04:                                                  // MTC0
            if (rd == kCause) cop0[kCause] = (cop0[kCause] & ~0x300u) | (T & 0x300u);
            else cop0[rd] = T;
            break;
        case 0x10: if ((op & 0x3F) == 0x10)                         // RFE
                       cop0[kSR] = (cop0[kSR] & ~0xFu) | ((cop0[kSR] >> 2) & 0xFu);
                   break;
        default: break;
        }
        break;
    case 0x20: delayedLoad(rt, static_cast<uint32_t>(static_cast<int8_t>(load(S + simm(op), 1)))); break;
    case 0x21: delayedLoad(rt, static_cast<uint32_t>(static_cast<int16_t>(load(S + simm(op), 2)))); break;
    case 0x22: {                                                    // LWL
        const uint32_t a = S + simm(op), w = load(a & ~3u, 4), sh = (a & 3) * 8;
        const uint32_t cur = mergeBase(rt);
        delayedLoad(rt, (cur & (0x00FFFFFFu >> sh)) | (w << (24 - sh)));
        break; }
    case 0x23: delayedLoad(rt, load(S + simm(op), 4)); break;
    case 0x24: delayedLoad(rt, load(S + simm(op), 1) & 0xFF); break;
    case 0x25: delayedLoad(rt, load(S + simm(op), 2) & 0xFFFF); break;
    case 0x26: {                                                    // LWR
        const uint32_t a = S + simm(op), w = load(a & ~3u, 4), sh = (a & 3) * 8;
        const uint32_t cur = mergeBase(rt);
        delayedLoad(rt, (cur & ~(0xFFFFFFFFu >> sh)) | (w >> sh));
        break; }
    case 0x28: store(S + simm(op), T & 0xFF, 1); break;
    case 0x29: store(S + simm(op), T & 0xFFFF, 2); break;
    case 0x2A: {                                                    // SWL
        const uint32_t a = S + simm(op), w = load(a & ~3u, 4), sh = (a & 3) * 8;
        store(a & ~3u, (w & ~(0xFFFFFFFFu >> (24 - sh))) | (T >> (24 - sh)), 4);
        break; }
    case 0x2B: store(S + simm(op), T, 4); break;
    case 0x2E: {                                                    // SWR
        const uint32_t a = S + simm(op), w = load(a & ~3u, 4), sh = (a & 3) * 8;
        store(a & ~3u, (w & ~(0xFFFFFFFFu << sh)) | (T << sh), 4);
        break; }
    default:
        if ((op >> 26) == 0x12 || (op >> 26) == 0x32 || (op >> 26) == 0x3A) break;   // COP2 (GTE absent on IOP): ignore
        raise(10);
        break;
    }

    // The previous instruction's load lands now, unless this one wrote the register itself.
    if (pendReg_ && pendReg_ != wroteReg_) gpr[pendReg_] = pendValue_;
    pendReg_ = raised ? 0 : loadReg_;
    pendValue_ = loadValue_;
    gpr[0] = 0;
    prevWasBranch_ = isBranch && !raised;
}

uint64_t IopCpu::run(uint64_t count) {
    stopRequested_ = false;
    uint64_t n = 0;
    while (n < count && !stopRequested_) {
        step();
        ++n;
    }
    instructions += n;
    return n;
}


} // namespace ps2
