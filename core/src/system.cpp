#include <cfenv>
#include <cstdlib>
#include "ps2core/system.h"
#include <cstdlib>
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ps2 {

namespace {
uint64_t sext(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }
} // namespace

System::System() : cpu_(bus_) {
    setupIopKernel();
    cpu_.statLook = &statPoll_[0].at;
    cpu_.onSyscall = [this](EE& ee) { handleSyscall(ee); };
    cpu_.onNote = [this](const std::string& s) { emit(s); };
    cpu_.onInterruptEnable = [this]() { deliverPendingIntc(); };
    cpu_.onNotice = [this](const std::string& s) { emit(s); };
    cpu_.onVu0Micro = [this](uint32_t pc) { runVu0Micro(pc); };
    cpu_.onVu0Sync = [this](EE::Vu0Sync how) { vu0Sync(how); };
    cpu_.onVu0Registers = [this](bool toMicro) { vu0Registers(toMicro); };
    bus_.onVu0Access = [this]() { if (cpu_.vu0Live) vu0Sync(EE::CatchUp); };
    cpu_.onVu1Micro = [this](uint32_t pc) { startVu1(pc); };
    cpu_.dmaCondition = [this] { toSprCheck(); return ((~dmaPcr_ | dmacStat_) & 0x3FF) == 0x3FF; };
    bus_.log = [this](const std::string& s) { emit("[hw] " + s + "\n"); };
    // (deliverPendingIntc looks at ioDepth_: an interrupt waits for the end of the load or store)
    bus_.ioRead = [this](uint32_t a, uint64_t& v) { ++ioDepth_; const bool ok = ioRead(a, v); --ioDepth_; return ok; };
    bus_.ioWrite = [this](uint32_t a, uint64_t v) { ++ioDepth_; const bool ok = ioWrite(a, v); --ioDepth_; return ok; };
    bus_.onVu1Access = [this]() { vuSync(kVsVu1Mem); };          // the EE looks at VU1 memory: let the VU1 thread catch up
    bus_.onVuCode = [this](int unit) { if (!unit) vu0Seen_.clear(); VU* v = unit ? vu1_.get() : vu0Micro_.get(); if (v) v->codeChanged(); };
    if (const char* c = std::getenv("PS2_EE_CPI")) cpu_.cycleRate8 = static_cast<uint32_t>(std::max(8.0, std::atof(c) * 8));
    if (const char* fs = std::getenv("PS2_FRAMESKIP")) frameSkip_ = fs[0] == '1';
    if (const char* cm = std::getenv("PS2_CALM")) setCalm(cm[0] == '1');
    if (const char* bh = std::getenv("PS2_BEHIND")) setBehind(bh[0] == '1');            // test: always skip every second frame
    if (const char* eb = std::getenv("PS2_EE_BLOCKS")) cpu_.blockEngine = eb[0] == '1';
    if (const char* vl = std::getenv("PS2_VU_LAG")) { const int n = std::atoi(vl); vuLag_ = n > 0; vuLagDepth_ = static_cast<uint64_t>(std::max(1, n)); }
    if (const char* g = std::getenv("PS2_GPU"); g && g[0] == '1') {
        std::string why;
        if (!gs_.setGpu(true, &why)) std::fprintf(stderr, "GPU drawing unavailable: %s\n", why.c_str());
    }
    const char* env = std::getenv("PS2_VU_THREAD");
    if (!(env && env[0] == '0') && std::thread::hardware_concurrency() >= 2) setVuThread(true);
}

// What the program itself prints, from either processor. The log gets the first of it.
void System::consoleText(const std::string& text) {
    if (onConsole) onConsole(text);
    if (consoleLogged_ >= 20000 || text.empty()) return;
    consoleLogged_ += text.size();
    emit("[tty] " + text + (text.back() == '\n' ? "" : "\n"));
}

void System::emit(const std::string& s) {
    std::lock_guard<std::mutex> lk(logMutex_);           // the VU1 thread logs too
    if (onLog) onLog(s);
}

bool System::loadElf(const std::vector<uint8_t>& f, std::string* error) {
    auto bad = [&](const char* why) { if (error) *error = why; return false; };
    if (f.size() < 52 || std::memcmp(f.data(), "\x7F" "ELF", 4) != 0) return bad("not an ELF file");
    vuSync();
    bus_.reset();
    ElfInfo info;
    if (!loadSegments(f, &info, nullptr, error)) return false;
    const uint32_t entry = info.entry;
    {
        std::string hooks;
        if (cpu_.installLibHooks(info.lowest, info.highest, &hooks)) emit(hooks);
    }

    cpu_.reset(entry);
    stackBase_ = Bus::kRamSize - 0x10000;          // default stack: top of RAM
    cpu_.gpr[29].lo = sext(Bus::kRamSize - 0x10);  // sp
    fb_.clear(); fbW_ = fbH_ = 0; frames_ = 0;
    lineBuf_.clear();
    halted_ = false;
    loaded_ = true;
    reportedSyscalls_.clear();
    resetKernel();

    char buf[128];
    std::snprintf(buf, sizeof buf, "Loaded ELF: entry 0x%08X, image 0x%08X-0x%08X\n",
                  entry, info.lowest, info.highest);
    emit(buf);
    return true;
}

bool System::bootDisc(const std::string& path, std::string* error) {
    auto bad = [&](const std::string& why) { if (error) *error = why; return false; };
    auto disc = std::make_unique<Disc>();
    std::string why;
    if (!disc->open(path, &why)) return bad(why);
    if (!recordTo.empty()) disc->startRecording(recordTo, 112ull << 20, 28ull << 20);
    auto iso = std::make_unique<Iso9660>(*disc);
    if (!iso->mount(&why)) return bad(why);
    if (!recordTo.empty()) emit(scoutDisc(*disc, *iso, 40ull << 20, 256));

    DiscFile cnf;
    if (!iso->find("SYSTEM.CNF", &cnf)) return bad("no SYSTEM.CNF on this disc, so it isn't a PlayStation game disc");
    std::vector<uint8_t> cnfData;
    if (!iso->readFile(cnf, &cnfData, 64 * 1024)) return bad("couldn't read SYSTEM.CNF");
    BootInfo info;
    if (!parseSystemCnf(std::string(cnfData.begin(), cnfData.end()), &info))
        return bad("SYSTEM.CNF has no boot line");
    if (!info.isPs2) return bad("this is a PS1 disc (" + info.gameId + "), not a PS2 disc");

    DiscFile exe;
    if (!iso->find(info.fileOnDisc, &exe)) return bad("the boot file " + info.fileOnDisc + " isn't on the disc");
    std::vector<uint8_t> elf;
    if (!iso->readFile(exe, &elf)) return bad("couldn't read " + info.fileOnDisc);

    bootArgs_ = {info.bootPath};
    if (!loadElf(elf, &why)) { bootArgs_.clear(); return bad(info.fileOnDisc + ": " + why); }
    programCrc_ = ps2::programCrc(elf);

    disc_ = std::move(disc);
    iso_ = std::move(iso);
    bootInfo_ = info;
    tray_ = DiscTray{}; nextDisc_.reset(); nextIso_.reset(); wantsDisc_.clear();
    discIn();
    char buf[200];
    std::snprintf(buf, sizeof buf, "Disc: %s (%s), %s, %u sectors%s%s%s\n", info.gameId.c_str(),
                  iso_->volumeId().c_str(), disc_->isDvd() ? "DVD" : "CD", disc_->sectorCount(),
                  disc_->isRaw() ? ", raw BIN" : "", *disc_->packedFormat() ? ", inside " : "", disc_->packedFormat());
    emit(buf);
    emit("Booting " + info.bootPath + (info.videoMode.empty() ? "" : " (" + info.videoMode + ")") + "\n");
    if (!modCodes.empty()) {
        emit("[mods] " + std::to_string(modCodes.size()) + " codes\n");
        writeCodes(true); writeCodes(false);
    }
    return true;
}

// The disc in the drive is another one: what the IOP's side knows of it.
void System::discIn() {
    if (!iopk_ || !disc_ || !iso_) return;
    iopk_->dualLayer = iso_->dualLayer();
    iopk_->layer1Start = iso_->layer1Start();
    iopk_->discType = disc_->isDvd() ? 0x14 : 0x12;
}

std::string System::discLabel() const {
    return disc_ && iso_ ? iso_->volumeId() + "/" + std::to_string(disc_->sectorCount()) : std::string();
}

bool System::changeDisc(const std::string& path, bool quietly, std::string* error) {
    auto bad = [&](const std::string& why) { if (error) *error = why; return false; };
    if (!loaded_ || halted_) return bad("no game is running");
    auto disc = std::make_unique<Disc>();
    std::string why;
    if (!disc->open(path, &why)) return bad(why);
    auto iso = std::make_unique<Iso9660>(*disc);
    if (!iso->mount(&why)) return bad(why);
    nextDisc_ = std::move(disc); nextIso_ = std::move(iso);
    wantsDisc_.clear();
    if (quietly) {
        iso_ = std::move(nextIso_); disc_ = std::move(nextDisc_);
        tray_ = DiscTray{};
        discIn();
        emit("[cd] the disc is " + discLabel() + " now\n");
        return true;
    }
    iso_.reset(); disc_.reset();                          // the door opens
    tray_.state = DiscTray::Open; tray_.opened = true;
    trayAt_ = now() + static_cast<uint64_t>(1.5 * 294912000);
    tray_.secondsLeft = 2.1;
    emit("[cd] the door is open\n");
    return true;
}

void System::trayTick() {
    const double left = trayAt_ > now() ? static_cast<double>(trayAt_ - now()) / 294912000 : 0;
    tray_.secondsLeft = left + (tray_.state == DiscTray::Open ? 0.6 : 0);
    if (now() < trayAt_) return;
    if (tray_.state == DiscTray::Open) {
        iso_ = std::move(nextIso_); disc_ = std::move(nextDisc_);
        discIn();
        tray_.state = DiscTray::Looking;
        trayAt_ = now() + static_cast<uint64_t>(0.6 * 294912000);
        emit("[cd] a disc was put in: " + discLabel() + "\n");
    } else { tray_.state = DiscTray::Ready; tray_.secondsLeft = 0; emit("[cd] the drive is ready\n"); }
}

void System::writeCodes(bool start) {
    static constexpr uint32_t kIopRam = 2u << 20;
    ModMemory m;
    m.at = [this](bool iop, uint32_t addr, uint32_t len) -> uint8_t* {
        addr &= 0x1FFFFFFF;
        if (iop) return iopk_ && addr + len <= kIopRam ? iopk_->ram(addr, len) : nullptr;
        return addr + len <= Bus::kRamSize ? bus_.ram.data() + addr : nullptr;
    };
    m.changing = [this](bool iop, uint32_t addr, uint32_t len) { if (!iop) bus_.noteRamWrite(addr & 0x1FFFFFFF, len); };
    runCodes(modCodes, start, m);
}

namespace {
// The R5900's FPU and VU0 cut results off (round toward zero) instead of rounding to the
// nearest float, divisions included (MC3 hangs otherwise). PS2_FPU_ROUND=nearest goes back to the host's default for comparison.
struct Ps2Rounding {
    int old = std::fegetround();
    Ps2Rounding() {
        static const bool nearest = [] { const char* e = std::getenv("PS2_FPU_ROUND"); return e && e[0] == 'n'; }();
        if (!nearest) std::fesetround(FE_TOWARDZERO);
    }
    ~Ps2Rounding() { std::fesetround(old); }
};
}

StopReason System::runFrame() {
    if (!loaded_ || halted_) return StopReason::Exit;
    const Ps2Rounding rounding;
    for (;;) {
        // Run in short slices so timer events and newly enabled interrupts are
        // handled promptly, stopping exactly at the next scheduled event.
        const uint64_t target = vblankStartFired_ ? cyclesPerFrame() : cyclesPerFrame() * 93 / 100;
        uint64_t slice = target > cyclesInFrame_ ? target - cyclesInFrame_ : 1;
        slice = std::min<uint64_t>(slice, 20000);
        const uint64_t timerAt = nextTimerEvent();
        if (timerAt != ~0ull) slice = std::min<uint64_t>(slice, timerAt > now() ? timerAt - now() : 1);
        const uint64_t before = cpu_.instructionCount;
        StopReason r;
        if (exec_.pending && !applyExec()) {
            halted_ = true;
            emit("CPU stopped: " + cpu_.errorMessage + "\n");
            return StopReason::Error;
        }
        if (idle_ && (cpu_.pc == kIdleStub || cpu_.pc == kIdleStub + 4) && userCalls_.empty()) {
            // Every thread waits: the idle stub would only spin ("b .") until the end of
            // the slice, and interrupts are delivered between slices, so skip it.
            cpu_.instructionCount += slice;
            r = StopReason::Budget;
        } else {
            const auto te = std::chrono::steady_clock::now();
            r = pollSkip(slice) ? StopReason::Budget : cpu_.run(slice);
            addTime(hostEe_, std::chrono::duration<double>(std::chrono::steady_clock::now() - te).count());
        }
        cyclesInFrame_ += cpu_.instructionCount - before;
        trail_[trailPos_++ & 31] = {cpu_.pc, static_cast<uint32_t>(cpu_.gpr[31].lo), idle_ ? 0 : currentThread_, userCalls_.empty() ? 0u : 1u};
        const bool inProfile = profDetail_ && vblanks_ >= profFrom_ && vblanks_ <= profTo_;
        cpu_.callCounts = inProfile ? &profCalls_ : nullptr;
        if (inProfile) {
            ++profSamples_;
            ++profPc_[cpu_.pc & ~0x3Fu];                   // 64-byte buckets
            ++profRa_[static_cast<uint32_t>(cpu_.gpr[31].lo)];
            const uint32_t th = idle_ ? 0 : currentThread_;
            profThread_[th] += cpu_.instructionCount - before;   // EE time per thread
            if (th == 1) ++profPcMain_[cpu_.pc & ~0x3Fu];
        }
        if (iopActive_) {                                   // the IOP runs at 1/8 of the EE clock
            iopCycleDebt_ += cpu_.instructionCount - before;
            if (iopCycleDebt_ >= 8 * 512) {
                const auto ti = std::chrono::steady_clock::now();
                iopk_->run(iopCycleDebt_ / 8); iopCycleDebt_ %= 8;
                addTime(hostIop_, std::chrono::duration<double>(std::chrono::steady_clock::now() - ti).count());
            }
        }
        if (vuThreadOn_ && (vqIntc_.load(std::memory_order_relaxed) | vqCsr_.load(std::memory_order_relaxed))) applyVuEvents();
        {
            const auto tm = std::chrono::steady_clock::now();
            timerEvents();
            iopTick();
            processIopReplies();
            toSprCheck();
            if (__builtin_expect(dmaLater_, 0)) dmaResume();
            deliverPendingIntc();
            dbgSlice_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - tm).count();
        }

        // A program that has lost its way (a damaged disc, say) can end up calling itself without end. Stop it before it
        // takes all the memory there is and iOS closes the app.
        if (userCalls_.size() > 4096 && r != StopReason::Error) {
            cpu_.errorMessage = "the game has gone astray (calls without end)";
            r = StopReason::Error;
        }
        if (r == StopReason::Error || r == StopReason::Exit || r == StopReason::Breakpoint) {
            halted_ = true;
            if (!lineBuf_.empty()) { emit(lineBuf_ + "\n"); lineBuf_.clear(); }
            if (r == StopReason::Exit) emit("Program exited.\n");
            else { emit(threadReport()); emit("CPU stopped: " + cpu_.errorMessage + "\n"); }
            return r;
        }
        if (!vblankStartFired_ && cyclesInFrame_ >= cyclesPerFrame() * 93 / 100) {
            vblankStartFired_ = true;
            if (!modCodes.empty()) writeCodes(false);
            gsCsr_ |= 1u << 3;                              // VSINT
            gsCsr_ ^= 1u << 13;                             // FIELD: a new one starts
            if (!(gsImr_ & (1u << 11))) intcStat_ |= 1;     // GS interrupt for VSync, unless masked
            // Tracing and recordings look at the GS from here: let the VU1 thread finish first.
            // Otherwise the readout is queued to the VU1 thread and the EE goes on.
            // Games expect the frame drawn before vblank to be finished by then (they pace on it),
            // so the VU1 thread always catches up here.
            const bool lag = vuLag_ && vuThreadOn_ && !gs_.tracing && gsTraceFrame_ == ~0ull && gfxRecPath_.empty();
            if (lag) {
                // Queue this vblank's readout behind the drawing; wait only for one a few
                // vblanks back. (Nothing is late because of that when the drawing keeps up.)
                vqPush(3, gsPriv_, 0x80, sizeof gsPriv_);
                vqPublish();
                ++dispSent_;
                if (dispDone_.load(std::memory_order_acquire) + vuLagDepth_ < dispSent_) {
                    const auto t0 = std::chrono::steady_clock::now();
                    std::unique_lock<std::mutex> lk(dispMutex_);
                    dispCv_.wait(lk, [&] { return dispDone_.load(std::memory_order_acquire) + vuLagDepth_ >= dispSent_; });
                    lk.unlock();
                    const double w = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    addTime(hostWait_, w);
                    vuSyncWait[kVsVblank] += w;
                }
                ++vuSyncs[kVsVblank];
                applyVuEvents();
                takeAsyncFrame();
            }
            const bool syncVblank = !lag;
            if (syncVblank) vuSync(kVsVblank);
            if (syncVblank && gs_.tracing) {
                gs_.flushTrace();
                char m[200];
                std::snprintf(m, sizeof m, "[gs] ---- vblank; display pmode=%llX dispfb1=%llX display1=%llX dispfb2=%llX\n",
                              (unsigned long long)gsPriv_[0], (unsigned long long)gsPriv_[7], (unsigned long long)gsPriv_[8],
                              (unsigned long long)gsPriv_[9]);
                if (gs_.traceOut) gs_.traceOut(m);
                gs_.tracing = vblanks_ + 1 < gsTraceFrame_ + 4;   // trace four frames
            }
            if (syncVblank && vblanks_ + 1 == gsTraceFrame_) gs_.tracing = true;
            if (syncVblank) showGsFrame();
            // Frame skip: alternate drawn/skipped over the frames the game actually draws.
            // The worker threads are idle here, so the GS flag can change safely.
            if (lag) {
                // frame skip is decided on the GS thread at the display marker
            } else if (gs_.primAttempts) {
                gs_.skipDraw = false;          // frame skip needs whole game frames: slack mode only
                gs_.primAttempts = 0;
            } else if (!frameSkip_) gs_.skipDraw = false;
            else {
                vqPush(3, gsPriv_, 0x80, sizeof gsPriv_);
                vqPublish();
                takeAsyncFrame();
            }
            gfxRecordFrame();
            padUpdate();
            if (vsyncFlagPtr_) bus_.write32(vsyncFlagPtr_, 1);
            if (vsyncCsrPtr_) bus_.write64(vsyncCsrPtr_, gsCsrWord());
            vsyncFlagPtr_ = vsyncCsrPtr_ = 0;                // once only: they are often on a stack that is used for something else next
            raiseIntc(2);                                   // INTC_VBLANK_S
        }
        if (cyclesInFrame_ >= cyclesPerFrame()) {
            // Host time for the profiled frames alone (gameplay without boot/movies).
            if (profFrom_ != ~0ull && profTo_ > profFrom_ && (vblanks_ == profFrom_ || vblanks_ == profTo_)) {
                const auto t = std::chrono::steady_clock::now();
                const HostTime h = hostTimes();
                double gsWait = 0;
                for (int i = 0; i < 8; ++i) gsWait += gs_.stats.syncWait[i];
                if (vblanks_ == profFrom_) for (int i = 0; i < 8; ++i) { profGsW0_[i] = gs_.stats.syncWait[i]; profGsN0_[i] = gs_.stats.syncs[i]; }
                else {
                    static const char* names[8] = {"queue-full/other", "clut", "readback", "upload", "vram-texel", "local-copy", "texture", "display"};
                    std::string w = "[profile] GS waits:";
                    for (int i = 0; i < 8; ++i) {
                        const uint64_t n = gs_.stats.syncs[i] - profGsN0_[i];
                        if (!n) continue;
                        char b[80]; std::snprintf(b, sizeof b, " %s %llux %.2fs", names[i], (unsigned long long)n, gs_.stats.syncWait[i] - profGsW0_[i]);
                        w += b;
                    }
                    emit(w + "\n");
                }
                if (vblanks_ == profFrom_) { profHost0_ = h; profWall0_ = t; profGsWait0_ = gsWait; profDbg0_[0] = dbgSlice_; profDbg0_[1] = dbgDma_; profDbg0_[2] = dbgIpu_; }
                else {
                    const double wall = std::chrono::duration<double>(t - profWall0_).count();
                    const double ee = h.ee - profHost0_.ee, iop = h.iop - profHost0_.iop, wait = h.wait - profHost0_.wait;
                    const double vu = h.vu1 - profHost0_.vu1, gs = h.gs - profHost0_.gs, disp = h.disp - profHost0_.disp;
                    const double gw = gsWait - profGsWait0_;
                    {
                        char d[200];
                        std::snprintf(d, sizeof d, "[profile] EE-thread extras: slice bookkeeping %.1f%%, DMA starts %.1f%%, IPU %.1f%%\n",
                                      100 * (dbgSlice_ - profDbg0_[0]) / wall, 100 * (dbgDma_ - profDbg0_[1]) / wall, 100 * (dbgIpu_ - profDbg0_[2]) / wall);
                        emit(d);
                    }
                    char m[600];
                    std::snprintf(m, sizeof m, "[profile] vblanks %llu-%llu: %.1fs for %.1fs of game time (%.0f%% speed) | EE thread: EE %.0f%% IOP %.0f%% picture wait %.0f%% other %.0f%% wait %.0f%% | VU thread: VU1 %.0f%% GS %.0f%% (of which waiting for drawing %.0f%%)\n",
                                  (unsigned long long)profFrom_, (unsigned long long)profTo_, wall, (profTo_ - profFrom_) / 59.94,
                                  100 * (profTo_ - profFrom_) / 59.94 / wall, 100 * ee / wall, 100 * iop / wall, 100 * disp / wall,
                                  100 * (wall - ee - iop - wait - disp) / wall, 100 * wait / wall, 100 * vu / wall, 100 * gs / wall, 100 * gw / wall);
                    emit(m);
                }
            }
            cyclesInFrame_ = 0;
            vblankStartFired_ = false;
            ++vblanks_;
            raiseIntc(3);                                   // INTC_VBLANK_E
            return StopReason::VBlank;
        }
        if (r == StopReason::Present) return r;
    }
}

