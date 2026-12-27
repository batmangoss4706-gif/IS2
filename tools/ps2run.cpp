// Desktop test runner: runs a PS2 ELF or disc image through the same core the iPhone app uses.
//   ps2run file.(elf|iso|bin) [--frames N] [--pad HEX] [--ppm out.ppm]
// --frames counts emulated 60 Hz video frames (vertical blanks).
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <fstream>
#include <iterator>
#include <map>
#include <vector>
#include "ps2core/system.h"
#include "ps2core/disc.h"

// --scout MB: after the run, list the disc's files and record (PS2_DISC_RECORD's format, "extra.N") the
// small ones and the start of the big ones, so that the game can be played on a little further from
// the recording alone when what stopped it is fixed.
static void scoutDisc(const char* path, uint64_t megabytes) {
#ifdef _WIN32
    _putenv_s("PS2_DISC_RECORD", "extra");
#else
    setenv("PS2_DISC_RECORD", "extra", 1);
#endif
    ps2::Disc disc; std::string error;
    ps2::Iso9660 fs(disc);
    if (!disc.open(path, &error) || !fs.mount(&error)) { std::printf("[scout] %s\n", error.c_str()); return; }
    std::fputs(ps2::scoutDisc(disc, fs, megabytes << 20, 4096).c_str(), stdout);
}

