// Memory card self-test: make a folder, write a file, list it, read it back, delete it.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include "ps2core/memcard.h"
#include "ps2core/sio2.h"

static int fails = 0;
static void check(bool ok, const char* what) { if (!ok) { std::printf("FAILED: %s\n", what); ++fails; } }
static std::vector<uint8_t> ee(1 << 20);
static void p32(std::vector<uint8_t>& v, size_t o, uint32_t x) { if (v.size() < o + 4) v.resize(o + 4); std::memcpy(&v[o], &x, 4); }
static std::vector<uint8_t> nameParam(int port, uint32_t flags, uint32_t maxent, uint32_t table, const char* name) {
    std::vector<uint8_t> v(20 + 1024);
    p32(v, 0, port); p32(v, 8, flags); p32(v, 12, maxent); p32(v, 16, table);
    std::strcpy(reinterpret_cast<char*>(&v[20]), name);
    return v;
}
static std::vector<uint8_t> desc(int fd, int port, uint32_t size, uint32_t offset, uint32_t origin, uint32_t buffer, uint32_t param) {
    std::vector<uint8_t> v(48);
    p32(v, 0, fd); p32(v, 4, port); p32(v, 12, size); p32(v, 16, offset); p32(v, 20, origin); p32(v, 24, buffer); p32(v, 28, param);
    return v;
}
static int32_t call(ps2::MemoryCards& mc, uint32_t fn, const std::vector<uint8_t>& in) {
    std::vector<uint8_t> out(16);
    if (!mc.call(fn, in, out)) return -9999;
    int32_t r; std::memcpy(&r, out.data(), 4); return r;
}
// The same card on the wire, for games with a card driver of their own.
static void raw(const std::string& file) {
    using ps2::RawCard;
    uint8_t sum[3];
    std::vector<uint8_t> all(128, 0);
    RawCard::ecc(all.data(), sum);
    check(sum[0] == 0x77 && sum[1] == 0x7F && sum[2] == 0x7F, "check bytes of an empty piece");
    for (int i = 0; i < 128; ++i) all[i] = static_cast<uint8_t>((0xB4 + i) * 7 + 2);
    RawCard::ecc(all.data(), sum);
    check(sum[0] == 0x07 && sum[1] == 0x27 && sum[2] == 0x58, "and as a game's own driver works them out");
    ps2::Sio2 port;
    std::string card = file;
    port.cardFile = [&](int slot) { return slot == 0 ? card : std::string(); };
    // Commands in blocks of 0x90 bytes, as drivers send them by DMA; answers the same way.
    std::vector<std::vector<uint8_t>> list;
    auto run = [&](uint32_t where = 2) {
        std::vector<uint8_t> in(list.size() * 0x90);
        std::memset(port.send3, 0, sizeof port.send3);
        for (size_t i = 0; i < list.size(); ++i) {
            const uint32_t n = static_cast<uint32_t>(list[i].size());
            port.send3[i] = where | 0x40 | n << 8 | n << 18;
            std::memcpy(&in[i * 0x90], list[i].data(), n);
        }
        port.clearFifos(); port.blocksIn(0x90);
        for (uint8_t b : in) port.push(b);
        port.transfer();
        std::vector<uint8_t> out(in.size());
        for (uint32_t i = 0; i < out.size(); ++i) out[i] = port.inBlocks(i, 0x90);
        list.clear();
        return out;
    };
    auto address = [&](uint8_t cmd, uint32_t page) {
        const uint8_t a = static_cast<uint8_t>(page), b = static_cast<uint8_t>(page >> 8);
        list.push_back({0x81, cmd, a, b, 0, 0, static_cast<uint8_t>(a ^ b), 0, 0});
    };
    auto read = [&](uint8_t n) { list.emplace_back(n + 6u); list.back()[0] = 0x81; list.back()[1] = 0x43; list.back()[2] = n; };
    list.push_back({0x81, 0x11, 0, 0});
    check(run(3)[3] == 0xFF && (port.recv1 & 0xF0000), "nothing in the second slot");
    list.push_back({0x81, 0x27, 0x5A, 0, 0}); list.push_back({0x81, 0x28, 0, 0, 0});
    std::vector<uint8_t> r = run();
    check(r[3] == 0x2B && r[4] == 0x55 && r[0x90 + 3] == 0x5A && !(port.recv1 & 0xF0000), "a card, and how it ends its answers");
    address(0x23, 0); read(128);
    r = run();
    check(std::memcmp(&r[0x90 + 4], "Sony PS2 Memory Card Format 1.2.0.0", 35) == 0 && r[0x90 + 133] == 0x5A, "it is formatted");
    std::vector<uint8_t> write(134);
    write[0] = 0x81; write[1] = 0x42; write[2] = 128;
    for (int i = 0; i < 128; ++i) write[3 + i] = all[i];
    address(0x21, 0x1005); list.push_back({0x81, 0x82, 0, 0});
    address(0x22, 0x1005); list.push_back(write); list.push_back(write); list.push_back({0x81, 0x81, 0, 0});
    run();
    ps2::Sio2 again;
    again.cardFile = port.cardFile;
    std::swap(port, again);                                  // another run of the app
    address(0x23, 0x1005); read(128); read(128); read(128);
    r = run();
    check(std::memcmp(&r[0x90 + 4], all.data(), 128) == 0 && std::memcmp(&r[0x120 + 4], all.data(), 128) == 0 && r[0x1B0 + 4] == 0xFF, "what was written is still there");
    address(0x21, 0x1000); list.push_back({0x81, 0x82, 0, 0});
    address(0x23, 0x1005); read(128);
    r = run();
    check(r[0x1B0 + 4] == 0xFF && r[0x1B0 + 100] == 0xFF, "a block is erased as a whole");
}

