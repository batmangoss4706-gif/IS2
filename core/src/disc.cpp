#include "ps2core/disc.h"
#include "ps2core/packed.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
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
    const uint32_t year = 1900u + r[18];
    const uint8_t date[8] = {0, r[23], r[22], r[21], r[20], r[19], static_cast<uint8_t>(year), static_cast<uint8_t>(year >> 8)};
    std::copy(date, date + 8, out->date);
    if (nameLen == 1 && r[33] == 0) out->name = ".";
    else if (nameLen == 1 && r[33] == 1) out->name = "..";
    else out->name = cleanName(std::string(reinterpret_cast<const char*>(r + 33), nameLen));
    return true;
}
} // namespace

// ---------------------------------------------------------------- Disc

Disc::Disc() = default;
Disc::~Disc() { close(); }

const char* Disc::packedFormat() const { return source_ ? source_->format() : ""; }

void Disc::close() {
    source_.reset();
    for (std::FILE* f : parts_) if (f != file_) std::fclose(f);
    parts_.clear(); extents_.clear();
    if (recordTo_) std::fclose(recordTo_);
    recordTo_ = nullptr; recorded_.clear(); recordPart_ = 0;
    if (file_) std::fclose(file_);
    file_ = nullptr;
    sectors_ = 0;
}

// ---- partial discs: "IS2DISC1", sector count, then [lba, count, count * 2048 bytes]... ----

static const char kPartialMagic[8] = {'I', 'S', '2', 'D', 'I', 'S', 'C', '1'};

void Disc::startRecording(const std::string& path, uint64_t limitBytes, uint64_t partBytes) {
    if (!extents_.empty() || !file_) return;           // (a recording of a recording: nothing new)
    recordPath_ = path;
    recordLeft_ = limitBytes; recordPartBytes_ = partBytes;
    recorded_.assign(sectors_, false);
}

void Disc::record(uint32_t lba, uint32_t count) {
    constexpr uint32_t kAhead = 48;                // timing differs a little from run to run
    const uint32_t end = static_cast<uint32_t>(std::min<uint64_t>(sectors_, uint64_t(lba) + count + kAhead));
    std::vector<uint8_t> buf;
    for (uint32_t a = lba; a < end;) {
        if (recorded_[a]) { ++a; continue; }
        uint32_t b = a;
        while (b < end && !recorded_[b]) ++b;
        buf.resize(static_cast<size_t>(b - a) * kSectorSize);
        const uint64_t bytes = 8 + buf.size();
        if (bytes > recordLeft_) { recorded_.clear(); return; }                      // that's enough
        if (!readImage(a, b - a, buf.data())) return;
        if (!recordTo_ || recordBytes_ + bytes > recordPartBytes_) {
            if (recordTo_) std::fclose(recordTo_);
            recordTo_ = std::fopen((recordPath_ + "." + std::to_string(++recordPart_)).c_str(), "wb");
            if (!recordTo_) { recorded_.clear(); return; }
            std::fwrite(kPartialMagic, 1, 8, recordTo_);
            std::fwrite(&sectors_, 4, 1, recordTo_);
            recordBytes_ = 12;
        }
        const uint32_t head[2] = {a, b - a};
        std::fwrite(head, 4, 2, recordTo_);
        std::fwrite(buf.data(), 1, buf.size(), recordTo_);
        std::fflush(recordTo_);                    // whole at any time: the app may be closed right after a freeze
        recordBytes_ += bytes;
        recordLeft_ -= bytes;
        for (; a < b; ++a) recorded_[a] = true;
    }
}

bool Disc::openPartial(const std::string& path, std::string* error) {
    const std::string base = path.size() > 2 && path[path.size() - 2] == '.' ? path.substr(0, path.size() - 1) : path + ".";
    for (uint32_t n = 1;; ++n) {
        std::FILE* f = n == 1 ? file_ : openUtf8(base + std::to_string(n));
        if (!f) break;
        parts_.push_back(f);
        uint64_t off = 12;
        for (;;) {
            uint32_t head[2];
            if (seek64(f, static_cast<FileOffset>(off), SEEK_SET) != 0 || std::fread(head, 4, 2, f) != 2) break;
            extents_.push_back({head[0], head[1], n - 1, off + 8});
            off += 8 + static_cast<uint64_t>(head[1]) * kSectorSize;
        }
        if (n == 1) { seek64(f, 8, SEEK_SET); if (std::fread(&sectors_, 4, 1, f) != 1) break; }
    }
    std::sort(extents_.begin(), extents_.end(), [](const Extent& a, const Extent& b) { return a.lba < b.lba; });
    rawSectorSize_ = kSectorSize; dataOffset_ = 0;
    if (!extents_.empty() && sectors_ > 16) return true;
    if (error) *error = "the partial disc is empty";
    close();
    return false;
}