// If the program is stuck, show where: the hottest instructions, the code around
// them, and the registers. That's enough to disassemble the loop and see what it waits for.
static void diagnoseLoop(ps2::System& sys) {
    ps2::EE& cpu = sys.cpu();
    std::map<uint32_t, uint64_t> hits;
    for (int i = 0; i < 300000 && cpu.run(1) == ps2::StopReason::Budget; ++i) ++hits[cpu.pc];
    std::vector<std::pair<uint64_t, uint32_t>> top;
    for (auto& h : hits) top.push_back({h.second, h.first});
    std::sort(top.rbegin(), top.rend());
    if (top.size() > 12) top.resize(12);

    std::printf("\n--- Where the game is spending its time (send this to Claude) ---\n");
    std::printf("hot pcs:");
    for (auto& t : top) std::printf(" %08X(%llu)", t.second, (unsigned long long)t.first);
    std::printf("\n");

    auto dump = [&](const char* label, uint32_t from, uint32_t to) {
        from &= ~3u;
        std::printf("%s %08X:", label, from);
        int n = 0;
        for (uint32_t a = from; a < to; a += 4, ++n) {
            if (n && n % 8 == 0) std::printf("\n%s %08X:", label, a);
            std::printf(" %08x", sys.bus().read32(a));
        }
        std::printf("\n");
    };
    if (top.empty()) dump("code", cpu.pc - 0x20, cpu.pc + 0x24);
    uint32_t lo = 0xFFFFFFFFu, hi = 0;
    for (auto& t : top) { lo = std::min(lo, t.second); hi = std::max(hi, t.second); }
    if (!top.empty() && hi - lo < 0x400) dump("code", lo - 0x40, hi + 0x44);
    else for (size_t i = 0; i < std::min<size_t>(top.size(), 4); ++i) dump("code", top[i].second - 0x20, top[i].second + 0x24);
    uint32_t ra = static_cast<uint32_t>(cpu.gpr[31].lo);
    dump("caller", ra - 0x30, ra + 0x10);

    static const char* names[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                    "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
    for (int i = 0; i < 32; ++i)
        std::printf("%s=%016llx%s", names[i], (unsigned long long)cpu.gpr[i].lo, i % 4 == 3 ? "\n" : "  ");
    std::printf("pc=%08X\n", cpu.pc);
    std::printf("state: %s\n", sys.debugState().c_str());
    std::printf("%s\n", sys.dmaSummary().c_str());

    // Recent calls, oldest first, with repeats collapsed. Shows the loop structure.
    std::printf("recent calls (site->target):");
    uint32_t lastSite = 0, lastTarget = 0, rep = 0, shown = 0;
    auto flushCall = [&]() {
        if (!lastSite) return;
        std::printf(rep > 1 ? " %08X->%08X(x%u)" : " %08X->%08X", lastSite, lastTarget, rep);
        if (++shown % 4 == 0) std::printf("\n   ");
    };
    for (uint32_t i = 0; i < 256; ++i) {
        const auto& c = cpu.callRing[(cpu.callRingPos + i) & 255];
        if (!c.site) continue;
        if (c.site == lastSite && c.target == lastTarget) { ++rep; continue; }
        flushCall();
        lastSite = c.site; lastTarget = c.target; rep = 1;
    }
    flushCall();
    std::printf("\n");
    // Code around the distinct call sites (the outer loops).
    std::vector<uint32_t> sites;
    for (uint32_t i = 0; i < 256 && sites.size() < 4; ++i) {
        const auto& c = cpu.callRing[(cpu.callRingPos - 1 - i) & 255];
        if (c.site && std::find(sites.begin(), sites.end(), c.site & ~0x3Fu) == sites.end()) sites.push_back(c.site & ~0x3Fu);
    }
    for (uint32_t site : sites) dump("site", site - 0x40, site + 0x40);
    if (!sys.bus().iopRamTouched.empty()) {
        std::printf("IOP RAM touched by the game:");
        for (uint32_t k : sys.bus().iopRamTouched) std::printf(" %s%05X", (k & 1) ? "w:" : "r:", k & ~15u);
        std::printf("\n");
    }
    // Registers that point at text (e.g. a string comparison in a loop).
    for (int i = 1; i < 32; ++i) {
        uint32_t p = static_cast<uint32_t>(cpu.gpr[i].lo);
        if (p < 0x00100000 || p >= 0x02000000) continue;
        std::string text;
        for (uint32_t k = 0; k < 48; ++k) {
            uint8_t c = sys.bus().read8(p + k);
            if (!c) break;
            if (c < 0x20 || c > 0x7E) { text.clear(); break; }
            text += static_cast<char>(c);
        }
        if (text.size() >= 2) {
            std::printf("text at %s (%08X): \"%s\"\n", names[i], p, text.c_str());
            dump("  mem", p - 0x10, p + 0x30);
        }
    }
}


// --extract DIR OUT: copies every file of a disc directory (e.g. SYSTEM) into OUT.
static int extractDir(const char* iso, const char* dir, const char* out) {
    ps2::Disc disc;
    std::string err;
    if (!disc.open(iso, &err)) { std::printf("can't open %s: %s\n", iso, err.c_str()); return 1; }
    ps2::Iso9660 fs(disc);
    if (!fs.mount(&err)) { std::printf("not a PS2 disc: %s\n", err.c_str()); return 1; }
    ps2::DiscFile d;
    if (!fs.find(dir, &d) || !d.isDirectory) { std::printf("no directory %s\n", dir); return 1; }
    for (const ps2::DiscFile& f : fs.list(d)) {
        if (f.isDirectory) continue;
        std::vector<uint8_t> data;
        if (!fs.readFile(f, &data)) continue;
        std::ofstream o(std::string(out) + "/" + f.name, std::ios::binary);
        o.write(reinterpret_cast<const char*>(data.data()), data.size());
        std::printf("%s %zu bytes\n", f.name.c_str(), data.size());
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc >= 5 && !std::strcmp(argv[1], "--extract")) return extractDir(argv[2], argv[3], argv[4]);
    if (argc < 2) { std::fprintf(stderr, "usage: ps2run file.elf [--frames N] [--pad HEX] [--ppm out.ppm]\n"); return 2; }
    // ps2run --replay rec.gfx [--shots N out-prefix]: play a graphics recording and time it.
    if (argc >= 3 && !std::strcmp(argv[1], "--replay")) {
        ps2::System sys;
        const char* prefix = argc >= 5 && !std::strcmp(argv[3], "--shots") ? nullptr : nullptr;
        uint64_t every = 0; std::string out;
        for (int i = 3; i + 1 < argc; ++i)
            if (!std::strcmp(argv[i], "--shots")) { every = std::strtoull(argv[i + 1], nullptr, 10); out = i + 2 < argc ? argv[i + 2] : "replay"; }
        (void)prefix;
        const auto t0 = std::chrono::steady_clock::now();
        uint64_t frames = 0;
        std::string err;
        const bool ok = sys.replayGfx(argv[2], [&](uint64_t f) {
            frames = f;
            if (every && f % every == 0) sys.syncFramebuffer();
            if (every && f % every == 0 && sys.frameWidth()) {
                char name[64]; std::snprintf(name, sizeof name, "%s_%05llu.ppm", out.c_str(), (unsigned long long)f);
                std::ofstream o(name, std::ios::binary);
                o << "P6\n" << sys.frameWidth() << " " << sys.frameHeight() << "\n255\n";
                for (uint32_t px : sys.framebuffer()) { char c[3] = {char(px), char(px >> 8), char(px >> 16)}; o.write(c, 3); }
            }
        }, &err);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (!ok) { std::printf("replay failed: %s\n", err.c_str()); return 1; }
        const auto ht = sys.hostTimes();
        std::printf("replayed %llu frames in %.2fs (%.1f fps) | GS %.2fs | VU1 %.2fs | other %.2fs\n", (unsigned long long)frames, secs,
                    frames / secs, ht.gs, ht.vu1, secs - ht.gs - ht.vu1);
        std::printf("%s\n", sys.dmaSummary().c_str());
        if (sys.gpuOn()) std::printf("%s\n", sys.gsTimingSummary().c_str());
        if (sys.gpuOn()) std::printf("GPU: %llu runs on the GPU, %llu on the CPU, %llu waits for the GPU\n", (unsigned long long)sys.gpuRuns(), (unsigned long long)sys.gpuCpuRuns(), (unsigned long long)sys.gpuWaits());
        std::printf("texture cache: %llu hits (%llu reused by content), %llu builds (%llu patched), %llu texels decoded, %llu uses straight from VRAM\n", (unsigned long long)sys.gsStats().texHits, (unsigned long long)sys.gsStats().texReuses, (unsigned long long)sys.gsStats().texBuilds, (unsigned long long)sys.gsStats().texPatches, 
                    (unsigned long long)sys.gsStats().texelsDecoded, (unsigned long long)sys.gsStats().texVram);
        {
            static const char* names[8] = {"queue-full/other", "clut", "readback", "upload", "vram-texel", "local-copy", "texture", "display"};
            std::printf("waits for drawing:");
            for (int i = 0; i < 8; ++i)
                if (sys.gsStats().syncs[i]) std::printf(" %s %llux %.2fs", names[i], (unsigned long long)sys.gsStats().syncs[i], sys.gsStats().syncWait[i]);
            std::printf("\n");
        }
        return 0;
    }
    uint64_t frames = 1000000; uint32_t pad = 0; const char* ppm = nullptr; const char* ramDump = nullptr; const char* iopDump = nullptr; std::string dumpSectors; std::string recordGfx; uint64_t schedFrom = ~0ull, schedTo = 0; uint64_t watchCallFrom = 0; int spuLog = 24; const char* vramDump = nullptr; uint64_t shotEvery = 0; uint64_t gsTrace = 0; const char* codes = nullptr;
    const char* wavPath = nullptr;
    uint64_t scout = 0;
    bool timeOnly = false;
    uint64_t rpcFrom = ~0ull, rpcTo = 0, profFrom = ~0ull, profTo = 0;
    std::vector<std::pair<uint32_t, int>> watch;
    std::vector<uint64_t> ramDumpAt;
    uint32_t watchLo = 0, watchHi = 0;
    std::string cardName = "slot1";
    uint64_t watchFrom = 0;
    long long vuTracePc = -1, vuTraceKick = -1, vuTraceMax = 0, vuTraceSkip = 0;
    std::vector<int16_t> audio;
    struct Hold { uint64_t from, to; uint32_t mask; };
    std::vector<Hold> holds;                              // --hold FROM:TO:HEX keeps buttons down
    std::string recordSprites;                            // --record-on-sprites N:COUNT:FILE, then stop
    std::vector<std::pair<uint64_t, uint32_t>> presses;   // --press FRAME:HEX holds buttons for 8 frames
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--frames")) frames = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--pad")) pad = std::strtoul(argv[i + 1], nullptr, 16);
        else if (!std::strcmp(argv[i], "--ppm")) ppm = argv[i + 1];
        else if (!std::strcmp(argv[i], "--press")) {
            const char* a = argv[i + 1]; char* end = nullptr;
            const uint64_t f = std::strtoull(a, &end, 10);
            if (end && *end == ':') presses.emplace_back(f, static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 16)));
        }
        else if (!std::strcmp(argv[i], "--hold")) {
            char* e = nullptr; Hold h{};
            h.from = std::strtoull(argv[i + 1], &e, 10);
            if (e && *e == ':') h.to = std::strtoull(e + 1, &e, 10);
            if (e && *e == ':') { h.mask = static_cast<uint32_t>(std::strtoul(e + 1, nullptr, 16)); holds.push_back(h); }
        }
        else if (!std::strcmp(argv[i], "--record-on-sprites")) recordSprites = argv[i + 1];
        else if (!std::strcmp(argv[i], "--codes")) codes = argv[i + 1];      // a .pnach file: all its codes
        else if (!std::strcmp(argv[i], "--gs-trace")) gsTrace = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--shots")) shotEvery = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--dump-vram")) vramDump = argv[i + 1];
        else if (!std::strcmp(argv[i], "--dump-ram")) ramDump = argv[i + 1];
        else if (!std::strcmp(argv[i], "--watch-call-from")) watchCallFrom = std::strtoull(argv[i + 1], nullptr, 10);   // report watched calls from this frame on
        else if (!std::strcmp(argv[i], "--sched-log")) {   // FROM:TO frames: thread switches
            char* e = nullptr; schedFrom = std::strtoull(argv[i + 1], &e, 10); if (e && *e == ':') schedTo = std::strtoull(e + 1, nullptr, 10); }
        else if (!std::strcmp(argv[i], "--dump-sectors")) dumpSectors = argv[i + 1];   // LSN:COUNT:FILE, raw disc sectors
        else if (!std::strcmp(argv[i], "--record-gfx")) recordGfx = argv[i + 1];   // FROM:TO:FILE graphics recording
        else if (!std::strcmp(argv[i], "--spu-log")) spuLog = std::atoi(argv[i + 1]);   // how many SPU2 DMAs to list
        else if (!std::strcmp(argv[i], "--dump-iop")) iopDump = argv[i + 1];   // IOP RAM; .spu (sound RAM) and .regs next to it
        else if (!std::strcmp(argv[i], "--dump-ram-at")) ramDumpAt.push_back(std::strtoull(argv[i + 1], nullptr, 10));   // ram_<frame>.bin   // raw 32 MB EE RAM at the end
        else if (!std::strcmp(argv[i], "--wav")) wavPath = argv[i + 1];
        else if (!std::strcmp(argv[i], "--scout")) scout = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--card")) cardName = argv[i + 1];   // memory card folder in ./memcards (default slot1)
        else if (!std::strcmp(argv[i], "--watch-write")) {         // ADDR[:BYTES]: log CPU writes there
            char* e = nullptr;
            watchLo = std::strtoul(argv[i + 1], &e, 16);
            watchHi = watchLo + ((e && *e == ':') ? std::strtoul(e + 1, nullptr, 16) : 16);
        }
        else if (!std::strcmp(argv[i], "--watch-from")) watchFrom = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--watch-call")) {          // ADDR[:N]: log calls (arg N as text)
            char* e = nullptr;
            const uint32_t a = std::strtoul(argv[i + 1], &e, 16);
            watch.emplace_back(a, (e && *e == ':') ? std::atoi(e + 1) : -1);
        }
        else if (!std::strcmp(argv[i], "--time")) {                // FROM:TO frames: host time split only (no sampling)
            char* e = nullptr;
            profFrom = std::strtoull(argv[i + 1], &e, 10);
            profTo = (e && *e == ':') ? std::strtoull(e + 1, nullptr, 10) : profFrom;
            timeOnly = true;
        }
        else if (!std::strcmp(argv[i], "--profile")) {             // FROM:TO frames
            char* e = nullptr;
            profFrom = std::strtoull(argv[i + 1], &e, 10);
            profTo = (e && *e == ':') ? std::strtoull(e + 1, nullptr, 10) : profFrom;
        }
        else if (!std::strcmp(argv[i], "--rpc-log")) {             // FROM:TO frames
            char* e = nullptr;
            rpcFrom = std::strtoull(argv[i + 1], &e, 10);
            rpcTo = (e && *e == ':') ? std::strtoull(e + 1, nullptr, 10) : rpcFrom;
        }
        else if (!std::strcmp(argv[i], "--vu-trace")) {
            char* e = nullptr;
            vuTracePc = std::strtoll(argv[i + 1], &e, 0);
            if (e && *e == ':') vuTraceKick = std::strtoll(e + 1, &e, 0);
            if (e && *e == ':') vuTraceMax = std::strtoll(e + 1, &e, 0);
            if (e && *e == ':') vuTraceSkip = std::strtoll(e + 1, nullptr, 0);   // skip the first N matching runs
        }         // sound, 48 kHz stereo
    }
    ps2::System sys;
    sys.spuDmaLogLimit = spuLog;
    if (!recordGfx.empty()) {
        char* e = nullptr;
        const uint64_t from = std::strtoull(recordGfx.c_str(), &e, 10);
        const uint64_t to = (e && *e == ':') ? std::strtoull(e + 1, &e, 10) : from + 60;
        sys.recordGfx((e && *e == ':') ? std::string(e + 1) : std::string("rec.gfx"), from, to);
    }
    if (!recordSprites.empty()) {
        char* e = nullptr;
        const uint64_t n = std::strtoull(recordSprites.c_str(), &e, 10);
        const uint64_t count = (e && *e == ':') ? std::strtoull(e + 1, &e, 10) : 60;
        sys.recordGfxOnSprites((e && *e == ':') ? std::string(e + 1) : std::string("rec.gfx"), n, count);
    }
    sys.schedLogFrom = schedFrom; sys.schedLogTo = schedTo;
    sys.memcards.root = "memcards";                  // saves go to ./memcards/<card> next to the tester
    sys.memcards.insert(0, cardName);
    sys.vuTracePc_ = vuTracePc;
    sys.vuTraceKick_ = vuTraceKick;
    sys.vuTraceMaxLines_ = vuTraceMax;
    sys.vuTraceSkip_ = vuTraceSkip;
    // Keep the log readable: collapse repeated lines and cap the total, so a game
    // printing in a loop can't produce a giant file. The final report is always printed.
    struct LogState { std::string last; uint64_t repeats = 0, lines = 0, dropped = 0; } logState;
    auto flushRepeats = [&logState]() {
        if (logState.repeats) {
            if (logState.lines < 400) {
                ++logState.lines;
                std::printf("  (previous line repeated %llu more times)\n", (unsigned long long)logState.repeats);
            } else {
                logState.dropped += logState.repeats;
            }
        }
        logState.repeats = 0;
    };
    std::ofstream rpcFile;
    if (profFrom != ~0ull) sys.profile(profFrom, profTo, !timeOnly);
    uint64_t watchLines = 0, writeLines = 0;
    if (watchHi) {
        sys.bus().watchLo = watchLo; sys.bus().watchHi = watchHi;
        sys.bus().onWatchWrite = [&sys, &writeLines, &watchFrom](uint32_t a, uint32_t size, uint64_t v) {
            if (sys.vblankCount() < watchFrom || ++writeLines > 4000) return;
            auto& c = sys.cpu();
            std::printf("[write f%llu] %08X (%u bytes) = %llX by pc %08X ra %08X\n", (unsigned long long)sys.vblankCount(), a, size,
                        (unsigned long long)v, c.currentPc(), static_cast<uint32_t>(c.gpr[31].lo));
        };
    }
    for (auto& [a, n] : watch) sys.cpu().watchedCalls[a] = n;
    sys.cpu().onWatchedReturn = [&sys, &watchLines, &watchCallFrom](uint32_t target, uint64_t v0) {
        if (sys.vblankCount() < watchCallFrom || ++watchLines > 3000) return;
        std::printf("[ret  f%llu] %08X returned %llX\n", (unsigned long long)sys.vblankCount(), target, (unsigned long long)v0);
    };
    sys.cpu().onWatchedCall = [&sys, &watchLines, &watchCallFrom](uint32_t site, uint32_t target, int strArg) {
        if (sys.vblankCount() < watchCallFrom || ++watchLines > 3000) return;
        auto& c = sys.cpu();
        auto a = [&](int k) { return static_cast<uint32_t>(c.gpr[4 + k].lo); };
        std::printf("[call f%llu] %08X from %08X args %08X %08X %08X %08X", (unsigned long long)sys.vblankCount(), target, site,
                    a(0), a(1), a(2), a(3));
        if (strArg >= 0 && strArg < 8) {
            std::string t;
            for (uint32_t k = 0, p = a(strArg); k < 160; ++k) {
                const uint8_t ch = sys.bus().read8(p + k);
                if (!ch) break;
                t += (ch >= 32 && ch < 127) ? static_cast<char>(ch) : '.';
            }
            std::printf(" \"%s\"", t.c_str());
        }
        std::printf("\n");
    };
    if (rpcTo >= rpcFrom && rpcFrom != ~0ull) { rpcFile.open("rpc_log.txt"); sys.traceRpc(rpcFrom, rpcTo); }
    sys.onLog = [&logState, &flushRepeats, &rpcFile](const std::string& s) {
        if (s.compare(0, 6, "[rpc f") == 0) { if (rpcFile) rpcFile << s; return; }   // --rpc-log lines: own file, no cap
        if (s.compare(0, 4, "[mc]") == 0 || s.compare(0, 7, "[sched ") == 0) { std::fputs(s.c_str(), stdout); return; }       // memory card activity: never capped
        if (s == logState.last) { ++logState.repeats; return; }
        flushRepeats();
        logState.last = s;
        if (logState.lines >= 400) { ++logState.dropped; return; }
        ++logState.lines;
        std::fputs(s.c_str(), stdout);
    };
    std::string err, path = argv[1];
    std::string ext = path.size() > 4 ? path.substr(path.size() - 4) : "";
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext == ".iso" || ext == ".bin" || ext == ".img" || ext == ".chd" || ext == ".cso" || ext == ".zso" || ext == ".zip") {
        if (const char* rec = std::getenv("PS2_RECORD_LIKE_APP"); rec && *rec) sys.recordTo = rec;
        if (codes) {
            std::ifstream in(codes, std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(in)), {});
            const ps2::ModFile file = ps2::parsePnach(text);
            for (const auto& g : file.groups) sys.modCodes.insert(sys.modCodes.end(), g.codes.begin(), g.codes.end());
        }
        if (!sys.bootDisc(path, &err)) { std::printf("disc boot failed: %s\n", err.c_str()); return 1; }
        if (!dumpSectors.empty() && sys.disc()) {
            char* e = nullptr;
            const unsigned long lsn = std::strtoul(dumpSectors.c_str(), &e, 0);
            const unsigned long count = (e && *e == ':') ? std::strtoul(e + 1, &e, 0) : 0;
            std::string out = (e && *e == ':') ? std::string(e + 1) : "sectors.bin";
            std::ofstream o(out, std::ios::binary);
            std::vector<uint8_t> sec(2048);
            for (unsigned long k = 0; k < count; ++k) {
                if (!sys.disc()->readSectors(static_cast<uint32_t>(lsn + k), 1, sec.data())) break;
                o.write(reinterpret_cast<const char*>(sec.data()), 2048);
            }
            std::printf("dumped %lu sectors from %lu to %s\n", count, lsn, out.c_str());
            return 0;
        }
    } else {
        std::ifstream in(path, std::ios::binary);
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!sys.loadElf(data, &err)) { std::printf("load failed: %s\n", err.c_str()); return 1; }
    }
    sys.padState = pad;
    // --gs-trace N: every GS draw of frame N into gs_trace.txt (next to --ppm's file)
    std::ofstream traceFile;
    if (gsTrace) {
        std::string base = ppm ? std::string(ppm) : std::string();
        const size_t slash = base.find_last_of("/\\");
        base = slash == std::string::npos ? std::string() : base.substr(0, slash + 1);
        traceFile.open(base + "gs_trace.txt");
        sys.traceGsFrame(gsTrace, [&traceFile](const std::string& line) { traceFile << line; });
    }
    // Call tracing (--calls) names more callers in reports, but then the plain interpreter runs instead
    // of the block engine that the app uses.
    bool calls = false;
    for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == "--calls") calls = true;
    sys.cpu().traceCalls = calls && !timeOnly;
    auto t0 = std::chrono::steady_clock::now();
    ps2::StopReason r = ps2::StopReason::None;
    auto writePpm = [&](const std::string& path) {
        sys.syncFramebuffer();
        std::ofstream o(path, std::ios::binary);
        o << "P6\n" << sys.frameWidth() << " " << sys.frameHeight() << "\n255\n";
        for (uint32_t px : sys.framebuffer()) { char c[3] = {char(px), char(px >> 8), char(px >> 16)}; o.write(c, 3); }
    };
    uint64_t nextShot = shotEvery;
    uint64_t movieLog = 0;
    for (int i = 1; i + 1 < argc; ++i) if (std::string(argv[i]) == "--dump-ipu") {   // --dump-ipu FILE[:FROM_FRAME]
        std::string a = argv[i + 1]; uint64_t from = 0;
        if (auto c = a.rfind(':'); c != std::string::npos && c > 1) { from = std::strtoull(a.c_str() + c + 1, nullptr, 10); a.resize(c); }
        sys.dumpIpuInput(a, from);
    }
    for (int i = 1; i + 1 < argc; ++i) if (std::string(argv[i]) == "--movie-log") movieLog = std::strtoull(argv[i + 1], nullptr, 10);
    uint64_t hostLog = 0;
    for (int i = 1; i + 1 < argc; ++i) if (std::string(argv[i]) == "--host-log") hostLog = std::strtoull(argv[i + 1], nullptr, 10);
    // --save-state FRAME:FILE (as often as wanted): a save state at that frame, or as soon after as one can be made.
    // --load-state FILE: carry on from one instead of from the start. --reload-every N: save and load again every N frames.
    std::vector<std::pair<uint64_t, std::string>> saveStates;
    uint64_t reloadEvery = 0;
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string a = argv[i], b = argv[i + 1];
        if (a == "--save-state") saveStates.push_back({std::strtoull(b.c_str(), nullptr, 10), b.substr(b.find(':') + 1)});
        if (a == "--reload-every") reloadEvery = std::strtoull(b.c_str(), nullptr, 10);
        if (a != "--load-state") continue;
        ps2::StateInfo info; std::vector<uint8_t> state; std::string why;
        if (!ps2::readStateFile(b, &info, &state, &why) || !sys.fitsGame(info, &why) || !sys.loadSnapshot(state, &why)) { std::printf("%s: %s\n", b.c_str(), why.c_str()); return 1; }
        nextShot = (sys.vblankCount() / std::max<uint64_t>(1, shotEvery) + 1) * shotEvery;
    }
    while (sys.vblankCount() < frames && !sys.halted() && !(sys.gfxRecordingDone() && !recordSprites.empty())) {
        if (!presses.empty() || !holds.empty()) {
            uint32_t held = pad;
            for (auto& pr : presses) if (sys.vblankCount() >= pr.first && sys.vblankCount() < pr.first + 8) held |= pr.second;
            for (auto& h : holds) if (sys.vblankCount() >= h.from && sys.vblankCount() < h.to) held |= h.mask;
            sys.padState = held;
        }
        r = sys.runFrame();
        if (sys.vblankCount() % 60 == 0) {
            const std::string stuck = sys.stuckReport(sys.framesPresented());
            if (!stuck.empty() && std::getenv("PS2_STUCK")) std::printf("%s", stuck.c_str());
        }
        // --movie-log N: every N frames, where the EE is and what the IPU/DMA are doing (movie debugging)
        if (movieLog && sys.vblankCount() % movieLog == 0) {
            std::printf("[movie] frame %llu pc=%08x %s\n", (unsigned long long)sys.vblankCount(), sys.cpu().pc, sys.dmaSummary().c_str());
            if (sys.iopKernel()) std::printf("[sound] frame %llu%s\n", (unsigned long long)sys.vblankCount(), sys.iopKernel()->describe().c_str());
        }
        // --host-log N: every N frames, host milliseconds per vblank of each part, and the slowest vblank for the EE thread
        if (hostLog) {
            static ps2::System::HostTime last = sys.hostTimes(), prev = last;
            static double worst = 0;
            const auto h = sys.hostTimes();
            worst = std::max(worst, h.ee + h.iop - prev.ee - prev.iop); prev = h;
            if (sys.vblankCount() % hostLog == 0) {
                const double k = 1000.0 / hostLog;
                std::printf("[host] frame %llu: EE %.2f IOP %.2f VU1 %.2f GS %.2f ms/vblank, slowest EE+IOP %.1f\n", (unsigned long long)sys.vblankCount(),
                            (h.ee - last.ee) * k, (h.iop - last.iop) * k, (h.vu1 - last.vu1) * k, (h.gs - last.gs) * k, worst * 1000);
                last = h; worst = 0;
            }
        }
        for (auto& w : saveStates) {
            if (w.second.empty() || sys.vblankCount() < w.first) continue;
            std::vector<uint8_t> state; std::string why;
            using Clock = std::chrono::steady_clock;
            const auto a = Clock::now();
            if (!sys.saveSnapshot(state)) { std::printf("[state] not at frame %llu\n", (unsigned long long)sys.vblankCount()); continue; }
            const auto b = Clock::now();
            if (!ps2::writeStateFile(w.second, sys.stateInfo(), state, &why)) std::printf("%s\n", why.c_str());
            std::printf("[state] frame %llu: %zu bytes, taken in %.0f ms, written in %.0f ms\n", (unsigned long long)sys.vblankCount(), state.size(),
                        std::chrono::duration<double>(b - a).count() * 1000, std::chrono::duration<double>(Clock::now() - b).count() * 1000);
            w.second.clear();
        }
        if (reloadEvery && sys.vblankCount() % reloadEvery == 0) {
            std::vector<uint8_t> state, again; std::string why;
            if (!sys.saveSnapshot(state)) std::printf("[state] not at frame %llu\n", (unsigned long long)sys.vblankCount());
            else if (!sys.loadSnapshot(state, &why) || !sys.saveSnapshot(again)) { std::printf("[state] reload failed at frame %llu: %s\n", (unsigned long long)sys.vblankCount(), why.c_str()); return 1; }
            else if (again != state) {
                size_t at = 0; while (at < state.size() && at < again.size() && state[at] == again[at]) ++at;
                std::printf("[state] frame %llu: not the same after loading, from byte %zu of %zu/%zu\n", (unsigned long long)sys.vblankCount(), at, state.size(), again.size());
            }
        }
        if (wavPath) { auto a = sys.takeAudio(); audio.insert(audio.end(), a.begin(), a.end()); }
        for (uint64_t f : ramDumpAt)
            if (sys.vblankCount() == f) {
                char name[32]; std::snprintf(name, sizeof name, "ram_%05llu.bin", (unsigned long long)f);
                std::ofstream o(name, std::ios::binary);
                o.write(reinterpret_cast<const char*>(sys.bus().ram.data()), static_cast<std::streamsize>(sys.bus().ram.size()));
            }
        // --shots N: a picture every N frames (shot_<frame>.ppm next to --ppm's file)
        if (shotEvery && sys.vblankCount() >= nextShot) {
            nextShot += shotEvery;
            if (sys.frameWidth() && ppm) {
                std::string base(ppm);
                const size_t slash = base.find_last_of("/\\");
                base = slash == std::string::npos ? std::string() : base.substr(0, slash + 1);
                char name[32]; std::snprintf(name, sizeof name, "shot_%05llu.ppm", (unsigned long long)sys.vblankCount());
                writePpm(base + name);
            }
        }
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    flushRepeats();
    if (logState.dropped)
        std::printf("... %llu more log lines not shown\n", (unsigned long long)logState.dropped);
    std::fflush(stdout);
    if (sys.disc() && sys.disc()->missingSectors)
        std::printf("partial disc: %llu sectors read that it doesn't have (first: %u)\n", (unsigned long long)sys.disc()->missingSectors, sys.disc()->firstMissing);
    if (!sys.halted()) {
        std::printf("Reached the frame limit (%llu frames) at pc 0x%08X", (unsigned long long)frames, sys.cpu().pc);
        if (sys.framesPresented()) {
            std::printf("\n");
            std::printf("state: %s\n", sys.debugState().c_str());
            std::printf("%s\n", sys.dmaSummary().c_str());
            std::printf("%s", sys.profileReport().c_str());
            {
                const auto ht = sys.hostTimes();
                const double secsTotal = secs;
                if (sys.vuThreadOn()) {
                    static const char* rn[8] = {"other", "vblank", "GS_CSR read", "SIGLBLID read", "GIF reset", "VU1 memory access", "reset", "dma"};
                    std::printf("VU thread syncs:");
                    for (int i = 0; i < 8; ++i) if (sys.vuSyncs[i]) std::printf(" %s %llux %.1fs", rn[i], (unsigned long long)sys.vuSyncs[i], sys.vuSyncWait[i]);
                    std::printf("\n");
                    const double ee = secsTotal - ht.iop - ht.wait;
                    std::printf("EE interpreter %.1fs, other EE-thread work %.1fs\n", ht.ee, ee - ht.ee);
                    {
                        const auto& bs = sys.cpu().blockStats;
                        std::printf("EE blocks: %s, compiled %llu, dropped %llu, block runs %llu, interpreter steps %llu, loops skipped %llu (%llu iterations)\n",
                                    sys.cpu().blockEngine ? "on" : "off", (unsigned long long)bs.compiled, (unsigned long long)bs.invalidated,
                                    (unsigned long long)bs.blockRuns, (unsigned long long)bs.stepRuns, (unsigned long long)bs.loopsSkipped,
                                    (unsigned long long)bs.itersSkipped);
                        std::printf("EE blocks: %llu instructions in blocks; code pages rewritten by CPU %llu, by DMA/HLE %llu; interpreter steps by opcode:",
                                    (unsigned long long)bs.instrInBlocks, (unsigned long long)sys.bus().codeWritesCpu, (unsigned long long)sys.bus().codeWritesHost);
                        for (int o = 0; o < 64; ++o) if (bs.stepOp[o] > bs.stepRuns / 100) std::printf(" %02x:%llu", o, (unsigned long long)bs.stepOp[o]);
                        std::printf("\n");
                    }
                    std::printf("host time: total %.1fs | EE thread: EE+rest %.1fs (%.0f%%) IOP %.1fs (%.0f%%) waiting for VU thread %.1fs (%.0f%%) | VU thread: VU1 %.1fs (%.0f%%) GS %.1fs (%.0f%%)\n",
                                secsTotal, ee, 100 * ee / secsTotal, ht.iop, 100 * ht.iop / secsTotal, ht.wait, 100 * ht.wait / secsTotal,
                                ht.vu1, 100 * ht.vu1 / secsTotal, ht.gs, 100 * ht.gs / secsTotal);
                } else {
                const double other = secsTotal - ht.gs - ht.vu1 - ht.iop;
                std::printf("host time: total %.1fs | EE+rest %.1fs (%.0f%%) | GS drawing %.1fs (%.0f%%) | VU1 %.1fs (%.0f%%) | IOP %.1fs (%.0f%%)\n",
                            secsTotal, other, 100 * other / secsTotal, ht.gs, 100 * ht.gs / secsTotal, ht.vu1, 100 * ht.vu1 / secsTotal,
                            ht.iop, 100 * ht.iop / secsTotal);
                }
            }
        }
        else {
            std::printf(" without drawing anything (probably waiting on hardware that isn't emulated yet)\n");
            diagnoseLoop(sys);
        }
    } else if (r == ps2::StopReason::Error) {
        diagnoseLoop(sys);
    }
    std::printf("instructions: %llu in %.3fs (%.1f MIPS), frames presented: %llu\n",
                (unsigned long long)sys.instructionCount(), secs,
                sys.instructionCount() / secs / 1e6, (unsigned long long)sys.framesPresented());
    if (ppm && sys.frameWidth()) writePpm(ppm);
    if (wavPath) {
        std::ofstream w(wavPath, std::ios::binary);
        auto u32 = [&](uint32_t v) { w.write(reinterpret_cast<const char*>(&v), 4); };
        auto u16 = [&](uint16_t v) { w.write(reinterpret_cast<const char*>(&v), 2); };
        const uint32_t bytes = static_cast<uint32_t>(audio.size() * 2);
        w.write("RIFF", 4); u32(36 + bytes); w.write("WAVEfmt ", 8); u32(16); u16(1); u16(2); u32(48000); u32(48000 * 4);
        u16(4); u16(16); w.write("data", 4); u32(bytes);
        w.write(reinterpret_cast<const char*>(audio.data()), bytes);
        int peak = 0;
        for (int16_t s : audio) peak = std::max(peak, std::abs(static_cast<int>(s)));
        std::printf("sound: %.1f s written to the WAV, peak level %d of 32767\n", audio.size() / 2 / 48000.0, peak);
    }
    if (vramDump) {
        std::ofstream o(vramDump, std::ios::binary);
        o.write(reinterpret_cast<const char*>(sys.gsVram().data()), sys.gsVram().size() * 4);
    }
    {                                                      // VU memories and scratchpad next to the RAM dump
        if (ramDump) {
            std::ofstream v1("vu1data.bin", std::ios::binary);
            v1.write(reinterpret_cast<const char*>(sys.bus().vu1Data.data()), static_cast<std::streamsize>(sys.bus().vu1Data.size()));
            std::ofstream v0("vu0data.bin", std::ios::binary);
            v0.write(reinterpret_cast<const char*>(sys.bus().vu0Data.data()), static_cast<std::streamsize>(sys.bus().vu0Data.size()));
            std::ofstream sp("scratch.bin", std::ios::binary);
            sp.write(reinterpret_cast<const char*>(sys.bus().scratch.data()), static_cast<std::streamsize>(sys.bus().scratch.size()));
            std::ofstream vc("vu1code.bin", std::ios::binary);
            vc.write(reinterpret_cast<const char*>(sys.bus().vu1Code.data()), static_cast<std::streamsize>(sys.bus().vu1Code.size()));
        }
    }
    if (iopDump && sys.iopKernel()) {
        std::ofstream o(iopDump, std::ios::binary);
        o.write(reinterpret_cast<const char*>(sys.bus().iopRam.data()), static_cast<std::streamsize>(sys.bus().iopRam.size()));
        auto& spu = sys.iopKernel()->spu;
        std::ofstream so(std::string(iopDump) + ".spu", std::ios::binary);
        so.write(reinterpret_cast<const char*>(spu.ram().data()), static_cast<std::streamsize>(spu.ram().size()));
        std::ofstream ro(std::string(iopDump) + ".regs", std::ios::binary);
        for (uint32_t off = 0; off < 0x800; off += 2) { const uint16_t v = spu.read16(off); ro.write(reinterpret_cast<const char*>(&v), 2); }
    }
    if (ramDump) {
        std::ofstream o(ramDump, std::ios::binary);
        o.write(reinterpret_cast<const char*>(sys.bus().ram.data()), static_cast<std::streamsize>(sys.bus().ram.size()));
    }
    if (scout) scoutDisc(argv[1], scout);
    return r == ps2::StopReason::Error ? 1 : 0;
}