int main() {
    const std::string root = (std::filesystem::temp_directory_path() / "ps2mc_test").string();
    std::filesystem::remove_all(root);
    ps2::MemoryCards mc;
    mc.root = root;
    mc.eeMemory = [](uint32_t a, uint32_t n) -> uint8_t* { return a + n <= ee.size() ? &ee[a] : nullptr; };
    check(call(mc, 0x01, desc(0, 0, 1, 1, 1, 0, 0x1000)) == -1, "first get info says new card");
    check(call(mc, 0x01, desc(0, 0, 1, 1, 1, 0, 0x1000)) == 0, "second get info ok");
    check(call(mc, 0x01, desc(0, 1, 1, 1, 1, 0, 0x1000)) == -10, "slot 2 empty");
    check(call(mc, 0x02, nameParam(0, 0x40, 0, 0, "/BASLUS-21355")) == 0, "mkdir");
    const int fd = call(mc, 0x02, nameParam(0, 0x203, 0, 0, "/BASLUS-21355/SAVE.DAT"));
    check(fd > 0, "open for writing");
    const char* text = "hello memory card, this is a save file!";   // 39 bytes: 7 head bytes + 32 from buffer
    std::vector<uint8_t> w = desc(fd, 0, 32, 0, 7, 0x2000, 0);
    w.resize(48);
    std::memcpy(&w[32], text, 7);
    std::memcpy(&ee[0x2000], text + 7, 32);
    check(call(mc, 0x06, w) == 39, "write 39 bytes");
    check(call(mc, 0x03, desc(fd, 0, 0, 0, 0, 0, 0)) == 0, "close");
    const int fd2 = call(mc, 0x02, nameParam(0, 1, 0, 0, "/BASLUS-21355/SAVE.DAT"));
    check(fd2 > 0, "open for reading");
    check(call(mc, 0x05, desc(fd2, 0, 100, 0, 0, 0x3000, 0x4000)) == 39, "read 39 bytes");
    check(std::memcmp(&ee[0x3000], text, 39) == 0, "read data matches");
    check(call(mc, 0x0D, nameParam(0, 0, 8, 0x5000, "/BASLUS-21355/*")) == 3, "getdir lists . .. SAVE.DAT");
    check(std::strcmp(reinterpret_cast<char*>(&ee[0x5000 + 2 * 64 + 32]), "SAVE.DAT") == 0, "getdir name");
    check(call(mc, 0x0D, nameParam(0, 0, 8, 0x5000, "/*")) == 1, "root lists the save folder");
    check(call(mc, 0x0D, nameParam(0, 0, 8, 0x5000, "/BASLUS-20909/*")) == -4, "a folder that isn't there");
    check(call(mc, 0x0D, nameParam(0, 0, 8, 0x5000, "/BASLUS-20909")) == 0, "no such name in the root");
    check(call(mc, 0x0D, nameParam(0, 0, 2, 0x5000, "/BASLUS-21355/*")) == 2 && call(mc, 0x0D, nameParam(0, 1, 2, 0x5000, "/BASLUS-21355/*")) == 1 &&
          std::strcmp(reinterpret_cast<char*>(&ee[0x5000 + 32]), "SAVE.DAT") == 0 && call(mc, 0x0D, nameParam(0, 1, 2, 0x5000, "/BASLUS-21355/*")) == 0, "a list in two parts");
    // The same through the numbers of the early libraries, which also have a smaller block for extra answers.
    ee[0x6000 + 48] = 0xAA;
    check(call(mc, 0x78, desc(0, 0, 1, 1, 1, 0, 0x6000)) == 0 && ee[0x6000] == 2 && ee[0x6000 + 48] == 0xAA, "early get info");
    const int early = call(mc, 0x71, nameParam(0, 1, 0, 0, "/BASLUS-21355/SAVE.DAT"));
    std::memset(&ee[0x3000], 0, 64);
    check(early > 0 && call(mc, 0x75, desc(early, 0, 0, 6, 0, 0, 0)) == 6 && call(mc, 0x73, desc(early, 0, 100, 0, 0, 0x3000, 0x4000)) == 33, "early open, seek, read");
    check(std::memcmp(&ee[0x3000], text + 6, 33) == 0 && call(mc, 0x72, desc(early, 0, 0, 0, 0, 0, 0)) == 0, "early data, close");
    check(call(mc, 0x76, nameParam(0, 0, 8, 0x5000, "/BASLUS-21355/*")) == 3 && call(mc, 0x70, desc(0, 0, 0, 0, 0, 0, 0)) == 0, "early getdir, init");
    // Midnight Club 3 only saves over a save whose folder date is still the one it saw when
    // loading (or after its last save): the date moves when something is written, never else.
    const std::string host = root + "/slot1/BASLUS-21355/SAVE.DAT";
    auto folderDate = [&]() {
        call(mc, 0x0D, nameParam(0, 0, 1, 0x6000, "/BASLUS-21355"));
        return std::string(reinterpret_cast<char*>(&ee[0x6008]), 8);
    };
    const auto now = std::filesystem::last_write_time(host);
    std::filesystem::last_write_time(host, now - std::chrono::hours(50));
    const std::string loaded = folderDate();
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    check(folderDate() == loaded, "folder date stays while nothing is written");
    const int fd3 = call(mc, 0x02, nameParam(0, 3, 0, 0, "/BASLUS-21355/SAVE.DAT"));
    w = desc(fd3, 0, 4, 0, 0, 0x2000, 0); w.resize(48);
    check(call(mc, 0x06, w) == 4, "write into it again");
    call(mc, 0x03, desc(fd3, 0, 0, 0, 0, 0, 0));
    const std::string saved = folderDate();
    check(saved != loaded, "folder date moves when it is written");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    check(folderDate() == saved, "and stays again after that");
    check(call(mc, 0x0F, nameParam(0, 0, 0, 0, "/BASLUS-21355")) == -6, "can't delete a non-empty folder");
    check(call(mc, 0x0F, nameParam(0, 0, 0, 0, "/BASLUS-21355/SAVE.DAT")) == 0, "delete file");
    check(call(mc, 0x02, nameParam(0, 1, 0, 0, "/BASLUS-21355/SAVE.DAT")) == -4, "deleted file is gone");
    raw(mc.rawFile(0));
    check(std::filesystem::exists(root + "/slot1/.card.ps2") && call(mc, 0x0D, nameParam(0, 0, 8, 0x5000, "/*")) == 1, "that file isn't one of the saves");
    std::filesystem::remove_all(root);
    std::printf(fails ? "memcard test FAILED\n" : "memcard test passed\n");
    return fails ? 1 : 0;
}
