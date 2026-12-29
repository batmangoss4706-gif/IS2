// Save states: the whole machine as it is between two frames, and back.
//
// Each part lists what it keeps in snapshot(). What is left out on purpose: translated code, decoded textures
// and everything else that is worked out again from memory; counters and notes that only the log shows; the
// player's settings; and the memory cards, whose files stay as they are.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <memory>
#include "ps2core/packed.h"
#include "ps2core/snap.h"
#include "ps2core/system.h"

namespace ps2 {

void EE::snapshot(Snap& s) {
    s.io(gpr, hi, lo, pc, nextPc, sa, cop0, fpr, acc, fcr31, countZero_, perfBase_, perfStart_, instructionCount, cycleFrac8_);
    s.io(vu0, vu0FlagsRead, vu0Live, vu0Shared, vu0Parked, vuNoticed_, curPc_);
    if (s.saving()) return;
    cycleFrac8_ &= 7;
    left_ = counted_ = 0;
    stop_ = StopReason::None;
    errorMessage.clear();
    watchRetCount_ = 0; watchTarget_ = 0xFFFFFFFFu;
}

void VU::snapshot(Snap& s) {
    if (s.saving()) leaveFast(); else midway_ = false;
    s.io(vf, vi, acc, q, p, i, r, status, mac, clip, pc_, hitLimit_, hold_, portions_, lastV_, lastM_, flagsStale_);
    s.io(qPending_, pPending_, qWait_, pWait_, flight_, ring_, cyc_, pendingFlags_, viBackupReg_, viBackupAge_, viBackupOld_, kickHeld_, kickAt_);
    if (s.loading()) { codeChanged(); fFlagsValid_ = false; }
}

void IPU::snapshot(Snap& s) {
    s.io(held_, bp_, cur_, out_, cmd_, data_, top_, ctrl_, busy_, irq_, iq_, niq_, vqclut_, thresh_, dcPred_, cbp_, dec_);
}

void IopCpu::snapshot(Snap& s) {
    s.io(gpr, hi, lo, pc, nextPc, cop0, instructions, scratch_, irq_, stopRequested_);
    s.io(loadReg_, loadValue_, pendReg_, pendValue_, wroteReg_, branchTaken_, inDelaySlot_, prevWasBranch_, nextPcAtFault_);
}

void Spu2::snapshot(Snap& s) {
    s.io(cores_, adma_, admaPos_, statx_, samples_, admaSamples);
    s.memory(regs_); s.memory(ram_);
    if (s.loading()) {
        output.clear();                                          // sound of the moment left behind
        for (int c = 0; c < 2; ++c) admaPos_[c] = std::min(admaPos_[c], adma_[c].size());
    }
}

void Sio2::snapshot(Snap& s) {
    s.io(send3, ctrl1, ctrl2, control, recv1, recv2, recv3, unk78, unk7c, stat, pads_, in_, out_, outPos_);
}

// ---- memory cards

uint64_t MemoryCards::fingerprint(int slot) const {
    namespace fs = std::filesystem;
    if (root.empty() || cardFolder[slot].empty()) return 0;
    uint64_t sum = 1;                                            // (the order in which files are listed doesn't matter)
    std::error_code ec;
    const fs::path at = fs::path(root) / cardFolder[slot];
    for (fs::recursive_directory_iterator it(at, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        uint64_t h = std::hash<std::string>{}(it->path().lexically_relative(at).generic_string());
        if (it->is_regular_file(e2)) {
            h = h * 31 + static_cast<uint64_t>(it->file_size(e2));
            h = h * 31 + static_cast<uint64_t>(it->last_write_time(e2).time_since_epoch().count());
        }
        sum += (h ^ (h >> 31)) * 0x9E3779B97F4A7C15ull;
    }
    return sum;
}

void MemoryCards::snapshot(Snap& s) {
    s.io(handles_, nextFd_, dirAt_, infoSeen_, curDir_);
    for (int slot = 0; slot < 2; ++slot) {
        const uint64_t now = fingerprint(slot);
        uint64_t then = now;
        s.io(then);
        changedSince[slot] = then != now;
        if (s.loading() && then != now) infoSeen_[slot] = false;   // the game reads the card anew, as if it had just been put in
    }
}

// ---- the IOP

bool IopKernel::quiet() const {
    if (!pendingModuleDone_.empty()) return false;
    for (const auto& [key, calls] : nested_) for (const NestedCall& c : calls) if (c.after && c.note.empty()) return false;
    for (const auto& [queue, requests] : rpcQueues_) for (const RpcRequest& r : requests) if (r.reply && r.note.empty()) return false;
    for (const auto& [thread, sv] : serving_) if (sv.req.reply && sv.req.note.empty()) return false;
    return true;
}

void IopKernel::snapshot(Snap& s) {
    s.io(cycles_, pollThread_, pollStreak_, pollLast_, pollSkipTo_, blocks_);
    s.io(threads_, current_, nextId_, readySeq_, needResched_);
    s.io(semas_, events_, boxes_, pools_, alarms_, vblankHandlers_, nextVblank_);
    s.section("iop threads");
    s.io(cdCallback_, cdCallbackGp_, stLsn_, stSize_, cdBusyUntil_, cdReason_, cdError_, cdStreamFlag_, cdReadBytes_, cdStreamCb_, cdStreamCbGp_, cdEvents_, cdBlock_, drive.head, strtokNext_);
    s.io(handlers_, irqEnabled_, pendingIrqs_, intrEnabled_, inInterrupt_, intrStack_, deferredCalls_, intrAfter_);
    s.io(timers_, counters_, libs_, modules_, nextModuleId_, forcedModuleId_, loadedModules_);
    s.section("iop modules");
    s.io(servers_, rpcQueues_, queueThread_, serving_, loopQueues_, cmdPacketBuf_, eeCalls_, nextRpcId_, cmdHandlers_, sregs_);
    s.io(files_, devices_, deviceFiles_, nested_, stubBase_, intrStackTop_, missingLibs_, ctypeTable_);
    s.section("iop calls");
    s.io(spuCycles_, dmaRegs_, dpcr_, dicr_, dpcr2_, dicr2_, dmaDoneAt_, dmaEndMadr_, admaPlayStart_, admaBytes_);
    s.io(sio2Auto_, sio2Slots_, sio2SlotsGp_, sio2Dma_, hostLibsdUsed_, sd_);
    cpu.snapshot(s); spu.snapshot(s); sio2.snapshot(s);
    s.section("iop hardware");
    if (s.saving() || !s.ok()) return;
    // The functions that belong to calls under way.
    pendingModuleDone_.clear();
    auto again = [&](RpcRequest& r) {
        if (r.note.empty()) r.reply = nullptr;
        else if (r.note[0] == kLocalCall && r.note.size() >= 5) r.reply = localReply(r.note);
        else if (r.note[0] == kEeCall && r.note.size() >= 11 && remakeReply) r.reply = remakeReply(r.note);
        else s.fail();
    };
    for (auto& [queue, requests] : rpcQueues_) for (RpcRequest& r : requests) again(r);
    for (auto& [thread, sv] : serving_) again(sv.req);
    for (auto& [key, calls] : nested_) for (NestedCall& c : calls) c.after = c.note.empty() ? nullptr : makeAfter(c.note);
    if (hostLibsdUsed_) sdHooks();
}

// ---- drawing

void GS::snapshot(Snap& s) {
    flush();                                                     // everything drawn, and nothing left with the GPU
    std::string state;
    if (s.saving()) saveState(state);
    s.io(state);
    if (s.loading()) {
        const char* p = state.data();
        if (!s.ok() || !loadState(p, p + state.size())) { s.fail(); return; }
        trxDeferred_ = trxWaitFirst_ = false;
        dispPending_ = false; dispReady_.store(false);           // a picture read out before
        dispKey_ = 0;                                            // the next one is shown whatever it is
    }
    s.io(cbp_, sigLblId_, signal_, finish_, rd_, rdFlushed_);
    s.io(sameShown_, shownFbp_, mainFbp_, copying_, skipFrame_, lastSkipped_, vblanksSinceCopy_, fromMain_, primAttempts, drewSinceRead);
    if (s.loading()) skipDraw = false;
}

// ---- the machine

void System::snapshotFields(Snap& s) {
    // Memory first: the parts after it look at it when they are loaded.
    for (std::vector<uint8_t>* m : {&bus_.ram, &bus_.scratch, &bus_.iopRam, &bus_.vu0Code, &bus_.vu0Data, &bus_.vu1Code, &bus_.vu1Data}) s.memory(*m);
    s.section("memory");
    cpu_.snapshot(s);
    bool vu0 = vu0Micro_ != nullptr, vu1 = vu1_ != nullptr;
    s.io(vu0, vu1);
    if (s.loading()) {                                           // (made when they are first used)
        if (vu0 && !vu0Micro_) setupVu0(); else if (!vu0) vu0Micro_.reset();
        if (vu1 && !vu1_) setupVu1(); else if (!vu1) vu1_.reset();
    }
    if (vu0) vu0Micro_->snapshot(s);
    if (vu1) vu1_->snapshot(s);
    s.io(vu0At_, vu0Together_, vu0Seen_);
    s.section("processors");

    gs_.snapshot(s);
    if (!s.ok()) return;
    s.io(gsImr_, gsCsr_, gsCrt_, gsPriv_, skipFbp_, skipSince_, skipFrontStale_, fb_, fbW_, fbH_);
    ipu_.snapshot(s);
    s.io(ipuChainEnded_, ipuInBuf_, ipuOutBuf_);
    s.section("pictures");

    s.io(dma_, dmaCtrl_, dmaPcr_, dmaSqwc_, dmaRbsr_, dmaRbor_, dmaStadr_, dmaEnable_, toSprOn_, toSprLast_, toSprSince_);
    s.io(dmaHeld_, dmaOff_, dmaLater_, dmaPauseSeen_, dmaLaterAt_, dmaWaits_, mfifoMoved_, dmacStat_, fifoBuf_);
    s.io(vif_, vifMark_, vifStat_, vifFront_, vifRegs_);
    s.io(p3Held_, p3At_, p3Left_, p3Eop_, p3MaskShown_, p3Masked_, p3ModeMasked_, p3Opened_, p3Age_, gsReadBuf_, gifMode_);
    s.section("dma");

    s.io(sifMscom_, sifSmcom_, sifMsflg_, sifSmflg_, sifKernelRegs_, sifDmaId_, eeCmdBuffer_, iopReplies_);
    s.io(iopRebootDoneAt_, iopActive_, iopCycleDebt_, bindRetries_, iopServices_, lastRpcPayload_, lastRpcPayloadDest_, iopHeapNext_, nextModuleId_);
    s.io(cdLastError_, cdJobs_, drive_.head, cdReads_, streamLsn_, streamSize_, eeFiles_, eeDirs_, loadedModules_);
    s.io(rpcNotes_, rpcNotesDropped_, pads_, realPadman_, padStatBuf_, padFrame_);
    iopk_->snapshot(s);
    memcards.snapshot(s);
    s.section("iop");

    s.io(threads_, currentThread_, idle_, needResched_, threadSeq_, waitingOnSema_, semas_, intcHandlers_, dmacHandlers_, nextHandlerId_, rotateCurrent_);
    s.io(intcMask_, intcStat_, dmacMask_, heapEnd_, vsyncFlagPtr_, vsyncCsrPtr_, ioReads_, ioReadPos_, statPoll_, userCalls_);
    s.io(timers_, alarms_, alarmIrqs_, alarmRoutine_, exec_, execLow_, execHigh_, bootArgs_, stackBase_);
    s.io(cyclesInFrame_, vblanks_, vblankStartFired_, hostPresented_, lineBuf_);
    s.section("kernel");
    s.io(alongside);
    if (s.loading() && s.atEnd()) { for (RawCard& c : iopk_->sio2.cards) c.swapped(); return; }      // (version 1 ended here)
    s.io(gs_.mipTables(), gs_.packedQ());
    for (int i = 0; i < 2; ++i) {
        iopk_->sio2.cards[i].snapshot(s);
        if (s.loading() && memcards.changedSince[i]) iopk_->sio2.cards[i].swapped();
    }
    const std::string mine = discLabel();
    std::string label = mine;
    if (!s.loading() || !s.atEnd()) s.io(label);                 // (version 2 ended here)
    if (s.loading()) wantsDisc_ = label == mine ? "" : label;
}

bool System::saveSnapshot(std::vector<uint8_t>& out) {
    out.clear();
    if (!snapshotReady()) return false;
    vuSync();
    out.reserve(46u << 20);
    Snap s(out);
    snapshotFields(s);
    return s.ok();
}

bool System::loadSnapshot(const std::vector<uint8_t>& in, std::string* error) {
    if (!loaded_) { if (error) *error = "no game is running"; return false; }
    vuSync();
    gs_.finishDrawing();
    if (tray_.state != DiscTray::Ready) {                        // a disc was just being changed: it is in at once
        if (nextDisc_) { iso_ = std::move(nextIso_); disc_ = std::move(nextDisc_); discIn(); }
        tray_ = DiscTray{};
    }
    Snap s(in.data(), in.size());
    snapshotFields(s);
    // What was translated from the memory before.
    cpu_.flushBlocks();
    poll_ = {};
    std::memset(bus_.codePage, 0, sizeof bus_.codePage);
    std::fill(bus_.codeWords.begin(), bus_.codeWords.end(), 0ull);
    ipu_.pullInput = [this](uint8_t* q) { return ipuPull(q); };
    if (vu0Micro_) { cpu_.vu0LiveVf = vu0Micro_->vf; cpu_.vu0LiveVi = vu0Micro_->vi; }
    else cpu_.vu0Live = false;
    if (threads_.size() < 2 || currentThread_ >= threads_.size()) s.fail();
    if (iopk_) { iopk_->drive.likeConsole = drive_.likeConsole; iopk_->setFieldCycles(static_cast<uint32_t>(cyclesPerFrame() / 8)); }
    stopMotors();
    vqIntc_.store(0); vqCsr_.store(0);
    {   // pictures on their way were of the moment left behind
        std::lock_guard<std::mutex> lk(fbMutex_);
        fbNext_.clear(); fbNextReady_.store(0); fbBacklog_ = 0;
    }
    stuckPictures_ = 0; stuckFor_ = stuckReports_ = stuckTold_ = 0;
    if (!s.ok() || !s.atEnd()) {
        halted_ = true;
        if (error) *error = std::string("the save state doesn't fit this version of the app") + (s.failedAt ? std::string(" (") + s.failedAt + ")" : "");
        cpu_.errorMessage = "a save state couldn't be loaded";
        return false;
    }
    halted_ = false;
    ++frames_;                                                   // the picture it was made at is there to be shown
    emit("[state] loaded: vblank " + std::to_string(vblanks_) + "\n");
    return true;
}

StateInfo System::stateInfo() const {
    StateInfo i;
    i.version = kSnapshotVersion; i.programCrc = programCrc_; i.game = bootInfo_.gameId; i.vblanks = vblanks_;
    return i;
}

bool System::fitsGame(const StateInfo& i, std::string* why) const {
    auto no = [&](const char* w) { if (why) *why = w; return false; };
    if (i.version < 1 || i.version > kSnapshotVersion) return no("this save state was made by another version of the app");
    if (i.game != bootInfo_.gameId || i.programCrc != programCrc_) return no("this save state belongs to another game, or to another version of this one");
    return true;
}

// ---- files: a header, then the state in pieces of 1 MB, each packed on its own (LZ4 blocks)

namespace {

constexpr char kFileMagic[8] = {'I', 'S', '2', 'S', 'T', 'A', 'T', 'E'};
constexpr size_t kPiece = 1u << 20;
constexpr uint64_t kMostState = 512u << 20;

uint32_t le32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

uint32_t checksum(const uint8_t* p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    auto in = [&](uint64_t v) { h = (h ^ v) * 0xD6E8FEB86659FD93ull; h ^= h >> 32; };
    for (; n >= 8; p += 8, n -= 8) { uint64_t v; std::memcpy(&v, p, 8); in(v); }
    uint64_t v = 0;
    std::memcpy(&v, p, n); in(v);
    return static_cast<uint32_t>(h ^ (h >> 29));
}

// LZ4's block format, greedily: fast, and lz4Block() in packed.cpp reads it. 0: it doesn't get smaller.
size_t packPiece(const uint8_t* in, size_t n, uint8_t* out, size_t room, std::vector<uint32_t>& table) {
    std::fill(table.begin(), table.end(), 0u);
    size_t i = 0, from = 0, o = 0;
    auto length = [&](size_t v) { for (; v >= 255; v -= 255) out[o++] = 255; out[o++] = static_cast<uint8_t>(v); };
    auto put = [&](size_t literals, size_t back, size_t match) {        // match 0: the end
        if (o + 1 + literals + literals / 255 + match / 255 + 8 > room) return false;
        const size_t m = match ? match - 4 : 0;
        out[o++] = static_cast<uint8_t>((std::min<size_t>(literals, 15) << 4) | std::min<size_t>(m, 15));
        if (literals >= 15) length(literals - 15);
        std::memcpy(out + o, in + from, literals); o += literals;
        if (!match) return true;
        out[o++] = static_cast<uint8_t>(back); out[o++] = static_cast<uint8_t>(back >> 8);
        if (m >= 15) length(m - 15);
        return true;
    };
    const size_t last = n > 12 ? n - 12 : 0;                            // (the format wants the end uncompressed)
    size_t misses = 0;
    while (i < last) {
        const uint32_t v = le32(in + i);
        uint32_t& slot = table[(v * 2654435761u) >> 16];
        const size_t c = slot;                                           // position + 1; 0: none
        slot = static_cast<uint32_t>(i + 1);
        if (!c || i + 1 - c > 65535 || le32(in + c - 1) != v) { i += 1 + (misses++ >> 6); continue; }
        misses = 0;
        const size_t at = c - 1;
        size_t len = 4;
        const size_t most = n - 5 - i;
        while (len + 8 <= most) {
            uint64_t a, b; std::memcpy(&a, in + i + len, 8); std::memcpy(&b, in + at + len, 8);
            if (a != b) { len += static_cast<size_t>(__builtin_ctzll(a ^ b)) >> 3; break; }
            len += 8;
        }
        if (len + 8 > most) while (len < most && in[i + len] == in[at + len]) ++len;
        if (!put(i - from, i - at, len)) return 0;
        i += len; from = i;
    }
    if (!put(n - from, 0, 0)) return 0;
    return o;
}

struct Closer { void operator()(std::FILE* f) const { std::fclose(f); } };
using File = std::unique_ptr<std::FILE, Closer>;

struct Header {
    char magic[8]; uint32_t version, programCrc; char game[32]; uint64_t vblanks, size; uint32_t pieces, reserved;
};
static_assert(sizeof(Header) == 72, "the file's header");

bool readHeader(std::FILE* f, StateInfo* info, uint32_t* pieces) {
    Header h;
    if (std::fread(&h, sizeof h, 1, f) != 1 || std::memcmp(h.magic, kFileMagic, 8) != 0) return false;
    if (h.size > kMostState || h.pieces != (h.size + kPiece - 1) / kPiece) return false;
    h.game[31] = 0;
    info->version = h.version; info->programCrc = h.programCrc; info->game = h.game; info->vblanks = h.vblanks; info->size = h.size;
    if (pieces) *pieces = h.pieces;
    return true;
}

} // namespace

bool writeStateFile(const std::string& path, const StateInfo& info, const std::vector<uint8_t>& state, std::string* error) {
    const std::string part = path + ".part";
    auto bad = [&](const char* why) { if (error) *error = why; std::remove(part.c_str()); return false; };
    File f(std::fopen(part.c_str(), "wb"));
    if (!f) return bad("the save state's file couldn't be made");
    Header h{};
    std::memcpy(h.magic, kFileMagic, 8);
    h.version = info.version; h.programCrc = info.programCrc; h.vblanks = info.vblanks; h.size = state.size();
    std::strncpy(h.game, info.game.c_str(), sizeof h.game - 1);
    h.pieces = static_cast<uint32_t>((state.size() + kPiece - 1) / kPiece);
    bool ok = std::fwrite(&h, sizeof h, 1, f.get()) == 1;
    std::vector<uint8_t> packed(kPiece);
    std::vector<uint32_t> table(65536);
    for (size_t at = 0; ok && at < state.size(); at += kPiece) {
        const size_t n = std::min(kPiece, state.size() - at);
        const size_t got = packPiece(&state[at], n, packed.data(), n - 1, table);
        const uint32_t head[2] = {static_cast<uint32_t>(got ? got : n), checksum(&state[at], n)};       // as long as the piece: stored as it is
        ok = std::fwrite(head, sizeof head, 1, f.get()) == 1 && std::fwrite(got ? packed.data() : &state[at], head[0], 1, f.get()) == 1;
    }
    ok = std::fclose(f.release()) == 0 && ok;
    if (!ok) return bad("the save state couldn't be written. Is the storage full?");
    if (std::rename(part.c_str(), path.c_str()) != 0) {
        std::error_code ec;                                      // (where rename doesn't replace)
        std::filesystem::remove(path, ec);
        if (std::rename(part.c_str(), path.c_str()) != 0) return bad("the save state couldn't be put in its place");
    }
    return true;
}

bool readStateInfo(const std::string& path, StateInfo* info) {
    File f(std::fopen(path.c_str(), "rb"));
    return f && readHeader(f.get(), info, nullptr);
}

bool readStateFile(const std::string& path, StateInfo* info, std::vector<uint8_t>* state, std::string* error) {
    auto bad = [&](const char* why) { if (error) *error = why; state->clear(); return false; };
    File f(std::fopen(path.c_str(), "rb"));
    if (!f) return bad("the save state's file is gone");
    uint32_t pieces = 0;
    if (!readHeader(f.get(), info, &pieces)) return bad("this isn't a save state, or it is damaged");
    state->resize(static_cast<size_t>(info->size));
    std::vector<uint8_t> packed(kPiece);
    for (uint32_t k = 0; k < pieces; ++k) {
        uint8_t* to = state->data() + k * kPiece;
        const size_t n = std::min<size_t>(kPiece, state->size() - k * kPiece);
        uint32_t head[2];
        if (std::fread(head, sizeof head, 1, f.get()) != 1 || !head[0] || head[0] > n) return bad("the save state is damaged");
        uint8_t* in = head[0] == n ? to : packed.data();
        if (std::fread(in, head[0], 1, f.get()) != 1) return bad("the save state is damaged");
        if (head[0] != n && !lz4Block(packed.data(), head[0], to, n)) return bad("the save state is damaged");
        if (checksum(to, n) != head[1]) return bad("the save state is damaged");
    }
    return true;
}

} // namespace ps2
