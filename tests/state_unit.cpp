// Save states: the files (packing, damage), and a program that is saved, loaded into another machine and goes on
// there exactly as it does here. Usage: state_unit PROGRAM.elf...
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include "ps2core/system.h"

using namespace ps2;

static int fails = 0;
static void check(bool ok, const char* what) { if (!ok) { ++fails; std::printf("FAILED: %s\n", what); } }

static std::vector<uint8_t> bytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

static void files() {
    const std::string path = "state_unit.tmp";
    uint32_t seed = 1;
    auto rnd = [&] { return seed = seed * 1664525u + 1013904223u; };
    for (int kind = 0; kind < 12; ++kind) {
        std::vector<uint8_t> in(kind == 0 ? 0 : kind < 4 ? static_cast<size_t>(kind) * 7 : (3u << 20) + rnd() % 5000);
        size_t i = 0;
        while (i < in.size()) {                                  // noise, runs and repeats in changing amounts
            const uint32_t what = kind == 4 ? 0 : kind == 5 ? 1 : (rnd() >> 16) % 3, n = 1 + (rnd() >> 12) % (kind < 8 ? 40 : 5000);
            const size_t back = i ? 1 + (rnd() >> 8) % std::min<size_t>(i, 70000) : 0;
            const uint8_t same = static_cast<uint8_t>(rnd() >> 24);
            for (uint32_t k = 0; k < n && i < in.size(); ++k, ++i)
                in[i] = what == 0 ? static_cast<uint8_t>(rnd() >> 24) : what == 1 || !back ? same : in[i - back];
        }
        StateInfo a, b; a.version = 3; a.programCrc = 0x1234; a.game = "SLUS-99999"; a.vblanks = 1ull << 40;
        std::vector<uint8_t> out;
        std::string why;
        check(writeStateFile(path, a, in, &why) && readStateFile(path, &b, &out, &why) && in == out, "a state comes back as it was");
        check(b.version == 3 && b.programCrc == 0x1234 && b.game == a.game && b.vblanks == a.vblanks && b.size == in.size(), "so does what is known about it");
        if (kind != 9) continue;
        const std::vector<uint8_t> good = bytes(path);
        for (int k = 0; k < 300; ++k) {                          // any damage is noticed (or doesn't matter)
            std::vector<uint8_t> hurt = good;
            if (k & 1) hurt.resize(rnd() % hurt.size());
            else for (int n = 0; n <= k % 5; ++n) hurt[72 + rnd() % (hurt.size() - 72)] ^= static_cast<uint8_t>(1 + (rnd() >> 24) % 255);
            std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(hurt.data()), static_cast<std::streamsize>(hurt.size()));
            if (readStateFile(path, &b, &out, &why)) check(out == in, "a damaged state isn't taken for a good one");
        }
    }
    std::remove(path.c_str());
    StateInfo none;
    check(!readStateInfo(path, &none), "no file, no state");
}

struct Machine {
    System sys;
    std::string said;
    explicit Machine(const std::vector<uint8_t>& elf) {
        sys.setVuThread(false);                                  // (when the drawing threads report back isn't the same each time)
        sys.onLog = [this](const std::string& s) { if (s[0] != '[') said += s; };
        std::string why;
        if (!sys.loadElf(elf, &why)) { std::printf("%s\n", why.c_str()); std::exit(1); }
        said.clear();
    }
    void run(int frames) { for (int i = 0; i < frames && !sys.halted(); ++i) sys.runFrame(); }
};

static void program(const std::string& path) {
    const std::vector<uint8_t> elf = bytes(path);
    std::printf("%s\n", path.c_str());
    for (int at : {1, 2, 7, 30}) {
        auto a = std::make_unique<Machine>(elf), b = std::make_unique<Machine>(elf);
        a->run(at);
        std::vector<uint8_t> state;
        if (a->sys.halted()) break;                              // it was over before
        check(a->sys.saveSnapshot(state), "a state can be made");
        b->run(3);                                               // whatever the other one was doing
        b->sys.padState = a->sys.padState.load();
        std::string why;
        check(b->sys.loadSnapshot(state, &why), why.c_str());
        a->said.clear(); b->said.clear();
        a->run(25); b->run(25);
        check(a->said == b->said, "both print the same from there on");
        check(a->sys.bus().ram == b->sys.bus().ram && a->sys.bus().iopRam == b->sys.bus().iopRam, "and have the same in their memory");
        check(a->sys.gsVram() == b->sys.gsVram() && a->sys.instructionCount() == b->sys.instructionCount() && a->sys.halted() == b->sys.halted(), "and draw the same");
        // Version 1 ended before the places of the smaller textures and what follows (56 bytes): it still loads.
        // Version 2 ended before the name of the disc (here: none, only its length).
        const size_t name = 8;
        std::vector<uint8_t> first(state.begin(), state.end() - 56 - name), second(state.begin(), state.end() - name);
        auto d = std::make_unique<Machine>(elf);
        StateInfo old = a->sys.stateInfo(); old.version = 1;
        check(d->sys.fitsGame(old, &why) && d->sys.loadSnapshot(first, &why), "a state of the first version can still be loaded");
        auto e = std::make_unique<Machine>(elf);
        check(e->sys.loadSnapshot(second, &why) && e->sys.wantsDisc().empty(), "and one of the second");
        // What doesn't fit is refused, not half used without a word.
        std::vector<uint8_t> cut(state.begin(), state.end() - 100);
        auto c = std::make_unique<Machine>(elf);
        check(!c->sys.loadSnapshot(cut, &why) && c->sys.halted(), "a state that ends too early stops the machine");
        StateInfo i = a->sys.stateInfo();
        check(c->sys.fitsGame(i, &why), "a state of this program fits");
        i.version += 1; check(!c->sys.fitsGame(i, &why), "one of another version doesn't");
        i.version -= 1; i.game = "SLES-1"; check(!c->sys.fitsGame(i, &why), "nor one of another game");
    }
}

int main(int argc, char** argv) {
    files();
    for (int i = 1; i < argc; ++i) program(argv[i]);
    std::printf(fails ? "%d checks failed\n" : "save states: all checks passed\n", fails);
    return fails ? 1 : 0;
}
