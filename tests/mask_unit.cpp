// Which bits of a pixel the frame's mask keeps, and answers from the IOP that must not run into each other.
#include <algorithm>
#include <atomic>
#include <array>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#define private public
#include "ps2core/system.h"
#undef private

using ps2::GS;
static int fails = 0;
static void check(bool ok, const char* what) { if (!ok) { ++fails; std::printf("FAILED: %s\n", what); } }

// One colour over a buffer full of ones or zeros.
static uint32_t drawn(uint32_t psm, uint32_t mask, uint32_t before, uint32_t color) {
    GS gs;
    std::fill(gs.vram.begin(), gs.vram.end(), before);
    gs.writeReg(0x1A, 1);
    gs.writeReg(0x4C, 1ull << 16 | static_cast<uint64_t>(psm) << 24 | static_cast<uint64_t>(mask) << 32);
    gs.writeReg(0x4E, 1ull << 32);
    gs.writeReg(0x47, 1ull << 16 | 1ull << 17);
    gs.writeReg(0x40, 63ull << 16 | 63ull << 48);
    gs.writeReg(0x00, 6);
    gs.writeReg(0x01, color);
    gs.writeReg(0x05, 0);
    gs.writeReg(0x05, 512ull | 512ull << 16);
    gs.finishDrawing();
    return gs.vram[0];
}

int main() {
    // 32 bits: as it stands there.
    check(drawn(0x00, 0x00FF00F0, 0, 0xFFFFFFFF) == 0xFF00FF0F, "32 bits");
    // 16 bits: the mask still speaks of eight bits for each part; those that a part has count.
    for (uint32_t psm : {0x02u, 0x0Au}) {
        check(drawn(psm, 0, 0, 0xFFFFFFFF) == 0xFFFFFFFF, "16 bits, all of it");
        check(drawn(psm, 0x00003FFF, 0, 0xFFFFFFFF) == 0xFF00FF00, "16 bits, the upper byte (Hulk's glow)");
        check(drawn(psm, 0xFFFF0000, 0, 0xFFFFFFFF) == 0x03FF03FF, "16 bits, red and green");
        check(drawn(psm, 0x00000007, 0, 0xFFFFFFFF) == 0xFFFFFFFF, "16 bits, a mask of bits there are none of");
        check(drawn(psm, 0x80000000, 0xFFFFFFFF, 0) == 0x80008000, "16 bits, alpha kept");
        check(drawn(psm, 0x000000F8, 0xFFFFFFFF, 0) == 0x001F001F, "16 bits, red kept");
    }

    // Two answers of the IOP and a game that is still copying the first when the second is there.
    auto s = std::make_unique<ps2::System>();
    s->eeCmdBuffer_ = 0x100000;
    auto lies = [&] { return s->bus_.read32(0x100000 + 16); };
    s->queueIopReply(0x80000008, {1});
    s->queueIopReply(0x80000008, {2});
    s->queueIopReply(0x80000008, {3});
    s->processIopReplies();
    check(lies() == 1, "the first answer");
    s->processIopReplies();
    check(lies() == 1, "the second waits for the interrupt");
    s->userCalls_.emplace_back();                              // the game's handler runs
    s->dmacStat_ &= ~(1u << 5);
    s->processIopReplies();
    check(lies() == 1 && s->sif0Held == 1, "and until the first has been copied");
    s->builtinSyscall(s->cpu_, 0x78);
    s->processIopReplies();
    check(lies() == 2, "then it comes");
    s->dmacStat_ &= ~(1u << 5);
    s->userCalls_.clear();
    s->processIopReplies();
    check(lies() == 3, "a handler that never says so is through when it is through");
    std::printf("mask_unit: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
