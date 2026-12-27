// IOP: the PS2's input/output processor, a MIPS R3000A at 36.864 MHz (1/8 of the
// EE clock). Games load IRX modules onto it (sound, controllers, memory cards).
//
// This is the CPU core: a MIPS I interpreter with the load delay slot, branch delay
// slot and COP0 exceptions. There is no BIOS: the IOP system software the modules
// call into is recreated on the host (iop_kernel.cpp) and reached through `onSyscall`
// hooks planted in IOP memory. Hardware registers go to the ioRead/ioWrite hooks.
#pragma once
#include <cstdint>
#include <algorithm>
#include <functional>
#include <vector>

namespace ps2 {

class Snap;

class IopCpu {
public:
    void snapshot(Snap& s);
    explicit IopCpu(std::vector<uint8_t>& ram) : ram_(ram) { reset(); }
    void reset();

    // Runs up to `count` instructions (fewer if `stop()` is called). Returns the number executed.
    uint64_t run(uint64_t count);
    void stop() { stopRequested_ = true; }

    // External interrupt line (IOP INTC output -> COP0 Cause IP2).
    void setIrq(bool level) { irq_ = level; }

    // Hardware register access: physical address, size in bytes (1, 2 or 4).
    std::function<uint32_t(uint32_t addr, int size)> ioRead;
    std::function<void(uint32_t addr, uint32_t value, int size)> ioWrite;
    // SYSCALL instruction. Return true if handled on the host (execution continues
    // after the instruction); false raises the normal exception.
    std::function<bool(uint32_t code)> onSyscall;

    uint32_t gpr[32];
    uint32_t hi = 0, lo = 0;
    uint32_t pc = 0, nextPc = 0;
    uint32_t cop0[32];
    uint64_t instructions = 0;

    uint32_t read32(uint32_t vaddr) { return load(vaddr, 4); }
    uint8_t read8(uint32_t vaddr) { return static_cast<uint8_t>(load(vaddr, 1)); }
    void write32(uint32_t vaddr, uint32_t v) { store(vaddr, v, 4); }
    void write8(uint32_t vaddr, uint8_t v) { store(vaddr, v, 1); }
    // Pointer into IOP RAM/scratchpad, or nullptr.
    uint8_t* hostPointer(uint32_t vaddr, uint32_t bytes);
    // Complete register state, for thread switches and interrupt handlers.
    struct Context {
        uint32_t gpr[32], hi, lo, pc, nextPc;
        int pendReg; uint32_t pendValue;
        bool prevWasBranch;
    };
    Context save() const {
        Context c;
        std::copy(gpr, gpr + 32, c.gpr);
        c.hi = hi; c.lo = lo; c.pc = pc; c.nextPc = nextPc;
        c.pendReg = pendReg_; c.pendValue = pendValue_; c.prevWasBranch = prevWasBranch_;
        return c;
    }
    void restore(const Context& c) {
        std::copy(c.gpr, c.gpr + 32, gpr);
        hi = c.hi; lo = c.lo; pc = c.pc; nextPc = c.nextPc;
        pendReg_ = c.pendReg; pendValue_ = c.pendValue; prevWasBranch_ = c.prevWasBranch;
    }
    // Sets pc so the next instruction executed is at `target` (no delay slot pending).
    void jump(uint32_t target) { pc = target; nextPc = target + 4; prevWasBranch_ = false; }

private:
    std::vector<uint8_t>& ram_;
    uint8_t scratch_[1024] = {};
    bool irq_ = false, stopRequested_ = false;

    int loadReg_ = 0; uint32_t loadValue_ = 0;     // load issued by the current instruction
    int pendReg_ = 0; uint32_t pendValue_ = 0;     // load from the previous instruction, lands after this one
    int wroteReg_ = 0;                             // register written directly by the current instruction
    bool branchTaken_ = false, inDelaySlot_ = false, prevWasBranch_ = false;
    uint32_t nextPcAtFault_ = 0;

    uint32_t load(uint32_t vaddr, int size);
    void store(uint32_t vaddr, uint32_t value, int size);
    void setReg(int r, uint32_t v) { if (r) { gpr[r] = v; wroteReg_ = r; } }
    void delayedLoad(int r, uint32_t v) { if (r) { loadReg_ = r; loadValue_ = v; } }
    uint32_t mergeBase(int r) const { return (pendReg_ == r) ? pendValue_ : gpr[r]; }
    void exception(uint32_t code);
    void branch(uint32_t target) { nextPc = target; branchTaken_ = true; }
    void step();
};

} // namespace ps2
