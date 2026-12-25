// Runs one test of github.com/unknownbrackets/ps2autotests (an .elf for the EE or an .irx for the
// IOP) and prints what it prints, to compare with what a real console printed (its .expected file).
//   autotest FILE [--interpreter] [--log]
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include "ps2core/iop_kernel.h"
#include "ps2core/system.h"

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    bool blocks = true, log = false;
    for (int i = 2; i < argc; ++i) { if (!std::strcmp(argv[i], "--interpreter")) blocks = false; if (!std::strcmp(argv[i], "--log")) log = true; }
    const std::string path = argv[1];
    std::ifstream f(path, std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(f)), {});
    std::string out;
    auto finished = [&] { return out.find("-- TEST END") != std::string::npos; };
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".irx") == 0) {
        std::vector<uint8_t> ram(2 * 1024 * 1024);
        ps2::IopKernel k(ram);
        k.log = [&](const std::string& s) { if (log) std::fputs(s.c_str(), stderr); };
        k.console = [&](const std::string& s) { out += s; };
        bool done = false;
        if (!k.loadModule("TEST.IRX", file, "", [&](int32_t, int32_t) { done = true; })) return 1;
        for (int i = 0; i < 1000 && !done; ++i) k.run(368640);
        for (int i = 0; i < 100 && !finished(); ++i) k.run(368640);
        if (!done) std::fprintf(stderr, "didn't finish: %s\n", k.describe().c_str());
    } else {
        ps2::System sys;
        sys.onLog = [&](const std::string& s) { if (log) std::fputs(s.c_str(), stderr); };
        sys.onConsole = [&](const std::string& s) { out += s; };
        sys.setEeBlocks(blocks);
        std::string why;
        if (!sys.loadElf(file, &why)) { std::fprintf(stderr, "%s\n", why.c_str()); return 1; }
        for (int i = 0; i < 1500 && !sys.halted() && !finished(); ++i) sys.runFrame();
        if (!sys.lastError().empty()) std::fprintf(stderr, "%s\n", sys.lastError().c_str());
        if (!finished()) std::fprintf(stderr, "didn't finish: %s\n", sys.debugState().c_str());
    }
    std::fputs(out.c_str(), stdout);
    return 0;
}
