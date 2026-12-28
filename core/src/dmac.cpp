// EE DMA controller (channels 0-9), VIF0/VIF1 command processing and the GIF.
//
// Transfers run to completion as soon as a channel is started; the channel's
// interrupt status is raised right away and delivered at the next instruction
// boundary the system checks for interrupts.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include "ps2core/system.h"
#include <chrono>

namespace ps2 {

namespace {
const uint32_t kChannelBase[10] = {0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
                                   0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400};
const char* kChannelName[10] = {"VIF0", "VIF1", "GIF", "fromIPU", "toIPU", "SIF0", "SIF1", "SIF2", "fromSPR", "toSPR"};
}

int System::dmaChannelFor(uint32_t addr) {
    for (int i = 0; i < 10; ++i)
        if (addr >= kChannelBase[i] && addr < kChannelBase[i] + 0x90) return i;
    return -1;
}

uint8_t* System::dmaPointer(uint32_t addr, uint32_t bytes) {
    if (addr & 0x80000000u) return bus_.hostPointer(0x70000000u | (addr & 0x3FF0), bytes);   // scratchpad
    return bus_.hostPointer(addr & 0x01FFFFF0u, bytes);
}

bool System::dmaRead(int ch, uint32_t reg, uint64_t& v) {
    if (ch >= 8) toSprCheck();
    const DmaChannel& c = dma_[ch];
    if (ch == 4 && ipuDumpLog_ && reg <= 0x30 && vblanks_ >= ipuDumpFrom_)
        std::fprintf(ipuDumpLog_, "game reads D4 %s (chcr %08x madr %08x qwc %u tadr %08x) fed=%llu held=%zu pc=%08x vblank=%llu\n",
                     reg == 0 ? "CHCR" : reg == 0x10 ? "MADR" : reg == 0x20 ? "QWC" : "TADR", c.chcr, c.madr, c.qwc, c.tadr,
                     (unsigned long long)ipuFed_, ipu_.heldQwords(), cpu_.currentPc(), (unsigned long long)vblanks_);
    switch (reg) {
    case 0x00: v = c.chcr; return true;
    case 0x10: v = c.madr; return true;
    case 0x20: v = c.qwc; return true;
    case 0x30: v = c.tadr; return true;
    case 0x40: v = c.asr[0]; return true;
    case 0x50: v = c.asr[1]; return true;
    case 0x80: v = c.sadr; return true;
    default: v = 0; return true;
    }
}

bool System::dmaWrite(int ch, uint32_t reg, uint32_t v) {
    DmaChannel& c = dma_[ch];
    if (ch == 4 && ipuDumpLog_ && reg <= 0x30)
        std::fprintf(ipuDumpLog_, "game writes D4 %s=%08x (chcr %08x madr %08x qwc %u tadr %08x) fed=%llu vblank=%llu\n",
                     reg == 0 ? "CHCR" : reg == 0x10 ? "MADR" : reg == 0x20 ? "QWC" : "TADR", v, c.chcr, c.madr, c.qwc, c.tadr,
                     (unsigned long long)ipuFed_, (unsigned long long)vblanks_);
    switch (reg) {
    case 0x00: {
        // While a channel runs, only STR can be written ("fields other than STR can only be
        // written to when the DMA is stopped"): writing 0 stops it and keeps the mode, tag
        // and the rest. Games pause a chain this way, read CHCR back and later restart with
        // it; turning a paused chain into normal mode made Midnight Club 3's movie player
        // lose the chain's next tag (skipped video data: blocky pictures, then a freeze).
        if (c.chcr & 0x100) {
            if (!(v & 0x100)) { c.chcr &= ~0x100u; if (ch == 9) toSprOn_ = false; dmaLater_ &= ~(1u << ch); dmaHeld_ &= ~(1u << ch); }
            return true;
        }
        const bool start = (v & 0x100) != 0;
        c.chcr = v;
        if (start && dmaSuspended()) dmaHeld_ |= 1u << ch;          // all of them go together when it is let on again
        else if (start) dmaStart(ch);
        return true; }
    case 0x10: c.madr = ch >= 8 ? v & 0x7FFFFFFFu : v; return true;    // (the scratchpad channels only go to RAM)
    case 0x20: c.qwc = v & 0xFFFF; return true;
    case 0x30: c.tadr = v; return true;
    case 0x40: c.asr[0] = v; return true;
    case 0x50: c.asr[1] = v; return true;
    case 0x80: c.sadr = v & 0x3FF0; return true;
    default: return true;
    }
}

void System::dmaDeliver(int ch, const uint8_t* data, uint32_t qwords) {
    if (!qwords) return;
    dmaStats_.qwords[ch] += qwords;
    switch (ch) {
    case 0:
    case 1:
        vifFeed(ch, reinterpret_cast<const uint32_t*>(data), qwords * 4);
        break;
    case 2:
        path3Data(reinterpret_cast<const uint64_t*>(data), qwords);
        break;
    case 9: {                                                      // RAM -> scratchpad
        for (uint32_t i = 0; i < qwords; ++i) {
            std::memcpy(bus_.scratch.data() + (dma_[9].sadr & 0x3FF0), data + i * 16, 16);
            dma_[9].sadr = (dma_[9].sadr + 16) & 0x3FF0;
        }
        break; }
    default: break;                                                // IPU: data accepted and dropped
    }
}

void System::gifPath(const uint64_t* q, size_t count, int path) {
    if (path == 3 && gfxRec_) gfxEvent(2, q, static_cast<uint32_t>(count), static_cast<uint32_t>(count * 16));
    if (vuThreadOn_ && !onGsThread()) { gqPush(path, q, count); return; }   // parsed on the GS thread
    const auto t0 = std::chrono::steady_clock::now();
    gs_.gifData(q, count, path);
    addTime(hostGs_, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    uint32_t csr = 0;
    if (gs_.takeSignal()) csr |= 1;
    if (gs_.takeFinish()) csr |= 2;
    if (csr) {
        if (onWorkerThread()) { vqCsr_.fetch_or(csr); return; }   // the EE thread applies it
        if (csr & 1) { gsCsr_ |= 1; if (!(gsImr_ & (1u << 8))) intcStat_ |= 1; }
        if (csr & 2) { gsCsr_ |= 2; if (!(gsImr_ & (1u << 9))) intcStat_ |= 1; }
    }
}

// Stall control: the channel that carries the data on (D_CTRL.STD) must not pass the address up to
// which the one that brings it (STS) has got (D_STADR). True: it has to wait there, still started.
bool System::dmaStalls(int ch, bool marked) {
    static constexpr int drain[4] = {-1, 1, 2, 6};
    DmaChannel& c = dma_[ch];
    if (!marked || !c.qwc || drain[(dmaCtrl_ >> 6) & 3] != ch) return false;
    const uint32_t ready = dmaStadr_ > c.madr ? (dmaStadr_ - c.madr) / 16 : 0;
    if (ready >= c.qwc) return false;
    if (ready) {
        if (const uint8_t* p = dmaPointer(c.madr, ready * 16)) dmaDeliver(ch, p, ready);
        c.madr += ready * 16; c.qwc -= ready;
    }
    if (!dmaWaits_) { dmaWaits_ = true; dmacStat_ |= 1u << 13; }     // SIS
    ++dmaStats_.stalls;
    return true;
}

// The stall address has moved on.
void System::dmaStallMoved() {
    if (!dmaWaits_) return;
    dmaWaits_ = false;
    static constexpr int drain[4] = {-1, 1, 2, 6};
    const int ch = drain[(dmaCtrl_ >> 6) & 3];
    for (int k = 1; k <= 2; ++k)                                      // (also when the game has turned stall control off meanwhile)
        if ((ch == k || ch < 0) && (dma_[k].chcr & 0x100) && dma_[k].qwc) dmaStart(k);
}

// toSPR, up to `room` quadwords of it. The scratchpad holds 1024. Games move bigger pieces of memory by
// starting toSPR and, right behind it, fromSPR: the two run at the same time, and fromSPR takes out what
// toSPR brings before it comes round to that place again. (Vice City moves whole blocks of its heap like
// that, the way out in tags that come along; with all of it copied in first, fromSPR found pixels where the
// tags had been and wrote them over the kernel.) So toSPR stops when the scratchpad is full and goes on as
// fromSPR reads. If nothing reads, it runs over what it brought, a little later: see toSprCheck.
void System::toSprRun(uint32_t room) {
    DmaChannel& c = dma_[9];
    const bool tte = ((c.chcr >> 6) & 1) && ((c.chcr >> 2) & 3) == 1, tie = (c.chcr >> 7) & 1;
    for (int guard = 0; guard < 1 << 20; ++guard) {
        if (c.qwc) {
            const uint32_t n = std::min(room, c.qwc);
            if (!n) return;
            if (const uint8_t* p = dmaPointer(c.madr, n * 16)) dmaDeliver(9, p, n);
            c.madr += n * 16; c.qwc -= n; room -= n;
            if (c.qwc) return;
        }
        if (toSprLast_) break;
        if (tte && !room) return;
        const uint8_t* tp = dmaPointer(c.tadr, 16);
        if (!tp) break;
        uint64_t tag; std::memcpy(&tag, tp, 8);
        const uint32_t qwc = tag & 0xFFFF, id = (tag >> 28) & 7, asp = (c.chcr >> 4) & 3;
        const uint32_t addr = static_cast<uint32_t>(tag >> 32) & 0xFFFFFFF0u, after = c.tadr + 16;
        c.chcr = (c.chcr & 0xFFFF) | (static_cast<uint32_t>(tag) & 0xFFFF0000u);
        if (tte) { dmaDeliver(9, tp, 1); --room; }                 // the tag too, also one without data (Vice City's end mark)
        c.madr = id == 0 || id == 3 || id == 4 ? addr : after;
        c.qwc = qwc;
        toSprLast_ = ((tag >> 31) & 1) && tie;
        switch (id) {
        case 0: c.tadr = after; toSprLast_ = true; break;                               // refe
        case 1: c.tadr = after + qwc * 16; break;                                       // cnt
        case 2: c.tadr = addr; break;                                                   // next
        case 3: case 4: c.tadr = after; break;                                          // ref, refs
        case 5:                                                                         // call
            if (asp < 2) c.asr[asp] = after + qwc * 16;
            c.chcr = (c.chcr & ~0x30u) | (std::min<uint32_t>(asp + 1, 2) << 4);
            c.tadr = addr;
            break;
        case 6:                                                                         // ret
            if (asp > 0) { c.tadr = c.asr[asp - 1]; c.chcr = (c.chcr & ~0x30u) | ((asp - 1) << 4); }
            else toSprLast_ = true;
            break;
        default: toSprLast_ = true; break;                                              // end
        }
    }
    toSprOn_ = false;
    dmaFinish(9);
}

// A toSPR that is still waiting for fromSPR after the time it would have taken: it doesn't wait on the
// console either. Looked at when the game asks for the state of these channels, and between slices.
void System::toSprCheck() {
    if (toSprOn_ && now() - toSprSince_ > 20000) toSprRun(~0u);
}

// A chain that goes on and on: tags that lead back to themselves until the program changes one of them,
// or one that never ends. The console sends it bit by bit while the program runs. Here a whole chain is
// sent at once, so such a one goes on a little later (as long as the console would have needed for what it
// has sent so far); all of it at once took the memory for gigabytes of drawing.
void System::dmaPause(int ch, uint64_t cycles) {
    if (!(dmaPauseSeen_ & (1u << ch))) {
        dmaPauseSeen_ |= 1u << ch;
        char buf[160];
        std::snprintf(buf, sizeof buf, "[dma] %s: a chain that doesn't end by itself (tag at %08X, sent %llu qw): it goes on bit by bit\n",
                      kChannelName[ch], dma_[ch].tadr, (unsigned long long)dmaStats_.qwords[ch]);
        emit(buf);
    }
    dmaLater_ |= 1u << ch;
    dmaLaterAt_[ch] = now() + cycles;
}

// D_ENABLEW.CPND or D_CTRL.DMAE: nothing moves until the program lets it. Programs that need two channels
// to run side by side start both this way, in any order: toSPR has to bring something before fromSPR looks.
bool System::dmaSuspended() const { return ((dmaEnable_ >> 16) & 1) || dmaOff_; }

void System::dmaLetGo() {
    if (dmaSuspended()) return;
    static constexpr int order[10] = {9, 8, 0, 1, 2, 3, 4, 5, 6, 7};
    for (int ch : order)
        if ((dmaHeld_ >> ch) & 1) {
            dmaHeld_ &= ~(1u << ch);
            if (dma_[ch].chcr & 0x100) dmaStart(ch);
        }
}

void System::dmaResume() {
    for (int ch = 0; ch < 3; ++ch)
        if ((dmaLater_ >> ch) & 1 && now() >= dmaLaterAt_[ch]) {
            dmaLater_ &= ~(1u << ch);
            if (dma_[ch].chcr & 0x100) dmaStart(ch);
        }
}

void System::dmaStart(int ch) {
    dmaLater_ &= ~(1u << ch);
    if (ch >= 8) spMoves_[spMovePos_++ & 15] = {cpu_.currentPc(), static_cast<uint32_t>(cpu_.gpr[31].lo), static_cast<uint32_t>(ch), dma_[ch].chcr, dma_[ch].madr,
                                                dma_[ch].qwc, dma_[ch].tadr, dma_[ch].sadr, dmaEnable_, static_cast<uint32_t>(vblanks_)};
    const auto tStart = std::chrono::steady_clock::now();
    struct Timer { double& acc; std::chrono::steady_clock::time_point t; ~Timer() { acc += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count(); } } timer{dbgDma_, tStart};
    DmaChannel& c = dma_[ch];
    ++dmaStats_.starts[ch];
    if (dmaStats_.logged < 12) {
        ++dmaStats_.logged;
        char buf[160];
        std::snprintf(buf, sizeof buf, "[dma] %s start: chcr=%08X madr=%08X qwc=%u tadr=%08X\n",
                      kChannelName[ch], c.chcr, c.madr, c.qwc, c.tadr);
        emit(buf);
    }
    if (ch == 0 && dmaStats_.vif0Logged < 6) {                     // VIF0 feeds VU0: show the first few in full
        ++dmaStats_.vif0Logged;
        char buf[200];
        uint32_t w[4] = {};
        if (const uint8_t* tp = dmaPointer(c.tadr, 16)) std::memcpy(w, tp, 16);
        std::snprintf(buf, sizeof buf, "[dma] VIF0 #%llu: chcr=%08X madr=%08X qwc=%u tadr=%08X tag=%08X %08X %08X %08X\n",
                      (unsigned long long)dmaStats_.starts[0], c.chcr, c.madr, c.qwc, c.tadr, w[0], w[1], w[2], w[3]);
        emit(buf);
    }
    if (ch >= 5 && ch <= 7) { c.chcr &= ~0x100u; return; }          // SIF: handled through the kernel HLE
    if (ch == 3 || ch == 4) { ipuDmaStart(ch); return; }           // IPU: runs alongside the decoder

    const uint32_t mode = (c.chcr >> 2) & 3;
    const bool toDevice = (c.chcr & 1) || ch == 9 || ch == 0;    // VIF0 only goes to the VIF (its DIR bit is ignored)

    if (ch == 8) {                                                 // scratchpad -> RAM
        const bool ring = mfifoChannel() >= 0;
        auto copyOut = [&](uint32_t n) {
            dmaStats_.qwords[8] += n;
            dmaWatch("fromSPR", c.madr, n * 16, c.sadr);
            // Interleave mode: D_SQWC says how much to write and how much to leave out after it.
            const uint32_t skip = mode == 2 ? dmaSqwc_ & 0xFF : 0, block = (dmaSqwc_ >> 16) & 0xFF;
            uint32_t inBlock = 0;
            if (skip) ++dmaStats_.interleaved;
            while (n--) {
                if (skip && inBlock++ == block) { c.madr += skip * 16; inBlock = 1; }
                if (ring) c.madr = ringAddr(c.madr);
                if (uint8_t* dst = dmaPointer(c.madr, 16)) std::memcpy(dst, bus_.scratch.data() + (c.sadr & 0x3FF0), 16);
                c.madr += 16; c.sadr = (c.sadr + 16) & 0x3FF0;
                if (__builtin_expect(toSprOn_, 0)) toSprRun(((c.sadr - dma_[9].sadr) & 0x3FF0) / 16);
            }
            if (skip && inBlock == block) c.madr += skip * 16;    // the last one's gap counts too
        };
        // As with the other chains: data left over from an END tag (still in CHCR) is the end of it. RenderWare
        // starts plain copies by setting only STR; after a chain (Vice City's animations) the mode is still
        // "chain", and going on from there read tags where there were none.
        const bool over = c.qwc && (((c.chcr >> 28) & 7) == 7 || ((c.chcr >> 31) & 1 && ((c.chcr >> 7) & 1)));
        copyOut(c.qwc);
        c.qwc = 0;
        if (mode == 1 && !over) {
            // Destination chain: tags in the scratchpad say where the data after them goes.
            // CNTS (0) also moves the stall address, CNT (1) doesn't, END (7) stops.
            ++dmaStats_.fromSprChains;
            const bool tie = (c.chcr >> 7) & 1;
            for (int guard = 0; guard < 4096; ++guard) {
                uint64_t tag; std::memcpy(&tag, bus_.scratch.data() + (c.sadr & 0x3FF0), 8);
                c.sadr = (c.sadr + 16) & 0x3FF0;
                if (toSprOn_) toSprRun(((c.sadr - dma_[9].sadr) & 0x3FF0) / 16);
                const uint32_t qwc = tag & 0xFFFF, id = (tag >> 28) & 7;
                const bool irq = (tag >> 31) & 1;
                c.chcr = (c.chcr & 0xFFFF) | (static_cast<uint32_t>(tag) & 0xFFFF0000u);
                c.madr = static_cast<uint32_t>(tag >> 32) & 0x7FFFFFF0u;
                if (qwc && c.madr < 0x80000) {                      // the kernel's memory: that wasn't a tag
                    if (!spLost_) {
                        spLost_ = true;
                        char buf[200];
                        std::snprintf(buf, sizeof buf, "[dma] fromSPR: no tag at %04X (%016llX, piece %d): stopped there. State:\n", (c.sadr - 16) & 0x3FF0,
                                      static_cast<unsigned long long>(tag), guard);
                        emit(buf + threadReport());
                    }
                    break;
                }
                copyOut(qwc);
                if (id == 0 && ((dmaCtrl_ >> 4) & 3) == 2) dmaStadr_ = c.madr;
                if (id == 7 || (irq && tie)) break;
            }
        }
        if (ring) c.madr = ringAddr(c.madr);
        const bool feeds = ((dmaCtrl_ >> 4) & 3) == 2;
        if (feeds) dmaStadr_ = c.madr;                             // stall address follows the source
        dmaFinish(ch);
        if (feeds) dmaStallMoved();
        if (const int drain = mfifoChannel(); ring && drain >= 0) {
            if ((dma_[drain].chcr & 0x100) && !vifFull(drain)) mfifoDrain(drain);
        }
        return;
    }
    if (!toDevice && (ch == 0 || ch == 1)) {   // VIF read-back: VIF1 brings pictures back from the GS
        if (ch == 1) vif1ToMemory();
        c.qwc = 0; dmaFinish(ch); return;
    }

    if (ch == 9 && mode < 2) {
        const uint32_t lastId = (c.chcr >> 28) & 7;
        toSprLast_ = mode == 0 || (c.qwc && (lastId == 0 || lastId == 7 || ((c.chcr >> 31) & 1 && ((c.chcr >> 7) & 1))));
        toSprOn_ = true; toSprSince_ = now();
        toSprRun(1024);
        return;
    }
    if (mode == 2 && ch == 9 && (dmaSqwc_ & 0xFF) && ((dmaSqwc_ >> 16) & 0xFF)) {   // interleave: leaves parts out
        const uint32_t skip = dmaSqwc_ & 0xFF, block = (dmaSqwc_ >> 16) & 0xFF;
        ++dmaStats_.interleaved;
        while (c.qwc) {
            const uint32_t n = std::min(c.qwc, block);
            if (const uint8_t* p = dmaPointer(c.madr, n * 16)) dmaDeliver(ch, p, n);
            c.madr += n * 16; c.qwc -= n;
            if (n == block) c.madr += skip * 16;
        }
        dmaFinish(ch);
        return;
    }
    if (mode == 0 || mode == 2) {                                  // normal
        if (dmaStalls(ch, true)) return;
        if (const uint8_t* p = dmaPointer(c.madr, c.qwc * 16)) dmaDeliver(ch, p, c.qwc);
        c.madr += c.qwc * 16;
        c.qwc = 0;
        if (vifFull(ch)) { vifFront_[ch].paused = 2; return; }
        dmaFinish(ch);
        return;
    }

    if (mfifoChannel() == ch) { mfifoMoved_ = false; mfifoDrain(ch); return; }   // drains the MFIFO ring

    // Source chain: follow DMA tags.
    const bool tte = (c.chcr >> 6) & 1, tie = (c.chcr >> 7) & 1;
    // A chain started with QWC != 0 first sends the remaining data at MADR; if that data
    // belonged to a refe/end tag (still in CHCR), the chain ends there.
    if (c.qwc) {
        if (dmaStalls(ch, ((c.chcr >> 28) & 7) == 4)) return;
        if (const uint8_t* p = dmaPointer(c.madr, c.qwc * 16)) dmaDeliver(ch, p, c.qwc);
        c.madr += c.qwc * 16;
        c.qwc = 0;
        const uint32_t lastId = (c.chcr >> 28) & 7;
        const bool last = lastId == 0 || lastId == 7 || ((c.chcr >> 31) & 1 && tie);
        if (vifFull(ch)) { vifFront_[ch].paused = last ? 2 : 1; return; }
        if (last) { dmaFinish(ch); return; }
    }
    uint32_t sent = 0;
    for (uint32_t tags = 0;; ++tags) {
        if (sent > (2u << 20) || tags > (1u << 18)) { dmaPause(ch, 2ull * sent + 4ull * tags); return; }
        const uint32_t here = c.tadr;
        const uint8_t* tp = dmaPointer(c.tadr, 16);
        if (!tp) break;
        uint64_t tag; std::memcpy(&tag, tp, 8);
        const uint32_t qwc = tag & 0xFFFF, id = (tag >> 28) & 7;
        const bool irq = (tag >> 31) & 1;
        const uint32_t addr = static_cast<uint32_t>(tag >> 32) & 0xFFFFFFF0u;
        c.chcr = (c.chcr & 0xFFFF) | (static_cast<uint32_t>(tag) & 0xFFFF0000u);
        sent += qwc;
        if (tte && ch < 2) vifFeed(ch, reinterpret_cast<const uint32_t*>(tp + 8), 2);
        bool end = false;
        uint32_t dataAt = c.tadr + 16, next = 0;
        switch (id) {
        case 0: dataAt = addr; next = c.tadr + 16; end = true; break;               // refe
        case 1: next = c.tadr + 16 + qwc * 16; break;                               // cnt
        case 2: next = addr; break;                                                 // next
        case 3: case 4: dataAt = addr; next = c.tadr + 16; break;                   // ref, refs
        case 5: {                                                                   // call
            const uint32_t asp = (c.chcr >> 4) & 3;
            if (asp < 2) c.asr[asp] = c.tadr + 16 + qwc * 16;
            c.chcr = (c.chcr & ~0x30u) | (std::min<uint32_t>(asp + 1, 2) << 4);
            next = addr;
            break; }
        case 6: {                                                                   // ret
            const uint32_t asp = (c.chcr >> 4) & 3;
            if (asp > 0) { next = c.asr[asp - 1]; c.chcr = (c.chcr & ~0x30u) | ((asp - 1) << 4); }
            else end = true;
            break; }
        default: end = true; break;                                                 // end
        }
        if (qwc) {
            if (id == 4) {                                                          // refs: may have to wait for its data
                c.madr = dataAt; c.qwc = qwc;
                if (dmaStalls(ch, true)) { c.tadr = next; return; }
                dataAt = c.madr;
            }
            const uint32_t left = id == 4 ? c.qwc : qwc;
            if (const uint8_t* p = dmaPointer(dataAt, left * 16)) dmaDeliver(ch, p, left);
            c.qwc = 0;
        }
        c.madr = addr && (id == 0 || id == 3 || id == 4) ? addr + qwc * 16 : dataAt + qwc * 16;
        if (!end || id == 0) c.tadr = next;
        const bool last = end || (irq && tie);
        if (vifFull(ch)) { vifFront_[ch].paused = last ? 2 : 1; return; }
        if (last) break;
        if (id == 2 && !qwc && c.tadr == here) { dmaPause(ch, 1024); return; }     // waits here until the program changes the tag
    }
    dmaFinish(ch);
}

// ---------------------------------------------------------------- IPU DMA

void System::ipuDmaStart(int ch) {
    if (ch == 4 && ipuDumpLog_ && ipuChainEnded_) std::fprintf(ipuDumpLog_, "toIPU restart after a chain end\n");
    if (ch == 4) {
        // A chain restarted part-way through a refe/end tag's data (QWC left, the tag in
        // CHCR) stops once that data is sent instead of reading TADR again. (Reading the
        // same refe again made Midnight Club 3's logo movie start over forever.)
        const DmaChannel& c = dma_[4];
        const uint32_t id = (c.chcr >> 28) & 7;
        const bool irqStop = ((c.chcr >> 31) & 1) && ((c.chcr >> 7) & 1);
        ipuChainEnded_ = ((c.chcr >> 2) & 3) == 1 && c.qwc && (id == 0 || id == 7 || irqStop);
    }
    if (ch == 4 && ipuDumpLog_)
        std::fprintf(ipuDumpLog_, "toIPU start madr=%08x qwc=%u chcr=%08x tadr=%08x fed=%llu held=%zu vblank=%llu\n", dma_[4].madr, dma_[4].qwc,
                     dma_[4].chcr, dma_[4].tadr, (unsigned long long)ipuFed_, ipu_.heldQwords(), (unsigned long long)vblanks_);
    if (rpcTracing()) {
        const DmaChannel& c = dma_[ch];
        char b[200];
        std::snprintf(b, sizeof b, "[rpc f%llu] %s start chcr %08X madr %08X qwc %u tadr %08X | ipu cmd %08X busy %d held %zu bp %u\n",
                      static_cast<unsigned long long>(vblanks_), ch == 4 ? "toIPU" : "fromIPU", c.chcr, c.madr, c.qwc, c.tadr,
                      ipu_.command(), ipu_.busy() ? 1 : 0, ipu_.heldQwords(), ipu_.bitPos());
        emit(b);
    }
    ipuSync();
}

// Next quadword for the IPU input FIFO from the toIPU channel (normal or source chain).
bool System::ipuPull(uint8_t* qw) {
    DmaChannel& c = dma_[4];
    if (!(c.chcr & 0x100)) return false;
    const bool chain = ((c.chcr >> 2) & 3) == 1;
    for (int guard = 0; guard < 4096; ++guard) {
        if (c.qwc) {
            const uint8_t* p = dmaPointer(c.madr, 16);
            if (p) std::memcpy(qw, p, 16); else std::memset(qw, 0, 16);
            if (!p && ipuDumpLog_) std::fprintf(ipuDumpLog_, "null-read madr=%08x fed=%llu\n", c.madr, (unsigned long long)ipuFed_);
            ipuDumpQword(qw);
            c.madr += 16; --c.qwc;
            ++dmaStats_.qwords[4];
            return true;
        }
        if (!chain || ipuChainEnded_) return false;
        const uint8_t* tp = dmaPointer(c.tadr, 16);
        if (!tp) { ipuChainEnded_ = true; return false; }
        uint64_t tag; std::memcpy(&tag, tp, 8);
        const uint32_t qwc = tag & 0xFFFF, id = (tag >> 28) & 7;
        const uint32_t addr = static_cast<uint32_t>(tag >> 32) & 0xFFFFFFF0u;
        c.chcr = (c.chcr & 0xFFFF) | (static_cast<uint32_t>(tag) & 0xFFFF0000u);
        if (ipuDumpLog_)
            std::fprintf(ipuDumpLog_, "toIPU tag at %08x: %016llx (id %u qwc %u addr %08x) madr was %08x fed=%llu vblank=%llu\n", c.tadr,
                         (unsigned long long)tag, id, qwc, addr, c.madr, (unsigned long long)ipuFed_, (unsigned long long)vblanks_);
        switch (id) {
        // (TADR moves past a refe tag too: a chain started again goes on with the next one. Without
        // that, Vice City's movie got the block of every such tag twice and broke up.)
        case 0: c.madr = addr; c.tadr += 16; ipuChainEnded_ = true; break;            // refe
        case 1: c.madr = c.tadr + 16; c.tadr = c.madr + qwc * 16; break;              // cnt
        case 2: c.madr = c.tadr + 16; c.tadr = addr; break;                           // next
        case 3: case 4: c.madr = addr; c.tadr += 16; break;                           // ref / refs
        case 5: case 6: {                                                             // call / ret
            const uint32_t asp = (c.chcr >> 4) & 3;
            c.madr = c.tadr + 16;
            if (id == 5) {
                if (asp < 2) c.asr[asp] = c.madr + qwc * 16;
                c.chcr = (c.chcr & ~0x30u) | (std::min<uint32_t>(asp + 1, 2) << 4);
                c.tadr = addr;
            } else if (asp) {
                c.tadr = c.asr[asp - 1];
                c.chcr = (c.chcr & ~0x30u) | ((asp - 1) << 4);
            } else ipuChainEnded_ = true;
            break; }
        default: c.madr = c.tadr + 16; ipuChainEnded_ = true; break;                  // end
        }
        c.qwc = qwc;
        if (((tag >> 31) & 1) && ((c.chcr >> 7) & 1)) ipuChainEnded_ = true;         // IRQ + TIE
    }
    return false;
}

void System::dumpIpuInput(const std::string& path, uint64_t fromVblank) {
    ipuDumpFrom_ = fromVblank;
    ipuDump_ = std::fopen(path.c_str(), "wb");
    ipuDumpLog_ = std::fopen((path + ".log").c_str(), "w");
}

void System::ipuDumpCmd(uint32_t addr, uint64_t v) {
    if (!ipuDumpLog_) return;
    const uint32_t a = addr & 0xF0;
    if (a == 0x00 && (v >> 28 & 15) == 0)
        std::fprintf(ipuDumpLog_, "bclr bp=%u fed=%llu held=%zu oldbp=%u vblank=%llu\n", static_cast<uint32_t>(v & 0x7F), (unsigned long long)ipuFed_,
                     ipu_.heldQwords(), ipu_.bitPos(), (unsigned long long)vblanks_);
    else if (a == 0x10 && (v & 0x40000000u))
        std::fprintf(ipuDumpLog_, "reset fed=%llu held=%zu vblank=%llu\n", (unsigned long long)ipuFed_, ipu_.heldQwords(), (unsigned long long)vblanks_);
}

// Moves data between the IPU and its two DMA channels and raises completions.
void System::ipuSync() {
    struct Timer { double& acc; std::chrono::steady_clock::time_point t; ~Timer() { acc += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count(); } } timer{dbgIpu_, std::chrono::steady_clock::now()};
    if (!ipu_.pullInput) ipu_.pullInput = [this](uint8_t* q) { return ipuPull(q); };
    // Like the real FIFO, keep the input topped up (internal buffer + 8 quadwords).
    uint8_t q[16];
    while (ipu_.heldQwords() < 10 && ipuPull(q)) ipu_.inputQword(q);
    ipu_.retry();
    // fromIPU: output FIFO -> memory
    DmaChannel& o = dma_[3];
    if (o.chcr & 0x100) {
        uint32_t w[4];
        while (o.qwc && ipu_.outputQword(w)) {
            if (uint8_t* p = dmaPointer(o.madr, 16)) std::memcpy(p, w, 16);
            dmaWatch("fromIPU", o.madr, 16, 0);
            o.madr += 16; --o.qwc;
            if (((dmaCtrl_ >> 4) & 3) == 3) { dmaStadr_ = o.madr; dmaStallMoved(); }
            ++dmaStats_.qwords[3];
        }
        if (!o.qwc) dmaFinish(3);
    }
    DmaChannel& in = dma_[4];
    if ((in.chcr & 0x100) && !in.qwc && (((in.chcr >> 2) & 3) != 1 || ipuChainEnded_)) dmaFinish(4);
    if (ipu_.takeIrq()) intcStat_ |= 1u << 8;
}

int System::mfifoChannel() const {
    switch ((dmaCtrl_ >> 2) & 3) {
    case 2: return 1;    // VIF1
    case 3: return 2;    // GIF
    default: return -1;
    }
}

uint32_t System::ringAddr(uint32_t a) const {
    return (dmaRbor_ & ~0xFu) + (a & dmaRbsr_ & ~0xFu);
}

// Runs a drain channel through the MFIFO ring until it catches up with what
// fromSPR has written (it then waits, still started) or reaches an end tag.
void System::mfifoDrain(int ch) {
    DmaChannel& c = dma_[ch];
    const bool tte = (c.chcr >> 6) & 1, tie = (c.chcr >> 7) & 1;
    const uint32_t ringSize = (dmaRbsr_ | 0xF) + 1;
    std::vector<uint8_t> tmp;
    auto ringCopy = [&](uint32_t from, uint32_t qwords) {
        tmp.resize(static_cast<size_t>(qwords) * 16);
        for (uint32_t i = 0; i < qwords; ++i) {
            const uint32_t a = ringAddr(from + i * 16);
            if (const uint8_t* p = dmaPointer(a, 16)) std::memcpy(&tmp[i * 16], p, 16);
        }
        return tmp.data();
    };
    for (int guard = 0; guard < 1 << 20; ++guard) {
        c.tadr = ringAddr(c.tadr);
        const uint32_t writeAt = ringAddr(dma_[8].madr);
        const uint32_t avail = (writeAt - c.tadr) & (ringSize - 1);
        if (avail < 16) {                                          // ring empty: wait for more data
            if (mfifoMoved_) { dmacStat_ |= 1u << 14; mfifoMoved_ = false; }   // MEIS
            return;
        }
        const uint8_t* tp = dmaPointer(c.tadr, 16);
        if (!tp) break;
        uint64_t tag; std::memcpy(&tag, tp, 8);
        const uint32_t qwc = tag & 0xFFFF, id = (tag >> 28) & 7;
        const bool irq = (tag >> 31) & 1;
        const uint32_t addr = static_cast<uint32_t>(tag >> 32) & 0xFFFFFFF0u;
        const bool inRing = id == 1 || id == 2 || id == 7 || id == 5 || id == 6;
        if (inRing && avail < 16 + qwc * 16) return;               // data not all there yet
        c.chcr = (c.chcr & 0xFFFF) | (static_cast<uint32_t>(tag) & 0xFFFF0000u);
        if (tte && ch == 1) vifFeed(1, reinterpret_cast<const uint32_t*>(tp + 8), 2);
        bool end = false;
        uint32_t next = c.tadr + 16;
        if (inRing) {
            if (qwc) dmaDeliver(ch, ringCopy(c.tadr + 16, qwc), qwc);
            next = c.tadr + 16 + qwc * 16;
            if (id == 2) next = addr;
            if (id == 7) end = true;
            c.madr = ringAddr(c.tadr + 16 + qwc * 16);
        } else {                                                    // ref / refs / refe: data elsewhere
            if (qwc) if (const uint8_t* p = dmaPointer(addr, qwc * 16)) dmaDeliver(ch, p, qwc);
            c.madr = addr + qwc * 16;
            if (id == 0) end = true;
        }
        mfifoMoved_ = true;
        c.tadr = ringAddr(next);
        const bool last = end || (irq && tie);
        if (vifFull(ch)) { vifFront_[ch].paused = last ? 2 : 1; return; }
        if (last) { dmaFinish(ch); return; }
    }
}

void System::dmaFinish(int ch) {
    dma_[ch].chcr &= ~0x100u;
    dma_[ch].qwc = 0;
    dmacStat_ |= 1u << ch;
}

// ---------------------------------------------------------------- VIF

uint8_t* System::vuMem(int unit, bool code) {
    if (unit == 0) return code ? bus_.vu0Code.data() : bus_.vu0Data.data();
    return code ? bus_.vu1Code.data() : bus_.vu1Data.data();
}

// How many words of data an UNPACK brings along.
static uint32_t unpackWords(uint32_t code, uint32_t cycle) {
    const uint32_t vn = (code >> 26) & 3, vl = (code >> 24) & 3, num = (code >> 16) & 0xFF, cnt = num ? num : 256;
    const uint32_t bitsPer = (vl == 3) ? 16 : (32u >> vl) * (vn + 1);
    const uint32_t cl = cycle & 0xFF, wl = (cycle >> 8) & 0xFF ? (cycle >> 8) & 0xFF : 256;   // (0 means 256)
    uint32_t reads = cnt;
    if (wl > cl) reads = (cnt / wl) * cl + std::min(cnt % wl, cl);
    return (reads * bitsPer + 31) / 32;
}

// Everything on its way to a VIF passes here first, on the EE's side: the work itself (vifData) may
// be done by another thread and later, but what the EE can see of it (MARK, STAT, the interrupts)
// has to come in step with the program. After a code with the interrupt bit the VIF stands
// still until the game lets it go on (FBRST.STC), and the DMA channel waits with it.
void System::vifFeed(int n, const uint32_t* w, size_t count) {
    VifFront& f = vifFront_[n];
    if (f.stopped) { f.held.insert(f.held.end(), w, w + count); return; }
    size_t i = 0;
    while (i < count) {
        if (f.need) {
            const size_t take = std::min<size_t>(f.need, count - i);
            f.need -= static_cast<uint32_t>(take); i += take;
        } else {
            const uint32_t code = f.code = w[i++], cmd = (code >> 24) & 0x7F, imm = code & 0xFFFF, num = (code >> 16) & 0xFF;
            f.interrupt = code >> 31;
            if (cmd >= 0x60) f.need = unpackWords(code, f.cycle);
            else switch (cmd) {
            case 0x01: f.cycle = imm; break;
            case 0x06: if (n == 1) p3MaskShown_ = (imm >> 15) & 1; break;
            case 0x07: vifMark_[n] = imm; vifStat_[n] |= 1u << 6; break;
            case 0x20: f.need = 1; break;
            case 0x30: case 0x31: f.need = 4; break;
            case 0x4A: f.need = (num ? num : 256) * 2; break;
            case 0x50: case 0x51: f.need = (imm ? imm : 65536) * 4; break;
            default: break;
            }
        }
        if (f.interrupt && !f.need) {
            f.interrupt = false;
            if (vifRegs_[n][2] & 1) continue;                      // ERR.MII: interrupts off
            vifStat_[n] |= 1u << 11;                               // INT
            intcStat_ |= 1u << (4 + n);
            if (((f.code >> 24) & 0x7F) == 0x07) continue;         // (a MARK doesn't stop it)
            vifStat_[n] |= 1u << 10;                               // VIS
            f.stopped = true;
            f.held.assign(w + i, w + count);
            break;
        }
    }
    if (i) { if (n == 1) vif1Data(w, i); else vifData(0, w, i); }
}

// The VIF may go on: what has piled up, then the rest of the DMA transfer.
void System::vifGoOn(int n) {
    VifFront& f = vifFront_[n];
    f.stopped = false;
    const std::vector<uint32_t> held = std::move(f.held);
    f.held.clear();
    if (!held.empty()) vifFeed(n, held.data(), held.size());
    if (f.stopped && vifFull(n)) return;
    const int paused = f.paused;
    f.paused = 0;
    if (!paused || !(dma_[n].chcr & 0x100)) return;
    if (paused == 2) dmaFinish(n); else dmaStart(n);
}

void System::vifData(int n, const uint32_t* w, size_t count) {
    if (n == 1 && gfxRec_) gfxEvent(1, w, static_cast<uint32_t>(count), static_cast<uint32_t>(count * 4));
    Vif& v = vif_[n];
    size_t i = 0;
    while (i < count) {
        if (v.need == 0) {                                         // next VIF code
            const uint32_t code = w[i++];
            v.code = code;
            const uint32_t cmd = (code >> 24) & 0x7F, imm = code & 0xFFFF, num = (code >> 16) & 0xFF;
            // PATH3 was let through and isn't masked again at once: the rest of it goes too.
            if (__builtin_expect(p3Opened_, 0) && n == 1 && cmd != 0x00 && cmd != 0x06) { p3Opened_ = false; path3Release(true); }
            ++dmaStats_.vifCmds[n];
            if (n == 1 && gs_.tracing && vifTrace_.size() < 400) vifTrace_.push_back(code);
            if (cmd >= 0x60) {                                     // UNPACK
                v.need = unpackWords(code, v.cycle);
                v.buf.clear();
                if (v.need == 0) vifUnpack(n, nullptr, 0);
                continue;
            }
            switch (cmd) {
            case 0x00: break;                                      // NOP
            case 0x01: v.cycle = imm; break;                       // STCYCL
            case 0x02: v.offset = imm & 0x3FF; v.dbf = false; v.tops = v.base; break;   // OFFSET
            case 0x03: v.base = imm & 0x3FF; break;                // BASE
            case 0x04: v.itops = imm & 0x3FF; break;               // ITOP
            case 0x05: v.mode = imm & 3; break;                    // STMOD
            case 0x06:                                             // MSKPATH3
                if (n == 1) {
                    const bool mask = (imm >> 15) & 1;
                    if (mask) { p3Opened_ = false; p3Masked_ = true; }
                    else if (p3Masked_) { p3Masked_ = false; if (!p3ModeMasked_ && !p3Held_.empty()) { path3Release(false); p3Opened_ = true; } }
                }
                break;
            case 0x07:                                             // MARK
                v.mark = imm;                                      // (the EE has seen it already: vifFeed)
                break;
            case 0x10: case 0x11: case 0x13: break;                // FLUSHE / FLUSH / FLUSHA
            case 0x14: case 0x15: case 0x17:                       // MSCAL / MSCALF / MSCNT
                vifMicroprogram(n, cmd == 0x17 ? ~0u : imm * 8);
                break;
            case 0x20: v.need = 1; break;                          // STMASK
            case 0x30: case 0x31: v.need = 4; break;               // STROW / STCOL
            case 0x4A: v.need = (num ? num : 256) * 2; v.buf.clear(); break;          // MPG
            case 0x50: case 0x51: v.need = (imm ? imm : 65536) * 4; v.buf.clear(); break;   // DIRECT / DIRECTHL
            default:
                if (!dmaStats_.badVif) {
                    dmaStats_.badVif = true;
                    char buf[96];
                    std::snprintf(buf, sizeof buf, "[vif] VIF%d unknown command %08X\n", n, code);
                    emit(buf);
                }
                break;
            }
            continue;
        }
        // Data for the current command.
        const uint32_t cmd = (v.code >> 24) & 0x7F;
        if (cmd == 0x50 || cmd == 0x51) {                          // DIRECT: whole qwords straight to the GIF
            const size_t whole = v.buf.empty() ? std::min<size_t>(v.need, count - i) / 4 : 0;
            if (whole) {
                if (reinterpret_cast<uintptr_t>(w + i) & 7) {      // the GIF reads 64-bit words
                    vifAlign_.resize(whole * 2);
                    std::memcpy(vifAlign_.data(), w + i, whole * 16);
                    gifPath(vifAlign_.data(), whole, 2);
                } else gifPath(reinterpret_cast<const uint64_t*>(w + i), whole, 2);
                i += whole * 4; v.need -= static_cast<uint32_t>(whole * 4);
                continue;
            }
            v.buf.push_back(w[i++]);
            --v.need;
            if (v.buf.size() == 4 || v.need == 0) {
                if (v.buf.size() == 4) gifPath(reinterpret_cast<const uint64_t*>(v.buf.data()), 1, 2);
                v.buf.clear();
            }
            continue;
        }
        const size_t take = std::min<size_t>(v.need, count - i);
        if (cmd >= 0x60 && take == v.need && v.buf.empty() && !(n == 1 && gs_.tracing)) {   // all here: unpack in place
            v.need = 0;
            vifUnpack(n, w + i, std::min(take + 1, count - i));    // (a 3-part vector reads one element further)
            i += take;
            continue;
        }
        v.buf.insert(v.buf.end(), w + i, w + i + take);
        i += take;
        v.need -= static_cast<uint32_t>(take);
        if (v.need) continue;
        switch (cmd) {
        case 0x20: v.mask = v.buf[0]; break;
        case 0x30: std::copy(v.buf.begin(), v.buf.begin() + 4, v.row); break;
        case 0x31: std::copy(v.buf.begin(), v.buf.begin() + 4, v.col); break;
        case 0x4A: {                                               // MPG: load microcode
            if (n == 0 && cpu_.vu0Live) vu0Sync(EE::UntilEnd);
            uint8_t* code = vuMem(n, true);
            const uint32_t size = n ? 16384 : 4096;
            uint32_t at = (v.code & 0xFFFF) * 8;
            for (uint32_t word : v.buf) { std::memcpy(code + (at % size), &word, 4); at += 4; }
            ++dmaStats_.mpg[n];
            if (n == 1 && vu1_) vu1_->codeChanged();
            if (n == 0) { vu0Seen_.clear(); if (vu0Micro_) vu0Micro_->codeChanged(); }
            break; }
        default:
            if (cmd >= 0x60) {
                if (n == 1 && gs_.tracing && vifTrace_.size() < 400) {   // show the unpacked data too: [ w0 w1 ... ]
                    vifTrace_.push_back(0xDA7A0000u | static_cast<uint32_t>(std::min<size_t>(v.buf.size(), 24)));
                    for (size_t k = 0; k < v.buf.size() && k < 24; ++k) vifTrace_.push_back(v.buf[k]);
                }
                vifUnpack(n, v.buf.data(), v.buf.size());
            }
            break;
        }
        v.buf.clear();
    }
}

namespace {
// The usual UNPACK (no mask, no row addition, data for every write): N elements of type T
// into each qword. N = 1 fills all four fields, 2 fills them twice, and with 3 the last field
// gets whatever comes next in the packet, as on the console.
template <typename T, int N> void unpackPlain(uint8_t* mem, uint32_t memQw, uint32_t addr, uint32_t cnt, uint32_t cl, uint32_t wl, const uint8_t* src, const uint8_t* end) {
    uint32_t qw = addr, pos = 0;
    for (uint32_t i = 0; i < cnt; ++i) {
        T e[N]; std::memcpy(e, src, sizeof e); src += sizeof e;
        uint32_t o[4];
        for (int k = 0; k < N; ++k) o[k] = static_cast<uint32_t>(static_cast<int32_t>(e[k]));   // sign-extends signed types
        if (N == 1) o[1] = o[2] = o[3] = o[0];
        if (N == 2) { o[2] = o[0]; o[3] = o[1]; }
        if (N == 3) { T next = 0; if (src + sizeof next <= end) std::memcpy(&next, src, sizeof next); o[3] = static_cast<uint32_t>(static_cast<int32_t>(next)); }
        std::memcpy(mem + (qw & (memQw - 1)) * 16, o, 16);
        ++qw;
        if (++pos == wl) { pos = 0; qw += cl - wl; }           // skipping writes
    }
}
template <typename T> void unpackPlainN(uint32_t vn, uint8_t* mem, uint32_t memQw, uint32_t addr, uint32_t cnt, uint32_t cl, uint32_t wl, const uint8_t* src, const uint8_t* end) {
    switch (vn) {
    case 0: unpackPlain<T, 1>(mem, memQw, addr, cnt, cl, wl, src, end); break;
    case 1: unpackPlain<T, 2>(mem, memQw, addr, cnt, cl, wl, src, end); break;
    case 2: unpackPlain<T, 3>(mem, memQw, addr, cnt, cl, wl, src, end); break;
    default: unpackPlain<T, 4>(mem, memQw, addr, cnt, cl, wl, src, end); break;
    }
}
}

void System::vifUnpack(int n, const uint32_t* src, size_t srcWords) {
    Vif& v = vif_[n];
    const uint32_t code = v.code, cmd = (code >> 24) & 0x7F;
    const uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
    const bool masked = (cmd >> 4) & 1;
    const bool usn = (code >> 14) & 1;
    const uint32_t cnt = ((code >> 16) & 0xFF) ? ((code >> 16) & 0xFF) : 256;
    uint32_t addr = code & 0x3FF;
    if (n == 1 && (code & 0x8000)) addr += v.tops;
    const uint32_t memQw = n ? 1024 : 256;
    uint8_t* mem = vuMem(n, false);
    const uint32_t cl = (v.cycle & 0xFF), wl = ((v.cycle >> 8) & 0xFF) ? ((v.cycle >> 8) & 0xFF) : 256;
    const uint32_t elemBits = 32u >> vl;
    if (!masked && v.mode == 0 && vl != 3 && !(wl > cl)) {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(src); const uint8_t* end = b + srcWords * 4;
        const uint32_t c = cl, l = wl;
        if (static_cast<size_t>(cnt) * (vn + 1) * elemBits <= srcWords * 32) {
            if (vl == 0) unpackPlainN<uint32_t>(vn, mem, memQw, addr, cnt, c, l, b, end);
            else if (vl == 1) { if (usn) unpackPlainN<uint16_t>(vn, mem, memQw, addr, cnt, c, l, b, end); else unpackPlainN<int16_t>(vn, mem, memQw, addr, cnt, c, l, b, end); }
            else { if (usn) unpackPlainN<uint8_t>(vn, mem, memQw, addr, cnt, c, l, b, end); else unpackPlainN<int8_t>(vn, mem, memQw, addr, cnt, c, l, b, end); }
            ++dmaStats_.unpacks[n];
            return;
        }
    }
    size_t bitPos = 0;
    auto readBits = [&](uint32_t nb) -> uint32_t {
        const size_t word = bitPos / 32, sh = bitPos % 32;
        bitPos += nb;
        uint64_t x = word < srcWords ? src[word] : 0;
        if (word + 1 < srcWords) x |= static_cast<uint64_t>(src[word + 1]) << 32;
        uint32_t val = static_cast<uint32_t>((x >> sh) & ((nb == 32) ? 0xFFFFFFFFull : ((1ull << nb) - 1)));
        if (!usn && nb < 32 && (val >> (nb - 1)) & 1) val |= ~((1u << nb) - 1);
        return val;
    };
    for (uint32_t i = 0; i < cnt; ++i) {
        const uint32_t pos = i % wl;
        uint32_t qw;
        if (cl >= wl) qw = addr + (i / wl) * cl + pos;
        else qw = addr + i;
        qw %= memQw;
        uint32_t* dst = reinterpret_cast<uint32_t*>(mem + qw * 16);
        const bool hasData = !(wl > cl) || pos < cl;
        uint32_t data[4] = {0, 0, 0, 0};
        if (hasData) {
            if (vl == 3) {                                         // V4-5: RGBA 5:5:5:1
                const uint32_t p = readBits(16) & 0xFFFF;
                data[0] = (p & 31) << 3; data[1] = ((p >> 5) & 31) << 3;
                data[2] = ((p >> 10) & 31) << 3; data[3] = (p >> 15) << 7;
            } else if (vn == 0) {
                data[0] = data[1] = data[2] = data[3] = readBits(elemBits);
            } else {
                for (uint32_t k = 0; k <= vn; ++k) data[k] = readBits(elemBits);
                if (vn == 1) { data[2] = data[0]; data[3] = data[1]; }
                if (vn == 2) { const size_t at = bitPos; data[3] = readBits(elemBits); bitPos = at; }      // the next element
            }
        }
        const uint32_t row = std::min<uint32_t>(pos, 3);
        for (int k = 0; k < 4; ++k) {
            uint32_t m = masked ? (v.mask >> (row * 8 + k * 2)) & 3 : 0;
            if (!hasData && m == 0) m = 1;                         // filling write without data: use ROW
            switch (m) {
            case 0: {
                uint32_t val = data[k];
                if (v.mode == 1) val += v.row[k];
                else if (v.mode == 2) { v.row[k] += val; val = v.row[k]; }
                else if (v.mode == 3) v.row[k] = val;
                dst[k] = val;
                break; }
            case 1: dst[k] = v.row[k]; break;
            case 2: dst[k] = v.col[row]; break;
            default: break;
            }
        }
    }
    ++dmaStats_.unpacks[n];
}

void System::vifMicroprogram(int n, uint32_t startAddr) {
    Vif& v = vif_[n];
    ++dmaStats_.mscal[n];
    if (n == 0) v.itop = v.itops;
    if (n == 1) {                                                  // double buffering
        v.top = v.tops;
        v.itop = v.itops;
        v.dbf = !v.dbf;
        v.tops = (v.base + (v.dbf ? v.offset : 0)) & 0x3FF;   // ten bits: 442 + 582 is buffer 0 (Jak and Daxter's characters ask for that)
    }
    if (n == 1) {
        if (!vu1_) setupVu1();
        const uint32_t pc = startAddr == ~0u ? vu1_->pc() : startAddr;
        if (gs_.tracing && gs_.traceOut) {
            gs_.flushTrace();
            std::string line = "[vu1] run pc=" + std::to_string(pc) + " top=" + std::to_string(v.top) + " vif:";
            char hx[12];
            for (uint32_t c : vifTrace_) { std::snprintf(hx, sizeof hx, " %08X", c); line += hx; }
            gs_.traceOut(line + "\n");
        }
        vifTrace_.clear();
        // --vu-trace PC[:QW]: trace VU1 runs starting at PC (that XGKICK at qword QW, if given).
        std::string vuTraceBuf;
        bool vuTracing = false;
        if (gs_.tracing && gs_.traceOut && vuTracePc_ >= 0 && static_cast<int64_t>(pc) == vuTracePc_ && vuTraceRuns_ < 8) {
            vuTracing = true;
            vuKickSeen_ = false;
            vu1_->traceOut = [&vuTraceBuf](const char* l) { if (vuTraceBuf.size() < 400000) vuTraceBuf += l; };
        }
        const auto tv = std::chrono::steady_clock::now();
        const double gsBefore = hostGs_.load(std::memory_order_relaxed);
        vu1_->run(pc);
        // GS work started by XGKICK is counted as GS, not VU1.
        const double gsDuring = vuThreadOn_ ? 0.0 : hostGs_.load(std::memory_order_relaxed) - gsBefore;   // GS has its own thread then
        addTime(hostVu1_, std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count() - gsDuring);
        vu1_->traceOut = nullptr;
        if (vuTracing && (vuTraceKick_ < 0 || vuKickSeen_) &&
            (vuTraceMaxLines_ <= 0 || std::count(vuTraceBuf.begin(), vuTraceBuf.end(), '\n') <= vuTraceMaxLines_) &&
            ++vuTraceMatched_ > vuTraceSkip_) {
            ++vuTraceRuns_;
            gs_.traceOut("[vu1] traced run:\n");
            gs_.traceOut(vuTraceBuf);
        }
        if (vu1_->hitLimit() && !dmaStats_.vuLimitNoticed) {
            dmaStats_.vuLimitNoticed = true;
            char buf[128];
            std::snprintf(buf, sizeof buf, "[vu1] microprogram at 0x%X didn't end (stopped at 0x%X)\n", pc, vu1_->pc());
            emit(buf);
        }
        return;
    }
    runVu0Micro(startAddr == ~0u ? (vu0Micro_ ? vu0Micro_->pc() : 0) : startAddr);
}

// VU0 micro mode: the same micro core as VU1, on VU0's 4 KB memories, sharing the
// registers the EE uses in macro mode (COP2). A program runs to its end at once, unless it
// doesn't get there: then it waits for something the EE is going to put in a register, and
// from there on the two take turns.
void System::vu0Registers(bool toMicro) {
    VU& m = *vu0Micro_;
    auto& r = cpu_.vu0;
    if (toMicro) {
        std::memcpy(m.vf, r.vf, sizeof m.vf);
        std::memcpy(m.vi, r.vi, sizeof m.vi);
        std::memcpy(m.acc, r.acc, sizeof m.acc);
        m.q = r.q; m.i = r.i; m.r = r.r; m.status = r.status; m.mac = r.mac; m.clip = r.clip;
        return;
    }
    std::memcpy(r.vf, m.vf, sizeof m.vf);
    std::memcpy(r.vi, m.vi, sizeof m.vi);
    std::memcpy(r.acc, m.acc, sizeof m.acc);
    r.q = m.q; r.i = m.i; r.r = m.r; r.status = m.status; r.mac = m.mac; r.clip = m.clip;
    r.vf[0][0] = r.vf[0][1] = r.vf[0][2] = 0.f; r.vf[0][3] = 1.f; r.vi[0] = 0;
    r.tpc = m.pc() / 8;
}

void System::setupVu0() {
    vu0Micro_ = std::make_unique<VU>(bus_.vu0Code.data(), 4096, bus_.vu0Data.data(), 4096);
    vu0Micro_->readItop = [this]() { return vif_[0].itop; };
}

void System::runVu0Micro(uint32_t pc) {
    constexpr uint64_t kAtOnce = 200000, kBeforeWaiting = 4096;
    if (!vu0Micro_) {
        setupVu0();
        emit("[vu0] first VU0 microprogram run\n");
    }
    if (cpu_.vu0Live) vu0Sync(EE::UntilEnd);
    ++vu0MicroRuns_;
    pc &= 0xFFF;
    if (!cpu_.vu0FlagsRead && std::find(vu0Seen_.begin(), vu0Seen_.end(), pc) == vu0Seen_.end()) {
        vu0Seen_.push_back(pc);
        if (vu0Micro_->looksAtOldFlags(pc)) { cpu_.vu0FlagsRead = true; cpu_.forgetBlocks(); }   // macro instructions have to keep them
    }
    const bool together = std::find(vu0Together_.begin(), vu0Together_.end(), pc) != vu0Together_.end();
    vu0Registers(true);
    vu0Micro_->wantSticky = cpu_.vu0StatusRead;
    bool goesOn = vu0Micro_->begin(pc, together ? 16 : kAtOnce), parked = false;
    for (uint64_t n = 16; together && goesOn && n < kBeforeWaiting && !(parked = vu0Micro_->onlyWaits()); n += 16) goesOn = vu0Micro_->goOn(16, false);
    vu0Registers(false);
    if (!goesOn) return;
    if (!together) {
        vu0Together_.push_back(pc);
        char buf[128];
        std::snprintf(buf, sizeof buf, "[vu0] the microprogram at 0x%X waits for the EE at 0x%X: they take turns\n", pc, vu0Micro_->pc());
        emit(buf);
    }
    cpu_.vu0Live = true;
    cpu_.vu0Parked = parked;
    cpu_.vu0LiveVf = vu0Micro_->vf; cpu_.vu0LiveVi = vu0Micro_->vi;
    vu0At_ = now();
    if (!cpu_.vu0Shared) {                              // code translated so far doesn't expect this
        cpu_.vu0Shared = true;
        cpu_.forgetBlocks();
    }
}

void System::vu0Sync(EE::Vu0Sync how) {
    if (!cpu_.vu0Live) return;
    const uint64_t t = now(), passed = t > vu0At_ ? t - vu0At_ : 0;
    vu0At_ = t;
    if (how == EE::CatchUp && cpu_.vu0Parked) return;
    cpu_.vu0Parked = false;
    bool goesOn = false;
    if (how == EE::CatchUp) {                           // in short pieces: most of the time it soon only waits
        for (uint64_t left = std::clamp<uint64_t>(passed, 16, 8192); left;) {
            const uint64_t n = std::min<uint64_t>(left, 16);
            goesOn = vu0Micro_->goOn(n, false);
            left -= n;
            if (!goesOn) break;
            if ((cpu_.vu0Parked = vu0Micro_->onlyWaits())) return;
        }
        if (goesOn) return;
    }
    else if (how != EE::Stop) goesOn = vu0Micro_->goOn(200000, how == EE::UntilEndOrMbit);
    if (goesOn && how == EE::UntilEndOrMbit && vu0Micro_->atMbit()) goesOn = true;
    else if (goesOn && how != EE::CatchUp) {            // the EE waits for an end that doesn't come
        if (!dmaStats_.vu0LimitNoticed) {
            dmaStats_.vu0LimitNoticed = true;
            char buf[128];
            std::snprintf(buf, sizeof buf, "[vu0] the microprogram didn't end (stopped at 0x%X)\n", vu0Micro_->pc());
            emit(buf);
        }
        goesOn = false;
    }
    if (goesOn) return;
    vu0Micro_->stop(); cpu_.vu0Live = false;
    vu0Registers(false);
}

void System::setupVu1() {
    vu1_ = std::make_unique<VU>(bus_.vu1Code.data(), 16384, bus_.vu1Data.data(), 16384);
    vu1_->allowLazyFlags = true;                       // nothing outside VU1 microcode reads its status
    vu1_->onXgkick = [this](uint32_t addr) { if (vuTraceKick_ >= 0 && addr / 16 == static_cast<uint32_t>(vuTraceKick_)) vuKickSeen_ = true; xgkick(addr); };
    vu1_->readTop = [this]() { return vif_[1].top; };
    vu1_->readItop = [this]() { return vif_[1].itop; };
}

// VU1 started by the EE itself (a write to CMSAR1) instead of by VIF1.
void System::startVu1(uint32_t pc) {
    vuSync();                                              // both worker threads are idle now
    if (!vu1_) setupVu1();
    vu1_->run(pc & 0x3FFF);
    if (vuThreadOn_) gqPublish();
}

// ---------------------------------------------------------------- VIF registers

bool System::vifRead(int n, uint32_t reg, uint64_t& v) {
    const VifFront& front = vifFront_[n];
    switch (reg) {
    case 0x00:
        v = vifStat_[n] | (front.stopped ? 2 : front.need ? 1 : 0);
        // Turned round (FDR) to bring a picture back from the GS: FQC says how much of it waits in the
        // FIFO. Sony's sceGsExecStoreImage looks before it takes the last part out by hand.
        if (n == 1 && (vifRegs_[1][0] & (1u << 23))) {
            vuSync(kVsGifReset);
            v |= (1u << 23) | static_cast<uint64_t>(std::min<size_t>(gs_.readTransferLeft(), 16)) << 24;
        }
        return true;
    case 0x30: v = vifMark_[n]; return true;
    case 0x60:                                             // NUM: what an unfinished code still waits for
        v = front.need ? (front.code >> 16) & 0xFF : 0;
        if (!v && front.need && n == 1) v = 0x100;
        return true;
    case 0x80: v = front.code & 0x7FFFFFFF; return true;   // CODE
    default: break;
    }
    if (n == 1) vuSync();
    const Vif& f = vif_[n];
    switch (reg) {
    case 0x40: v = f.cycle; break;
    case 0x50: v = f.mode; break;
    case 0x70: v = f.mask; break;
    case 0x90: v = f.itops; break;
    case 0xA0: v = f.base; break;
    case 0xB0: v = f.offset; break;
    case 0xC0: v = f.tops; break;
    case 0xD0: v = f.itop; break;
    case 0xE0: v = f.top; break;
    case 0x100: case 0x110: case 0x120: case 0x130: v = f.row[(reg >> 4) & 3]; break;
    case 0x140: case 0x150: case 0x160: case 0x170: v = f.col[(reg >> 4) & 3]; break;
    default: v = vifRegs_[n][reg >> 4]; break;
    }
    return true;
}

void System::vifWrite(int n, uint32_t reg, uint32_t v) {
    vifRegs_[n][reg >> 4] = v;
    if (reg == 0x10) {                                     // FBRST
        if (v & 1) {                                       // reset: drops the command it was in
            if (n == 1) vuSync();
            vifRegs_[n][0] = 0;
            vif_[n].need = 0; vif_[n].buf.clear();
            vifStat_[n] = 0; vifMark_[n] = 0;
            const int paused = vifFront_[n].paused;
            vifFront_[n] = VifFront{};
            vifFront_[n].cycle = vif_[n].cycle; vifFront_[n].paused = paused;
            if (paused) vifGoOn(n);                        // the DMA channel fills the FIFO again
        }
        if (v & 8) {                                       // STC: go on after an interrupt
            vifStat_[n] &= ~0x3F00u;
            if (vifFront_[n].stopped) vifGoOn(n);
        }
    } else if (reg == 0x30) {                              // MARK: also clears its bit in STAT
        vifMark_[n] = v & 0xFFFF;
        vifStat_[n] &= ~(1u << 6);
    }
}

// GS memory -> RAM through VIF1 (screenshots, picture effects done by the EE).
void System::vif1ToMemory() {
    DmaChannel& c = dma_[1];
    ++dmaStats_.gsReads;
    vuSync(kVsGifReset);
    std::vector<uint32_t> px(static_cast<size_t>(c.qwc) * 4);
    gs_.readTransfer(px.data(), c.qwc);
    if (uint8_t* p = dmaPointer(c.madr, c.qwc * 16)) std::memcpy(p, px.data(), px.size() * 4);
    dmaWatch("fromGS", c.madr, c.qwc * 16, 0);
    c.madr += c.qwc * 16;
}

// ---------------------------------------------------------------- PATH3 masking

// Follows the GIF tags; returns how many quadwords belong to the packet under way (all, if it doesn't end here).
size_t System::path3Packet(const uint64_t* q, size_t count) {
    size_t i = 0;
    while (i < count) {
        if (p3Left_) {
            const size_t n = std::min<size_t>(p3Left_, count - i);
            i += n; p3Left_ -= static_cast<uint32_t>(n);
        } else {
            const uint64_t tag = q[i * 2];
            const uint32_t nloop = tag & 0x7FFF, flg = (tag >> 58) & 3;
            uint32_t nreg = (tag >> 60) & 0xF; if (!nreg) nreg = 16;
            p3Eop_ = (tag >> 15) & 1;
            p3Left_ = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
            ++i;
        }
        if (!p3Left_ && p3Eop_) return i;
    }
    return count;
}

void System::path3Arrive(const uint64_t* q, size_t count) {
    const bool masked = p3Masked_ || p3ModeMasked_;
    if (!p3Held_.empty()) {
        if (masked && p3Held_.size() < (4u << 20)) { p3Held_.insert(p3Held_.end(), q, q + count * 2); return; }     // (32 MB: nobody waits for that)
        path3Release(true);
    }
    size_t pass = count;
    if (masked) {                                          // only the packet it is in the middle of
        pass = p3Left_ || !p3Eop_ ? path3Packet(q, count) : 0;
    } else {
        for (size_t i = 0; i < count;) i += path3Packet(q + i * 2, count - i);
    }
    if (pass) gifPath(q, pass, 3);
    if (pass < count) {
        if (p3Held_.empty()) p3Age_ = 0;
        ++dmaStats_.path3Held;
        p3Held_.insert(p3Held_.end(), q + pass * 2, q + count * 2);
    }
}

void System::path3Release(bool all) {
    const size_t total = p3Held_.size() / 2;
    size_t to = p3At_;
    do { if (to < total) to += path3Packet(&p3Held_[to * 2], total - to); } while (all && to < total);
    if (to > p3At_) gifPath(&p3Held_[p3At_ * 2], to - p3At_, 3);
    p3At_ = to;
    p3Age_ = 0;
    if (p3At_ >= total) { p3Held_.clear(); p3At_ = 0; p3Opened_ = false; }
}

// Sends GIF packets from VU1 data memory (PATH1) until one has the EOP bit.
void System::xgkick(uint32_t addr) {
    ++dmaStats_.xgkicks;
    const uint8_t* mem = bus_.vu1Data.data();
    if (gs_.tracing && gs_.traceOut) {
        std::string line = "[vu1] xgkick at " + std::to_string(addr / 16) + ":";
        char hx[12];
        for (int i = 0; i < 16; ++i) { uint32_t w; std::memcpy(&w, mem + ((addr + i * 4) & 0x3FFF), 4); std::snprintf(hx, sizeof hx, " %08X", w); line += hx; }
        gs_.traceOut(line + "\n");
    }
    for (int packets = 0; packets < 4096; ++packets) {
        uint64_t q[2];
        std::memcpy(q, mem + (addr & 0x3FF0), 16);
        const uint32_t nloop = q[0] & 0x7FFF, flg = (q[0] >> 58) & 3;
        uint32_t nreg = (q[0] >> 60) & 0xF; if (!nreg) nreg = 16;
        const bool eop = (q[0] >> 15) & 1;
        uint32_t qwords;
        if (flg == 0) qwords = nloop * nreg;
        else if (flg == 1) qwords = (nloop * nreg + 1) / 2;
        else qwords = nloop;
        // tag + data, wrapping around the 16 KB data memory
        std::vector<uint64_t> buf((qwords + 1) * 2);
        for (uint32_t i = 0; i <= qwords; ++i) std::memcpy(&buf[i * 2], mem + ((addr + i * 16) & 0x3FF0), 16);
        gifPath(buf.data(), qwords + 1, 1);
        addr += (qwords + 1) * 16;
        if (eop) break;
    }
}

void System::resetDma() {
    vuSync();
    for (DmaChannel& c : dma_) c = DmaChannel{};
    for (Vif& v : vif_) v = Vif{};
    toSprOn_ = false; dmaLater_ = dmaHeld_ = 0; dmaOff_ = false;
    dmaWaits_ = false; dmaCtrl_ = dmaPcr_ = dmaSqwc_ = dmaRbsr_ = dmaRbor_ = dmaStadr_ = 0;
    dmaEnable_ = 0x1201;
    std::memset(fifoBuf_, 0, sizeof fifoBuf_);
    dmaStats_ = DmaStats{};
    for (int i = 0; i < 2; ++i) { vifMark_[i] = 0; vifStat_[i] = 0; vifFront_[i] = VifFront{}; }
    p3Held_.clear(); p3At_ = 0; p3Left_ = 0; p3Eop_ = true; p3Masked_ = p3ModeMasked_ = p3Opened_ = false; p3MaskShown_ = false; p3Age_ = 0; gifMode_ = 0;
    gsFramesShown_ = 0;
    gs_.reset();
    if (vu1_) vu1_->reset();
    ipu_.reset();
    ipuChainEnded_ = false;
}

// Copies the GS display area into the frame buffer the app shows.
void System::showGsFrame() {
    vuSync();
    if (!p3Held_.empty() && ++p3Age_ > 6) { ++dmaStats_.path3Late; path3Release(true); if (vuThreadOn_) gsSync(); }
    // The picture queued at the last vblank is shown now (it was drawn and read out
    // while the emulator went on); this one is queued behind the drawing for it.
    collectGsFrame(true);
    gs_.noteShown(gsPriv_);
    if (!gs_.displayChanged(gsPriv_)) return;
    gs_.drewSinceRead = false;
    gs_.queueDisplay(gsPriv_);
}

void System::collectGsFrame(bool wait) {
    uint32_t w = 0, h = 0;
    const auto t0 = std::chrono::steady_clock::now();
    const bool got = gs_.takeDisplay(fb_, w, h, wait);
    addTime(hostDisp_, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    if (!got) return;
    fbW_ = w; fbH_ = h;
    ++frames_;
    ++gsFramesShown_;
}

std::string System::gsTimingSummary() const {
    static const char* names[8] = {"queue-full/other", "clut", "readback", "upload", "vram-texel", "local-copy", "texture", "display"};
    char b[360];
    std::snprintf(b, sizeof b, "gs-timing: gpu runs=%llu cpu runs=%llu prims=%llu splits=%llu waits=%llu setup=%.2fs gpu-wait=%.2fs gpu-busy=%.2fs kernels=%d frames=%llu skipped=%llu | waits for drawing:",
                  (unsigned long long)gs_.gpuRuns, (unsigned long long)gs_.cpuRuns, (unsigned long long)gs_.gpuPrims, (unsigned long long)gs_.gpuSplits, (unsigned long long)gs_.gpuFinishes, gs_.gpuSetupSecs, gs_.gpuWaitSecs, gs_.gpuBusySeconds(), gs_.gpuKernels(), (unsigned long long)gs_.framesSeen, (unsigned long long)gs_.framesSkipped);
    std::string out = b;
    std::snprintf(b, sizeof b, " | gpu waits: picture %llux %.2fs palette %llux %.2fs upload %llux %.2fs texture %llux %.2fs, avoided: %llu uploads %llu reads",
                  (unsigned long long)gs_.gpuWaitCount[0], gs_.gpuWaitFor[0], (unsigned long long)gs_.gpuWaitCount[1], gs_.gpuWaitFor[1],
                  (unsigned long long)gs_.gpuWaitCount[2], gs_.gpuWaitFor[2], (unsigned long long)gs_.gpuWaitCount[3], gs_.gpuWaitFor[3],
                  (unsigned long long)gs_.gpuUploads, (unsigned long long)gs_.gpuShadowReads);
    out += b;
    std::snprintf(b, sizeof b, " | hardware rasterizer: %s, %llu runs in %llu passes, pictures lost %llu | EE waits:", gs_.gpuRasterOn() ? "on" : "off",
                  (unsigned long long)gs_.gpuRasterRuns(), (unsigned long long)gs_.gpuRasterPasses(), (unsigned long long)picturesLost);
    out += b;
    for (int i = 0; i < kVsCount; ++i)
        if (vuSyncWait[i] > 0.01) { std::snprintf(b, sizeof b, " [%d] %llux %.2fs", i, (unsigned long long)vuSyncs[i], vuSyncWait[i]); out += b; }
    for (int i = 0; i < 8; ++i)
        if (gs_.stats.syncs[i]) { std::snprintf(b, sizeof b, " %s %llux %.2fs", names[i], (unsigned long long)gs_.stats.syncs[i], gs_.stats.syncWait[i]); out += b; }
    return out;
}

std::string System::dmaSummary(bool exact) {
    if (exact) vuSync();                                     // (waits for all drawing: never while playing)
    std::string out = "dma:";
    char buf[200];
    if (disc_) {
        const auto& rs = disc_->readStats;
        std::snprintf(buf, sizeof buf, " disc[retried=%llu failed=%llu", (unsigned long long)rs.retried, (unsigned long long)rs.failed);
        out += buf;
        if (rs.failed) { std::snprintf(buf, sizeof buf, " last=lsn %u errno %d", rs.lastFailedLba, rs.lastErrno); out += buf; }
        out += "]";
    }
    if (dmaStats_.fromSprChains) {
        std::snprintf(buf, sizeof buf, " fromSPR-chains=%llu", (unsigned long long)dmaStats_.fromSprChains);
        out += buf;
    }
    if (dmaStats_.path3Held | dmaStats_.gsReads | dmaStats_.interleaved | dmaStats_.stalls) {
        std::snprintf(buf, sizeof buf, " path3-held=%llu late=%llu gs-reads=%llu interleaved=%llu stalls=%llu", (unsigned long long)dmaStats_.path3Held,
                      (unsigned long long)dmaStats_.path3Late, (unsigned long long)dmaStats_.gsReads, (unsigned long long)dmaStats_.interleaved, (unsigned long long)dmaStats_.stalls);
        out += buf;
    }
    for (int i = 0; i < 10; ++i) {
        if (!dmaStats_.starts[i]) continue;
        std::snprintf(buf, sizeof buf, " %s=%llux/%lluqw", kChannelName[i],
                      static_cast<unsigned long long>(dmaStats_.starts[i]), static_cast<unsigned long long>(dmaStats_.qwords[i]));
        out += buf;
    }
    std::snprintf(buf, sizeof buf, " | vif0 cmds=%llu unpacks=%llu mscal=%llu vu0 runs=%llu", static_cast<unsigned long long>(dmaStats_.vifCmds[0]),
                  static_cast<unsigned long long>(dmaStats_.unpacks[0]), static_cast<unsigned long long>(dmaStats_.mscal[0]),
                  static_cast<unsigned long long>(vu0MicroRuns_));
    out += buf;
    std::snprintf(buf, sizeof buf, " | vif1 cmds=%llu unpacks=%llu mpg=%llu mscal=%llu",
                  static_cast<unsigned long long>(dmaStats_.vifCmds[1]), static_cast<unsigned long long>(dmaStats_.unpacks[1]),
                  static_cast<unsigned long long>(dmaStats_.mpg[1]), static_cast<unsigned long long>(dmaStats_.mscal[1]));
    out += buf;
    std::snprintf(buf, sizeof buf, " | ipu idec=%llu bdec=%llu vdec=%llu fdec=%llu csc=%llu mbs=%llu",
                  (unsigned long long)ipu_.stats.commands[1], (unsigned long long)ipu_.stats.commands[2],
                  (unsigned long long)ipu_.stats.commands[3], (unsigned long long)ipu_.stats.commands[4],
                  (unsigned long long)ipu_.stats.commands[7], (unsigned long long)ipu_.stats.macroblocks);
    out += buf;
    std::snprintf(buf, sizeof buf, " [cmd=%08X busy=%d held=%zu bp=%u retries=%llu toIPU chcr=%08X qwc=%u madr=%08X tadr=%08X ended=%d]",
                  ipu_.command(), ipu_.busy() ? 1 : 0, ipu_.heldQwords(), ipu_.bitPos(), (unsigned long long)ipu_.stats.retries,
                  dma_[4].chcr, dma_[4].qwc, dma_[4].madr, dma_[4].tadr, ipuChainEnded_ ? 1 : 0);
    out += buf;
    std::snprintf(buf, sizeof buf, " vu1 instr=%llu xgkick=%llu",
                  static_cast<unsigned long long>(vu1_ ? vu1_->totalInstr : 0), static_cast<unsigned long long>(dmaStats_.xgkicks));
    out += buf;
    std::snprintf(buf, sizeof buf, " | gs packets=%llu prims=%llu pixels=%llu uploads=%llu",
                  static_cast<unsigned long long>(gs_.stats.packets), static_cast<unsigned long long>(gs_.stats.prims),
                  static_cast<unsigned long long>(gs_.stats.pixels), static_cast<unsigned long long>(gs_.stats.uploads));
    out += buf;
    std::snprintf(buf, sizeof buf, " [pt=%llu ln=%llu tri=%llu strip=%llu fan=%llu spr=%llu]",
                  (unsigned long long)gs_.stats.primsByType[0], (unsigned long long)(gs_.stats.primsByType[1] + gs_.stats.primsByType[2]),
                  (unsigned long long)gs_.stats.primsByType[3], (unsigned long long)gs_.stats.primsByType[4],
                  (unsigned long long)gs_.stats.primsByType[5], (unsigned long long)gs_.stats.primsByType[6]);
    out += buf;
    char big[200];
    std::snprintf(big, sizeof big, "\ngs display: pmode=%llX smode2=%llX dispfb1=%llX display1=%llX dispfb2=%llX display2=%llX",
                  (unsigned long long)gsPriv_[0], (unsigned long long)gsPriv_[2], (unsigned long long)gsPriv_[7],
                  (unsigned long long)gsPriv_[8], (unsigned long long)gsPriv_[9], (unsigned long long)gsPriv_[10]);
    out += big;
    out += gs_.describe();
    return out;
}

} // namespace ps2
