#include "ps2core/cardfiles.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#ifdef _WIN32
#include <sys/utime.h>
#define timegm _mkgmtime
#define utimbuf _utimbuf
#define utime _utime
#else
#include <utime.h>
#endif

namespace fs = std::filesystem;

namespace ps2 {

namespace {

constexpr size_t kMostBytes = 16u << 20;        // no save is larger than its card

uint32_t le16(const uint8_t* p) { return p[0] | static_cast<uint32_t>(p[1]) << 8; }
uint32_t le32(const uint8_t* p) { return le16(p) | le16(p + 2) << 16; }
float lef(const uint8_t* p) { const uint32_t v = le32(p); float f; std::memcpy(&f, &v, 4); return f; }
float s16f(const uint8_t* p) { return static_cast<int16_t>(le16(p)) / 4096.0f; }

std::vector<uint8_t> load(const fs::path& p, size_t most = kMostBytes) {
    std::error_code ec;
    const uint64_t n = fs::file_size(p, ec);
    if (ec || n > most) return {};
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
}
int64_t whenOf(const fs::path& p) { struct stat st{}; return stat(p.string().c_str(), &st) == 0 ? static_cast<int64_t>(st.st_mtime) : 0; }
void setWhen(const fs::path& p, int64_t t) {
    if (t <= 0) return;
    struct utimbuf both{};
    both.actime = both.modtime = static_cast<time_t>(t);
    utime(p.string().c_str(), &both);
}

// The card's time (as Japan's clocks show it) and back: { -, sec, min, hour, day, month, year(u16) }
int64_t cardTime(const uint8_t* d) {
    std::tm t{};
    t.tm_sec = d[1]; t.tm_min = d[2]; t.tm_hour = d[3]; t.tm_mday = d[4]; t.tm_mon = d[5] - 1; t.tm_year = static_cast<int>(le16(d + 6)) - 1900;
    if (t.tm_year < 80 || t.tm_year > 300 || t.tm_mon < 0 || t.tm_mon > 11 || t.tm_mday < 1 || t.tm_mday > 31) return 0;
    return static_cast<int64_t>(timegm(&t)) - 9 * 3600;
}
void putCardTime(uint8_t* d, int64_t when) {
    const std::time_t t = static_cast<std::time_t>(when + 9 * 3600);
    std::tm tm{};
    if (const std::tm* g = std::gmtime(&t)) tm = *g;
    d[0] = 0; d[1] = static_cast<uint8_t>(tm.tm_sec); d[2] = static_cast<uint8_t>(tm.tm_min); d[3] = static_cast<uint8_t>(tm.tm_hour);
    d[4] = static_cast<uint8_t>(tm.tm_mday); d[5] = static_cast<uint8_t>(tm.tm_mon + 1);
    const uint32_t y = static_cast<uint32_t>(tm.tm_year + 1900);
    d[6] = static_cast<uint8_t>(y); d[7] = static_cast<uint8_t>(y >> 8);
}

// A name from a file someone sends must stay inside the card's folder.
bool goodName(const std::string& n) {
    if (n.empty() || n.size() > 32 || n[0] == '.') return false;
    return std::none_of(n.begin(), n.end(), [](char c) { return c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 32; });
}
std::string nameAt(const uint8_t* p) { return std::string(reinterpret_cast<const char*>(p), strnlen(reinterpret_cast<const char*>(p), 32)); }

void readTitle(const std::vector<uint8_t>& sys, CardSave* s) {
    if (sys.size() < 0x144 || std::memcmp(sys.data(), "PS2D", 4) != 0) return;
    const char* t = reinterpret_cast<const char*>(sys.data()) + 0xC0;
    s->title.assign(t, strnlen(t, 68));
    s->line = std::min<uint32_t>(le16(sys.data() + 6), static_cast<uint32_t>(s->title.size()));
    const char* i = reinterpret_cast<const char*>(sys.data()) + 0x104;
    s->icon.assign(i, strnlen(i, 64));
}

// The file system of a whole card in one file.
class CardImage {
public:
    explicit CardImage(const std::vector<uint8_t>& im) : im_(im) {
        if (im.size() < 0x200 || std::memcmp(im.data(), "Sony PS2 Memory Card Format ", 28) != 0) return;
        page_ = le16(&im[0x28]); per_ = le16(&im[0x2A]);
        const uint32_t clusters = le32(&im[0x30]);
        if (page_ != 512 || per_ != 2 || clusters < 1024 || clusters > (1u << 20)) return;
        const uint64_t pages = static_cast<uint64_t>(clusters) * per_;
        raw_ = im.size() >= pages * (page_ + 16) ? page_ + 16 : page_;
        if (im.size() < pages * raw_) return;
        count_ = clusters; first_ = le32(&im[0x34]); root_ = le32(&im[0x3C]);
        for (int i = 0; i < 32; ++i) ifc_[i] = le32(&im[0x50 + 4 * i]);
        ok = true;
    }
    bool ok = false;