void System::handleSyscall(EE& ee) {
    ++syscalls_;
    if (ee.currentPc() == kTrampoline) { userFunctionReturned(); return; }
    const uint32_t pcNow = ee.currentPc();
    if (pcNow >= kStubBase && pcNow < kStubBase + 256 * 16) {   // an original handler, called directly
        int32_t n = static_cast<int32_t>((pcNow - kStubBase) / 16);
        builtinSyscall(ee, n);
        return;
    }
    const uint32_t v1 = static_cast<uint32_t>(ee.gpr[3].lo);
    if ((v1 & 0xFFFF0000u) == kHostCallBase) hostCall(ee, v1 & 0xFFFF);
    else kernelCall(ee, static_cast<int32_t>(v1));
}

void System::hostCall(EE& ee, uint32_t n) {
    auto arg = [&](int i) { return static_cast<uint32_t>(ee.gpr[4 + i].lo); };
    auto ret = [&](uint32_t v) { ee.gpr[2].lo = sext(v); };
    switch (n) {
    case HostPrint: {
        uint32_t ptr = arg(0), len = std::min<uint32_t>(arg(1), 4096);
        for (uint32_t i = 0; i < len; ++i) {
            char c = static_cast<char>(bus_.read8(ptr + i));
            if (c == '\n') { emit(lineBuf_ + "\n"); lineBuf_.clear(); }
            else lineBuf_ += c;
        }
        ret(len);
        break; }
    case HostPresent: {
        uint32_t ptr = arg(0), w = arg(1), h = arg(2);
        if (w == 0 || h == 0 || w > 1024 || h > 1024) { ret(0xFFFFFFFFu); break; }
        const uint8_t* src = bus_.hostPointer(ptr, w * h * 4);
        if (!src) { ret(0xFFFFFFFFu); break; }
        fb_.resize(static_cast<size_t>(w) * h);
        std::memcpy(fb_.data(), src, fb_.size() * 4);
        fbW_ = w; fbH_ = h;
        ++frames_;
        hostPresented_ = true;
        ret(0);
        ee.requestStop(StopReason::Present);
        break; }
    case HostReadPad:
        ret(padState.load(std::memory_order_relaxed));
        break;
    case HostTicks:
        ret(static_cast<uint32_t>(frames_));
        break;
    default:
        ret(0xFFFFFFFFu);
        break;
    }
}

