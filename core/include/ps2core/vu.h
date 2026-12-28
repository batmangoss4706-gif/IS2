// Vector Unit in micro mode: runs microprograms (64-bit instruction pairs, an
// upper FMAC op and a lower integer/load/store/branch/EFU op) from micro memory.
// Used for VU1, which transforms and lights geometry and sends it to the GS with
// XGKICK. Q (divider) and P (EFU) results arrive after their real latencies,
// because microcode commonly overlaps a division with use of the previous result.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "ps2core/vu_uses.h"

namespace ps2 {

class Snap;
struct VuFast;                                                    // translated microprograms (vu_fast.cpp)
struct VuFast0;                                                   // the same for VU0 (vu0_fast.cpp)

class VU {
public:
    VU(uint8_t* code, uint32_t codeSize, uint8_t* data, uint32_t dataSize)
        : code_(code), codeSize_(codeSize), data_(data), dataSize_(dataSize) { exactAdd_ = codeSize == 4096; reset(); }
    void reset();

    // Runs from byte address `pc` until the end flag (E bit) or `maxInstr`.
    // Returns the number of instruction pairs executed.
    uint64_t run(uint32_t pc, uint64_t maxInstr = 4'000'000);
    uint32_t pc() const { return pc_; }
    bool hitLimit() const { return hitLimit_; }
    // The same in portions, for a program that works together with the EE while both run: what is under
    // way (branches, results on their way) is kept in between. False once the end flag was reached.
    // toMbit: also come back after an instruction with the M bit (it lets a waiting EE go on).
    bool begin(uint32_t pc, uint64_t maxInstr);
    bool goOn(uint64_t maxInstr, bool toMbit);
    bool atMbit() const { return hold_.toMbit; }    // that is why it came back
    void stop();                                    // give the program up
    // Is it in a loop that does nothing but look at integer registers, which nothing but the EE can change?
    bool onlyWaits() const;
    // Could the program at `pc` look at MAC or status flags from before it was started?
    bool looksAtOldFlags(uint32_t pc) const;

    alignas(16) float vf[32][4];
    uint16_t vi[16];
    float acc[4];
    float q, p, i;
    uint32_t r;
    uint32_t status, mac, clip;

    // Hooks supplied by the system.
    std::function<void(uint32_t addr)> onXgkick;   // VU1: send a GIF packet from data memory (byte address)
    std::function<uint32_t()> readTop, readItop;    // VIF1 TOP / ITOP

    uint64_t totalInstr = 0;
    // Call after micro memory is rewritten (MPG, state loads): it is re-checked for
    // instructions that read the MAC/status flags before the next run.
    void codeChanged() { codeScanned_ = false; fCodeSeen_ = false; }
    // VU1 only (nothing outside the microprograms reads its status): when no loaded
    // microcode tests the sticky status bits, MAC/status are worked out only when read.
    bool allowLazyFlags = false;
    bool useFast = true;                            // translated microprograms (needs allowLazyFlags)
    bool wantSticky = false;                        // VU0: the EE looks at the status bits that stay: every result's count
    // Registers and pipeline state, for graphics recordings.
    void saveState(std::string& out) const;
    bool loadState(const char*& p, const char* end);
    // The same for save states, with everything a program in the middle of its run needs.
    void snapshot(Snap& s);
    // Debugging: when set, every instruction pair and the registers it changed are reported.
    std::function<void(const char*)> traceOut;

private:
    bool exactAdd_ = false;             // VU0: add the way the hardware does, to the last bit
    uint8_t* code_; uint32_t codeSize_;
    uint8_t* data_; uint32_t dataSize_;
    uint32_t pc_ = 0;
    bool hitLimit_ = false;
    struct Hold { bool toMbit = false, ending = false, branch = false; uint32_t target = 0; } hold_;
    bool portions_ = false;
    void settle();
    // MAC/status results are only worked out when some loaded microcode can read them.
    bool codeScanned_ = false, macUsed_ = true, lazy_ = false, stickyUsed_ = false;
    // Lazy flags: the last FMAC result that landed, turned into MAC/status when read.
    float lastV_[4] = {}; uint32_t lastM_ = 0; bool flagsStale_ = false;
    void resolveFlags();
    static void macOf(const float* v, uint32_t m, uint32_t& mac, uint32_t& st);
    void scanCode();
    // Delayed Q / P
    float qPending_ = 0, pPending_ = 0;
    int qWait_ = 0, pWait_ = 0;