// What a file that isn't a disc image is, if it's one of the usual suspects: the text for the player.
static const char* otherKind(const uint8_t* h, size_t n, const std::string& path) {
    auto is = [&](const char* magic, size_t len) { return n >= len && std::memcmp(h, magic, len) == 0; };
    if (is("MComprHD", 8)) return "this CHD file can't be read";
    if (is("CISO", 4) || is("ZISO", 4)) return "this CSO/ZSO file can't be read";
    if (is("PK\x03\x04", 4) || is("PK\x05\x06", 4)) return "this is a ZIP file: add it from the menu, which unpacks it";
    if (is("7z\xBC\xAF", 4)) return "this is a 7-Zip file: add it from the menu, which unpacks it";
    if (is("Rar!", 4)) return "this is a RAR file, which the app can't unpack. Unpack it with another app or a computer first, then add the ISO inside";
    if (is("\x1F\x8B", 2)) return "this is a GZIP file: add it from the menu, which unpacks it";
    std::string end = path.size() > 4 ? upper(path.substr(path.size() - 4)) : "";
    if (is("FILE \"", 6) || end == ".CUE") return "this is only the list of tracks (CUE). Add the BIN file next to it instead";
    if (end == ".MDS" || end == ".CCD" || end == ".SUB") return "this is only the disc's description. Add the big file next to it (MDF, IMG or BIN) instead";
    return nullptr;
}

bool Disc::open(const std::string& path, std::string* error) {
    close();
    auto bad = [&](const std::string& why) { if (error) *error = why; close(); return false; };
    file_ = openUtf8(path);
    if (!file_) return bad("couldn't open the file");
    if (seek64(file_, 0, SEEK_END) != 0) return bad("couldn't read the file size");
    uint64_t size = static_cast<uint64_t>(tell64(file_));
    seek64(file_, 0, SEEK_SET);

    uint8_t head[16] = {};
    if (std::fread(head, 1, sizeof head, file_) != sizeof head) return bad("file is too small to be a disc image");
    if (!std::memcmp(head, kPartialMagic, 8)) return openPartial(path, error);
    std::string packedError;
    source_ = openPackedImage([this](uint64_t off, uint8_t* to, size_t n) { return readFile(off, to, n); }, size, &packedError);
    if (!packedError.empty()) return bad(packedError);
    if (source_) {
        size = source_->size();
        if (!readAt(0, head, sizeof head)) return bad(std::string("this ") + source_->format() + " file is damaged");
    }
    // Go by what's inside, not by the file's name: the volume descriptor ("CD001") is in sector 16.
    // Raw CD images keep more than the 2048 bytes of data per sector.
    static const struct { uint32_t sector, data; } layouts[] = {
        {2048, 0}, {2352, 24}, {2352, 16}, {2448, 24}, {2448, 16}, {2336, 8}, {2336, 0}, {2340, 12}, {2340, 4}, {2056, 8},
        {2448, 0},                                  // a CD-style CHD of a plain ISO
    };
    bool known = false;
    for (const auto& l : layouts) {
        uint8_t id[6] = {};
        if (17ull * l.sector > size || !readAt(16ull * l.sector + l.data, id, 6)) continue;
        if (std::memcmp(id + 1, "CD001", 5) != 0) continue;
        rawSectorSize_ = l.sector; dataOffset_ = l.data;
        known = true;
        break;
    }
    if (!known) {
        if (const char* kind = otherKind(head, sizeof head, path)) return bad(kind);
        static const uint8_t sync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
        const bool raw = std::memcmp(head, sync, 12) == 0;
        rawSectorSize_ = raw ? 2352 : kSectorSize;
        dataOffset_ = !raw ? 0 : head[15] == 2 ? 24 : 16;      // mode 2 form 1 vs mode 1
    }
    rawBuf_.resize(rawSectorSize_);
    sectors_ = static_cast<uint32_t>(size / rawSectorSize_);
    if (sectors_ < 17) return bad("file is too small to be a disc image");
    if (const char* rec = std::getenv("PS2_DISC_RECORD"); rec && *rec)
        startRecording(rec, UINT64_MAX, 380ull << 20);
    return true;
}

