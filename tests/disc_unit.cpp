// Changing the disc while a game runs: what the game sees of the drive's door through both of its libraries, that the
// new disc is the one that is read, and that a save state knows which disc it was made with.
// Usage: disc_unit ONE.iso OTHER.iso
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#define private public
#include "ps2core/system.h"
#undef private
using namespace ps2;

static int bad = 0;
#define CHECK(x) do { if (!(x)) { ++bad; std::printf("line %d: %s\n", __LINE__, #x); } } while (0)

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    auto sys = std::make_unique<System>();
    System& s = *sys;
    std::string why;
    if (!s.bootDisc(argv[1], &why)) { std::printf("%s\n", why.c_str()); return 2; }
    s.halted_ = false;
    const uint32_t answer = 0x700000;
    auto cd = [&](uint32_t sid, uint32_t fn, std::vector<uint32_t> in = {}) {
        in.resize(8);
        s.lastRpcPayload_.assign(reinterpret_cast<uint8_t*>(in.data()), reinterpret_cast<uint8_t*>(in.data() + in.size()));
        for (uint32_t i = 0; i < 16; i += 4) s.bus_.write32(answer + i, 0xDEAD);
        CHECK(s.cdService(sid, fn, answer, 16));
        return s.bus_.read32(answer);
    };
    auto type = [&] { return cd(0x80000593, 3); };
    auto opened = [&] { cd(0x80000593, 5, {2}); return s.bus_.read32(answer + 4); };
    auto status = [&] { return cd(0x80000593, 12); };
    auto ready = [&] { return cd(0x8000059A, 1, {1}); };
    auto read = [&](uint32_t lsn) { cd(0x80000595, 1, {lsn, 1, 0x710000, 0, 0, 0}); return cd(0x80000593, 4); };
    auto pass = [&](double seconds) { s.cpu_.instructionCount += static_cast<uint64_t>(seconds * 294912000); s.iopTick(); };

    const std::string first = s.discLabel();
    const uint32_t kind = type();
    CHECK(kind == 0x12 || kind == 0x14); CHECK(opened() == 0); CHECK(status() == 0x0A); CHECK(ready() == 2); CHECK(read(16) == 0);
    std::vector<uint8_t> state;
    CHECK(s.saveSnapshot(state));

    CHECK(!s.changeDisc("/nowhere.iso", false, &why) && !why.empty()); CHECK(type() == kind);     // nothing has changed
    CHECK(s.changeDisc(argv[2], false, &why));
    CHECK(type() == 0); CHECK(status() == 1); CHECK(ready() == 6); CHECK(read(16) == 0x13);
    CHECK(opened() == 1); CHECK(opened() == 0);                 // told once
    CHECK(!s.snapshotReady());
    s.lastRpcPayload_.assign(32, 0);
    const double wait = s.cdCommandSeconds(0x8000059A, 1);      // "wait until it is ready"
    CHECK(wait > 1.9 && wait < 2.3);
    pass(1.0); CHECK(type() == 0);
    pass(0.6); CHECK(type() == 1); CHECK(ready() == 6);
    pass(0.7); CHECK(type() == kind); CHECK(ready() == 2); CHECK(status() == 0x0A); CHECK(read(16) == 0); CHECK(s.snapshotReady());
    CHECK(s.discLabel() != first);
    DiscFile f;
    CHECK(s.iso_->find("GAME/MAIN.ELF", &f));
    CHECK(s.iopk_->discType == kind);
    CHECK(s.cdCommandSeconds(0x8000059A, 1) < 0);

    // The state is from the time before.
    CHECK(s.loadSnapshot(state, &why)); CHECK(s.wantsDisc() == first);
    CHECK(s.changeDisc(argv[1], true, &why)); CHECK(s.wantsDisc().empty()); CHECK(s.discLabel() == first); CHECK(type() == kind); CHECK(opened() == 0);
    CHECK(s.loadSnapshot(state, &why)); CHECK(s.wantsDisc().empty());
    // Loaded while the door is open: the new disc is in at once.
    CHECK(s.changeDisc(argv[2], false, &why)); CHECK(s.loadSnapshot(state, &why)); CHECK(type() == kind); CHECK(s.wantsDisc() == first);
    std::printf(bad ? "changing discs: %d FAILED\n" : "changing discs passed\n", bad);
    return bad ? 1 : 0;
}
