// Starting programs, and the start-up services most games use: programs that load another
// program (LoadExecPS2, ExecPS2, SifLoadElf), the disc services of CDVDFSV, the kernel's alarms
// and the controller service of the console's own (older) PADMAN.
//
// Protocols as in PS2SDK's EE libraries and CDVDFSV, which mirror Sony's.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include "ps2core/system.h"

namespace ps2 {

namespace {
uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint16_t rd16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
uint64_t sext(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }
}

// ---------------------------------------------------------------- ELF files

// Copies a program's segments into RAM. Nothing else changes.
bool System::loadSegments(const std::vector<uint8_t>& f, ElfInfo* info, uint32_t* gp, std::string* error) {
    auto bad = [&](const char* why) { if (error) *error = why; return false; };
    if (f.size() < 52 || std::memcmp(f.data(), "\x7F" "ELF", 4) != 0) return bad("not an ELF file");
    if (f[4] != 1) return bad("not a 32-bit ELF");
    if (f[5] != 1) return bad("not little-endian (PS2 ELFs are little-endian MIPS)");
    if (rd16(&f[18]) != 8) return bad("not a MIPS executable");
    info->entry = rd32(&f[24]);
    const uint32_t phoff = rd32(&f[28]), shoff = rd32(&f[32]);
    const uint16_t phentsize = rd16(&f[42]), phnum = rd16(&f[44]), shentsize = rd16(&f[46]), shnum = rd16(&f[48]);
    if (phentsize < 32 || phoff + static_cast<uint64_t>(phnum) * phentsize > f.size()) return bad("corrupt program header table");
    if (gp) *gp = 0;
    auto regInfo = [&](uint64_t at) { if (gp && at + 24 <= f.size()) *gp = rd32(&f[static_cast<size_t>(at) + 20]); };
    int loaded = 0;
    for (uint16_t i = 0; i < phnum; ++i) {
        const uint8_t* ph = &f[phoff + i * phentsize];
        const uint32_t type = rd32(ph), offset = rd32(ph + 4), vaddr = rd32(ph + 8), filesz = rd32(ph + 16), memsz = rd32(ph + 20);
        if (type == 0x70000000u) regInfo(offset);
        if (type != 1 || (!memsz && !filesz)) continue;                      // PT_LOAD only
        // Some games' files say a segment is a little smaller in memory than in the file.
        const uint32_t size = std::max(memsz, filesz);
        if (static_cast<uint64_t>(offset) + filesz > f.size()) return bad("segment points outside the file");
        uint8_t* dst = bus_.hostPointer(vaddr, size);
        if (!dst) return bad("segment does not fit in PS2 RAM");
        std::memcpy(dst, &f[offset], filesz);
        std::memset(dst + filesz, 0, size - filesz);
        info->lowest = std::min(info->lowest, vaddr);
        info->highest = std::max(info->highest, vaddr + size);
        ++loaded;
    }
    if (gp && !*gp)
        for (uint32_t i = 0; i < shnum && shentsize >= 40; ++i) {
            const uint64_t at = shoff + static_cast<uint64_t>(i) * shentsize;
            if (at + 40 > f.size()) break;
            if (rd32(&f[static_cast<size_t>(at) + 4]) == 0x70000006u) { regInfo(rd32(&f[static_cast<size_t>(at) + 16])); break; }
        }
    return loaded || bad("no loadable segments");
}

// The loader service's "load ELF" (sceSifLoadElf): the program goes into RAM, and the game
// gets its entry point to start it with ExecPS2.
bool System::loadElfForGame(const std::string& path, uint32_t* entry, uint32_t* gp) {
    DiscFile f;
    std::vector<uint8_t> elf;
    std::string why = "it isn't on the disc";
    ElfInfo info;
    vuSync();
    if (iso_ && iso_->find(path, &f) && !f.isDirectory) {
        if (!iso_->readFile(f, &elf)) why = "it couldn't be read";
        else if (loadSegments(elf, &info, gp, &why)) {
            *entry = info.entry;
            execLow_ = std::min(execLow_, info.lowest); execHigh_ = std::max(execHigh_, info.highest);
            char b[320];
            std::snprintf(b, sizeof b, "[boot] game loads the program %s (entry 0x%08X)\n", path.c_str(), info.entry);
            emit(b);
            return true;
        }
    }
    emit("[boot] game couldn't load the program " + path + ": " + why + "\n");
    return false;
}

std::vector<std::string> System::readArgs(uint32_t argc, uint32_t argv) {
    std::vector<std::string> out;
    for (uint32_t i = 0; argv && i < std::min<uint32_t>(argc, 15); ++i) {
        const uint32_t p = bus_.read32(argv + i * 4);
        std::string s;
        for (uint32_t k = 0; p && k < 256; ++k) { const uint8_t c = bus_.read8(p + k); if (!c) break; s += static_cast<char>(c); }
        out.push_back(s);
    }
    return out;
}

// LoadExecPS2(path, argc, argv): the running program is replaced by another one from the disc.
void System::requestLoadExec(uint32_t pathPtr, uint32_t argc, uint32_t argv) {
    std::string path;
    for (uint32_t k = 0; pathPtr && k < 256; ++k) { const uint8_t c = bus_.read8(pathPtr + k); if (!c) break; path += static_cast<char>(c); }
    exec_ = ExecRequest{};
    exec_.args = readArgs(argc, argv);
    exec_.args.insert(exec_.args.begin(), path);
    std::string upper;
    for (char c : path) upper += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    DiscFile f;
    emit("[boot] game starts another program: " + (path.empty() ? std::string("(none)") : path) + "\n");
    if (path.empty() || upper.rfind("ROM", 0) == 0) { cpu_.requestStop(StopReason::Exit); return; }   // back to the console's menu
    if (!iso_ || !iso_->find(path, &f) || f.isDirectory || !iso_->readFile(f, &exec_.elf)) {
        cpu_.errorMessage = "the game wants to start " + path + ", which isn't on the disc";
        cpu_.requestStop(StopReason::Error);
        return;
    }
    exec_.pending = exec_.load = true;
    cpu_.requestStop(StopReason::Budget);                                    // carried out between slices
}

// ExecPS2(entry, gp, argc, argv): start a program that is in RAM already.
void System::requestExec(uint32_t entry, uint32_t gp, uint32_t argc, uint32_t argv) {
    char b[100];
    std::snprintf(b, sizeof b, "[boot] game starts the program at 0x%08X\n", entry);
    emit(b);
    exec_ = ExecRequest{};
    exec_.args = readArgs(argc, argv);
    exec_.entry = entry; exec_.gp = gp;
    exec_.pending = true;
    cpu_.requestStop(StopReason::Budget);
}

// The kernel starts over (threads, semaphores, handlers); the IOP and what runs on it stay.
bool System::applyExec() {
    vuSync();
    ExecRequest e = std::move(exec_);
    exec_ = ExecRequest{};
    if (e.load) {
        ElfInfo info;
        std::string why;
        if (uint8_t* p = bus_.hostPointer(0x00100000, Bus::kRamSize - 0x00100000)) std::memset(p, 0, Bus::kRamSize - 0x00100000);
        if (!loadSegments(e.elf, &info, nullptr, &why)) {
            cpu_.errorMessage = "couldn't start " + e.args[0] + ": " + why;
            return false;
        }
        e.entry = info.entry;
        execLow_ = info.lowest; execHigh_ = info.highest;
    }
    if (execLow_ < execHigh_) {
        std::string hooks;
        if (cpu_.installLibHooks(execLow_, std::min<uint32_t>(execHigh_, Bus::kRamSize), &hooks)) emit(hooks);
    }
    execLow_ = 0xFFFFFFFFu; execHigh_ = 0;
    const uint64_t clock = cpu_.instructionCount;
    cpu_.reset(e.entry);
    cpu_.instructionCount = clock;                                          // time goes on
    bootArgs_ = e.args;
    stackBase_ = Bus::kRamSize - 0x10000;
    cpu_.gpr[28].lo = sext(e.gp);
    cpu_.gpr[29].lo = sext(Bus::kRamSize - 0x10);
    resetKernel(true);
    if (!modCodes.empty()) { writeCodes(true); writeCodes(false); }          // the program may be the one they are for
    return true;
}

// ---------------------------------------------------------------- alarms

uint32_t System::setAlarm(uint32_t lines, uint32_t callback, uint32_t arg) {
    if (alarms_.size() >= 64) return 0xFFFFFFFFu;
    lines &= 0xFFFF;
    uint32_t id = 0;
    while (std::any_of(alarms_.begin(), alarms_.end(), [&](const Alarm& a) { return a.id == id; })) ++id;
    alarms_.push_back({id, lines, callback, arg, static_cast<uint32_t>(cpu_.gpr[28].lo), now() + lines * timerDivider(3)});
    return id;
}

uint32_t System::releaseAlarm(uint32_t id) {
    for (size_t i = 0; i < alarms_.size(); ++i) {
        if (alarms_[i].id != id) continue;
        const uint64_t left = alarms_[i].due > now() ? (alarms_[i].due - now()) / timerDivider(3) : 0;
        alarms_.erase(alarms_.begin() + static_cast<long>(i));
        return static_cast<uint32_t>(left);
    }
    return 0xFFFFFFFFu;
}

// Calls the game back for an alarm that is due: callback(id, lines, arg), as an interrupt.
bool System::deliverAlarm() {
    size_t best = alarms_.size();
    for (size_t i = 0; i < alarms_.size(); ++i)
        if (alarms_[i].due <= now() && (best == alarms_.size() || alarms_[i].due < alarms_[best].due)) best = i;
    if (best == alarms_.size()) return false;
    const Alarm a = alarms_[best];
    alarms_.erase(alarms_.begin() + static_cast<long>(best));
    UserCall call;
    call.saved = saveState();
    call.cause = 12;
    call.isInterrupt = true;
    call.keepV0 = true;
    userCalls_.push_back(call);
    startInterrupt(a.callback, a.id, a.lines, a.gp);
    cpu_.gpr[6].lo = sext(a.arg);
    return true;
}

// ---------------------------------------------------------------- CD/DVD services

std::string System::romFile(const std::string& lowerPath) const {
    // The console's version file, which games read to tell the region: "0160" + region + type + date.
    if (lowerPath.rfind("rom0:romver", 0) != 0) return "";
    const std::string& id = bootInfo_.gameId;
    const char region = id.size() > 2 && id[2] == 'E' ? 'E' : id.size() > 2 && id[2] == 'P' ? 'J' : 'A';
    return std::string("0160") + region + "C20020207\n";
}

bool System::discToEe(uint32_t lsn, uint32_t count, uint32_t dest, uint32_t sectorSize) {
    if (!disc_ || count > 0x8000) return false;
    std::vector<uint8_t> sector(std::max(Disc::kSectorSize, sectorSize));
    for (uint32_t i = 0; i < count; ++i) {
        if (!disc_->readAs(lsn + i, sectorSize, sector.data())) return false;
        const uint32_t at = dest + i * sectorSize;
        dmaWatch("disc read", at, sectorSize, lsn + i);
        if (uint8_t* p = bus_.hostPointer(at, sectorSize)) std::memcpy(p, sector.data(), sectorSize);
        else for (uint32_t k = 0; k < sectorSize; ++k) bus_.write8(at + k, sector[k]);
    }
    return true;
}

// How long the drive needs for the call in lastRpcPayload_, or a negative number for one that is
// answered at once. Commands go through one after the other, so anything after a long one waits.
double System::cdCommandSeconds(uint32_t sid, uint32_t fn) {
    const std::vector<uint8_t>& in = lastRpcPayload_;
    auto arg = [&](size_t i) { return i * 4 + 4 <= in.size() ? rd32(&in[i * 4]) : 0u; };
    const bool dvd = !disc_ || disc_->isDvd();
    if ((sid == 0x8000059A || sid == 0x8000059C) && arg(0) == 0 && tray_.state != DiscTray::Ready) return tray_.secondsLeft + 0.05;   // until the new disc is there
    if (sid == 0x80000595) {
        switch (fn) {
        case 1: case 2: case 3: case 13: case 19: return drive_.seconds(arg(0), std::min(arg(1), 0x8000u), dvd);
        case 5: return drive_.seconds(arg(0), 0, dvd);
        case 4: case 6: case 7: case 8: return 0.0002;          // contents, standby, stop, pause
        case 9: if (drive_.likeConsole && arg(3) == 2) return drive_.seconds(streamLsn_, std::min(arg(1), 0x8000u), dvd); break;
        case 15: {
            double t = 0;
            for (size_t i = 0; i < 64; ++i) {
                if (arg(i * 3) == 0xFFFFFFFFu || arg(i * 3 + 1) == 0xFFFFFFFFu || arg(i * 3 + 2) == 0xFFFFFFFFu) break;
                t += drive_.seconds(arg(i * 3), std::min(arg(i * 3 + 1), 0x8000u), dvd);
            }
            return t; }
        default: break;
        }
        return cdJobs_.empty() ? -1 : 0;
    }
    if (sid == 0x80000597) return cdJobs_.empty() ? -1 : 0;     // the same thread on the IOP serves file searches
    if ((sid == 0x8000059A || sid == 0x8000059C) && arg(0) == 0) return cdJobs_.empty() ? -1 : 0;   // "wait until ready"
    return -1;
}

bool System::cdService(uint32_t sid, uint32_t fn, uint32_t recv, uint32_t recvSize) {
    const std::vector<uint8_t>& in = lastRpcPayload_;
    auto arg = [&](size_t i) { return i * 4 + 4 <= in.size() ? rd32(&in[i * 4]) : 0u; };
    auto reply = [&](uint32_t off, uint32_t v) { if (recv && off + 4 <= recvSize) bus_.write32(recv + off, v); };
    // A read's mode says how much of each sector it wants; only CDs have more than the data.
    auto sectorBytes = [&](uint32_t mode) {
        const uint32_t pattern = disc_ && !disc_->isDvd() ? (mode >> 16) & 0xFF : 0;
        return pattern == 1 ? 2328u : pattern == 2 ? 2340u : 2048u;
    };

    switch (sid) {
    case 0x80000592:                                    // init: { result, module versions (0: the oldest kind) }
        reply(0, 1);
        return true;
    case 0x8000059A: case 0x8000059C:                   // is the drive ready? { 0: wait for it, 1: just ask } -> 2: yes, 6: no
        reply(0, arg(0) && (!cdJobs_.empty() || tray_.state != DiscTray::Ready) ? 6 : 2);
        return true;
    case 0x80000597: {                                  // search file: { sceCdlFILE, [attributes], name[256], address, [layer] }
        const size_t at = in.size() >= 0x128 ? 36 : 32; // (the attributes came with later libraries)
        if (in.size() < at + 260) return false;
        std::string name;
        for (size_t i = at; i < at + 256 && in[i]; ++i) name += static_cast<char>(in[i]);
        const uint32_t dest = rd32(&in[at + 256]);
        DiscFile f;
        const bool found = iso_ && iso_->find(name, &f);
        if (searchLogged_ < 60 || (!found && searchLogged_ < 200)) {
            ++searchLogged_;
            char b[360];
            std::snprintf(b, sizeof b, "[cd] search \"%s\": %s (sector %u, %u bytes)\n", name.c_str(), found ? "found" : "NOT FOUND", f.lba, f.size);
            emit(b);
        }
        if (found && dest) {
            uint8_t out[36] = {};
            std::memcpy(out, &f.lba, 4); std::memcpy(out + 4, &f.size, 4);
            for (size_t i = 0; i < 15 && i < f.name.size(); ++i) out[8 + i] = static_cast<uint8_t>(f.name[i]);
            out[32] = f.isDirectory ? 2 : 0;
            for (size_t i = 0; i < at; ++i) bus_.write8(dest + static_cast<uint32_t>(i), out[i]);
        }
        reply(0, found ? 1 : 0);
        return true; }

    case 0x80000593:                                    // S-commands (answered at once)
        switch (fn) {
        case 1: {                                       // read the clock (Japan's time, two decimal digits per byte)
            const std::time_t t = std::time(nullptr) + 9 * 3600;
            const std::tm* c = std::gmtime(&t);
            auto bcd = [](int v) { return static_cast<uint32_t>((v / 10) << 4 | v % 10); };
            reply(0, 1);
            if (c) {
                reply(4, bcd(c->tm_sec) << 8 | bcd(c->tm_min) << 16 | bcd(c->tm_hour) << 24);
                reply(8, bcd(c->tm_mday) << 8 | bcd(c->tm_mon + 1) << 16 | bcd(c->tm_year % 100) << 24);
            }
            return true; }
        case 3: reply(0, tray_.type(disc_ && disc_->isDvd())); return true;   // disc type: PS2 DVD / PS2 CD, or none yet
        case 4: reply(0, cdLastError_); return true;
        case 5: reply(0, 1); reply(4, tray_.asked() ? 1 : 0); return true;    // tray: was it opened since the last time?
        case 12: reply(0, tray_.status(!cdJobs_.empty())); return true;   // drive status: turning and ready, or reading
        case 22:                                        // stop what it is doing
            if (!cdJobs_.empty()) { cdJobs_.front().due = now(); cdJobs_.front().aborted = true; }
            reply(0, 1);
            return true;
        case 35: reply(0, 0); return true;              // thread priority: ok
        case 39: {                                      // two layers? { result, yes/no, where layer 1 starts }
            const bool dual = iso_ && iso_->dualLayer();
            reply(0, 1); reply(4, dual ? 1 : 0); reply(8, dual ? iso_->layer1Start() : 0);
            return true; }
        default: reply(0, 1); return true;              // done, status 0 (tray, power, settings...)
        }

    case 0x80000595:                                    // N-commands
        switch (fn) {
        case 1: case 3: case 19: {                      // read: { lsn, sectors, address, mode, edges, progress }
            const uint32_t lsn = arg(0), count = arg(1), dest = arg(2), edges = arg(4);
            const uint32_t size = sectorBytes(arg(3));
            const bool ok = discToEe(lsn, count, dest, size);
            if (fn == 1 && ok && arg(5)) bus_.write32(arg(5), count * size);       // sceCdGetReadPos
            // We write straight into EE memory, so the "unaligned edges" block reports nothing left over.
            if (edges) for (uint32_t k = 0; k < 16; k += 4) bus_.write32(edges + k, 0);
            cdLastError_ = ok ? 0 : disc_ ? 0x30 : 0x13;           // read error, or not ready: the door is open
            ++cdReads_;
            if (rpcTracing() || cdReads_ <= 8 || !ok) {
                char b[128];
                std::snprintf(b, sizeof b, "[cd] read %u sector(s) from %u into 0x%08X%s\n", count, lsn, dest, ok ? "" : " FAILED");
                emit(b);
            } else if (cdReads_ == 9) emit("[cd] (further reads not listed; --rpc-log FROM:TO lists them)\n");
            return true; }
        case 2: {                                       // CD audio: whole sectors (from a raw image)
            const uint32_t pattern = (arg(3) >> 16) & 0xFF;
            const bool ok = disc_ && !disc_->isDvd() && discToEe(arg(0), arg(1), arg(2), pattern == 1 ? 2368 : pattern == 2 ? 2448 : 2352);
            if (arg(4)) for (uint32_t k = 0; k < 16; k += 4) bus_.write32(arg(4) + k, 0);
            cdLastError_ = ok ? 0 : 0x30;
            return true; }
        case 4: {                                       // table of contents: { address }
            if (disc_ && arg(0)) {
                const std::vector<uint8_t> toc = disc_->tableOfContents(iso_ && iso_->dualLayer(), iso_ ? iso_->layer1Start() : 0);
                for (uint32_t k = 0; k < toc.size(); ++k) bus_.write8(arg(0) + k, toc[k]);
            }
            reply(0, 1); reply(4, disc_ && disc_->isDvd() ? 1 : 0);
            return true; }
        case 9: {                                       // streaming: { lsn, sectors, address, command, mode }
            const uint32_t lsn = arg(0), count = arg(1), dest = arg(2), command = arg(3);
            uint32_t r = 1;
            switch (command) {
            case 1: streamLsn_ = lsn; break;                                         // start
            case 2: {                                                                // read: count | error << 16
                const uint32_t n = std::min<uint32_t>(count, 0x7FFF);
                if (n && discToEe(streamLsn_, n, dest, 2048)) { streamLsn_ += n; r = n; }
                else r = n ? 0x32u << 16 : 0;
                break; }
            case 4: case 9: streamLsn_ = lsn; break;                                 // seek
            case 5: streamSize_ = lsn; break;                                        // init: buffer size in sectors
            case 6: r = streamSize_; break;                                          // how much is buffered: all of it
            default: break;                                                          // stop, pause, resume
            }
            reply(0, r);
            return true; }
        case 13: {                                      // read into IOP memory
            const uint32_t lsn = arg(0), count = arg(1), dest = arg(2) & 0x1FFFFF;
            const uint64_t bytes = static_cast<uint64_t>(count) * 2048;
            const bool ok = disc_ && dest + bytes <= bus_.iopRam.size() && disc_->readSectors(lsn, count, &bus_.iopRam[dest]);
            cdLastError_ = ok ? 0 : 0x30;
            return true; }
        case 14: reply(0, tray_.state == DiscTray::Ready ? 2 : 6); return true;
        case 15: {                                      // several reads: { lsn, sectors, address (bit 0: IOP) }[64], then the mode
            const uint32_t size = sectorBytes(arg(65 * 3));
            uint32_t bytes = 0;
            bool ok = true;
            for (size_t i = 0; i < 64 && ok; ++i) {
                const uint32_t lsn = arg(i * 3), count = arg(i * 3 + 1), dest = arg(i * 3 + 2);
                if (lsn == 0xFFFFFFFFu || count == 0xFFFFFFFFu || dest == 0xFFFFFFFFu) break;
                if (dest & 1) {
                    const uint32_t at = dest & 0x1FFFFE;
                    ok = disc_ && at + static_cast<uint64_t>(count) * 2048 <= bus_.iopRam.size() && disc_->readSectors(lsn, count, &bus_.iopRam[at]);
                } else ok = discToEe(lsn, count, dest, size);
                bytes += count * size;
            }
            if (arg(65 * 3 + 1)) bus_.write32(arg(65 * 3 + 1), bytes);
            cdLastError_ = ok ? 0 : 0x30;
            return true; }
        default: reply(0, 1); return true;              // seek, standby, stop, pause...
        }
    default:
        return false;
    }
}

} // namespace ps2
