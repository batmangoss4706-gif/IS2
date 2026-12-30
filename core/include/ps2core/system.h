// Ties the bus, CPU and high-level-emulated (HLE) services together.
// This is the only header the iPhone app needs.
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <fstream>
#include <string>
#include <vector>
#include <unordered_map>
#include "ps2core/mods.h"
#include "ps2core/bus.h"
#include "ps2core/gs.h"
#include "ps2core/vu.h"
#include "ps2core/ipu.h"
#include "ps2core/disc.h"
#include "ps2core/ee.h"
#include "ps2core/iop_kernel.h"
#include "ps2core/snap.h"
#include "ps2core/memcard.h"

namespace ps2 {

// Button bits for padState(), using the PS2's own DualShock 2 bit order
// (active-high here: 1 = pressed).
enum PadButton : uint32_t {
    PadSelect = 1u << 0, PadL3 = 1u << 1, PadR3 = 1u << 2, PadStart = 1u << 3,
    PadUp = 1u << 4, PadRight = 1u << 5, PadDown = 1u << 6, PadLeft = 1u << 7,
    PadL2 = 1u << 8, PadR2 = 1u << 9, PadL1 = 1u << 10, PadR1 = 1u << 11,
    PadTriangle = 1u << 12, PadCircle = 1u << 13, PadCross = 1u << 14, PadSquare = 1u << 15,
};

// Host calls: a SYSCALL with $v1 = kHostCallBase + n. These are this project's own
// interface for homebrew and test programs, not part of the real PS2 kernel.
constexpr uint32_t kHostCallBase = 0xC0DE0000u;
enum HostCall : uint32_t {
    HostPrint = 1,      // a0 = char*, a1 = length
    HostPresent = 2,    // a0 = RGBA8888 pixels, a1 = width, a2 = height; ends the frame
    HostReadPad = 3,    // returns button bits in v0
    HostTicks = 4,      // returns frames presented so far in v0
};

struct ElfInfo {
    uint32_t entry = 0;
    uint32_t lowest = 0xFFFFFFFFu, highest = 0;
};

class System {
public:
    System();
    ~System();

    // Loads a PS2 ELF (homebrew, or a game's main SLUS_/SCUS_ executable).
    bool loadElf(const std::vector<uint8_t>& file, std::string* error);
    bool loadBios(const std::vector<uint8_t>& image) { return bus_.loadBios(image); }

    // Opens a game disc image (.iso or .bin), reads SYSTEM.CNF and loads the
    // game's main executable from the disc. The disc stays open for later reads.
    // Codes that change the game's memory (see mods.h). Set them before bootDisc: those for the start are
    // written right after the program is loaded, the others also at every vblank.
    std::vector<ModCode> modCodes;
    uint32_t programCrc() const { return programCrc_; }     // of the disc's boot program, as PCSX2 counts it
    bool bootDisc(const std::string& imagePath, std::string* error);
    // Another disc instead of the one in the drive, for games that come on several or ask for an earlier one's. The game
    // sees the door open, stay open for a moment, and close (`quietly`: it sees nothing, as after loading a save state).
    // Between frames. False: it can't be used, and nothing has changed.
    bool changeDisc(const std::string& imagePath, bool quietly, std::string* error);
    std::string discLabel() const;                         // tells discs apart: name and size
    // After loading a save state: the label of the disc it was made with, if that isn't the one in the drive.
    const std::string& wantsDisc() const { return wantsDisc_; }
    // Not empty: the next disc that is booted is recorded there (Disc::startRecording), at most 112 MB in parts of 28.
    std::string recordTo;
    std::function<void(const std::string&)> onConsole;      // what the program prints
    void consoleText(const std::string& text);
    uint64_t consoleLogged_ = 0;
    const BootInfo& bootInfo() const { return bootInfo_; }
    Iso9660* filesystem() { return iso_.get(); }
    Disc* disc() { return disc_.get(); }

    // Runs the CPU until the end of the current video frame (returns VBlank), or until
    // the program presents a picture, exits or stops. Fires the VBLANK interrupts.
    StopReason runFrame();
    uint64_t vblankCount() const { return vblanks_; }
    // Log every SIF RPC call and disc read made while the frame number is in [from, to].
    void traceRpc(uint64_t from, uint64_t to) { rpcTraceFrom_ = from; rpcTraceTo_ = to; }
    // Sample where the EE spends its time during frames [from, to]; profileReport() lists the hot spots.
    void profile(uint64_t from, uint64_t to, bool detail = true) { profFrom_ = from; profTo_ = to; profDetail_ = detail; }
    std::string profileReport() const;

    // EE timing: about 294.912 MHz / 59.94 Hz, one instruction counted as one cycle.
    static constexpr uint64_t kCyclesPerFrame = 4'920'000;
    // A game that sets the European picture gets 50 fields a second instead of 59.94, each that much longer.
    static constexpr uint64_t kCyclesPerFrame50 = 5'898'240;
    bool pal() const { return gsCrt_[1] == 3; }
    uint64_t cyclesPerFrame() const { return pal() ? kCyclesPerFrame50 : kCyclesPerFrame; }
    double fieldRate() const { return pal() ? 50.0 : 59.94; }

    // Latest presented frame, 0xAABBGGRR per pixel (RGBA8888 in memory order).
    const std::vector<uint32_t>& framebuffer() const { return fb_; }
    // Waits for the picture still being drawn and makes it the framebuffer (tools/screenshots;
    // the app shows pictures one vblank late instead of waiting).
    void syncFramebuffer() { vuSync(); takeAsyncFrame(); collectGsFrame(true); }
    uint32_t frameWidth() const { return fbW_; }
    uint32_t frameHeight() const { return fbH_; }
    uint64_t framesPresented() const { return frames_; }

