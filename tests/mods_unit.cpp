// Patches and codes.
//   mods_unit                                     its own small cases
//   mods_unit game patch expected [patch expected]...   patches made with other tools
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "ps2core/mods.h"
#include "ps2core/packed.h"

using namespace ps2;
static int failed = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

static std::vector<uint8_t> load(const std::string& p) { PlainFile f(p, false); std::vector<uint8_t> v(f.ok() ? static_cast<size_t>(f.size()) : 0); if (!v.empty()) f.read(0, v.data(), v.size()); return v; }
static void save(const std::string& p, const std::vector<uint8_t>& v) { PlainFile f(p, true); f.write(0, v.data(), v.size()); f.close(); }
static void add(std::vector<uint8_t>& v, const void* d, size_t n) { v.insert(v.end(), static_cast<const uint8_t*>(d), static_cast<const uint8_t*>(d) + n); }
static void num(std::vector<uint8_t>& v, uint64_t x, int n) { for (int k = 0; k < n; ++k) v.push_back(static_cast<uint8_t>(x >> (8 * k))); }

static void patches(const std::string& dir) {
    std::vector<uint8_t> game(200000);
    uint32_t r = 1; for (auto& b : game) { r = r * 1664525 + 1013904223; b = static_cast<uint8_t>(r >> 24); }
    save(dir + "/mt_game.iso", game);
    std::string why;
    {   // PPF 3 with a check and undo data
        std::vector<uint8_t> p; add(p, "PPF30\x02", 6); p.resize(56, ' '); p.push_back(0); p.push_back(1); p.push_back(1); p.push_back(0);
        add(p, &game[0x9320], 1024);
        num(p, 100, 8); p.push_back(3); add(p, "abc", 3); add(p, &game[100], 3);
        num(p, 199990, 8); p.push_back(10); add(p, "0123456789", 10); add(p, &game[199990], 10);
        add(p, "@BEGIN_FILE_ID.DIZ hello", 24);
        save(dir + "/mt Three.ppf", p);
        CHECK(modKind(dir + "/mt Three.ppf") == "PPF");
        const std::string made = applyPatch(dir + "/mt Three.ppf", dir + "/mt_game.iso", dir, nullptr, &why);
        CHECK(made == dir + "/mt Three.iso");
        auto want = game; std::memcpy(&want[100], "abc", 3); std::memcpy(&want[199990], "0123456789", 10);
        CHECK(load(made) == want);
        CHECK(load(dir + "/mt_game.iso") == game);           // left alone
        // The result isn't the game it was made for? (It is, but for the checked part.)
        auto other = game; other[0x9400] ^= 1; save(dir + "/mt_other.iso", other);
        CHECK(applyPatch(dir + "/mt Three.ppf", dir + "/mt_other.iso", dir, nullptr, &why).empty() && why.find("different copy") != std::string::npos);
        CHECK(!PlainFile(dir + "/mt Three 2.iso", false).ok());                              // nothing left behind
        p.resize(p.size() - 40); save(dir + "/mt_cut.ppf", p);
        CHECK(applyPatch(dir + "/mt_cut.ppf", dir + "/mt_game.iso", dir, nullptr, &why).empty() && why.find("damaged") != std::string::npos);
        CHECK(applyPatch(dir + "/mt Three.ppf", dir + "/mt_game.iso", dir, [](uint64_t, uint64_t) { return false; }, &why).empty() && why == "stopped");
        removePlainFile(made);
    }
    {   // PPF 1
        std::vector<uint8_t> p; add(p, "PPF10", 5); p.push_back(0); p.resize(56, ' ');
        num(p, 5, 4); p.push_back(1); p.push_back('x');
        save(dir + "/mt_one.ppf", p);
        const std::string made = applyPatch(dir + "/mt_one.ppf", dir + "/mt_game.iso", dir, nullptr, &why);
        auto want = game; want[5] = 'x';
        CHECK(load(made) == want); removePlainFile(made);
    }
    {   // IPS: bytes, and a run
        std::vector<uint8_t> p; add(p, "PATCH", 5);
        add(p, "\x01\x00\x00\x00\x02hi", 7); add(p, "\x00\x00\x10\x00\x00\x00\x40z", 8); add(p, "EOF", 3);
        save(dir + "/mt_i.ips", p);
        const std::string made = applyPatch(dir + "/mt_i.ips", dir + "/mt_game.iso", dir, nullptr, &why);
        auto want = game; std::memcpy(&want[0x10000], "hi", 2); std::memset(&want[16], 'z', 64);
        CHECK(load(made) == want); removePlainFile(made);
    }
    {   // VCDIFF by hand: add "ab", run of 5 'c', copy 10 from the game at 1000, copy overlapping itself
        std::vector<uint8_t> inst{1 + 2, 0, 5, 19 + 7, 19, 12}, data{'a', 'b', 'c'}, addr{0, 0x88, 0x06};      // 1024 + 6 = here - 2 ... see below
        // segment: 1024 bytes at 1000. here for the last copy = 1024 + 17; address 1024 + 15 = 1039 -> two bytes repeated.
        addr = {0, static_cast<uint8_t>(0x80 | (1039 >> 7)), static_cast<uint8_t>(1039 & 127)};
        std::vector<uint8_t> d{29, 0, 3, 6, 3}; add(d, data.data(), 3); add(d, inst.data(), 6); add(d, addr.data(), 3);
        std::vector<uint8_t> p{0xD6, 0xC3, 0xC4, 0, 0, 1, 0x88, 0x00, static_cast<uint8_t>(0x80 | (1000 >> 7)), 1000 & 127, static_cast<uint8_t>(d.size())};
        add(p, d.data(), d.size());
        save(dir + "/mt_v.xdelta", p);
        CHECK(modKind(dir + "/mt_v.xdelta") == "xdelta");
        const std::string made = applyPatch(dir + "/mt_v.xdelta", dir + "/mt_game.iso", dir, nullptr, &why);
        std::vector<uint8_t> want{'a', 'b', 'c', 'c', 'c', 'c', 'c'}; add(want, &game[1000], 10);
        for (int k = 0; k < 12; ++k) want.push_back(want[want.size() - 2]);
        CHECK(load(made) == want); if (load(made) != want) std::printf("  %s, %zu bytes\n", why.c_str(), load(made).size());
        removePlainFile(made);
    }
    CHECK(modKind(dir + "/mt_game.iso").empty());
    for (const char* n : {"mt_game.iso", "mt_other.iso", "mt Three.ppf", "mt_cut.ppf", "mt_one.ppf", "mt_i.ips", "mt_v.xdelta"}) removePlainFile(dir + "/" + n);
}

