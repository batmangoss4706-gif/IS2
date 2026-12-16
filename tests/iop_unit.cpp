// IOP CPU test: runs tests/iop/cputest.bin (MIPS I, linked at 0x10000) and checks
// the results it stores at 0x1000.
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <vector>
#include "ps2core/iop.h"

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "tests/iop/cputest.bin";
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> prog((std::istreambuf_iterator<char>(f)), {});
    if (prog.empty()) { std::printf("can't read %s\n", path); return 2; }
    std::vector<uint8_t> ram(2 * 1024 * 1024);
    std::copy(prog.begin(), prog.end(), ram.begin() + 0x10000);
    ps2::IopCpu cpu(ram);
    bool done = false;
    cpu.onSyscall = [&](uint32_t code) { if (code == 0x1234) { done = true; cpu.stop(); } return true; };
    cpu.jump(0x80010000);
    cpu.run(10000);
    if (!done) { std::printf("program didn't finish (pc %08X)\n", cpu.pc); return 1; }
    const uint32_t expect[] = {7, 0x11223344, 5, 0x04030201, static_cast<uint32_t>(-3), static_cast<uint32_t>(-1),
                               18, 0xDD000000, 0x00AABBCC, static_cast<uint32_t>(-4), 0};
    bool ok = true;
    for (size_t i = 0; i < sizeof expect / 4; ++i) {
        const uint32_t got = cpu.read32(0x1000 + static_cast<uint32_t>(i) * 4);
        if (got != expect[i]) { std::printf("result %zu: got %08X want %08X\n", i, got, expect[i]); ok = false; }
    }
    std::printf("iop cpu test %s\n", ok ? "passed" : "FAILED");
    return ok ? 0 : 1;
}