    std::atomic<uint32_t> padState{0};
    // Analog sticks, one byte each in PS2 order: right X, right Y, left X, left Y (0x80 = centre).
    std::atomic<uint32_t> padAnalog{0x80808080u};
    // The same for a controller in the second port, if there is one.
    std::atomic<uint32_t> pad2State{0}, pad2Analog{0x80808080u};
    std::atomic<bool> pad2Connected{false};
    // How hard a button is pressed (by port and PadButton bit): 1-255, 0 where that isn't known (a pressed button then
    // counts as pressed all the way).
    std::atomic<uint8_t> padPressure[2][16] = {};
    // What the game wants the controllers' motors to do: the big one's speed (0-255) in the low byte, the small one
    // (on or off) in bit 8.
    std::atomic<uint32_t> padMotors[2] = {};

    std::function<void(const std::string&)> onLog;   // console output + diagnostics

    const std::string& lastError() const { return cpu_.errorMessage; }
    uint64_t instructionCount() const { return cpu_.instructionCount; }
    bool halted() const { return halted_; }

    // One-line summary of interrupt / IOP state, for the stuck-loop report.
    std::string debugState() const;
    // Call about once a second with the number of pictures shown. When a game has shown nothing new
    // for a while, returns once (a few times per game) what it is waiting for: the code around each
    // thread's position, registers, and the hardware registers it keeps reading. Otherwise empty.
    // The console's memories as they are now (only while nothing runs), to look into away from the phone why a
    // game stopped: "IS2MEM1", then for each its name (8 bytes), size (32-bit) and contents.
    std::vector<uint8_t> memoryImage();
    // Save states (savestate.cpp): the whole machine between two frames, as bytes. The memory cards and the
    // player's settings aren't part of it. saveSnapshot is false while something is under way that can't be kept
    // (snapshotReady; it passes within a few frames). loadSnapshot goes into a running game of the same disc; if
    // it fails after it has begun, the machine is halted.
    // Raise kSnapshotVersion whenever something is added (at the end, so that older states can still be read:
    // 2 brought where the smaller versions of textures are),
    // 3 which disc was in the drive.
    static constexpr uint32_t kSnapshotVersion = 3;
    std::string alongside;                                     // whatever the app wants kept with a state (achievements' progress)
    bool snapshotReady() const { return loaded_ && !halted_ && tray_.state == DiscTray::Ready && iopk_->quiet() && gfxRecPath_.empty(); }
    bool saveSnapshot(std::vector<uint8_t>& out);
    bool loadSnapshot(const std::vector<uint8_t>& in, std::string* error);
    // Is there a state in this file that belongs to the game running? If not, why.
    bool fitsGame(const StateInfo& info, std::string* why) const;
    StateInfo stateInfo() const;
    std::string backlog() const;                   // how much work and memory is queued, for the log when memory runs short
    int stuckSeconds() const { return stuckFor_; }
    std::string stuckReport(uint64_t pictures, bool leaving = false);   // leaving: the player closes the game now
    // The same details at this moment (added to the log when a game crashes).
    std::string threadReport();
    // Memory cards: set memcards.root to a folder before booting to enable saving.
    MemoryCards memcards;
    uint64_t intcRaised_[16] = {}, intcDelivered_[16] = {};
    int64_t vuTracePc_ = -1;          // with --vu-trace PC: VU1 runs starting there are traced (in --gs-trace frames)
    int vuTraceRuns_ = 0;
    int64_t vuTraceKick_ = -1;
    int64_t vuTraceMaxLines_ = 0;
    int64_t vuTraceSkip_ = 0, vuTraceMatched_ = 0;
    bool vuKickSeen_ = false;
    // Sound produced since the last call: 48 kHz stereo, interleaved L/R.
    std::vector<int16_t> takeAudio();
    IopKernel* iopKernel() { return iopk_.get(); }
    const GS::Stats& gsStats() const { return gs_.stats; }
    int spuDmaLogLimit = 24;
    // Graphics recordings: from frame `from` to `to`, everything that reaches VIF1, the
    // GIF (PATH3) and the GS display registers, after a snapshot of VU1/VIF1/GS state.
    // replayGfx plays one back without the rest of the machine (for timing and tuning).
    // Records `count` vblanks as soon as more than `sprites` sprites are drawn per game frame (2 vblanks).
    void recordGfxOnSprites(const std::string& path, uint64_t sprites, uint64_t count) { gfxRecPath_ = path; gfxTrigSprites_ = sprites; gfxTrigCount_ = count; }
    bool gfxRecordingDone() const { return gfxRecDone_; }
    void recordGfx(const std::string& path, uint64_t from, uint64_t to) { gfxRecPath_ = path; gfxRecFrom_ = from; gfxRecTo_ = to; }
    bool replayGfx(const std::string& path, const std::function<void(uint64_t)>& onFrame, std::string* err);
    uint64_t schedLogFrom = ~0ull, schedLogTo = 0;   // log thread switches in this frame range
    uint32_t schedLogged_ = 0;
    uint64_t audioSamplesMade() const { return iopk_ ? iopk_->spu.samples() : 0; }
    bool usesHostPresent() const { return hostPresented_; }
    const auto& gsVram() const { return gs_.vram; }
    // Draws on the GPU where there is one (Metal). False if not available.
    bool setGpu(bool on, std::string* why = nullptr) { vuSync(); return gs_.setGpu(on, why); }
    bool gpuOn() const { return gs_.gpuOn(); }
    uint64_t gpuRuns() const { return gs_.gpuRuns; }
    uint64_t gpuCpuRuns() const { return gs_.cpuRuns; }
    uint64_t gpuWaits() const { return gs_.gpuFinishes; }
    // One line on drawing: GPU runs, setup/GPU time, and why the GS front end waited for drawing.
    std::string gsTimingSummary() const;
    // Debugging: every quadword fed to the IPU input goes to `path`, and BCLR/reset
    // events (with how many quadwords had been fed) to `path`.log.
    void dumpIpuInput(const std::string& path, uint64_t fromVblank = 0);
    // Records every GS draw during one frame (vblank number `frame`) to `out`.
    void traceGsFrame(uint64_t frame, std::function<void(const std::string&)> out) { gsTraceFrame_ = frame; gs_.traceOut = std::move(out); }