    // Upper-op result waiting to be committed after the lower op ran.
    struct Pending {
        int reg = -1;            // vf register written (or -1)
        bool toAcc = false;
        uint32_t mask = 0;       // xyzw mask (bit 3 = x ... bit 0 = w)
        float v[4];              // filled by every op that writes a register or ACC (not zeroed: hot path)
        bool setsFlags = false;
        bool clipWrite = false;
        uint32_t clipValue = 0;
    };

    void upper(uint32_t op, Pending& out);
    void lower(uint32_t op, uint32_t& nextPc, bool& branched);
    void commit(const Pending& p);
    // Data memory sizes are powers of two (4 KB VU0, 16 KB VU1): addresses wrap with a mask.
    float* mem(uint32_t qwordAddr) { return reinterpret_cast<float*>(data_ + ((qwordAddr * 16) & (dataSize_ - 1))); }
    uint32_t* memw(uint32_t qwordAddr) { return reinterpret_cast<uint32_t*>(data_ + ((qwordAddr * 16) & (dataSize_ - 1))); }
    void tickDelays();
    // Results that aren't there yet: what was written at the last three cycles (index: cycle & 3).
    struct InFlight { VuUses::Reg w[2]; uint8_t vi = 0; };
    InFlight flight_[4];
    std::vector<VuUses> uses_; std::vector<uint8_t> usesKnown_;   // by instruction address / 8
    void waitForOperands(const VuUses& u, uint32_t hi, uint32_t lo);
    // FMAC flag results (MAC, status, clip) become visible 4 cycles after issue;
    // microcode is scheduled around that, so FC*/FM*/FS* must see the older values.
    struct FlagUpdate { int wait; bool mac; uint32_t macValue, statusBits; bool clip; uint32_t clipValue; };
    // Every update lands exactly 4 cycles after issue, so pending ones sit in a ring
    // indexed by issue cycle: slot c&3 holds what was issued at cycle c.
    struct FlagSlot { bool used = false, mac = false; uint32_t macValue = 0, statusBits = 0; bool clip = false; uint32_t clipValue = 0;
                      bool raw = false; float v[4] = {}; uint32_t m = 0; };   // raw: result kept as is (lazy flags)
    FlagSlot ring_[4];
    uint32_t cyc_ = 0;
    int pendingFlags_ = 0;
    void pushFlags(const FlagUpdate& f);
    // A conditional branch right after an integer ALU write sees the register's old value.
    int viBackupReg_ = -1, viBackupAge_ = 0;
    uint16_t viBackupOld_ = 0;
    void backupVi(int reg);

    // ---- translated microprograms (vu_fast.cpp) ----
    friend struct VuFastAccess;
    friend struct VuFast;
    friend struct VuFast0Access;
    friend struct VuFast0;
    uint64_t runSlow(uint32_t pc, uint64_t maxInstr);
    uint64_t runFast(uint32_t pc, uint64_t maxInstr);
    uint64_t runFast0(uint32_t pc, uint64_t maxInstr);
#ifdef VU_VERIFY
    uint64_t runVerify(uint32_t pc, uint64_t maxInstr);
#endif
    void lowerOnce(uint32_t op, uint32_t& nextPc, bool& branched);
public:                                              // called by the handlers
    void lowerSlow(uint32_t op);
    void fKick(uint32_t addr);
    // XGKICK starts sending one instruction later: the pair after it can still finish the packet (Ratchet writes the
    // tag's "last one" there). 2: just issued, 1: goes out after the next pair.
    void holdKick(uint32_t addr) { sendKick(); kickAt_ = addr; kickHeld_ = 2; }
    void sendKick() { if (kickHeld_) { kickHeld_ = 0; fKick(kickAt_); } }
    int kickHeld_ = 0;
    uint32_t kickAt_ = 0;
    void fEndPc(uint32_t pc);
    void fStopPc(uint32_t link);
    void fStopPc0(uint32_t link);
    uint32_t fHandOver();
    uint32_t fHandOver0();
    void leaveFast();                                // VU0, in the middle of a program: the interpreter goes on with it
private:
    std::shared_ptr<VuFast> fast_;
    std::shared_ptr<VuFast0> fast0_;
    bool midway_ = false;                            // VU0: a translated program has stopped between two blocks
    bool fCodeSeen_ = false, fFlagsValid_ = false;
    alignas(16) uint32_t fMask_[16][4] = {};         // field masks, by the instruction's xyzw bits
    alignas(16) float fTmp_[4] = {}, fSink_[4] = {};
    alignas(16) uint32_t fFlags_[4 + 64][8] = {};    // FMAC results kept for flag reads: value, then the field mask
    uint64_t fClip_ = 0;                             // CLIP history including results that haven't landed
    uint32_t fJump_ = 0;
};

} // namespace ps2
