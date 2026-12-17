#include "ps2core/disc.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <thread>
#include <sys/types.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ps2 {

namespace {
// 64-bit file positions on every platform (DVD images are bigger than 4 GB).
#ifdef _WIN32
using FileOffset = long long;
int seek64(std::FILE* f, FileOffset off, int whence) { return _fseeki64(f, off, whence); }
FileOffset tell64(std::FILE* f) { return _ftelli64(f); }
std::FILE* openUtf8(const std::string& path) {
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (n <= 0) return nullptr;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &w[0], n);
    return _wfopen(w.c_str(), L"rb");
}
#else
using FileOffset = off_t;
int seek64(std::FILE* f, FileOffset off, int whence) { return fseeko(f, off, whence); }
FileOffset tell64(std::FILE* f) { return ftello(f); }
std::FILE* openUtf8(const std::string& path) { return std::fopen(path.c_str(), "rb"); }
#endif

uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// "SLUS_203.12;1" -> "SLUS_203.12", "README." -> "README"
std::string cleanName(std::string s) {
    size_t semi = s.find(';');
    if (semi != std::string::npos) s.resize(semi);
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool parseRecord(const uint8_t* r, DiscFile* out) {
    const uint8_t len = r[0];
    if (len < 34) return false;
    const uint8_t nameLen = r[32];
    if (33u + nameLen > len) return false;
    out->lba = le32(r + 2);
    out->size = le32(r + 10);
    out->isDirectory = (r[25] & 2) != 0;
    if (nameLen == 1 && r[33] == 0) out->name = ".";
    else if (nameLen == 1 && r[33] == 1) out->name = "..";
    else out->name = cleanName(std::string(reinterpret_cast<const char*>(r + 33), nameLen));
    return true;
}
} // namespace

// ---------------------------------------------------------------- Disc

Disc::~Disc() { close(); }

void Disc::close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
    sectors_ = 0;
}

bool Disc::open(const std::string& path, std::string* error) {
    close();
    auto bad = [&](const std::string& why) { if (error) *error = why; close(); return false; };
    file_ = openUtf8(path);
    if (!file_) return bad("couldn't open the file");
    if (seek64(file_, 0, SEEK_END) != 0) return bad("couldn't read the file size");
    const uint64_t size = static_cast<uint64_t>(tell64(file_));
    seek64(file_, 0, SEEK_SET);

    uint8_t head[16] = {};
    if (std::fread(head, 1, sizeof head, file_) != sizeof head) return bad("file is too small to be a disc image");
    static const uint8_t sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    if (std::memcmp(head, sync, 12) == 0 && size % 2352 == 0) {
        rawSectorSize_ = 2352;                     // raw CD image (.bin)
        dataOffset_ = head[15] == 2 ? 24 : 16;     // mode 2 form 1 vs mode 1
        rawBuf_.resize(2352);
    } else {
        rawSectorSize_ = kSectorSize;              // plain .iso
        dataOffset_ = 0;
    }
    sectors_ = static_cast<uint32_t>(size / rawSectorSize_);
    if (sectors_ < 17) return bad("file is too small to be a disc image");
    return true;
}

// Reads len bytes at off. Short reads and passing errors (a file the system is
// still fetching, an interrupted call) get several more tries before giving up;
// a failure is counted so it shows in the logs instead of handing the game junk.
bool Disc::readAt(uint64_t off, uint8_t* out, size_t len) {
    size_t done = 0;
    for (int attempt = 0; attempt < 8 && done < len; ++attempt) {
        if (attempt) {
            ++readStats.retried;
            std::this_thread::sleep_for(std::chrono::milliseconds(attempt < 3 ? 1 : 20));
        }
#ifdef _WIN32
        std::clearerr(file_);
        if (seek64(file_, static_cast<FileOffset>(off + done), SEEK_SET) != 0) { readStats.lastErrno = errno; continue; }
        done += std::fread(out + done, 1, len - done, file_);
        if (done < len) readStats.lastErrno = errno;
#else
        while (done < len) {             // pread: one call, no shared file position
            const ssize_t r = pread(fileno(file_), out + done, len - done, static_cast<off_t>(off + done));
            if (r > 0) { done += static_cast<size_t>(r); continue; }
            readStats.lastErrno = r < 0 ? errno : 0;
            if (r < 0 && errno == EINTR) continue;
            break;
        }
#endif
    }
    return done == len;
}

bool Disc::readSectors(uint32_t lba, uint32_t count, uint8_t* out) {
    if (!file_ || count == 0 || lba >= sectors_ || count > sectors_ - lba) return false;
    bool ok = true;
    if (rawSectorSize_ == kSectorSize) {
        ok = readAt(static_cast<uint64_t>(lba) * kSectorSize, out, static_cast<size_t>(count) * kSectorSize);
    } else {
        for (uint32_t i = 0; i < count && ok; ++i) {
            ok = readAt(static_cast<uint64_t>(lba + i) * rawSectorSize_, rawBuf_.data(), rawSectorSize_);
            if (ok) std::memcpy(out + static_cast<size_t>(i) * kSectorSize, rawBuf_.data() + dataOffset_, kSectorSize);
        }
    }
    if (!ok) { ++readStats.failed; readStats.lastFailedLba = lba; }
    return ok;
}

// ---------------------------------------------------------------- ISO9660