    Bus& bus() { return bus_; }
    const Bus& bus() const { return bus_; }
    EE& cpu() { return cpu_; }

public:
    uint64_t sif0Held = 0;             // answers that had to wait because the one before was still being copied
private:
    void handleSyscall(EE& ee);
    void kernelCall(EE& ee, int32_t number);
    void reportOnce(int32_t key, const std::string& message);
    void resetKernel(bool keepIop = false);

    // ---- starting programs, disc services, alarms (boot.cpp)
    bool loadSegments(const std::vector<uint8_t>& file, ElfInfo* info, uint32_t* gp, std::string* error);
    bool loadElfForGame(const std::string& path, uint32_t* entry, uint32_t* gp);
    std::vector<std::string> readArgs(uint32_t argc, uint32_t argv);
    void requestLoadExec(uint32_t path, uint32_t argc, uint32_t argv);
    void requestExec(uint32_t entry, uint32_t gp, uint32_t argc, uint32_t argv);
    bool applyExec();
    struct ExecRequest { bool pending = false, load = false; std::vector<uint8_t> elf; std::vector<std::string> args; uint32_t entry = 0, gp = 0;
                         template <class S> void fields(S& s) { s.io(pending, load, elf, args, entry, gp); } };
    ExecRequest exec_;
    uint32_t execLow_ = 0xFFFFFFFFu, execHigh_ = 0;   // RAM filled by programs the game loaded itself
    struct Alarm { uint32_t id, lines, callback, arg, gp; uint64_t due; };
    std::vector<Alarm> alarms_;
    uint32_t setAlarm(uint32_t lines, uint32_t callback, uint32_t arg);
    uint32_t releaseAlarm(uint32_t id);
    bool deliverAlarm();
    std::string romFile(const std::string& lowerPath) const;
    bool discToEe(uint32_t lsn, uint32_t count, uint32_t dest, uint32_t sectorSize);
    bool cdService(uint32_t sid, uint32_t fn, uint32_t recv, uint32_t recvSize);
    uint32_t streamLsn_ = 0, streamSize_ = 0;
    int searchLogged_ = 0;

    // Calling into game code from the "kernel" (interrupt handlers, custom syscalls).
    // The CPU state is saved, the function runs with $ra pointing at a trampoline,
    // and when it returns the state is restored.
    struct CpuState {
        u128 gpr[32]; u128 hi, lo; uint32_t pc, nextPc; uint64_t sa;
        float fpr[32]; float acc; uint32_t fcr31;
        uint32_t status = 0, epc = 0;
    };
    struct UserCall {
        CpuState saved;
        bool keepV0 = false;                          // custom syscall: pass its return value back
        struct Next { uint32_t fn, arg, gp; };
        std::vector<Next> pending;                    // further handlers to run
        uint32_t cause = 0;
        bool isInterrupt = false;                     // restore Status/EPC on return, like ERET
        template <class S> void fields(S& s) { s.io(saved, keepV0, pending, cause, isInterrupt); }
    };
    CpuState saveState() const;
    void restoreState(const CpuState& s, bool keepV0);
    void startInterrupt(uint32_t fn, uint32_t a0, uint32_t a1);
    void startInterrupt(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t gp);
    void userFunctionReturned();
    void raiseIntc(uint32_t cause);
    void deliverPendingIntc();
    bool interruptsEnabled() const;

    // EE timers 0-3 (registers at 0x10000000 + n*0x800).
    struct Timer {
        uint32_t mode = 0, comp = 0, hold = 0;
        uint32_t countAtStart = 0;     // count value at startCycle
        uint64_t startCycle = 0;
        uint64_t eventCycle = ~0ull;   // next compare/overflow, in EE cycles
    };
    Timer timers_[4];
    uint64_t now() const { return cpu_.instructionCount; }
    static uint64_t timerDivider(uint32_t mode);
    uint32_t timerCount(int i) const;
    void timerRebase(int i);
    void timerSchedule(int i);
    void timerEvents();
    uint64_t nextTimerEvent() const;
    bool ioRead(uint32_t addr, uint64_t& v);
    bool ioWrite(uint32_t addr, uint64_t v);
    void hostCall(EE& ee, uint32_t number);
    void emit(const std::string& s);

    Bus bus_;
    EE cpu_;
    std::vector<uint32_t> fb_;
    void collectGsFrame(bool wait);
    // With the VU1 thread, the vblank readout runs there; finished pictures come back here.
    std::mutex fbMutex_;
    // Finished pictures on their way to the EE thread, which takes one per vblank. Drawing is
    // sometimes late and then catches up, so two can arrive at once: both are shown.
    struct Picture { std::vector<uint32_t> px; uint32_t w = 0, h = 0; };
    std::deque<Picture> fbNext_; std::vector<std::vector<uint32_t>> fbSpare_;
    std::atomic<uint32_t> fbNextReady_{0};
    int fbBacklog_ = 0;
public:
    uint64_t picturesLost = 0;                               // more than the queue holds
private:
    void vuShowFrame(const uint64_t* priv);           // on the VU1 thread
    void takeAsyncFrame();                            // on the EE thread
    uint32_t fbW_ = 0, fbH_ = 0;
    uint64_t frames_ = 0;
    uint32_t stackBase_ = 0;
    std::unique_ptr<Disc> disc_;
    std::unique_ptr<Iso9660> iso_;
    DiscTray tray_;
    uint64_t trayAt_ = 0;
    std::unique_ptr<Disc> nextDisc_;
    std::unique_ptr<Iso9660> nextIso_;
    std::string wantsDisc_;
    void discIn();
    void trayTick();
    BootInfo bootInfo_;
    std::vector<std::string> bootArgs_;
    std::vector<int32_t> reportedSyscalls_;
    uint32_t alarmIrqs_ = 0;
    int ioDepth_ = 0;                   // in a load or store to a hardware register: interrupts wait for its end
    uint32_t alarmRoutine_ = 0;         // the game library's own timer 3 routine (SetSyscall 0x12C), 0: ours
    bool hostPresented_ = false;
    uint64_t gsTraceFrame_ = ~0ull;
    struct Pad {
        bool open = false, analog = false, pressure = false, old = false;
        uint8_t lock = 0, align[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};      // mode button locked (3); which motor each byte drives
        uint32_t area = 0, tapArea[3] = {};
    };
    Pad pads_[2];
    bool padThere(int port) const { return port == 0 || pad2Connected.load(std::memory_order_relaxed); }
    uint32_t padButtons(int port) const { return (port ? pad2State : padState).load(std::memory_order_relaxed) & 0xFFFF; }
    uint32_t padSticks(int port) const { return (port ? pad2Analog : padAnalog).load(std::memory_order_relaxed); }
    void padPresses(int port, uint8_t out[12]) const;   // in the order a poll reports them
    void stopMotors() { for (auto& m : padMotors) m.store(0, std::memory_order_relaxed); }
    bool realPadman_ = false;           // the game's own PADMAN runs on the IOP and serves the controllers
    int padDriver_ = 0;                 // 0: built in for the versions it knows, 1: always the game's own
    uint32_t padStatBuf_ = 0, padFrame_ = 0;
    void padUpdate();