std::string System::profileReport() const {
    if (!profSamples_) return {};
    auto top = [&](const std::unordered_map<uint32_t, uint64_t>& m, const char* what) {
        std::vector<std::pair<uint64_t, uint32_t>> v;
        for (const auto& [k, n] : m) v.emplace_back(n, k);
        std::sort(v.rbegin(), v.rend());
        std::string out = std::string("profile, ") + what + ":";
        for (size_t i = 0; i < v.size() && i < 30; ++i) {
            char b[40];
            std::snprintf(b, sizeof b, " %08X=%.1f%%", v[i].second, 100.0 * v[i].first / profSamples_);
            out += b;
        }
        return out + "\n";
    };
    char h[80];
    std::snprintf(h, sizeof h, "profile: %llu samples\n", static_cast<unsigned long long>(profSamples_));
    std::string calls;                                  // every function called, with its call count
    {
        std::vector<std::pair<uint32_t, uint64_t>> v(profCalls_.begin(), profCalls_.end());
        std::sort(v.begin(), v.end());
        calls = "profile, calls per function:";
        for (const auto& [f, n] : v) { char b[32]; std::snprintf(b, sizeof b, " %X:%llu", f, static_cast<unsigned long long>(n)); calls += b; }
        calls += "\n";
    }
    std::string threads = "profile, EE instructions per thread (0 = idle):";
    {
        uint64_t total = 0;
        for (const auto& [t, n] : profThread_) total += n;
        for (const auto& [t, n] : profThread_) { char b[40]; std::snprintf(b, sizeof b, " %u=%.1f%%", t, total ? 100.0 * n / total : 0.0); threads += b; }
        threads += "\n";
    }
    return h + threads + top(profPc_, "EE pc (64-byte blocks)") + top(profPcMain_, "thread 1 pc") + top(profRa_, "return address register") + calls;
}

