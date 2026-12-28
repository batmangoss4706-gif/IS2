#include "ps2core/memcard.h"
#include <algorithm>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace fs = std::filesystem;

namespace ps2 {

namespace {
// sceMc result codes
constexpr int32_t kOk = 0, kChangedCard = -1, kNoEntry = -4, kDenied = -5, kNotEmpty = -6, kTooManyHandles = -7,
                  kNoCard = -10;
constexpr uint32_t kOpenRead = 1, kOpenWrite = 2, kOpenCreate = 0x200, kOpenTrunc = 0x400, kMakeDir = 0x40;

uint32_t rd32(const std::vector<uint8_t>& p, size_t off) {
    uint32_t v = 0;
    if (off + 4 <= p.size()) std::memcpy(&v, &p[off], 4);
    return v;
}
std::string rdStr(const std::vector<uint8_t>& p, size_t off, size_t max) {
    std::string s;
    for (size_t i = off; i < p.size() && i < off + max && p[i]; ++i) s += static_cast<char>(p[i]);
    return s;
}
void put32(std::vector<uint8_t>& r, size_t off, uint32_t v) {
    if (off + 4 <= r.size()) std::memcpy(&r[off], &v, 4);
}
// Simple '*' / '?' match, case-sensitive like the memory card file system.
bool match(const char* pat, const char* s) {
    if (!*pat) return !*s;
    if (*pat == '*') return match(pat + 1, s) || (*s && match(pat, s + 1));
    if (*s && (*pat == '?' || *pat == *s)) return match(pat + 1, s + 1);
    return false;
}
// sceMcStDateTime: { resv, sec, min, hour, day, month, year(u16) }
void putTime(uint8_t* d, std::time_t t) {
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    d[0] = 0; d[1] = static_cast<uint8_t>(tm.tm_sec); d[2] = static_cast<uint8_t>(tm.tm_min); d[3] = static_cast<uint8_t>(tm.tm_hour);
    d[4] = static_cast<uint8_t>(tm.tm_mday); d[5] = static_cast<uint8_t>(tm.tm_mon + 1);
    const uint16_t y = static_cast<uint16_t>(tm.tm_year + 1900);
    std::memcpy(d + 6, &y, 2);
}
// When a file was last written; for a folder, when anything in it was. Games compare this
// between loading and saving to tell whether it is still the same save (Midnight Club 3
// refuses to save if it changed), so it must only move when something is written.
std::time_t modified(const fs::path& p, bool isDir) {
    struct stat st{};
    std::time_t t = stat(p.string().c_str(), &st) == 0 ? st.st_mtime : 0;
    if (!isDir) return t;
    std::error_code ec;
    std::time_t newest = 0;
    for (const auto& e : fs::directory_iterator(p, ec))
        if (stat(e.path().string().c_str(), &st) == 0) newest = std::max<std::time_t>(newest, st.st_mtime);
    return newest ? newest : t;
}
}

void MemoryCards::reset() {
    handles_.clear();
    nextFd_ = 1;
    infoSeen_[0] = infoSeen_[1] = false;
    curDir_[0] = curDir_[1] = "/";
    dirAt_ = 0;
}

void MemoryCards::writeEe(uint32_t addr, const void* data, uint32_t size) {
    if (!eeMemory || !size) return;
    if (uint8_t* p = eeMemory(addr & 0x1FFFFFFF, size)) std::memcpy(p, data, size);
}

bool MemoryCards::readEe(uint32_t addr, void* data, uint32_t size) {
    if (!eeMemory || !size) return size == 0;
    const uint8_t* p = eeMemory(addr & 0x1FFFFFFF, size);
    if (!p) return false;
    std::memcpy(data, p, size);
    return true;
}

// PS2 path (absolute, or relative to the card's current folder) -> normalised PS2 path.
std::string MemoryCards::resolve(int port, const std::string& name) const {
    std::string p = name.empty() || name[0] != '/' ? curDir_[port & 1] + "/" + name : name;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= p.size()) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        const std::string part = p.substr(i, j - i);
        if (part == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!part.empty() && part != ".") parts.push_back(part);
        i = j + 1;
    }
    std::string out;
    for (const auto& s : parts) out += "/" + s;
    return out.empty() ? "/" : out;
}