bool Iso9660::mount(std::string* error) {
    mounted_ = false;
    uint8_t s[Disc::kSectorSize];
    for (uint32_t lba = 16; lba < 32; ++lba) {
        if (!disc_.readSectors(lba, 1, s)) break;
        if (std::memcmp(s + 1, "CD001", 5) != 0) break;
        if (s[0] == 255) break;                    // descriptor set terminator
        if (s[0] != 1) continue;                   // not the primary volume descriptor
        if (!parseRecord(s + 156, &root_)) break;
        root_.name = "";
        root_.isDirectory = true;
        volumeId_ = trim(std::string(reinterpret_cast<const char*>(s + 40), 32));
        mounted_ = true;
        // Layer 1 of a DVD9 starts right after layer 0's volume: its own volume
        // descriptor sits 16 sectors in (like on layer 0).
        layer1_ = false;
        uint32_t volSize = 0;
        std::memcpy(&volSize, s + 80, 4);
        uint8_t s1[Disc::kSectorSize];
        if (volSize > 16 && volSize < disc_.sectorCount() && disc_.readSectors(volSize, 1, s1) &&
            std::memcmp(s1 + 1, "CD001", 5) == 0 && s1[0] == 1 && parseRecord(s1 + 156, &root1_)) {
            layer1_ = true;
            layer1Start_ = volSize - 16;
            root1_.name = "";
            root1_.isDirectory = true;
            root1_.lba += layer1Start_;
        }
        return true;
    }
    if (error) *error = "no ISO9660 file system found (is this a PS2 or PS1 disc image?)";
    return false;
}

std::vector<DiscFile> Iso9660::list(const DiscFile& dir) {
    return list(dir, layer1_ && dir.lba >= layer1Start_ && dir.lba >= root1_.lba ? layer1Start_ : 0);
}

std::vector<DiscFile> Iso9660::list(const DiscFile& dir, uint32_t base) {
    std::vector<DiscFile> out;
    if (!mounted_ || !dir.isDirectory) return out;
    const uint32_t sectors = std::min<uint32_t>((dir.size + Disc::kSectorSize - 1) / Disc::kSectorSize, 4096);
    std::vector<uint8_t> buf(static_cast<size_t>(sectors) * Disc::kSectorSize);
    if (!sectors || !disc_.readSectors(dir.lba, sectors, buf.data())) return out;

    size_t pos = 0;
    while (pos < buf.size()) {
        const uint8_t len = buf[pos];
        if (len == 0) {                            // records never cross sectors: skip padding
            pos = (pos / Disc::kSectorSize + 1) * Disc::kSectorSize;
            continue;
        }
        if (pos + len > buf.size()) break;
        DiscFile f;
        if (parseRecord(&buf[pos], &f) && f.name != "." && f.name != "..") { f.lba += base; out.push_back(f); }
        pos += len;
    }
    return out;
}

bool Iso9660::find(const std::string& rawPath, DiscFile* out) {
    if (!mounted_) return false;
    std::string path = rawPath;
    size_t colon = path.find(':');                 // drop "cdrom0:" style device prefixes
    if (colon != std::string::npos) path = path.substr(colon + 1);
    std::replace(path.begin(), path.end(), '/', '\\');
    if (findIn(root_, 0, path, out)) return true;
    return layer1_ && findIn(root1_, layer1Start_, path, out);
}

bool Iso9660::findIn(const DiscFile& root, uint32_t base, const std::string& path, DiscFile* out) {
    DiscFile cur = root;
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find('\\', start);
        if (end == std::string::npos) end = path.size();
        std::string part = upper(cleanName(trim(path.substr(start, end - start))));
        start = end + 1;
        if (part.empty()) { if (end == path.size()) break; continue; }
        if (!cur.isDirectory) return false;
        bool found = false;
        for (const DiscFile& f : list(cur, base)) {
            if (upper(f.name) == part) { cur = f; found = true; break; }
        }
        if (!found) return false;
    }
    *out = cur;
    return true;
}

bool Iso9660::readFile(const DiscFile& f, std::vector<uint8_t>* out, uint32_t maxBytes) {
    if (f.isDirectory || f.size > maxBytes) return false;
    const uint32_t sectors = (f.size + Disc::kSectorSize - 1) / Disc::kSectorSize;
    out->assign(static_cast<size_t>(sectors) * Disc::kSectorSize, 0);
    if (sectors && !disc_.readSectors(f.lba, sectors, out->data())) return false;
    out->resize(f.size);
    return true;
}

// ---------------------------------------------------------------- SYSTEM.CNF

bool parseSystemCnf(const std::string& text, BootInfo* out) {
    BootInfo info;
    std::string boot1;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find_first_of("\r\n", start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        start = end + 1;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = upper(trim(line.substr(0, eq)));
        std::string value = trim(line.substr(eq + 1));
        if (key == "BOOT2") info.bootPath = value;
        else if (key == "BOOT") boot1 = value;
        else if (key == "VER") info.version = value;
        else if (key == "VMODE") info.videoMode = upper(value);
    }
    info.isPs2 = !info.bootPath.empty();
    if (!info.isPs2) info.bootPath = boot1;
    if (info.bootPath.empty()) return false;

    // Strip any arguments, the device prefix and the version suffix.
    std::string p = info.bootPath;
    size_t space = p.find(' ');
    if (space != std::string::npos) p.resize(space);
    size_t colon = p.find(':');
    if (colon != std::string::npos) p = p.substr(colon + 1);
    while (!p.empty() && (p[0] == '\\' || p[0] == '/')) p.erase(0, 1);
    info.fileOnDisc = cleanName(p);

    // Game ID from the file name: "SLUS_203.12" -> "SLUS-20312".
    std::string base = info.fileOnDisc;
    size_t slash = base.find_last_of("\\/");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    for (char c : base) {
        if (c == '_') info.gameId += '-';
        else if (c != '.') info.gameId += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    *out = info;
    return true;
}

} // namespace ps2
