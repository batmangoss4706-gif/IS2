// Controllers: what a game gets to see of them (a second one, how hard buttons are pressed), what it does to their
// motors, through the built-in driver and packet by packet; and how long a field lasts with either kind of picture.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>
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

// One call to the controller service, as libpad 4 makes it.
static uint32_t pad(System& s, std::vector<uint32_t> words) {
    words.resize(32);
    s.lastRpcPayload_.assign(reinterpret_cast<uint8_t*>(words.data()), reinterpret_cast<uint8_t*>(words.data() + words.size()));
    s.bus_.write32(0x700000 + 12, 0xDEAD);
    CHECK(s.iopRpcCall(0x80000100, 1, 0x700000, 128));
    return s.bus_.read32(0x700000 + 12);
}
static uint32_t pack(int a, int b, int c, int d) { return uint32_t(a & 255) | uint32_t(b & 255) << 8 | uint32_t(c & 255) << 16 | uint32_t(d & 255) << 24; }

int main(int argc, char** argv) {
    std::ifstream f(argc > 1 ? argv[1] : "tests/bin/fliptest.elf", std::ios::binary);
    const std::vector<uint8_t> elf((std::istreambuf_iterator<char>(f)), {});
    auto sys = std::make_unique<System>();
    System& s = *sys;
    std::string why;
    if (!s.loadElf(elf, &why)) { std::printf("%s\n", why.c_str()); return 2; }

    // ---- the built-in driver: two ports open, both set to analogue with pressure
    const uint32_t area[2] = {0x600000, 0x600100};
    for (uint32_t port = 0; port < 2; ++port) {
        CHECK(pad(s, {0x01, port, 0, 0, area[port]}) == 1);
        CHECK(pad(s, {0x06, port, 0, 1, 3}) == 1);
        CHECK(pad(s, {0x0A, port, 0, 0xFFF}) == 1);
    }
    auto now = [&](int port) { s.padUpdate(); const uint32_t at = area[port] + ((s.padFrame_ & 1) ? 128 : 0); return at; };
    s.padState = PadCross | PadR2; s.padAnalog = 0x11223344;
    s.pad2State = PadCircle; s.pad2Analog = 0x55667788;
    uint32_t at = now(0);
    CHECK(s.bus_.read8(at + 112) == 6); CHECK(s.bus_.read8(at + 1) == 0x79);
    CHECK(s.bus_.read32(at + 4) == 0x11223344);
    CHECK(s.bus_.read8(at + 8 + 6) == 0xFF);                 // cross, all the way
    CHECK(s.bus_.read8(at + 8 + 11) == 0xFF); CHECK(s.bus_.read8(at + 8 + 10) == 0);     // R2, L2
    at = now(1);
    CHECK(s.bus_.read8(at + 112) == 0);                      // nothing in the second port
    s.padPressure[0][9] = 0x40; s.padPressure[0][8] = 0x30;  // R2 a little; L2 isn't pressed at all
    at = now(0);
    CHECK(s.bus_.read8(at + 8 + 11) == 0x40); CHECK(s.bus_.read8(at + 8 + 10) == 0);
    s.pad2Connected = true;
    at = now(1);
    CHECK(s.bus_.read8(at + 112) == 6); CHECK(s.bus_.read8(at + 1) == 0x41);    // starts afresh: digital
    CHECK(pad(s, {0x06, 1, 0, 1, 3}) == 1);
    at = now(1);
    CHECK(s.bus_.read8(at + 1) == 0x73); CHECK(s.bus_.read32(at + 4) == 0x55667788);
    CHECK(s.bus_.read8(at + 3) == uint8_t(~(PadCircle >> 8)));

    // ---- motors: byte 0 drives the small one, byte 1 the big one, as games set it up
    CHECK(pad(s, {0x07, 0, 0, pack(1, 200, 0, 0), 0}) == 1);
    CHECK(s.padMotors[0] == 0);                              // nothing assigned yet
    CHECK(pad(s, {0x08, 0, 0, pack(0, 1, 255, 255), 0xFFFF}) == 1);
    CHECK(pad(s, {0x07, 0, 0, pack(1, 200, 9, 9), 0x0909}) == 1);
    CHECK(s.padMotors[0] == (0x100 | 200)); CHECK(s.padMotors[1] == 0);
    CHECK(pad(s, {0x07, 0, 0, 0, 0}) == 1); CHECK(s.padMotors[0] == 0);
    CHECK(pad(s, {0x08, 1, 0, pack(1, 0, 255, 255), 0xFFFF}) == 1);
    CHECK(pad(s, {0x07, 1, 0, pack(77, 0, 0, 0), 0}) == 1); CHECK(s.padMotors[1] == 77);
    CHECK(pad(s, {0x0E, 1, 0}) == 1); CHECK(s.padMotors[1] == 0);      // closed: still

    // ---- the same packet by packet, for games with a driver of their own
    DualShock2 ds;
    uint8_t r[21];
    auto send = [&](std::initializer_list<int> bytes, const uint8_t* presses = nullptr) {
        uint8_t c[21] = {};
        size_t n = 0;
        for (int b : bytes) c[n++] = uint8_t(b);
        const int32_t m = ds.motorsOf(c, sizeof c);
        ds.packet(c, sizeof c, r, sizeof r, PadCross | PadL2, 0x80808080, presses);
        return m;
    };
    CHECK(send({1, 0x42, 0, 1, 200}) == 0);
    CHECK(send({1, 0x43, 0, 1}) == -1);
    send({1, 0x44, 0, 1, 3}); send({1, 0x4D, 0, 0, 1, 0xFF, 0xFF, 0xFF, 0xFF}); send({1, 0x4F, 0, 0xFF, 0xFF, 3});
    CHECK(send({1, 0x42, 0, 1, 200}) == -1);                 // (still being set up)
    send({1, 0x43, 0, 0});
    CHECK(send({1, 0x42, 0, 1, 200}) == (0x100 | 200));
    CHECK(send({1, 0x42, 0, 0, 0}) == 0);
    uint8_t presses[12] = {}; presses[6] = 5; presses[10] = 99;
    send({1, 0x42, 0, 0, 0}, presses);
    CHECK(r[1] == 0x79); CHECK(r[9 + 6] == 5); CHECK(r[9 + 10] == 99); CHECK(r[9 + 7] == 0);
    send({1, 0x42, 0, 0, 0});
    CHECK(r[9 + 6] == 0xFF);

    // ---- how long a field lasts
    auto field = [&] { s.runFrame(); const uint64_t a = s.now(); for (int i = 0; i < 10; ++i) s.runFrame(); return (s.now() - a) / 10; };
    const uint64_t ntsc = field();
    s.gsCrt_[1] = 3;
    const uint64_t pal = field();
    CHECK(ntsc > 4'900'000 && ntsc < 4'940'000);
    CHECK(pal > 5'880'000 && pal < 5'920'000);
    CHECK(s.fieldRate() == 50.0);
    std::printf(bad ? "controllers: %d FAILED\n" : "controllers passed\n", bad);
    return bad ? 1 : 0;
}