// Reads len bytes at off. Short reads and passing errors (a file the system is
// still fetching, an interrupted call) get several more tries before giving up;
// a failure is counted so it shows in the logs instead of handing the game junk.
bool Disc::readAt(uint64_t off, uint8_t* out, size_t len) {
    return source_ ? source_->read(off, out, len) : readFile(off, out, len);
}

bool Disc::readFile(uint64_t off, uint8_t* out, size_t len) {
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

bool Disc::readImage(uint32_t lba, uint32_t count, uint8_t* out) {
    if (rawSectorSize_ == kSectorSize)
        return readAt(static_cast<uint64_t>(lba) * kSectorSize, out, static_cast<size_t>(count) * kSectorSize);
    for (uint32_t i = 0; i < count; ++i) {
        if (!readAt(static_cast<uint64_t>(lba + i) * rawSectorSize_, rawBuf_.data(), rawSectorSize_)) return false;
        std::memcpy(out + static_cast<size_t>(i) * kSectorSize, rawBuf_.data() + dataOffset_, kSectorSize);
    }
    return true;
}

bool Disc::readSectors(uint32_t lba, uint32_t count, uint8_t* out) {
    if (!file_ || count == 0 || lba >= sectors_ || count > sectors_ - lba) return false;
    bool ok = true;
    if (!extents_.empty()) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t want = lba + i;
            uint8_t* to = out + static_cast<size_t>(i) * kSectorSize;
            auto it = std::upper_bound(extents_.begin(), extents_.end(), want, [](uint32_t v, const Extent& e) { return v < e.lba; });
            if (it != extents_.begin() && want < (it - 1)->lba + (it - 1)->count) {
                --it;
                std::FILE* f = parts_[it->part];
                if (seek64(f, static_cast<FileOffset>(it->off + static_cast<uint64_t>(want - it->lba) * kSectorSize), SEEK_SET) == 0 &&
                    std::fread(to, 1, kSectorSize, f) == kSectorSize) continue;
            }
            // PS2_DISC_ALIAS=LO:HI:TO:COUNT: a stream missing between LO and HI plays the recorded one at TO instead.
            static const std::vector<uint32_t> alias = [] {
                std::vector<uint32_t> v;
                for (const char* p = std::getenv("PS2_DISC_ALIAS"); p && *p; ++p) { char* end = nullptr; v.push_back(static_cast<uint32_t>(std::strtoul(p, &end, 10))); p = end; if (!*p) break; }
                return v;
            }();
            if (alias.size() == 4 && want >= alias[0] && want < alias[1]) {
                static uint32_t base = 0;
                if (want < base || want >= base + 4000 || !base) base = want;
                readSectors(alias[2] + (want - base) % alias[3], 1, to);
                continue;
            }
            // MPEG "end of program" codes: a movie with a gap just ends there.
            for (uint32_t k = 0; k < kSectorSize; k += 4) { static const uint8_t end[4] = {0, 0, 1, 0xB9}; std::memcpy(to + k, end, 4); }
            if (!missingSectors++) firstMissing = want;
            if (missingSectors < 40 && std::getenv("PS2_DISC_TRACE")) std::printf("[disc] missing sector %u\n", want);
        }
        return true;
    }
    if (!recorded_.empty()) record(lba, count);
    ok = readImage(lba, count, out);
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
    if (error) *error = "there's no PlayStation disc in this file: it isn't a disc image, or the copy is incomplete or damaged";
    return false;
}

bool Disc::readRaw(uint32_t lba, uint8_t* out) {
    if (lba >= sectors_) return false;
    if (rawSectorSize_ >= 2352 && dataOffset_ >= 16) {
        std::vector<uint8_t> whole(rawSectorSize_);
        if (!readAt(static_cast<uint64_t>(lba) * rawSectorSize_, whole.data(), rawSectorSize_)) return false;
        std::memcpy(out, whole.data(), 2352);
        return true;
    }
    static const uint8_t sync[12] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0};
    auto bcd = [](uint32_t v) { return static_cast<uint8_t>((v / 10) << 4 | v % 10); };
    const uint32_t at = lba + 150;
    std::memset(out, 0, 2352);
    std::memcpy(out, sync, 12);
    out[12] = bcd(at / 4500); out[13] = bcd(at / 75 % 60); out[14] = bcd(at % 75); out[15] = 2;    // address, mode 2
    out[18] = out[22] = 8;                                      // form 1 data
    return readSectors(lba, 1, out + 24);
}