    struct Entry { uint32_t mode, length, cluster; int64_t modified; std::string name; };
    std::vector<Entry> folder(uint32_t cluster, uint32_t length) const {
        std::vector<Entry> all;
        const std::vector<uint8_t> d = chain(cluster, static_cast<uint64_t>(length) * 512);
        for (size_t at = 0; at + 512 <= d.size(); at += 512) {
            const uint8_t* e = &d[at];
            all.push_back({le16(e), le32(e + 4), le32(e + 0x10), cardTime(e + 0x18), nameAt(e + 0x40)});
        }
        return all;
    }
    std::vector<Entry> root() const {
        const std::vector<Entry> self = folder(root_, 1);           // its first entry knows how many there are
        return self.empty() || self[0].length > 4096 ? std::vector<Entry>() : folder(root_, self[0].length);
    }
    std::vector<uint8_t> chain(uint32_t cluster, uint64_t bytes) const {
        std::vector<uint8_t> out;
        if (bytes > kMostBytes) return out;
        for (uint32_t steps = 0; out.size() < bytes && steps < count_; ++steps) {
            uint8_t c[1024];
            if (!read(first_ + cluster, c)) return {};
            out.insert(out.end(), c, c + std::min<uint64_t>(1024, bytes - out.size()));
            const uint32_t next = fat(cluster);
            if (next == 0xFFFFFFFFu || !(next & 0x80000000u)) break;
            cluster = next & 0x7FFFFFFFu;
        }
        return out.size() == bytes ? out : std::vector<uint8_t>();
    }

private:
    bool read(uint32_t cluster, uint8_t* to) const {
        if (cluster >= count_) return false;
        for (uint32_t p = 0; p < 2; ++p) std::memcpy(to + p * 512, &im_[(static_cast<size_t>(cluster) * 2 + p) * raw_], 512);
        return true;
    }
    uint32_t fat(uint32_t n) const {
        uint8_t c[1024];
        const uint32_t which = n / 256;
        if (which / 256 >= 32 || !read(ifc_[which / 256], c) || !read(le32(c + 4 * (which % 256)), c)) return 0xFFFFFFFFu;
        return le32(c + 4 * (n % 256));
    }
    const std::vector<uint8_t>& im_;
    uint32_t page_ = 0, per_ = 0, raw_ = 0, count_ = 0, first_ = 0, root_ = 0, ifc_[32] = {};
};

constexpr uint32_t kThere = 0x8000, kFolder = 0x20;

fs::path rawPath(const std::string& card) { return fs::path(card) / ".card.ps2"; }

} // namespace

std::string CardSave::serial() const {
    // "BASLUS-21355NAME", "BESLES_123.45...": the letters after the two for the region, then the digits.
    if (folder.size() < 12) return "";
    std::string s = folder.substr(2, 4), digits;
    if (!std::all_of(s.begin(), s.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) return "";
    for (size_t i = 6; i < folder.size() && digits.size() < 5; ++i) {
        if (folder[i] >= '0' && folder[i] <= '9') digits += folder[i];
        else if (folder[i] != '-' && folder[i] != '_' && folder[i] != '.') break;
    }
    return digits.size() == 5 ? s + "-" + digits : "";
}

std::vector<CardSave> listSaves(const std::string& card) {
    std::vector<CardSave> all;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(card, ec)) {
        CardSave s;
        s.folder = e.path().filename().string();
        if (!e.is_directory(ec) || s.folder.empty() || s.folder[0] == '.') continue;
        std::error_code e2;
        for (const auto& f : fs::directory_iterator(e.path(), e2)) {
            if (!f.is_regular_file(e2)) continue;
            s.bytes += f.file_size(e2); ++s.files;
            s.modified = std::max(s.modified, whenOf(f.path()));
        }
        readTitle(load(e.path() / "icon.sys", 1 << 16), &s);
        all.push_back(std::move(s));
    }
    if (const std::vector<uint8_t> im = load(rawPath(card)); !im.empty()) {
        std::vector<WholeSave> in;
        if (fromCardImage(im, &in)) for (const WholeSave& w : in) {
            CardSave s;
            s.folder = w.folder; s.modified = w.modified; s.raw = true;
            for (const SaveFile& f : w.files) {
                s.bytes += f.data.size(); ++s.files;
                if (f.name == "icon.sys") readTitle(f.data, &s);
            }
            all.push_back(std::move(s));
        }
    }
    std::sort(all.begin(), all.end(), [](const CardSave& a, const CardSave& b) { return a.modified != b.modified ? a.modified > b.modified : a.folder < b.folder; });
    return all;
}

bool readSave(const std::string& card, const CardSave& save, WholeSave* out) {
    if (!goodName(save.folder)) return false;
    if (save.raw) {
        std::vector<WholeSave> in;
        if (!fromCardImage(load(rawPath(card)), &in)) return false;
        for (WholeSave& w : in) if (w.folder == save.folder) { *out = std::move(w); return true; }
        return false;
    }
    *out = WholeSave{};
    out->folder = save.folder;
    const fs::path dir = fs::path(card) / save.folder;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return false;
    for (const auto& f : fs::directory_iterator(dir, ec)) {
        std::error_code e2;
        const std::string name = f.path().filename().string();
        if (!f.is_regular_file(e2) || !goodName(name)) continue;
        SaveFile one{name, load(f.path()), whenOf(f.path())};
        if (one.data.size() != f.file_size(e2)) return false;
        out->modified = std::max(out->modified, one.modified);
        out->files.push_back(std::move(one));
    }
    std::sort(out->files.begin(), out->files.end(), [](const SaveFile& a, const SaveFile& b) { return a.name < b.name; });
    return true;
}

bool writeSave(const std::string& card, const WholeSave& save, std::string* why) {
    auto no = [&](const char* s) { if (why) *why = s; return false; };
    if (!goodName(save.folder)) return no("the save has a name that can't be used");
    for (const SaveFile& f : save.files) if (!goodName(f.name)) return no("a file in the save has a name that can't be used");
    // Written beside it first, so that whatever goes wrong the old one is still there.
    const fs::path to = fs::path(card) / save.folder, fresh = fs::path(card) / ".new", old = fs::path(card) / ".old";
    std::error_code ec;
    fs::remove_all(fresh, ec); fs::remove_all(old, ec);
    if (!fs::create_directories(fresh, ec)) return no("the memory card can't be written to");
    for (const SaveFile& f : save.files) {
        std::ofstream o(fresh / f.name, std::ios::binary | std::ios::trunc);
        o.write(reinterpret_cast<const char*>(f.data.data()), static_cast<std::streamsize>(f.data.size()));
        o.close();
        if (!o) { fs::remove_all(fresh, ec); return no("there isn't enough space"); }
        setWhen(fresh / f.name, f.modified);
    }
    ec.clear();
    const bool had = fs::exists(to, ec);
    if (had) { fs::rename(to, old, ec); if (ec) { fs::remove_all(fresh, ec); return no("the save on the card can't be replaced"); } }
    fs::rename(fresh, to, ec);
    if (ec) { if (had) { std::error_code e2; fs::rename(old, to, e2); } return no("the memory card can't be written to"); }
    fs::remove_all(old, ec);
    return true;
}

bool removeSave(const std::string& card, const std::string& folder) {
    if (!goodName(folder)) return false;
    std::error_code ec;
    return fs::remove_all(fs::path(card) / folder, ec) > 0 && !ec;
}

// ---------------------------------------------------------------- files from and for elsewhere

std::vector<uint8_t> toPsu(const WholeSave& save) {
    std::vector<uint8_t> out;
    auto entry = [&](uint32_t mode, uint32_t length, const std::string& name, int64_t when) {
        const size_t at = out.size();
        out.resize(at + 512);
        uint8_t* e = &out[at];
        for (int i = 0; i < 4; ++i) { e[i] = static_cast<uint8_t>(mode >> (8 * i)); e[4 + i] = static_cast<uint8_t>(length >> (8 * i)); }
        putCardTime(e + 8, when); putCardTime(e + 0x18, when);
        std::memcpy(e + 0x40, name.data(), std::min<size_t>(name.size(), 32));
    };
    entry(0x8427, static_cast<uint32_t>(save.files.size() + 2), save.folder, save.modified);
    entry(0x8427, 0, ".", save.modified);
    entry(0x8427, 0, "..", save.modified);
    for (const SaveFile& f : save.files) {
        entry(0x8497, static_cast<uint32_t>(f.data.size()), f.name, f.modified);
        const size_t from = out.size();
        out.insert(out.end(), f.data.begin(), f.data.end());
        out.resize(from + (f.data.size() + 1023) / 1024 * 1024);
    }
    return out;
}

bool fromPsu(const std::vector<uint8_t>& f, WholeSave* out) {
    if (f.size() < 1536 || (le16(&f[0]) & (kThere | kFolder)) != (kThere | kFolder)) return false;
    const uint32_t count = le32(&f[4]);
    if (count < 2 || count > 512) return false;
    *out = WholeSave{};
    out->folder = nameAt(&f[0x40]); out->modified = cardTime(&f[0x18]);
    if (!goodName(out->folder)) return false;
    size_t at = 512;
    for (uint32_t i = 0; i < count; ++i) {
        if (at + 512 > f.size()) return false;
        const uint8_t* e = &f[at];
        const uint32_t mode = le16(e), length = le32(e + 4);
        const std::string name = nameAt(e + 0x40);
        at += 512;
        if (mode & kFolder) continue;                                    // "." and ".."
        if (!goodName(name) || length > f.size() - at) return false;
        out->files.push_back({name, std::vector<uint8_t>(f.begin() + static_cast<std::ptrdiff_t>(at), f.begin() + static_cast<std::ptrdiff_t>(at + length)), cardTime(e + 0x18)});
        at += (static_cast<size_t>(length) + 1023) / 1024 * 1024;
    }
    return !out->files.empty();
}

bool fromCardImage(const std::vector<uint8_t>& image, std::vector<WholeSave>* out) {
    const CardImage card(image);
    if (!card.ok) return false;
    out->clear();
    for (const auto& e : card.root()) {
        if ((e.mode & (kThere | kFolder)) != (kThere | kFolder) || !goodName(e.name)) continue;
        WholeSave w;
        w.folder = e.name; w.modified = e.modified;
        bool whole = e.length <= 1024;
        if (whole) for (const auto& f : card.folder(e.cluster, e.length)) {
            if (!(f.mode & kThere) || (f.mode & kFolder) || !goodName(f.name)) continue;
            SaveFile one{f.name, f.length ? card.chain(f.cluster, f.length) : std::vector<uint8_t>(), f.modified};
            if (one.data.size() != f.length) { whole = false; break; }
            w.files.push_back(std::move(one));
        }
        if (whole && !w.files.empty()) out->push_back(std::move(w));
    }
    return true;
}

bool savesInFile(const std::string& path, std::vector<WholeSave>* out, std::string* why) {
    const std::vector<uint8_t> f = load(path, 80u << 20);
    out->clear();
    if (fromCardImage(f, out)) {
        if (out->empty() && why) *why = "there are no saves on this memory card";
        return !out->empty();
    }
    WholeSave one;
    if (fromPsu(f, &one)) { out->push_back(std::move(one)); return true; }
    if (why) *why = "this isn't a save the app knows. It can read single saves (.psu) and whole PS2 memory cards (.ps2)";
    return false;
}

// ---------------------------------------------------------------- icons

bool parseIcon(const std::vector<uint8_t>& f, const std::vector<uint8_t>& sys, SaveIcon* out) {
    if (f.size() < 20 || le32(&f[0]) != 0x00010000) return false;
    const uint32_t shapes = le32(&f[4]), kind = le32(&f[8]), corners = le32(&f[16]);
    if (!shapes || shapes > 64 || !corners || corners > 60000 || corners % 3) return false;
    const size_t each = shapes * 8 + 16;
    size_t at = 20 + each * corners;
    if (at > f.size()) return false;
    *out = SaveIcon{};
    out->shapes = static_cast<int>(shapes);
    out->corners.resize(corners);
    out->places.resize(static_cast<size_t>(shapes) * corners * 3);
    for (uint32_t i = 0; i < corners; ++i) {
        const uint8_t* p = &f[20 + each * i];
        for (uint32_t s = 0; s < shapes; ++s) for (int k = 0; k < 3; ++k) out->places[(static_cast<size_t>(s) * corners + i) * 3 + static_cast<size_t>(k)] = s16f(p + s * 8 + static_cast<uint32_t>(k) * 2);
        p += shapes * 8;
        SaveIcon::Vertex& v = out->corners[i];
        for (int k = 0; k < 3; ++k) { v.n[k] = s16f(p + 2 * k); v.rgb[k] = p[12 + k] / 128.0f; }
        for (int k = 0; k < 2; ++k) v.uv[k] = s16f(p + 8 + 2 * k);
    }
    // How it moves: one time through takes `length` pictures at `speed`.
    if (at + 20 <= f.size() && le32(&f[at]) == 1) {
        const float length = static_cast<float>(le32(&f[at + 4])), speed = lef(&f[at + 8]);
        if (shapes > 1 && length > 0 && length < 100000) out->seconds = std::min(20.0f, std::max(0.2f, length / 60.0f / (speed > 0.01f && speed < 100 ? speed : 1.0f)));
        const uint32_t frames = le32(&f[at + 16]);
        at += 20;
        for (uint32_t i = 0; i < frames && at + 8 <= f.size(); ++i) at += 8 + static_cast<size_t>(std::min<uint32_t>(le32(&f[at + 4]), 4096)) * 8;     // (shape, keys, and for each the time and how much)
    }
    // The texture: 128 x 128 in 16 bits, last in the file, or packed after its length.
    constexpr size_t kTexels = 128 * 128;
    std::vector<uint16_t> t;
    if (kind & 8) {
        // (Not every program that makes icons counts the keys right: the place where the length fits what is left is the right one.)
        size_t from = 0;
        auto fits = [&](size_t a) { return a + 4 <= f.size() && le32(&f[a]) >= 4 && le32(&f[a]) <= f.size() - a - 4 && f.size() - a - 4 - le32(&f[a]) < 16; };
        if (fits(at)) from = at;
        else for (size_t a = 20 + each * corners; a + 4 <= f.size() && !from; a += 4) if (fits(a)) from = a;
        if (from) {
            const size_t end = from + 4 + le32(&f[from]);
            for (size_t p = from + 4; p + 2 <= end && t.size() < kTexels;) {
                const uint32_t code = le16(&f[p]);
                p += 2;
                if (code & 0x8000) { for (uint32_t n = 0x10000 - code; n && p + 2 <= end; --n, p += 2) t.push_back(static_cast<uint16_t>(le16(&f[p]))); }
                else if (p + 2 <= end) { t.insert(t.end(), code, static_cast<uint16_t>(le16(&f[p]))); p += 2; }
            }
        }
    } else if ((kind & 4) && f.size() >= kTexels * 2 + 20 + each * corners) {
        const uint8_t* p = &f[f.size() - kTexels * 2];
        for (size_t i = 0; i < kTexels; ++i) t.push_back(static_cast<uint16_t>(le16(p + 2 * i)));
    }
    if (t.size() >= kTexels) {
        out->texture.resize(kTexels);
        for (size_t i = 0; i < kTexels; ++i) {
            auto wide = [&](int shift) { const uint32_t c = t[i] >> shift & 31u; return c << 3 | c >> 2; };
            out->texture[i] = wide(0) | wide(5) << 8 | wide(10) << 16 | 0xFF000000u;
        }
    }
    bool lit = false;
    if (sys.size() >= 0xC0 && std::memcmp(sys.data(), "PS2D", 4) == 0) {
        for (size_t l = 0; l < 3; ++l) for (size_t k = 0; k < 3; ++k) {
            out->direction[l][k] = lef(&sys[0x50 + l * 16 + k * 4]);
            out->colour[l][k] = lef(&sys[0x80 + l * 16 + k * 4]);
            lit |= out->colour[l][k] > 0.01f;
        }
        for (size_t k = 0; k < 3; ++k) out->ambient[k] = lef(&sys[0xB0 + k * 4]);
        auto odd = [](float v) { return !std::isfinite(v) || std::fabs(v) > 1000; };
        for (size_t l = 0; l < 3; ++l) for (size_t k = 0; k < 3; ++k) if (odd(out->direction[l][k]) || odd(out->colour[l][k])) lit = false;
        for (float v : out->ambient) if (odd(v)) lit = false;
    }
    if (!lit) { out->direction = {{{0.5f, 0.5f, 0.5f}, {0, -0.4f, -0.1f}, {-0.5f, -0.5f, 0.5f}}}; out->colour = {{{0.48f, 0.48f, 0.48f}, {0.5f, 0.5f, 0.5f}, {0.3f, 0.3f, 0.3f}}}; out->ambient = {0.5f, 0.5f, 0.5f}; }
    return true;
}

std::vector<uint32_t> drawIcon(const SaveIcon& icon, int size, float yaw, float at) {
    // Twice as fine, then two by two into one: smooth edges.
    const int n = size * 2;
    const size_t corners = icon.corners.size();
    std::vector<uint32_t> out(static_cast<size_t>(size) * static_cast<size_t>(size), 0);
    if (!corners || size < 1 || size > 2048) return out;
    // It has to fit however it is turned: around its upright middle.
    float top = 1e9f, bottom = -1e9f, reach = 0.01f;
    for (size_t i = 0; i < icon.places.size(); i += 3) {
        top = std::min(top, icon.places[i + 1]); bottom = std::max(bottom, icon.places[i + 1]);
        reach = std::max(reach, std::hypot(icon.places[i], icon.places[i + 2]));
    }
    const float middle = (top + bottom) / 2, half = std::max(reach, (bottom - top) / 2);
    const float away = half * 4.6f, zoom = n * 0.5f * 0.90f * std::sqrt(away * away - half * half) / half, tilt = 0.22f;
    const float cy = std::cos(yaw), sy = std::sin(yaw), ct = std::cos(tilt), st = std::sin(tilt);
    // Which two of its shapes it is between.
    const float step = (at - std::floor(at)) * static_cast<float>(icon.shapes);
    const size_t a = std::min<size_t>(static_cast<size_t>(step), static_cast<size_t>(icon.shapes - 1)), b = (a + 1) % static_cast<size_t>(icon.shapes);
    const float mix = icon.shapes > 1 ? step - static_cast<float>(a) : 0;
    struct P { float x, y, w, u, v, c[3]; };                  // w: 1 / distance; the rest already times w
    std::vector<P> p(corners);
    for (size_t i = 0; i < corners; ++i) {
        const float* pa = &icon.places[(a * corners + i) * 3]; const float* pb = &icon.places[(b * corners + i) * 3];
        const SaveIcon::Vertex& v = icon.corners[i];
        const float x = pa[0] + (pb[0] - pa[0]) * mix, y = pa[1] + (pb[1] - pa[1]) * mix - middle, z = pa[2] + (pb[2] - pa[2]) * mix;
        // (Down is positive in the file, as on the screen; the front looks towards -z.)
        const float tx = x * cy + z * sy, tz = z * cy - x * sy;
        const float vy = y * ct + tz * st, vz = tz * ct - y * st;
        const float w = 1 / (vz + away);
        // The lights stand still while it turns.
        const float nx = v.n[0] * cy + v.n[2] * sy, nz = v.n[2] * cy - v.n[0] * sy;
        P& o = p[i];
        o.x = n * 0.5f + tx * w * zoom; o.y = n * 0.5f + vy * w * zoom; o.w = w; o.u = v.uv[0] * w; o.v = v.uv[1] * w;
        for (int k = 0; k < 3; ++k) {
            float light = icon.ambient[static_cast<size_t>(k)];
            for (size_t l = 0; l < 3; ++l) {
                const auto& d = icon.direction[l];
                const float long_ = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (long_ > 1e-4f) light += std::max(0.0f, -(nx * d[0] + v.n[1] * d[1] + nz * d[2]) / long_) * icon.colour[l][static_cast<size_t>(k)];
            }
            o.c[k] = std::min(1.6f, light) * v.rgb[k] * w;
        }
    }
    std::vector<float> depth(static_cast<size_t>(n) * static_cast<size_t>(n), 0);
    std::vector<uint32_t> fine(depth.size(), 0);
    for (size_t i = 0; i + 2 < corners; i += 3) {
        const P &A = p[i], &B = p[i + 1], &C = p[i + 2];
        const float area = (B.x - A.x) * (C.y - A.y) - (B.y - A.y) * (C.x - A.x);
        if (std::fabs(area) < 1e-6f || !std::isfinite(area)) continue;
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({A.x, B.x, C.x})))), x1 = std::min(n - 1, static_cast<int>(std::ceil(std::max({A.x, B.x, C.x}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({A.y, B.y, C.y})))), y1 = std::min(n - 1, static_cast<int>(std::ceil(std::max({A.y, B.y, C.y}))));
        for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) {
            const float X = static_cast<float>(x) + 0.5f, Y = static_cast<float>(y) + 0.5f;
            const float wb = ((X - A.x) * (C.y - A.y) - (Y - A.y) * (C.x - A.x)) / area, wc = ((B.x - A.x) * (Y - A.y) - (B.y - A.y) * (X - A.x)) / area, wa = 1 - wb - wc;
            if (wa < 0 || wb < 0 || wc < 0) continue;
            const float w = wa * A.w + wb * B.w + wc * C.w;
            const size_t to = static_cast<size_t>(y) * static_cast<size_t>(n) + static_cast<size_t>(x);
            if (w <= depth[to]) continue;
            depth[to] = w;
            float c[3];
            for (int k = 0; k < 3; ++k) c[k] = (wa * A.c[k] + wb * B.c[k] + wc * C.c[k]) / w * 255;
            if (!icon.texture.empty()) {
                const float u = (wa * A.u + wb * B.u + wc * C.u) / w * 128 - 0.5f, v = (wa * A.v + wb * B.v + wc * C.v) / w * 128 - 0.5f;
                const float fu = u - std::floor(u), fv = v - std::floor(v);
                const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
                auto texel = [&](int s, int t) { return icon.texture[static_cast<size_t>((t & 127) * 128 + (s & 127))]; };
                const uint32_t t00 = texel(iu, iv), t10 = texel(iu + 1, iv), t01 = texel(iu, iv + 1), t11 = texel(iu + 1, iv + 1);
                for (int k = 0; k < 3; ++k) {
                    auto part = [&](uint32_t t) { return static_cast<float>(t >> (8 * k) & 255); };
                    c[k] *= ((part(t00) * (1 - fu) + part(t10) * fu) * (1 - fv) + (part(t01) * (1 - fu) + part(t11) * fu) * fv) / 255;
                }
            }
            uint32_t px = 0xFF000000u;
            for (int k = 0; k < 3; ++k) px |= static_cast<uint32_t>(std::min(255.0f, std::max(0.0f, c[k]))) << (8 * k);
            fine[to] = px;
        }
    }
    for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {     // colours already times how much is covered
        uint32_t sum[4] = {};
        for (int k = 0; k < 4; ++k) {
            const uint32_t v = fine[static_cast<size_t>(y * 2 + (k >> 1)) * static_cast<size_t>(n) + static_cast<size_t>(x * 2 + (k & 1))];
            for (int c = 0; c < 4; ++c) sum[c] += v >> (8 * c) & 255;
        }
        out[static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)] = sum[0] / 4 | sum[1] / 4 << 8 | sum[2] / 4 << 16 | sum[3] / 4 << 24;
    }
    return out;
}

} // namespace ps2
