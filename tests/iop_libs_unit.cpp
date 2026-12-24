// Runs tests/iop/libs.irx on the recreated IOP: message boxes, memory pools, heaps, alarms,
// vertical blank handlers, disc callbacks and streaming.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "ps2core/iop_kernel.h"

int main(int argc, char** argv) {
    std::ifstream f(argc > 1 ? argv[1] : "tests/iop/libs.irx", std::ios::binary);
    const std::vector<uint8_t> irx((std::istreambuf_iterator<char>(f)), {});
    if (irx.empty()) { std::printf("can't read the module\n"); return 2; }
    std::vector<uint8_t> ram(2 * 1024 * 1024);
    ps2::IopKernel k(ram);
    std::string log;
    k.log = [&](const std::string& s) { log += s; };
    k.readSectors = [](uint32_t lsn, uint32_t n, uint8_t* out) {          // every word of a sector is its number
        if (lsn >= 0x100000) return false;
        for (uint32_t i = 0; i < n * 512; ++i) { const uint32_t v = lsn + i / 512; std::memcpy(out + i * 4, &v, 4); }
        return true;
    };
    k.sio2.readPad = [](int port, uint32_t& buttons, uint32_t& sticks) {  // Start and Cross held
        buttons = 0x4008; sticks = 0x44332211;
        return port == 0;
    };
    k.tableOfContents = [] { return std::vector<uint8_t>(2064, 0x55); };
    int32_t result = -1;
    if (!k.loadModule("LIBS.IRX", irx, "", [&](int32_t, int32_t r) { result = r; })) { std::printf("%s", log.c_str()); return 1; }
    k.run(36864000ull * 2);                                               // two seconds
    // Two calls to a server that fetches its own requests, the second while the first still runs.
    uint32_t answers[2] = {};
    for (uint32_t i = 0; i < 2; ++i)
        k.rpcCall(0x1234, 5 + i, {7, 0, 0, 0}, 4, [&, i](const std::vector<uint8_t>& r) { std::memcpy(&answers[i], r.data(), 4); });
    k.run(36864 * 20);
    const bool served = answers[0] == 5011 && answers[1] == 6011;
    if (!served) std::printf("server: %u %u\n", answers[0], answers[1]);
    const bool ok = served && result == 0 && log.find("libraries ok") != std::string::npos;
    if (!ok) std::printf("%s%s\n", log.c_str(), k.describe().c_str());
    std::printf("iop library test %s\n", ok ? "passed" : "FAILED");
    return ok ? 0 : 1;
}