    // ---- DMA controller, VIF and GS (dmac.cpp, gs.cpp)
    GS gs_;
    std::unique_ptr<VU> vu1_, vu0Micro_;
    void runVu0Micro(uint32_t pc);
    void vu0Sync(EE::Vu0Sync how);
    void vu0Registers(bool toMicro);
    uint64_t vu0At_ = 0;                // when a VU0 program running beside the EE got as far as it is
    std::vector<uint32_t> vu0Together_; // where programs start that wait for the EE
    std::vector<uint32_t> vu0Seen_;     // where programs start that were looked through for flags they read (VU::looksAtOldFlags)
    uint64_t vu0MicroRuns_ = 0;
    std::vector<uint32_t> vifTrace_;
    IPU ipu_;
    bool ipuChainEnded_ = false;
    uint32_t ipuInBuf_[4] = {}, ipuOutBuf_[4] = {};
    bool ipuPull(uint8_t* qw);
    std::FILE* ipuDump_ = nullptr; std::FILE* ipuDumpLog_ = nullptr; uint64_t ipuFed_ = 0, ipuDumpFrom_ = 0;
    bool ipuDumpStarted_ = false;
    void ipuDumpQword(const uint8_t* q) {
        if (!ipuDump_) return;
        if (vblanks_ >= ipuDumpFrom_) {
            if (!ipuDumpStarted_) { ipuDumpStarted_ = true; std::fprintf(ipuDumpLog_, "dump starts fed=%llu\n", (unsigned long long)ipuFed_); }
            std::fwrite(q, 1, 16, ipuDump_);
        }
        ++ipuFed_;
    }
    void ipuDumpCmd(uint32_t addr, uint64_t v);
    // Debugging: DMA/HLE writes into the bus watch range (--watch-write) are reported too.
    uint64_t dmaWatchLines_ = 0;
    void dmaWatch(const char* what, uint32_t addr, uint32_t bytes, uint32_t src) {
        if (!bus_.watchHi) return;
        const uint32_t a = addr & 0x01FFFFF0u;
        if (a + bytes <= bus_.watchLo || a >= bus_.watchHi || ++dmaWatchLines_ > 4000) return;
        char b[200];
        std::snprintf(b, sizeof b, "[dma-write f%llu] %s -> %08X (%u bytes) from %08X\n", (unsigned long long)vblanks_, what, addr, bytes, src);
        emit(b);
    }
    void ipuSync();
    void ipuDmaStart(int ch);
    void xgkick(uint32_t addr);
    void setupVu1();
    struct DmaChannel { uint32_t chcr = 0, madr = 0, qwc = 0, tadr = 0, asr[2] = {0, 0}, sadr = 0; };
    DmaChannel dma_[10];
    uint32_t dmaCtrl_ = 0, dmaPcr_ = 0, dmaSqwc_ = 0, dmaRbsr_ = 0, dmaRbor_ = 0, dmaStadr_ = 0, dmaEnable_ = 0x1201;
    struct Vif {
        uint32_t code = 0, need = 0;
        std::vector<uint32_t> buf;
        uint32_t cycle = 0x0404, mode = 0, mask = 0, row[4] = {}, col[4] = {};
        uint32_t base = 0, offset = 0, tops = 0, top = 0, itops = 0, itop = 0, mark = 0;
        bool dbf = false;
        template <class S> void fields(S& s) { s.io(code, need, buf, cycle, mode, mask, row, col, base, offset, tops, top, itops, itop, mark, dbf); }
    };
    Vif vif_[2];
    // What the EE sees of the VIFs, kept in step with the program (vifFeed): MARK, the MARK and interrupt
    // bits of STAT, and where in the codes the data has got to.
    uint32_t vifMark_[2] = {}, vifStat_[2] = {};
    struct VifFront {
        uint32_t code = 0, need = 0, cycle = 0x0404;   // the code under way and the words it still waits for
        bool interrupt = false, stopped = false;       // stopped: after an interrupt, until FBRST.STC
        int paused = 0;                                // the DMA channel waits with it: 1 = more to come, 2 = all sent
        std::vector<uint32_t> held;                    // what came after the stop
        template <class S> void fields(S& s) { s.io(code, need, cycle, interrupt, stopped, paused, held); }
    };
    VifFront vifFront_[2];
    void vifFeed(int n, const uint32_t* w, size_t count);
    void vifGoOn(int n);
    bool vifFull(int ch) const { return ch < 2 && vifFront_[ch].stopped && vifFront_[ch].held.size() > (ch ? 64u : 32u); }   // more than the FIFO holds
    bool vifRead(int n, uint32_t reg, uint64_t& v);
    void vifWrite(int n, uint32_t reg, uint32_t v);
    // PATH3 masking (MSKPATH3 in VIF1 data, or GIF_MODE): textures sent through the GIF channel
    // wait and go in between the VIF1 packets, one GIF packet each time the mask is lifted.
    // Lives where VIF1 data is processed.
    void path3Arrive(const uint64_t* q, size_t count);
    size_t path3Packet(const uint64_t* q, size_t count);     // quadwords up to the end of the current packet
    void path3Release(bool all);
    std::vector<uint64_t> p3Held_;
    size_t p3At_ = 0;
    uint32_t p3Left_ = 0; bool p3Eop_ = true;                 // the GIF packet being sent: data left, last tag had EOP
    bool p3MaskShown_ = false;
    bool p3Masked_ = false, p3ModeMasked_ = false, p3Opened_ = false;
    int p3Age_ = 0;
    void vif1ToMemory();
    uint32_t gsReadBuf_[4] = {}, gifMode_ = 0;
    void startVu1(uint32_t pc);
    uint32_t fifoBuf_[3][4] = {};          // VIF0/VIF1/GIF FIFO quadword being assembled
    struct DmaStats {
        uint64_t starts[10] = {}, qwords[10] = {}, fromSprChains = 0, path3Held = 0, path3Late = 0, gsReads = 0, interleaved = 0, stalls = 0;
        uint64_t vifCmds[2] = {}, unpacks[2] = {}, mpg[2] = {}, mscal[2] = {};
        bool mscalNoticed[2] = {false, false};
        bool badVif = false;
        bool vuLimitNoticed = false;
        int vif0Logged = 0;
        bool vu0LimitNoticed = false;
        uint64_t xgkicks = 0;
        int logged = 0;
    };
    DmaStats dmaStats_;
    uint64_t gsFramesShown_ = 0;
    static int dmaChannelFor(uint32_t addr);
    uint8_t* dmaPointer(uint32_t addr, uint32_t bytes);
    bool dmaRead(int ch, uint32_t reg, uint64_t& v);
    bool dmaWrite(int ch, uint32_t reg, uint32_t v);
    void dmaStart(int ch);
    void dmaFinish(int ch);
    // A transfer to the scratchpad that is bigger than it goes on while fromSPR empties it (see dmac.cpp).
    void toSprRun(uint32_t room);
    void toSprCheck();
    bool toSprOn_ = false, toSprLast_ = false;
    uint64_t toSprSince_ = 0;
    void dmaPause(int ch, uint64_t cycles);
    void dmaResume();
    bool dmaSuspended() const;
    void dmaLetGo();
    struct SpMove { uint32_t pc, ra, ch, chcr, madr, qwc, tadr, sadr, enable, vblank; };
    SpMove spMoves_[16] = {};                       // the last starts of the scratchpad's channels, for reports
    uint32_t spMovePos_ = 0; bool spLost_ = false;
    uint32_t dmaHeld_ = 0;                          // channels started while all of them were suspended
    bool dmaOff_ = false;                           // the program has cleared D_CTRL.DMAE
    uint32_t dmaLater_ = 0, dmaPauseSeen_ = 0;      // channels whose chain goes on later
    uint64_t dmaLaterAt_[10] = {};
    static constexpr size_t kMaxVq = 48, kMaxGq = 128;   // chunks waiting for a thread before the one that makes them waits too
    void dmaDeliver(int ch, const uint8_t* data, uint32_t qwords);
    void gifPath(const uint64_t* q, size_t count, int path);
    uint8_t* vuMem(int unit, bool code);
    void vifData(int n, const uint32_t* words, size_t count);
    void vifUnpack(int n, const uint32_t* src, size_t srcWords);
    std::vector<uint64_t> vifAlign_;
    void vifMicroprogram(int n, uint32_t startAddr);
    void resetDma();
    int mfifoChannel() const;
    uint32_t ringAddr(uint32_t a) const;
    void mfifoDrain(int ch);
    bool dmaStalls(int ch, bool marked);
    void dmaStallMoved();
    bool dmaWaits_ = false;                        // a channel waits at D_STADR
    bool mfifoMoved_ = false;
    void showGsFrame();
    std::string gfxRecPath_; uint64_t gfxRecFrom_ = 0, gfxRecTo_ = 0;
    uint64_t gfxTrigSprites_ = 0, gfxTrigCount_ = 0, gfxTrigLast_ = 0;   // start recording when sprites/frame jump
    bool gfxRecDone_ = false;
    std::unique_ptr<std::ofstream> gfxRec_;
    void gfxRecordFrame();
    void gfxEvent(uint8_t type, const void* data, uint32_t count, uint32_t bytes);
public:
    std::string dmaSummary(bool exact = true);
private:

    // ---- SIF (link to the IOP). The IOP itself isn't emulated yet: its side reports
    // "booted and ready", and commands the EE sends are decoded and logged.
    uint32_t sifReg(uint32_t index) const;
    void setSifReg(uint32_t index, uint32_t value);
    void sifDmaToIop(uint32_t src, uint32_t dest, uint32_t size, uint32_t attr);
    uint32_t sifMscom_ = 0, sifSmcom_ = 0, sifMsflg_ = 0, sifSmflg_ = 0;
    std::vector<std::pair<uint32_t, uint32_t>> sifKernelRegs_;   // (index, value) for indices >= 0x80000000
    uint32_t sifDmaId_ = 0;
    // IOP -> EE replies: SIF command packets (as 32-bit words) waiting to be DMA'd into
    // the EE's command receive buffer, one per SIF0 (DMA channel 5) interrupt.
    uint32_t eeCmdBuffer_ = 0;
    bool sif0Ready_ = true;            // the packet in it has been taken (processIopReplies)
    std::vector<std::vector<uint32_t>> iopReplies_;
    void queueIopReply(uint32_t cid, const std::vector<uint32_t>& payload);
    void processIopReplies();
public:
    // Original drive speed instead of a quick one (some games only work with it).
    // Controllers through the driver on the game's disc instead of the built-in one (from the next start on).
    void setOwnPadDriver(bool on) { padDriver_ = on; }
    void setDiscSpeedLikeConsole(bool on) { drive_.likeConsole = on; if (iopk_) iopk_->drive.likeConsole = on; }
private:
    uint32_t dmacStat_ = 0;           // D_STAT channel status bits
    uint32_t waitingOnSema_ = 0;      // last semaphore the main thread blocked on (diagnostics)
    uint64_t iopRebootDoneAt_ = 0;    // cycle when a requested IOP reboot "finishes" (0 = none)
    void iopReboot(const std::string& image);
    void iopTick();
    // The recreated IOP: real IRX modules from the disc (the sound system) run on an
    // emulated IOP CPU over host-written kernel libraries. Everything else stays HLE.
    std::unique_ptr<IopKernel> iopk_;
    bool iopActive_ = false;
    uint64_t iopCycleDebt_ = 0;
    void setupIopKernel();
    bool loadIopModule(const std::string& path, const std::string& args, int32_t* id, int32_t* result);
    static bool runsOnIop(const std::string& path);
    bool hleService(uint32_t sid) const;
    bool runIopUntil(const bool& done, const char* what);
    std::map<uint32_t, int> bindRetries_;
    // IOP RPC services the game has connected to (HLE: replies only, no real modules yet).
    struct IopService { uint32_t sid, server, buffer; };
    std::vector<IopService> iopServices_;
    std::vector<uint64_t> loggedRpcCalls_;
    const IopService& iopService(uint32_t sid);
    // Data sent along with an RPC call lands in the service's buffer first.
    std::vector<uint8_t> lastRpcPayload_;
    uint64_t rpcTraceFrom_ = ~0ull, rpcTraceTo_ = 0;
    int mcLogged_ = 0;
    struct EeFile { uint32_t lba, size, pos; std::string data; template <class S> void fields(S& s) { s.io(lba, size, pos, data); } };   // data: a file that isn't on the disc
    std::map<int, EeFile> eeFiles_;                  // FILEIO handles (disc files opened by the EE)
    // The last calls to IOP services, for the report when a game stops.
    struct RpcNote { uint64_t frame; uint32_t sid, fn, sent, wants, in[4], out[2]; bool answered; };
    std::deque<RpcNote> rpcNotes_;
    size_t rpcNotesDropped_ = 0;
    size_t noteRpc(uint32_t sid, uint32_t fn, uint32_t sent, uint32_t wants);
    void noteRpcDone(size_t note, uint32_t recv, uint32_t size);
    IopKernel::Reply rpcReply(const std::vector<uint32_t>& what);
    struct EeDir { std::vector<DiscFile> files; size_t next; template <class S> void fields(S& s) { s.io(files, next); } };
    std::map<int, EeDir> eeDirs_;                    // folders being read
    std::vector<uint32_t> fileCallsLogged_;
    int fileLogged_ = 0;
    int freeEeFd() const { int fd = 3; while (eeFiles_.count(fd) || eeDirs_.count(fd)) ++fd; return fd; }   // the lowest free one, as on the console
public:
    // Host time spent per part (seconds), for finding what to speed up.
    // wait = EE thread time spent waiting for the VU1 thread to catch up.
    struct HostTime { double gs = 0, vu1 = 0, iop = 0, total = 0, wait = 0, ee = 0, disp = 0; };
    HostTime hostTimes() const {
        return {hostGs_.load(std::memory_order_relaxed), hostVu1_.load(std::memory_order_relaxed),
                hostIop_.load(std::memory_order_relaxed), 0, hostWait_.load(std::memory_order_relaxed),
                hostEe_.load(std::memory_order_relaxed), hostDisp_.load(std::memory_order_relaxed)};
    }
    // The VU1 thread: VIF1 + VU1 + the GS front end run beside the EE (see vuthread.cpp).
    void setVuThread(bool on);
    // Draw only every other frame the game renders (game logic still runs every frame).
    void setFrameSkip(bool on) { frameSkip_ = on; }
    // The caller can't keep up with real time because of drawing: leave out every second game
    // frame until told otherwise (see GS::behind). Any thread.
    // The GPU's own rasterizer (tile memory), or the compute kernel for everything.
    void setGpuRaster(bool on) { gs_.gpuRaster.store(on, std::memory_order_relaxed); }
    double gpuBusySeconds() const { return gs_.gpuBusySeconds(); }
    void setBehind(bool on) { gs_.behind.store(on, std::memory_order_relaxed); }
    uint64_t gpuStarts() const { return gs_.gpuStarts(); }
    void setCalm(bool on) { gs_.calm.store(on, std::memory_order_relaxed); }     // see GS::calm
    // EE block engine (decoded blocks instead of instruction-by-instruction); same results.
    bool pollSkipping = true;                       // leave out the time a thread spends asking again and again
    uint64_t pollSkips = 0, pollSkipped = 0;        // slices and cycles left out so
    void setEeBlocks(bool on) { cpu_.blockEngine = on; if (!on) cpu_.flushBlocks(); }
    bool eeBlocks() const { return cpu_.blockEngine; }
    bool frameSkip() const { return frameSkip_; }
    // EE cycles per instruction (1.0 = every instruction one cycle; 2.0 = half as much EE work per frame).
    void setEeCycleRate(double cpi) { cpu_.cycleRate8 = static_cast<uint32_t>(std::max(1.0, cpi) * 8 + 0.5); }
    double eeCycleRate() const { return cpu_.cycleRate8 / 8.0; }
    bool vuThreadOn() const { return vuThreadOn_; }
    // One frame of slack: at vblank the EE waits only for the previous frame's drawing,
    // so the EE and the VU1/GS threads overlap across frames (the picture shown is the
    // one finished a frame earlier). Waits on GS_CSR, VU1 memory etc. stay exact.
    void setVuLag(bool on) { if (on != vuLag_) { vuSync(); dispSent_ = dispDone_.load(); vuLag_ = on; } }
    bool vuLag() const { return vuLag_; }
    // Let the VU1 thread finish everything queued. Reasons are counted for profiling.
    enum VuSyncReason { kVsOther, kVsVblank, kVsCsr, kVsSiglbl, kVsGifReset, kVsVu1Mem, kVsReset, kVsDmaRead, kVsCount };
    void vuSync(int reason = kVsOther);
    uint64_t vuSyncs[kVsCount] = {};
    double vuSyncWait[kVsCount] = {};
private:
    HostTime profHost0_{};
    double profGsWait0_ = 0, profGsW0_[8] = {};
    uint64_t profGsN0_[8] = {};
    double dbgSlice_ = 0, dbgDma_ = 0, dbgIpu_ = 0, profDbg0_[3] = {};
    std::chrono::steady_clock::time_point profWall0_{};
    std::atomic<double> hostGs_{0}, hostVu1_{0}, hostIop_{0}, hostWait_{0}, hostEe_{0}, hostDisp_{0};
    static void addTime(std::atomic<double>& a, double d) { a.store(a.load(std::memory_order_relaxed) + d, std::memory_order_relaxed); }
    bool vuThreadOn_ = false;
    bool frameSkip_ = false;
    uint32_t skipFbp_ = ~0u, skipSince_ = 0;      // frame skip state (GS thread, slack mode)
    bool skipFrontStale_ = false;
    bool vuLag_ = false;
    uint64_t vuLagDepth_ = 3;                    // how many vblanks the drawing may be behind the EE before the EE waits
    // Display markers: queued at vblank, handled in order on the GS thread.
    uint64_t dispSent_ = 0;
    std::atomic<uint64_t> dispDone_{0};
    std::mutex dispMutex_;
    std::condition_variable dispCv_;
    void snapshotFields(Snap& s);
    void setupVu0();
    void gsDisplayMarker(const uint64_t* priv);
    std::thread vuThread_;
    std::mutex vqMutex_;
    std::condition_variable vqWake_, vqDone_;
    std::deque<std::vector<uint8_t>> vq_;            // chunks of queued work: [kind u8][count u32][data]
    std::vector<uint8_t> vqPending_;                 // being filled by the EE
    bool vqBusy_ = false, vqQuit_ = false;
    std::atomic<int> chunksOut_{0};                 // chunks handed to the two threads and not finished
    std::atomic<uint32_t> vqIntc_{0}, vqCsr_{0};    // INTC / GS_CSR events raised on the VU1 / GS threads
    // The GS thread: GIF packets (PATH1/2 from the VU1 thread, PATH3 in queue order)
    // are parsed and queued for drawing there, so VU1 never waits on the GS.
    std::thread gsThread_;
    std::mutex gqMutex_;
    std::condition_variable gqWake_, gqDone_;
    std::deque<std::vector<uint8_t>> gq_;
    std::vector<uint8_t> gqPending_;                 // filled by the one thread producing GIF packets
    bool gqBusy_ = false, gqQuit_ = false;
    void gqPush(int path, const uint64_t* q, size_t count);
    void gqPublish();
    void gsSync();
    void gsThreadLoop();
    static bool onWorkerThread();
    static bool onGsThread();
    std::mutex logMutex_;
    void vqPush(uint8_t kind, const void* data, uint32_t count, uint32_t bytes);
    void vqPublish();
    void vuThreadLoop();
    void applyVuEvents();
    static bool onVuThread();
    void vif1Data(const uint32_t* w, size_t count);    // VIF1 words, queued when the VU1 thread runs
    void path3Data(const uint64_t* q, size_t count);   // PATH3 quadwords, likewise
public:
private:
    uint64_t profFrom_ = ~0ull, profTo_ = 0, profSamples_ = 0;
    bool profDetail_ = true;
    std::unordered_map<uint32_t, uint64_t> profPc_, profRa_, profCalls_, profThread_, profPcMain_;
    bool rpcTracing() const { return vblanks_ >= rpcTraceFrom_ && vblanks_ <= rpcTraceTo_; }
    uint32_t lastRpcPayloadDest_ = 0;
    uint32_t iopHeapNext_ = 0;
    uint32_t nextModuleId_ = 0;
    uint32_t cdLastError_ = 0;
    // Drive commands from the EE that take time: done, and answered, when they are due, in order.
    struct CdJob { uint64_t due; uint32_t sid, fn, recv, recvSize, server; std::vector<uint32_t> head; std::vector<uint8_t> payload; size_t note; bool aborted;
                   template <class S> void fields(S& s) { s.io(due, sid, fn, recv, recvSize, server, head, payload, note, aborted); } };
    std::deque<CdJob> cdJobs_;
    DriveTiming drive_;
    double cdCommandSeconds(uint32_t sid, uint32_t fn);      // of the call in lastRpcPayload_; below 0: answered at once
    void finishCdJobs();
    uint64_t cdReads_ = 0;
    std::vector<std::string> loadedModules_;
    // Fills the reply buffer for calls to services we implement. Returns true if handled.
    bool iopRpcCall(uint32_t sid, uint32_t fn, uint32_t recv, uint32_t recvSize);
    static const char* iopServiceName(uint32_t sid);
    std::vector<uint32_t> sifSeenCommands_, sifSeenServices_;
    // ---- threads: priority-based, switched at kernel calls and after interrupts,
    // like the real EE kernel. Index 0 is unused; the main thread is id 1.
    enum ThreadStatus : uint32_t { kRun = 1, kReady = 2, kWait = 4, kSuspend = 8, kDormant = 16 };
    enum WaitType : uint32_t { kWaitNone = 0, kWaitSleep = 1, kWaitSema = 2 };
    struct Thread {
        bool used = false;
        uint32_t status = kDormant;
        uint32_t entry = 0, stack = 0, stackSize = 0, gp = 0, initPriority = 0, priority = 0;
        uint32_t waitType = kWaitNone, waitId = 0;
        int32_t wakeupCount = 0;
        bool suspended = false, saysSuspended = false;
        uint64_t seq = 0;              // ready-queue / wait-queue order
        CpuState ctx{};
    };
    std::vector<Thread> threads_;
    uint32_t currentThread_ = 1;
    bool idle_ = false;                // no thread runnable: CPU parked on the idle stub
    bool needResched_ = false;         // a handler made a thread ready; switch after it returns
    uint64_t threadSeq_ = 0;
    static constexpr uint32_t kThreadExitStub = 0x80001100u;
    static constexpr uint32_t kIdleStub = 0x80001200u;
    bool threadSyscall(EE& ee, int32_t num);
    void schedule();
    void switchTo(uint32_t id);
    void blockCurrent(uint32_t waitType, uint32_t waitId);
    void makeReady(uint32_t id);
    void enterIdle();
    bool inThreadContext() const { return userCalls_.empty(); }
    uint32_t threadCount() const;