std::string MemoryCards::hostPath(int port, const std::string& psPath) const {
    const std::string& folder = cardFolder[port & 1];
    return (fs::path(root) / (folder.empty() ? (port ? "slot2" : "slot1") : folder)).string() + psPath;
}

std::string MemoryCards::rawFile(int slot) const {
    return root.empty() || !slotPresent[slot & 1] || cardFolder[slot & 1].empty() ? std::string() : hostPath(slot & 1, "/.card.ps2");
}

uint32_t MemoryCards::commandNumber(uint32_t fn) {
    if (fn < 0x70 || fn > 0x80) return fn;
    static constexpr uint8_t newer[17] = {0xFE, 0x02, 0x03, 0x05, 0x06, 0x04, 0x0D, 0x10, 0x01, 0x0F, 0x0A, 0x0C, 0x0E, 0x34, 0x35, 0x36, 0x11};
    return newer[fn - 0x70];
}

bool MemoryCards::call(uint32_t fn, const std::vector<uint8_t>& in, std::vector<uint8_t>& reply) {
    // mcDescParam_t: { fd, port, slot, size, offset, origin, buffer, param, data[16] }
    // name params:   { port, slot, flags, maxent, table/curdir, name[1024] }
    auto result = [&](int32_t v) { put32(reply, 0, static_cast<uint32_t>(v)); };
    const uint32_t endBytes = fn >= 0x70 && fn <= 0x80 ? 48 : 192;      // the early libraries' block for extra answers is smaller
    fn = commandNumber(fn);
    const bool haveRoot = !root.empty();
    auto cardIn = [&](int port) { return haveRoot && port >= 0 && port < 2 && slotPresent[port] && !cardFolder[port].empty(); };
    switch (fn) {
    case 0xFE:                                                  // init
        result(kOk); put32(reply, 4, 0x0210); put32(reply, 8, 0x0210);
        return true;
    case 0x0A:                                                  // flush(fd)
        result(handles_.count(static_cast<int>(rd32(in, 0))) ? kOk : kDenied);
        return true;
    case 0x14: case 0x0E: case 0x10: case 0x11: case 0x33:      // priority / set info / format / unformat / check
        result(kOk);
        return true;
    case 0x01: {                                                // get info
        const int port = static_cast<int>(rd32(in, 4)) & 1;
        const uint32_t param = rd32(in, 28);
        uint8_t ep[192] = {};
        if (!cardIn(port)) { if (param) writeEe(param, ep, endBytes); result(kNoCard); return true; }
        fs::create_directories(hostPath(port, ""));
        const int32_t type = 2, freeClusters = 0x1F00, formatted = 1;   // a PS2 card, ~7.75 MB free
        std::memcpy(ep + 0, &type, 4); std::memcpy(ep + 4, &freeClusters, 4); if (endBytes > 144) std::memcpy(ep + 144, &formatted, 4);
        if (param) writeEe(param, ep, endBytes);
        result(infoSeen_[port] ? kOk : kChangedCard);           // first look: "a new card was inserted"
        infoSeen_[port] = true;
        return true; }
    case 0x02: {                                                // open(port, slot, flags, name)
        const int port = static_cast<int>(rd32(in, 0)) & 1;
        const uint32_t flags = rd32(in, 8);
        if (!cardIn(port)) { result(kNoCard); return true; }
        const std::string ps = resolve(port, rdStr(in, 20, 1024));
        const std::string host = hostPath(port, ps);
        std::error_code ec;
        if (flags & kMakeDir) {
            if (fs::exists(host, ec)) { result(kNoEntry); return true; }   // MCMAN: "already exists" is -4, which games accept
            fs::create_directories(host, ec);
            if (log) log("[mc] created folder " + ps + "\n");
            result(ec ? kDenied : kOk);
            return true;
        }
        if (fs::is_directory(host, ec)) { result(kDenied); return true; }
        const bool exists = fs::exists(host, ec);
        if (!exists && !(flags & kOpenCreate)) { result(kNoEntry); return true; }
        if (!exists || (flags & kOpenTrunc)) {
            fs::create_directories(fs::path(host).parent_path(), ec);
            std::ofstream(host, std::ios::binary | std::ios::trunc);
        }
        if (handles_.size() >= 32) { result(kTooManyHandles); return true; }
        const int fd = nextFd_++;
        handles_[fd] = Handle{port, host, 0, (flags & kOpenWrite) != 0};
        if (log) log("[mc] open " + ps + "\n");
        result(fd);
        return true; }
    case 0x03:                                                  // close(fd)
        result(handles_.erase(static_cast<int>(rd32(in, 0))) ? kOk : kDenied);
        return true;
    case 0x04: {                                                // seek(fd, offset, origin)
        auto it = handles_.find(static_cast<int>(rd32(in, 0)));
        if (it == handles_.end()) { result(kDenied); return true; }
        std::error_code ec;
        const int64_t size = static_cast<int64_t>(fs::file_size(it->second.path, ec));
        const int32_t off = static_cast<int32_t>(rd32(in, 16));
        const uint32_t origin = rd32(in, 20);
        const int64_t base = origin == 1 ? it->second.pos : origin == 2 ? size : 0;
        it->second.pos = static_cast<uint32_t>(std::max<int64_t>(0, base + off));
        result(static_cast<int32_t>(it->second.pos));
        return true; }
    case 0x05: {                                                // read(fd, size, buffer, param)
        auto it = handles_.find(static_cast<int>(rd32(in, 0)));
        if (it == handles_.end()) { result(kDenied); return true; }
        const uint32_t size = rd32(in, 12), buffer = rd32(in, 24), param = rd32(in, 28);
        std::ifstream f(it->second.path, std::ios::binary);
        f.seekg(it->second.pos);
        std::vector<uint8_t> data(size);
        f.read(reinterpret_cast<char*>(data.data()), size);
        const uint32_t got = static_cast<uint32_t>(std::max<std::streamsize>(0, f.gcount()));
        writeEe(buffer, data.data(), got);
        it->second.pos += got;
        uint8_t ep[192] = {};                                   // nothing left to fix up for alignment
        if (param) writeEe(param, ep, endBytes);
        result(static_cast<int32_t>(got));
        return true; }
    case 0x06: {                                                // write(fd, size, origin=head bytes, buffer, data[16])
        auto it = handles_.find(static_cast<int>(rd32(in, 0)));
        if (it == handles_.end() || !it->second.write) { result(kDenied); return true; }
        const uint32_t size = rd32(in, 12), head = std::min<uint32_t>(rd32(in, 20), 16), buffer = rd32(in, 24);
        std::vector<uint8_t> data(head + size);
        for (uint32_t i = 0; i < head && 32 + i < in.size(); ++i) data[i] = in[32 + i];
        if (size && !readEe(buffer, data.data() + head, size)) { result(kDenied); return true; }
        std::fstream f(it->second.path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(it->second.pos);
        f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        it->second.pos += static_cast<uint32_t>(data.size());
        result(static_cast<int32_t>(data.size()));
        return true; }
    case 0x0C: {                                                // chdir(port, slot, curdir out, name)
        const int port = static_cast<int>(rd32(in, 0)) & 1;
        if (!cardIn(port)) { result(kNoCard); return true; }
        const uint32_t out = rd32(in, 16);
        const std::string old = curDir_[port];
        const std::string ps = resolve(port, rdStr(in, 20, 1024));
        std::error_code ec;
        if (!fs::is_directory(hostPath(port, ps), ec)) { result(kNoEntry); return true; }
        curDir_[port] = ps;
        if (out) writeEe(out, old.c_str(), static_cast<uint32_t>(old.size() + 1));
        result(kOk);
        return true; }
    case 0x0D: {                                                // getdir(port, slot, flags, maxent, table, name)
        const int port = static_cast<int>(rd32(in, 0)) & 1;
        if (!cardIn(port)) { result(kNoCard); return true; }
        const int maxent = static_cast<int>(rd32(in, 12));
        const uint32_t table = rd32(in, 16);
        const std::string ps = resolve(port, rdStr(in, 20, 1024));
        const size_t slash = ps.find_last_of('/');
        const std::string dir = ps.substr(0, slash == 0 ? 1 : slash), pattern = ps.substr(slash + 1);
        const std::string hostDir = hostPath(port, dir == "/" ? "" : dir);
        std::error_code ec;
        fs::create_directories(hostPath(port, ""), ec);
        // A folder that isn't there is an error, not an empty folder: Crash Twinsanity took "." and ".." for
        // a save of its own and never made the folder. (Nothing in an existing folder fits: 0.)
        if (!fs::is_directory(hostDir, ec)) { result(kNoEntry); return true; }
        std::vector<std::pair<std::string, bool>> names;        // name, is directory
        if (dir != "/") { names.push_back({".", true}); names.push_back({"..", true}); }
        for (const auto& e : fs::directory_iterator(hostDir, ec))
            if (std::string name = e.path().filename().string(); name[0] != '.') names.push_back({std::move(name), e.is_directory()});   // (rawFile, .DS_Store)
        // Mode 1 goes on where the last call stopped (for lists longer than the game's table).
        if (!(rd32(in, 8) & 1)) dirAt_ = 0;
        int count = 0;
        size_t fits = 0;
        for (const auto& [name, isDir] : names) {
            if (count >= maxent) break;
            if (!match(pattern.c_str(), name.c_str())) continue;
            if (fits++ < dirAt_) continue;
            uint8_t ent[64] = {};
            const fs::path item = name == "." ? fs::path(hostDir) : name == ".." ? fs::path(hostDir).parent_path() : fs::path(hostDir) / name;
            const std::time_t when = modified(item, isDir);
            putTime(ent, when); putTime(ent + 8, when);         // created, modified
            uint32_t size = 0;
            if (!isDir) size = static_cast<uint32_t>(fs::file_size(fs::path(hostDir) / name, ec));
            else if (name != "." && name != "..") {
                for (const auto& sub : fs::directory_iterator(fs::path(hostDir) / name, ec)) { (void)sub; ++size; }
                size += 2;
            }
            std::memcpy(ent + 16, &size, 4);
            const uint16_t attr = isDir ? 0x8427 : 0x8497;
            std::memcpy(ent + 20, &attr, 2);
            std::strncpy(reinterpret_cast<char*>(ent + 32), name.c_str(), 31);
            if (table) writeEe(table + static_cast<uint32_t>(count) * 64, ent, 64);
            ++count;
        }
        dirAt_ += static_cast<size_t>(count);
        result(count);
        return true; }
    case 0x0F: {                                                // delete(port, slot, flags, name)
        const int port = static_cast<int>(rd32(in, 0)) & 1;
        if (!cardIn(port)) { result(kNoCard); return true; }
        const std::string host = hostPath(port, resolve(port, rdStr(in, 20, 1024)));
        std::error_code ec;
        if (!fs::exists(host, ec)) { result(kNoEntry); return true; }
        if (fs::is_directory(host, ec) && !fs::is_empty(host, ec)) { result(kNotEmpty); return true; }
        fs::remove(host, ec);
        result(ec ? kDenied : kOk);
        return true; }
    case 0x12:                                                  // free entries in a folder
        result(0x20);
        return true;
    default:
        return false;
    }
}

} // namespace ps2