static void codes() {
    const ModFile f = parsePnach("\xEF\xBB\xBFgametitle=A Game (SLUS-12345)\r\ncomment=hello\r\n"
        "patch=1,EE,00000100,word,11223344 // always\r\n"
        "patch=0,EE,00000104,short,5566\r\n"
        "[60 FPS]\r\nauthor=someone\r\ndescription=Runs at 60\r\npatch=1,EE,20000108,extended,AABBCCDD\r\n"
        "[Cheats\\Money]\r\npatch=1,EE,D0000100,extended,01103344\r\npatch=1,EE,20000200,extended,1\r\npatch=1,EE,20000204,extended,2\r\n"
        "[Empty]\r\n[Other]\r\npatch=2,IOP,00000010,byte,7F\r\npatch=1,EE,00000300,bytes,0102030405\r\npatch=1,EE,00000310,beword,01020304\r\nnonsense\r\npatch=1,EE,zz,word,1\r\n");
    CHECK(f.title == "A Game (SLUS-12345)"); CHECK(f.groups.size() == 4); CHECK(f.unknown == 2);
    if (f.groups.size() != 4) return;
    CHECK(f.groups[0].name.empty() && f.groups[0].codes.size() == 2 && f.groups[1].author == "someone" && f.groups[1].description == "Runs at 60" && f.groups[2].name == "Cheats/Money");
    std::vector<uint8_t> ram(0x1000), iop(0x100); int writes = 0;
    ModMemory m;
    m.at = [&](bool i, uint32_t a, uint32_t n) -> uint8_t* { auto& v = i ? iop : ram; return a + n <= v.size() ? &v[a] : nullptr; };
    m.changing = [&](bool, uint32_t, uint32_t) { ++writes; };
    auto w = [&](uint32_t a) { uint32_t v; std::memcpy(&v, &ram[a], 4); return v; };
    auto set = [&](uint32_t a, uint32_t v) { std::memcpy(&ram[a], &v, 4); };
    std::vector<ModCode> all; for (const auto& g : f.groups) all.insert(all.end(), g.codes.begin(), g.codes.end());
    runCodes(all, true, m);
    CHECK(w(0x100) == 0 && w(0x104) == 0x5566 && iop[0x10] == 0x7F);
    runCodes(all, false, m);
    // the condition (16 bits at 0x100 not 0x3344) fails: the next line only is left out
    CHECK(w(0x100) == 0x11223344 && w(0x108) == 0xAABBCCDD && w(0x200) == 0 && w(0x204) == 2);
    CHECK(ram[0x300] == 1 && ram[0x304] == 5 && ram[0x310] == 1 && ram[0x313] == 4);
    const int before = writes; runCodes(all, false, m); CHECK(writes == before);          // nothing changes: nothing is written
    auto run = [&](std::vector<std::pair<uint32_t, uint32_t>> lines) {
        std::vector<ModCode> c; for (auto& l : lines) { ModCode x; x.extended = true; x.addr = l.first; x.data = l.second; c.push_back(x); }
        runCodes(c, false, m);
    };
    run({{0x40000400, 0x00030002}, {10, 5}}); CHECK(w(0x400) == 10 && w(0x408) == 15 && w(0x410) == 20 && w(0x404) == 0);
    run({{0x50000400, 0x11}, {0x00000500, 0}}); CHECK(w(0x500) == 10 && ram[0x510] == 20);
    set(0x600, 0x700); set(0x710, 0x800);
    run({{0x60000600, 0x1234}, {0x00010001, 0x20}, {0x20000720 + 8, 9}}); CHECK(w(0x720) == 0x1234 && w(0x728) == 9);
    run({{0x60000600, 0x77}, {0x00020002, 0x10}, {0x30, 0}, {0x20000A00, 5}}); CHECK(w(0x830) == 0x77 && w(0xA00) == 5);
    set(0x900, 0xF0F0); run({{0x70000900, 0x0000000F}}); CHECK(w(0x900) == 0xF0FF);
    run({{0x70000900, 0x00300FFF}}); CHECK(w(0x900) == 0x00FF); run({{0x70000900, 0x005000F0}}); CHECK(w(0x900) == 0x000F);
    set(0x910, 250); run({{0x30000003, 0x910}}); CHECK(w(0x910) == 253); run({{0x30300010, 0x910}}); CHECK(w(0x910) == 237);
    run({{0x30400000, 0x910}, {1000, 0}}); CHECK(w(0x910) == 1237);
    set(0x920, 7); run({{0xE1020007, 0x00000920}, {0x20000924, 1}, {0x20000928, 1}, {0x2000092C, 1}}); CHECK(w(0x924) == 1 && w(0x92C) == 1);
    run({{0xE1020008, 0x00000920}, {0x20000924, 2}, {0x20000928, 2}, {0x2000092C, 2}}); CHECK(w(0x924) == 1 && w(0x928) == 1 && w(0x92C) == 2);
    run({{0xC0000920, 8}, {0x2000092C, 3}}); CHECK(w(0x92C) == 2);
    run({{0x20FFFFFC, 1}, {0x60000FF0, 1}, {0x00020001, 0x20}, {0x400FFFFC, 0x00100001}, {1, 1}});       // outside the memory, null pointer: nothing
    CHECK(programCrc({1, 0, 0, 0, 3, 0, 0, 0x80, 9}) == 0x80000002);
}

int main(int argc, char** argv) {
    const char* t = std::getenv("TMPDIR");
    const std::string dir = t && *t ? t : "/tmp";
    patches(dir); codes();
    for (int a = 2; a + 1 < argc; a += 2) {
        std::string why;
        const std::string made = applyPatch(argv[a], argv[1], dir, nullptr, &why);
        const bool ok = !made.empty() && load(made) == load(argv[a + 1]);
        ++checks; failed += !ok;
        std::printf("%s: %s\n", argv[a], ok ? "ok" : ("FAILED " + why).c_str());
        if (!made.empty()) removePlainFile(made);
    }
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