    // ---- HLE kernel state
    struct Sema { bool used = false; int32_t count = 0, max = 0, init = 0; uint32_t attr = 0, option = 0; };
    struct Handler { uint32_t id, fn, arg, gp; bool enabled = true; };
    std::vector<Sema> semas_;
    // A thread that goes round and round until something from outside changes (pollskip.cpp).
    struct PollLoop {
        struct Place { const uint8_t* at; uint32_t addr; uint8_t was[16]; };
        bool proven = false;                        // one round was gone through: it leaves everything as it was, but for the counters
        uint32_t pc = 0, thread = 0, fcr31 = 0, status = 0, fails = 0, wait = 0, quiet = 0, run = 0;
        uint64_t calls = 0, cycles = 0, sa = 0;
        u128 gpr[32], hi, lo;
        float fpr[32], acc = 0;
        std::vector<Place> places;                  // the memory it touched
        std::vector<std::pair<uint32_t, int32_t>> semas;   // the semaphores, and their counts
        // Counters ("give up after so many times"): what each of them grows by in a round, and the rounds until one of
        // the tests they are put to could come out differently.
        int32_t step = 0;
        uint32_t regs = 0;                          // registers that hold one (a bit each)
        std::vector<std::pair<uint32_t, const uint8_t*>> words;     // words in memory: the address, and where that is here
        uint64_t length = 0, rest = 0;              // cycles of a round, and those that have passed of the next
        int64_t limit = 0;
    };
    PollLoop poll_;
    uint64_t syscalls_ = 0;
    bool pollSame() const;
    bool pollHolds() const;
    bool pollCounters();
    bool pollTry();
    bool pollLeap(uint64_t slice);
    bool pollSkip(uint64_t& slice);
    std::vector<Handler> intcHandlers_[16];
    std::vector<Handler> dmacHandlers_[16];
    uint32_t nextHandlerId_ = 1;
    bool rotateCurrent_ = false;                    // the running thread goes to the back of its queue at the next chance
    uint32_t intcMask_ = 0, intcStat_ = 0, dmacMask_ = 0;
    uint32_t heapEnd_ = 0;
    uint64_t gsImr_ = 0x7F00, gsCsr_ = 0;
    uint32_t gsCrt_[3] = {};          // SetGsCrt: interlaced, video mode, field/frame
    uint64_t gsPriv_[0x80] = {};      // GS privileged registers 0x12000000-0x120007F0 (PMODE, DISPLAY, ...)
    uint32_t vifRegs_[2][0x20] = {};  // VIF0/VIF1 registers (stored only, for now)
    uint32_t vsyncFlagPtr_ = 0, vsyncCsrPtr_ = 0;
    // A program that spins on INTC_STAT or D_STAT while a handler for the same event is installed
    // (libgraph's sceGsSyncV): on the hardware the loop's load sees the bit just before the
    // interrupt is taken and the kernel clears it. Handlers run between instructions here, so the
    // bit is kept for that thread's next read. [0] = INTC_STAT, [1] = D_STAT.
    uint32_t ioReads_[16] = {}, ioReadPos_ = 0;           // addresses of the last register reads
    struct Slice { uint32_t pc, ra, thread, cause; } trail_[32] = {}; uint32_t trailPos_ = 0;   // where the EE has been
    uint64_t stuckPictures_ = 0, stuckDrawn_ = 0; int stuckFor_ = 0, stuckReports_ = 0, stuckTold_ = 0;
    struct StatPoll { uint64_t at = ~0ull; uint32_t thread = 0, seen = 0, kept = 0; } statPoll_[2];
    void keepForPoll(int which, uint32_t bit);
    uint32_t pollStat(int which, uint32_t value);
    // The kernel's syscall table lives in emulated kernel RAM, like on a real PS2, so
    // games can find and patch it. Each entry starts out pointing at a stub; an entry
    // that points anywhere else is game code to call instead of the built-in handler.
    static constexpr uint32_t kSyscallTable = 0x80000300u;   // 256 entries
    static constexpr uint32_t kStubBase = 0x80002000u;       // 16 bytes per syscall
    // GS_CSR as read: events, field, the GS FIFO empty (it is whenever the EE looks: Hulk waits for it), revision, id.
    uint64_t gsCsrWord() const { return gsCsr_ | (1ull << 14) | (0x1Bull << 16) | (0x55ull << 24); }
    static uint32_t stubFor(int32_t n) { return kStubBase + static_cast<uint32_t>(n & 0xFF) * 16; }
    void builtinSyscall(EE& ee, int32_t number);
    std::vector<UserCall> userCalls_;
    uint64_t cyclesInFrame_ = 0, vblanks_ = 0;
    bool vblankStartFired_ = false;
    uint32_t programCrc_ = 0;
    void writeCodes(bool start);
    static constexpr uint32_t kInterruptStack = 0x80018000u;   // top of the kernel's own stack, for handlers
    static constexpr uint32_t kTrampoline = 0x80001000u;   // kernel RAM the game never uses
    std::string lineBuf_;
    bool halted_ = false;
    bool loaded_ = false;
};

} // namespace ps2
