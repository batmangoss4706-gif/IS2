// Loads IRX modules into the recreated IOP and runs them, printing what they do.
// usage: iop_modules [--cycles N] [--call SID FN HEXPAYLOAD RECV] mod1.irx [args] mod2.irx ...
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "ps2core/iop_kernel.h"

int main(int argc, char** argv) {
    std::vector<uint8_t> ram(2 * 1024 * 1024);
    std::vector<uint8_t> ee(32 * 1024 * 1024);
    ps2::IopKernel k(ram);
    k.log = [](const std::string& s) { std::fputs(s.c_str(), stdout); };
    k.eeMemory = [&](uint32_t a, uint32_t n) -> uint8_t* { a &= 0x1FFFFFF; return a + n <= ee.size() ? &ee[a] : nullptr; };
    k.sendToEe = [](const std::vector<uint32_t>& p) { std::printf("[ee] SIF command 0x%08X from IOP\n", p.size() > 2 ? p[2] : 0); };
    uint64_t cycles = 36864000;
    struct Call { uint32_t sid, fn, recv; std::vector<uint8_t> payload; };
    std::vector<Call> calls;
    std::vector<std::string> mods;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--cycles" && i + 1 < argc) cycles = std::strtoull(argv[++i], nullptr, 0);
        else if (a == "--call" && i + 4 < argc) {
            Call c{static_cast<uint32_t>(std::strtoul(argv[i + 1], nullptr, 0)), static_cast<uint32_t>(std::strtoul(argv[i + 2], nullptr, 0)),
                   static_cast<uint32_t>(std::strtoul(argv[i + 4], nullptr, 0)), {}};
            std::string h = argv[i + 3];
            for (size_t p = 0; p + 1 < h.size(); p += 2) c.payload.push_back(static_cast<uint8_t>(std::strtoul(h.substr(p, 2).c_str(), nullptr, 16)));
            calls.push_back(c);
            i += 4;
        } else mods.push_back(a);
    }
    size_t next = 0;
    std::function<void()> loadNext = [&] {
        if (next >= mods.size()) return;
        const std::string path = mods[next++];
        std::ifstream f(path, std::ios::binary);
        std::vector<uint8_t> img((std::istreambuf_iterator<char>(f)), {});
        std::string name = path.substr(path.find_last_of('/') + 1);
        if (!k.loadModule(name, img, "", [&](int32_t, int32_t) { loadNext(); })) loadNext();
    };
    loadNext();
    for (int step = 0; step < 100 && next <= mods.size(); ++step) {
        k.run(cycles / 100);
    }
    std::printf("%s\n", k.describe().c_str());
    for (const Call& c : calls) {
        bool done = false;
        k.rpcCall(c.sid, c.fn, c.payload, c.recv, [&](const std::vector<uint8_t>& r) {
            done = true;
            std::printf("[ee] RPC 0x%X fn %u replied:", c.sid, c.fn);
            for (size_t i = 0; i < r.size() && i < 64; ++i) std::printf("%s%02X", i % 4 ? "" : " ", r[i]);
            std::printf("\n");
        });
        for (int s = 0; s < 100 && !done; ++s) k.run(cycles / 100);
        if (!done) std::printf("[ee] RPC 0x%X fn %u: no reply\n", c.sid, c.fn);
        std::printf("%s\n", k.describe().c_str());
    }
    std::ofstream("iopram.bin", std::ios::binary).write(reinterpret_cast<const char*>(ram.data()), static_cast<std::streamsize>(ram.size()));
}