// (Read while the threads run: good enough for a look at the sizes.)
std::string System::backlog() const {
    char b[300];
    std::snprintf(b, sizeof b, "vblank %llu, EE at %08X; pieces of drawing waiting %d, PATH3 held %zu KB, textures %zu + %zu + %zu MB, "
                  "VIF1 %llu MB, GIF %llu MB so far, channels going on %X", static_cast<unsigned long long>(vblanks_), cpu_.currentPc(),
                  chunksOut_.load(), p3Held_.size() / 128, gs_.held(0) >> 20, gs_.held(1) >> 20, gs_.held(2) >> 20,
                  static_cast<unsigned long long>(dmaStats_.qwords[1] >> 16), static_cast<unsigned long long>(dmaStats_.qwords[2] >> 16), dmaLater_ | dmaHeld_ << 16);
    return b;
}

std::vector<uint8_t> System::memoryImage() {
    vuSync();
    std::vector<uint8_t> out;
    auto bytes = [&](const void* p, size_t n) { out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    auto add = [&](const char* name, const void* p, size_t n) {
        char label[8] = {};
        std::strncpy(label, name, sizeof label);
        const uint32_t size = static_cast<uint32_t>(n);
        bytes(label, 8); bytes(&size, 4); bytes(p, n);
    };
    out.reserve((40u << 20) + 65536);
    bytes("IS2MEM1", 8);
    const std::string state = threadReport() + debugState() + "\n" + dmaSummary(false) + "\n";
    add("state", state.data(), state.size());
    add("cpu", &cpu_.gpr, sizeof cpu_.gpr);
    add("ram", bus_.ram.data(), bus_.ram.size());
    add("iopram", bus_.iopRam.data(), bus_.iopRam.size());
    add("scratch", bus_.scratch.data(), bus_.scratch.size());
    add("vu0code", bus_.vu0Code.data(), bus_.vu0Code.size());
    add("vu0data", bus_.vu0Data.data(), bus_.vu0Data.size());
    add("vu1code", bus_.vu1Code.data(), bus_.vu1Code.size());
    add("vu1data", bus_.vu1Data.data(), bus_.vu1Data.size());
    add("vram", gs_.vram.data(), gs_.vram.size() * sizeof(gs_.vram[0]));
    return out;
}

} // namespace ps2