bool Disc::readAs(uint32_t lba, uint32_t size, uint8_t* out) {
    if (size <= kSectorSize) return readSectors(lba, 1, out);
    uint8_t raw[2352];
    if (!readRaw(lba, raw)) return false;
    const uint32_t from = size == 2328 ? 24 : size == 2340 ? 12 : 0, n = std::min(size, 2352 - from);
    std::memcpy(out, raw + from, n);
    std::memset(out + n, 0, size - n);
    return true;
}

std::vector<uint8_t> Disc::tableOfContents(bool dualLayer, uint32_t layer1Start) const {
    std::vector<uint8_t> t(2064);
    auto be32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) t[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i)); };
    if (isDvd()) {                                              // the disc's description: layers, first and last sector
        const uint8_t kind[6] = {static_cast<uint8_t>(dualLayer ? 0x24 : 0x04), 0x02, 0xF2, 0x00, static_cast<uint8_t>(dualLayer ? 0x41 : 0x86),
                                 static_cast<uint8_t>(dualLayer ? 0x95 : 0x72)};
        std::memcpy(t.data(), kind, 6);
        if (dualLayer) { t[14] = 0x71; be32(24, layer1Start + 0x30000 - 1); }
        be32(16, 0x30000);
        be32(20, sectors_ + 0x30000 - 1);
        return t;
    }
    // CD: first track, last track, end of the disc, then every track (one, of data).
    auto bcd = [](uint32_t v) { return static_cast<uint8_t>((v / 10) << 4 | v % 10); };
    auto entry = [&](int i, uint8_t point, uint8_t m, uint8_t s2, uint8_t f) {
        uint8_t* e = &t[static_cast<size_t>(i) * 10];
        e[0] = 0x41; e[2] = point; e[7] = m; e[8] = s2; e[9] = f;
    };
    const uint32_t end = sectors_ + 150;
    entry(0, 0xA0, 1, 0x20, 0);
    entry(1, 0xA1, 1, 0, 0);
    entry(2, 0xA2, bcd(end / 4500), bcd(end / 75 % 60), bcd(end % 75));
    entry(3, 1, 0, 2, 0);
    return t;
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

std::string scoutDisc(Disc& disc, Iso9660& fs, uint64_t bytes, uint32_t startOfBig) {
    std::vector<std::pair<std::string, DiscFile>> files, dirs{{"", fs.root()}};
    for (size_t i = 0; i < dirs.size() && i < 2000; ++i)
        for (const DiscFile& f : fs.list(dirs[i].second)) {
            const std::string name = dirs[i].first + "/" + f.name;
            if (f.isDirectory) { if (f.lba != dirs[i].second.lba && f.lba != fs.root().lba) dirs.emplace_back(name, f); }
            else files.emplace_back(name, f);
        }
    std::string out = "[scout] " + std::to_string(files.size()) + " files\n";
    for (size_t i = 0; i < files.size() && i < 600; ++i)
        out += "[scout] " + std::to_string(files[i].second.lba) + " " + std::to_string(files[i].second.size) + " " + files[i].first + "\n";
    std::stable_sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.second.size < b.second.size; });
    uint64_t left = bytes / Disc::kSectorSize;
    std::vector<uint8_t> buf(64 * Disc::kSectorSize);
    auto read = [&](uint32_t at, uint32_t todo) {
        while (todo && left) {
            const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(left, std::min<uint32_t>(todo, 64)));
            if (!disc.readSectors(at, n, buf.data())) break;
            at += n; todo -= n; left -= n;
        }
    };
    auto sectors = [](const DiscFile& f) { return static_cast<uint32_t>((uint64_t(f.size) + Disc::kSectorSize - 1) / Disc::kSectorSize); };
    for (const auto& f : files) read(f.second.lba, std::min(sectors(f.second), startOfBig));
    // then the rest of the ones that can be a program or a part of one: only half of one is of no use
    for (const auto& f : files)
        if (const uint32_t n = sectors(f.second); n > startOfBig && n <= 4096) read(f.second.lba + startOfBig, n - startOfBig);
    return out;
}

} // namespace ps2
