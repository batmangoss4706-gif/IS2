// Memory card self-test: make a folder, write a file, list it, read it back, delete it.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include "ps2core/memcard.h"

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
int main() {
    const std::string root = (std::filesystem::temp_directory_path() / "ps2mc_test").string();
    std::filesystem::remove_all(root);
    ps2::MemoryCards mc;
    mc.root = root;
    mc.eeMemory = [](uint32_t a, uint32_t n) -> uint8_t* { return a + n <= ee.size() ? &ee[a] : nullptr; };
    int fails = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FAILED: %s\n", what); ++fails; } };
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
    std::filesystem::remove_all(root);
    std::printf(fails ? "memcard test FAILED\n" : "memcard test passed\n");
    return fails ? 1 : 0;
}
