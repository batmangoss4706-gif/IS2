#include "ps2core/mods.h"
#include "ps2core/disc.h"
#include "ps2core/packed.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>
#ifdef __APPLE__
#include <sys/clonefile.h>
#endif

namespace ps2 {
namespace {

struct Bad { std::string why; };
struct Halt {};

const char* const kDamaged = "the patch file is incomplete or damaged";
const char* const kOther = "this patch is for a different copy of the game (another region or version, or one that is patched already)";

uint64_t le(const uint8_t* p, int n) { uint64_t v = 0; for (int i = n; i-- > 0;) v = v << 8 | p[i]; return v; }
uint32_t be(const uint8_t* p, int n) { uint32_t v = 0; for (int i = 0; i < n; ++i) v = v << 8 | p[i]; return v; }

std::string fileName(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}
std::string lower(std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }

// The patch file, front to back.
struct Input {
    PlainFile f; uint64_t size = 0, at = 0;
    std::vector<uint8_t> buf; size_t pos = 0, len = 0;
    explicit Input(const std::string& path) : f(path, false), buf(1 << 20) { if (!f.ok()) throw Bad{"couldn't open the patch file"}; size = f.size(); }
    bool fill() {
        if (pos < len) return true;
        len = static_cast<size_t>(std::min<uint64_t>(buf.size(), size - at)); pos = 0;
        if (!len) return false;
        if (!f.read(at, buf.data(), len)) throw Bad{"couldn't read the patch file"};
        at += len;
        return true;
    }
    uint64_t tell() const { return at - (len - pos); }
    bool end() { return !fill(); }
    uint8_t byte() { if (!fill()) throw Bad{kDamaged}; return buf[pos++]; }
    void bytes(uint8_t* out, size_t n) {
        while (n) {
            if (!fill()) throw Bad{kDamaged};
            const size_t k = std::min(n, len - pos);
            std::memcpy(out, &buf[pos], k); pos += k; out += k; n -= k;
        }
    }
    uint64_t left() const { return size - tell(); }
};

// The game, wherever the patch wants to look: the pieces used last stay in memory.
struct Source {
    PlainFile f; std::unique_ptr<ImageSource> packed; uint64_t size = 0;
    static constexpr size_t kPiece = 256 << 10; static constexpr size_t kPieces = 64;
    std::vector<uint8_t> mem; std::vector<uint64_t> have;
    explicit Source(const std::string& path) : f(path, false), mem(kPiece * kPieces), have(kPieces, ~0ull) {
        if (!f.ok()) throw Bad{"couldn't open the game"};
        size = f.size();
        std::string why;
        packed = openPackedImage([this](uint64_t off, uint8_t* to, size_t n) { return f.read(off, to, n); }, size, &why);
        if (!why.empty()) throw Bad{why};
        if (packed) size = packed->size();
    }
    void straight(uint64_t off, uint8_t* out, size_t n) {
        if (off > size || n > size - off) throw Bad{kOther};
        if (!(packed ? packed->read(off, out, n) : f.read(off, out, n))) throw Bad{"couldn't read the game's file"};
    }
    void read(uint64_t off, uint8_t* out, size_t n) {
        if (off > size || n > size - off) throw Bad{kOther};
        while (n) {
            const uint64_t piece = off / kPiece; const size_t slot = piece % kPieces, in = static_cast<size_t>(off % kPiece);
            uint8_t* const m = &mem[slot * kPiece];
            if (have[slot] != piece) {
                have[slot] = ~0ull;
                straight(piece * kPiece, m, static_cast<size_t>(std::min<uint64_t>(kPiece, size - piece * kPiece)));
                have[slot] = piece;
            }
            const size_t k = std::min(n, kPiece - in);
            std::memcpy(out, m + in, k); out += k; off += k; n -= k;
        }
    }
};

struct Job {
    std::string target;
    std::unique_ptr<PlainFile> out;
    const std::function<bool(uint64_t, uint64_t)>& progress;
    uint64_t done = 0, total = 0, told = 0;
    void name(const std::string& folder, const std::string& patch) {
        std::string stem = fileName(patch);
        if (const size_t dot = stem.rfind('.'); dot != std::string::npos && dot) stem.resize(dot);
        // "Game.iso.xdelta"
        if (stem.size() > 4 && lower(stem.substr(stem.size() - 4)) == ".iso") stem.resize(stem.size() - 4);
        target = folder + "/" + stem + ".iso";
        for (int n = 2; n < 1000 && PlainFile(target, false).ok(); ++n) target = folder + "/" + stem + " " + std::to_string(n) + ".iso";
    }
    void create() { out = std::make_unique<PlainFile>(target, true); if (!out->ok()) { out.reset(); throw Bad{"couldn't write to the app's folder"}; } }
    void write(uint64_t off, const uint8_t* d, size_t n) { if (n && !out->write(off, d, n)) throw Bad{"there isn't enough free storage for the patched game"}; }
    void moved(uint64_t n) {
        done += n;
        if (done - told >= (4u << 20) || done == total) { told = done; if (progress && !progress(done, total)) throw Halt{}; }
    }
    // A copy of the game, for patches that only change some bytes.
    void copy(Source& from, const std::string& game) {
#ifdef __APPLE__
        // On the same volume iOS can share the storage between the two: at once, and it takes no space.
        if (!from.packed && clonefile(game.c_str(), target.c_str(), 0) == 0) {
            out = std::make_unique<PlainFile>(target, false, true);
            if (out->ok()) { total = from.size; moved(total); return; }
            out.reset(); removePlainFile(target);
        }
#else
        (void)game;
#endif
        create();
        total = from.size;
        std::vector<uint8_t> b(1 << 20);
        for (uint64_t at = 0; at < from.size;) {
            const size_t n = static_cast<size_t>(std::min<uint64_t>(b.size(), from.size - at));
            from.straight(at, b.data(), n);
            write(at, b.data(), n);
            at += n; moved(n);
        }
    }
};

// ---------------------------------------------------------------- PPF

void ppf(Input& in, Source& game, Job& job, const std::string& gamePath) {
    uint8_t h[60]; in.bytes(h, 56);
    const int version = h[3] - '0';
    if (version < 1 || version > 3) throw Bad{"this PPF file is of a kind the app can't read"};
    bool undo = false;
    auto check = [&](uint64_t at) {                          // 1 KB of the game the patch was made for
        std::vector<uint8_t> want(1024), is(1024);
        in.bytes(want.data(), 1024);
        if (at + 1024 > game.size) throw Bad{kOther};
        game.read(at, is.data(), 1024);
        if (want != is) throw Bad{kOther};
    };
    if (version == 2) {
        in.bytes(h + 56, 4);
        if (le(h + 56, 4) != (game.size & 0xFFFFFFFF)) throw Bad{kOther};
        check(0x9320);
    } else if (version == 3) {
        in.bytes(h + 56, 4);
        undo = h[58] != 0;
        if (h[57]) check(h[56] == 1 ? 0x80A0 : 0x9320);
    }
    job.copy(game, gamePath);
    const int offBytes = version == 3 ? 8 : 4;
    uint8_t r[16], data[255];
    while (!in.end()) {
        in.bytes(r, 4);
        if (!std::memcmp(r, "@BEG", 4)) break;               // a description at the end
        if (offBytes == 8) in.bytes(r + 4, 4);
        const uint64_t at = le(r, offBytes);
        const size_t n = in.byte();
        in.bytes(data, n);
        if (at > game.size || n > game.size - at) throw Bad{kOther};
        job.write(at, data, n);
        if (undo) in.bytes(data, n);
    }
}

// ---------------------------------------------------------------- IPS

void ips(Input& in, Source& game, Job& job, const std::string& gamePath) {
    uint8_t h[5]; in.bytes(h, 5);
    job.copy(game, gamePath);
    std::vector<uint8_t> data(65536);
    for (;;) {
        in.bytes(h, 3);
        if (!std::memcmp(h, "EOF", 3)) break;
        const uint32_t at = be(h, 3);
        in.bytes(h, 2);
        size_t n = be(h, 2);
        if (n) in.bytes(data.data(), n);
        else { in.bytes(h, 3); n = be(h, 2); std::fill_n(data.begin(), n, h[2]); }
        if (at + n > game.size) throw Bad{kOther};
        job.write(at, data.data(), n);
    }
}

// ---------------------------------------------------------------- VCDIFF (xdelta)

struct Span {
    const uint8_t* p; const uint8_t* e;
    uint8_t byte() { if (p == e) throw Bad{kDamaged}; return *p++; }
    uint64_t number() { uint64_t v = 0; for (int i = 0; i < 10; ++i) { const uint8_t b = byte(); v = v << 7 | (b & 127); if (!(b & 128)) return v; } throw Bad{kDamaged}; }
    const uint8_t* take(uint64_t n) { if (n > static_cast<uint64_t>(e - p)) throw Bad{kDamaged}; const uint8_t* r = p; p += n; return r; }
};

struct Instruction { uint8_t type, size, mode; };             // type: 0 nothing, 1 add, 2 run, 3 copy
struct CodeTable {                                           // the standard one (RFC 3284, 5.6)
    Instruction a[256][2] = {};
    CodeTable() {
        int k = 0;
        auto put = [&](Instruction x, Instruction y = {0, 0, 0}) { a[k][0] = x; a[k][1] = y; ++k; };
        auto num = [](int v) { return static_cast<uint8_t>(v); };
        put({2, 0, 0});
        for (int s = 0; s <= 17; ++s) put({1, num(s), 0});
        for (int m = 0; m < 9; ++m) { put({3, 0, num(m)}); for (int s = 4; s <= 18; ++s) put({3, num(s), num(m)}); }
        for (int m = 0; m < 6; ++m) for (int s = 1; s <= 4; ++s) for (int c = 4; c <= 6; ++c) put({1, num(s), 0}, {3, num(c), num(m)});
        for (int m = 6; m < 9; ++m) for (int s = 1; s <= 4; ++s) put({1, num(s), 0}, {3, 4, num(m)});
        for (int m = 0; m < 9; ++m) put({3, 4, num(m)}, {1, 1, 0});
    }
};

uint32_t adler32(const uint8_t* d, size_t n) {
    uint32_t a = 1, b = 0;
    while (n) { const size_t k = std::min<size_t>(n, 5552); for (size_t i = 0; i < k; ++i) { a += d[i]; b += a; } a %= 65521; b %= 65521; d += k; n -= k; }
    return b << 16 | a;
}

// The other compression xdelta3 offers ("djw"): up to eight sets of Huffman codes, and for every few
// bytes which set they use. Bits come lowest first, numbers and codes highest bit first; lists of code
// lengths are written as "how far down in the list of recently used ones", with runs of the top one.
struct Djw {
    const uint8_t* p; const uint8_t* e; uint32_t cur = 0; int have = 0;
    uint32_t bit() {
        if (!have) { if (p == e) throw Bad{kDamaged}; cur = *p++; have = 8; }
        const uint32_t b = cur & 1; cur >>= 1; --have;
        return b;
    }
    uint32_t bits(int n) { uint32_t v = 0; while (n--) v = v << 1 | bit(); return v; }

    struct Codes {
        uint32_t count[24] = {}; std::vector<uint8_t> symbol; int longest = 0;
        Codes() = default;
        Codes(const uint8_t* len, size_t n) {
            for (size_t i = 0; i < n; ++i) if (len[i]) { if (len[i] > 20) throw Bad{kDamaged}; ++count[len[i]]; longest = std::max<int>(longest, len[i]); }
            for (int l = 1; l <= longest; ++l) for (size_t i = 0; i < n; ++i) if (len[i] == l) symbol.push_back(static_cast<uint8_t>(i));
        }
    };
    uint32_t next(const Codes& c) {
        uint32_t code = 0, first = 0, index = 0;
        for (int l = 1; l <= c.longest; ++l) {
            code = code << 1 | bit(); first <<= 1;
            if (code < first + c.count[l]) { if (code < first) break; return c.symbol[index + code - first]; }
            first += c.count[l]; index += c.count[l];
        }
        throw Bad{kDamaged};
    }
    // `width` not 0: lists of that many one after the other, where a 0 stays 0 in all that follow.
    std::vector<uint8_t> list(const Codes& c, std::vector<uint8_t> recent, size_t n, size_t width) {
        std::vector<uint8_t> v(n);
        size_t run = 0; uint32_t down = 0; int digit = 0;
        for (size_t i = 0; i < n;) {
            if (width && i >= width && !v[i - width]) { ++i; continue; }
            if (run) { v[i++] = recent[0]; --run; continue; }
            if (down) {
                if (down >= recent.size()) throw Bad{kDamaged};
                const uint8_t x = recent[down];
                recent.erase(recent.begin() + down); recent.insert(recent.begin(), x);
                v[i++] = x; down = 0;
                continue;
            }
            const uint32_t s = next(c);
            if (s < 2) { if (digit > 28) throw Bad{kDamaged}; run = static_cast<size_t>(s + 1) << digit++; }
            else { down = s - 1; digit = 0; }
        }
        if (run) throw Bad{kDamaged};
        return v;
    }
    void unpack(uint8_t* out, size_t n) {
        if (!n) return;
        const size_t sets = bits(3) + 1, sector = sets > 1 ? (bits(5) + 1) * 5 : n, sectors = 1 + (n - 1) / sector;
        std::vector<uint8_t> len(22);
        const size_t given = bits(4) + 7;
        for (size_t i = 0; i < given; ++i) len[i] = static_cast<uint8_t>(bits(4));
        const Codes lengths(len.data(), len.size());
        const std::vector<uint8_t> all = list(lengths, kLengths(), 256 * sets, 256);
        std::vector<Codes> codes;
        for (size_t k = 0; k < sets; ++k) codes.emplace_back(&all[k * 256], 256);
        std::vector<uint8_t> which;
        if (sets > 1) {
            std::vector<uint8_t> l(sets + 1), order(sets + 1);
            for (size_t k = 0; k <= sets; ++k) { l[k] = static_cast<uint8_t>(bits(3)); order[k] = static_cast<uint8_t>(k); }
            which = list(Codes(l.data(), l.size()), order, sectors, 0);
        }
        for (size_t k = 0, at = 0; k < sectors; ++k) {
            if (sets > 1 && which[k] >= sets) throw Bad{kDamaged};
            const Codes& c = codes[sets > 1 ? which[k] : 0];
            for (size_t m = std::min(sector, n - at); m; --m) out[at++] = static_cast<uint8_t>(next(c));
        }
    }
    // The code lengths in the order such a list starts with.
    static std::vector<uint8_t> kLengths() { return {0, 4, 5, 6, 7, 8, 9, 10, 3, 11, 2, 12, 13, 1, 14, 15, 16, 17, 18, 19, 20}; }
};

void vcdiff(Input& in, Source& game, Job& job) {
    static const CodeTable table;
    auto number = [&] { uint64_t v = 0; for (int i = 0; i < 10; ++i) { const uint8_t b = in.byte(); v = v << 7 | (b & 127); if (!(b & 128)) return v; } throw Bad{kDamaged}; };
    uint8_t h[4]; in.bytes(h, 4);
    const uint8_t header = in.byte();
    XzSections second[3]; uint8_t id = 0;
    if (header & 1) {
        id = in.byte();
        if (id != 1 && id != 2) throw Bad{"this patch is compressed in a way the app can't read"};
    }
    if (header & 2) throw Bad{"this patch is of a kind the app can't read (it has a code table of its own)"};
    if (header & 4) { uint64_t n = number(); if (n > in.left()) throw Bad{kDamaged}; while (n--) in.byte(); }
    job.create();
    job.total = 0;                                           // (the patch doesn't say how big the result is)
    std::vector<uint8_t> delta, made, open[3];
    uint64_t written = 0;
    while (!in.end()) {
        const uint8_t win = in.byte();
        uint64_t segLen = 0, segAt = 0;
        if (win & 3) { segLen = number(); segAt = number(); }
        if (win & 2) throw Bad{"this patch is of a kind the app can't read (it copies from its own result)"};
        if (segLen && (segAt > game.size || segLen > game.size - segAt)) throw Bad{kOther};
        const uint64_t deltaLen = number();
        if (deltaLen > in.left() || deltaLen > (1u << 30)) throw Bad{kDamaged};
        delta.resize(static_cast<size_t>(deltaLen));
        in.bytes(delta.data(), delta.size());
        Span d{delta.data(), delta.data() + delta.size()};
        const uint64_t targetLen = d.number();
        if (targetLen > (1u << 29)) throw Bad{kDamaged};
        const uint8_t packed = d.byte();
        uint64_t lens[3]; for (uint64_t& l : lens) l = d.number();          // data, instructions, addresses
        uint32_t sum = 0;
        if (win & 4) sum = be(d.take(4), 4);
        Span s[3];
        for (int k = 0; k < 3; ++k) {
            const uint8_t* p = d.take(lens[k]);
            s[k] = {p, p + lens[k]};
            if (!((packed >> k) & 1)) continue;
            const uint64_t n = s[k].number();
            if (n > (1u << 29) || !(header & 1)) throw Bad{kDamaged};
            open[k].resize(static_cast<size_t>(n));
            if (id == 1) Djw{s[k].p, s[k].e}.unpack(open[k].data(), open[k].size());
            else if (!second[k].next(s[k].p, static_cast<size_t>(s[k].e - s[k].p), open[k].data(), open[k].size())) throw Bad{kDamaged};
            s[k] = {open[k].data(), open[k].data() + open[k].size()};
        }
        Span &data = s[0], &inst = s[1], &addr = s[2];
        made.resize(static_cast<size_t>(targetLen));
        uint64_t near[4] = {}, same[3 * 256] = {}; int nextNear = 0;
        size_t at = 0;
        while (inst.p != inst.e) {
            const Instruction* pair = table.a[inst.byte()];
            for (int k = 0; k < 2; ++k) {
                const Instruction& i = pair[k];
                if (!i.type) continue;
                const uint64_t n = i.size ? i.size : inst.number();
                if (n > made.size() - at) throw Bad{kDamaged};
                if (i.type == 1) std::memcpy(&made[at], data.take(n), static_cast<size_t>(n));
                else if (i.type == 2) std::memset(&made[at], data.byte(), static_cast<size_t>(n));
                else {
                    const uint64_t here = segLen + at;
                    uint64_t a;
                    if (i.mode == 0) a = addr.number();
                    else if (i.mode == 1) a = here - addr.number();
                    else if (i.mode < 6) a = near[i.mode - 2] + addr.number();
                    else a = same[(i.mode - 6) * 256 + addr.byte()];
                    if (a >= here) throw Bad{kDamaged};
                    near[nextNear] = a; nextNear = (nextNear + 1) & 3;
                    same[a % (3 * 256)] = a;
                    uint64_t left = n;
                    if (a < segLen) {
                        const uint64_t k2 = std::min(left, segLen - a);
                        game.read(segAt + a, &made[at], static_cast<size_t>(k2));
                        left -= k2; a += k2;
                        const size_t to = at + static_cast<size_t>(k2);
                        for (uint64_t j = 0; j < left; ++j) made[to + j] = made[static_cast<size_t>(a - segLen + j)];
                    } else {
                        const size_t from = static_cast<size_t>(a - segLen);     // may overlap what is being written
                        for (uint64_t j = 0; j < left; ++j) made[at + j] = made[from + j];
                    }
                }
                at += static_cast<size_t>(n);
            }
        }
        if (at != made.size()) throw Bad{kDamaged};
        if ((win & 4) && adler32(made.data(), made.size()) != sum) throw Bad{kOther};
        job.write(written, made.data(), made.size());
        written += made.size();
        job.moved(made.size());
    }
    if (!written) throw Bad{kDamaged};
}

} // namespace

std::string modKind(const std::string& path) {
    PlainFile f(path, false);
    if (!f.ok()) return "";
    uint8_t h[5] = {};
    if (f.size() >= 5 && f.read(0, h, 5)) {
        if (h[0] == 0xD6 && h[1] == 0xC3 && h[2] == 0xC4 && h[3] == 0) return "xdelta";
        if (!std::memcmp(h, "PPF", 3) && h[3] >= '1' && h[3] <= '3') return "PPF";
        if (!std::memcmp(h, "PATCH", 5)) return "IPS";
    }
    const std::string name = lower(path);
    return name.size() > 6 && name.substr(name.size() - 6) == ".pnach" ? "pnach" : "";
}

std::string applyPatch(const std::string& patch, const std::string& game, const std::string& folder,
                       const std::function<bool(uint64_t, uint64_t)>& progress, std::string* error) {
    Job job{{}, nullptr, progress};
    std::string why;
    try {
        const std::string kind = modKind(patch);
        if (kind.empty() || kind == "pnach") throw Bad{"this isn't a patch the app knows (xdelta, PPF or IPS)"};
        Input in(patch);
        Source from(game);
        job.name(folder, patch);
        if (kind == "PPF") ppf(in, from, job, game);
        else if (kind == "IPS") ips(in, from, job, game);
        else vcdiff(in, from, job);
        if (!job.out->close()) throw Bad{"there isn't enough free storage for the patched game"};
        return job.target;
    } catch (const Bad& b) { why = b.why; }
    catch (const Halt&) { why = "stopped"; }
    catch (const std::bad_alloc&) { why = "there isn't enough memory for this patch"; }
    if (job.out) { job.out.reset(); removePlainFile(job.target); }
    if (error) *error = why;
    return "";
}

// ---------------------------------------------------------------- codes

ModFile parsePnach(const std::string& text) {
    ModFile file;
    file.groups.emplace_back();
    auto trim = [](std::string s) {
        const size_t a = s.find_first_not_of(" \t\r\xEF\xBB\xBF"), b = s.find_last_not_of(" \t\r");
        return a == std::string::npos || b < a ? std::string() : s.substr(a, b - a + 1);
    };
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (const size_t c = line.find("//"); c != std::string::npos) line.resize(c);
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[' && line.back() == ']') {
            std::string name = trim(line.substr(1, line.size() - 2));
            std::replace(name.begin(), name.end(), '\\', '/');
            file.groups.emplace_back(); file.groups.back().name = name;
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) { ++file.unknown; continue; }
        const std::string key = lower(trim(line.substr(0, eq))), value = trim(line.substr(eq + 1));
        ModGroup& g = file.groups.back();
        if (key == "gametitle") { if (file.title.empty()) file.title = value; continue; }
        if (key == "author") { g.author = value; continue; }
        if (key == "description" || key == "comment") { if (g.description.empty()) g.description = value; continue; }
        if (key != "patch") { if (key != "gsaspectratio" && key != "gsinterlacemode") ++file.unknown; continue; }
        std::vector<std::string> f(1);
        for (char c : value) if (c == ',') f.emplace_back(); else f.back() += c;
        for (std::string& s : f) s = lower(trim(s));
        auto hex = [](const std::string& s, uint64_t& v) { char* e = nullptr; v = std::strtoull(s.c_str(), &e, 16); return !s.empty() && !*e; };
        uint64_t addr = 0, data = 0;
        if (f.size() < 5 || !hex(f[2], addr) || (f[1] != "ee" && f[1] != "iop")) { ++file.unknown; continue; }
        ModCode c;
        c.atStart = f[0] == "0" || f[0] == "2" || f[0] == "3"; c.always = f[0] == "1" || f[0] == "2";
        c.iop = f[1] == "iop"; c.addr = static_cast<uint32_t>(addr);
        const std::string& type = f[3];
        if (type == "bytes") {                               // any number of bytes, as they lie in memory
            const std::string& s = f[4];
            if (s.size() < 2 || s.size() % 2 || s.find_first_not_of("0123456789abcdef") != std::string::npos) { ++file.unknown; continue; }
            for (size_t k = 0; k < s.size(); k += 2) {
                hex(s.substr(k, 2), data); c.size = 1; c.data = data;
                g.codes.push_back(c); ++c.addr;
            }
            continue;
        }
        if (!hex(f[4], data)) { ++file.unknown; continue; }
        auto swapped = [&](int n) { uint64_t v = 0; for (int k = 0; k < n; ++k) v |= ((data >> (8 * k)) & 255) << (8 * (n - 1 - k)); return v; };
        if (type == "byte") c.size = 1;
        else if (type == "short") c.size = 2;
        else if (type == "word") c.size = 4;
        else if (type == "double") c.size = 8;
        else if (type == "beshort") { c.size = 2; data = swapped(2); }
        else if (type == "beword") { c.size = 4; data = swapped(4); }
        else if (type == "bedouble") { c.size = 8; data = swapped(8); }
        else if (type == "extended") c.extended = true;
        else { ++file.unknown; continue; }
        c.data = data;
        g.codes.push_back(c);
    }
    file.groups.erase(std::remove_if(file.groups.begin(), file.groups.end(), [](const ModGroup& g) { return g.codes.empty(); }), file.groups.end());
    return file;
}

void runCodes(const std::vector<ModCode>& codes, bool start, const ModMemory& m) {
    auto get = [&](const ModCode& c, uint32_t a, int n) -> uint64_t {
        const uint8_t* p = m.at(c.iop, a, static_cast<uint32_t>(n));
        return p ? le(p, n) : 0;
    };
    auto put = [&](const ModCode& c, uint32_t a, uint64_t v, int n) {
        uint8_t* p = m.at(c.iop, a, static_cast<uint32_t>(n));
        if (!p || !std::memcmp(p, &v, static_cast<size_t>(n))) return;
        m.changing(c.iop, a, static_cast<uint32_t>(n));
        std::memcpy(p, &v, static_cast<size_t>(n));
    };
    auto holds = [](uint32_t kind, uint32_t is, uint32_t v) {
        switch (kind) {
        case 0: return is == v; case 1: return is != v; case 2: return is < v; case 3: return is > v;
        case 4: return !(is & v); case 5: return (is & v) != 0; case 6: return !(is | v); case 7: return (is | v) != 0;
        default: return true;
        }
    };
    // (Conditions count lines, so lines for another moment are left out first.)
    static const ModCode none{};
    std::vector<const ModCode*> list;
    for (const ModCode& c : codes) if (start ? c.atStart : c.always) list.push_back(&c);
    for (size_t i = 0; i < list.size(); ++i) {
        const ModCode& c = *list[i];
        if (!c.extended) { put(c, c.addr, c.data, c.size); continue; }
        const uint32_t kind = c.addr >> 28, a = c.addr & 0x0FFFFFFF, d = static_cast<uint32_t>(c.data);
        const ModCode& n = i + 1 < list.size() ? *list[i + 1] : none;
        switch (kind) {
        case 0: put(c, a, d & 0xFF, 1); break;
        case 1: put(c, a, d & 0xFFFF, 2); break;
        case 2: put(c, a, d, 4); break;
        case 3: {                                            // count up or down (at every picture)
            const uint32_t t = d & 0x0FFFFFFF;
            switch ((a >> 20) & 15) {
            case 0: put(c, t, (get(c, t, 1) + (a & 0xFF)) & 0xFF, 1); break;
            case 1: put(c, t, (get(c, t, 1) - (a & 0xFF)) & 0xFF, 1); break;
            case 2: put(c, t, (get(c, t, 2) + (a & 0xFFFF)) & 0xFFFF, 2); break;
            case 3: put(c, t, (get(c, t, 2) - (a & 0xFFFF)) & 0xFFFF, 2); break;
            case 4: put(c, t, static_cast<uint32_t>(get(c, t, 4) + n.addr), 4); ++i; break;
            case 5: put(c, t, static_cast<uint32_t>(get(c, t, 4) - n.addr), 4); ++i; break;
            default: break;
            }
            break;
        }
        case 4:                                              // many words, in steps
            for (uint32_t k = 0; k < (d >> 16); ++k) put(c, a + k * (d & 0xFFFF) * 4, static_cast<uint32_t>(n.addr + k * static_cast<uint32_t>(n.data)), 4);
            ++i; break;
        case 5:                                              // copy bytes
            for (uint32_t k = 0; k < std::min(d, 1u << 20); ++k) put(c, (n.addr & 0x0FFFFFFF) + k, get(c, a + k, 1), 1);
            ++i; break;
        case 6: {                                            // through one pointer or more
            const uint32_t count = std::max(1u, n.addr & 0xFFFF), size = (n.addr >> 16) & 15;
            uint32_t p = static_cast<uint32_t>(get(c, a, 4)), offset = static_cast<uint32_t>(n.data);
            size_t line = i + 1;
            bool ok = p != 0;
            for (uint32_t k = 1; k < count; ++k) {           // further offsets: two to a line
                if (k & 1) ++line;
                const ModCode& more = line < list.size() ? *list[line] : none;
                if (ok) { p = static_cast<uint32_t>(get(c, p + offset, 4)); ok = p != 0; }
                offset = k & 1 ? more.addr : static_cast<uint32_t>(more.data);
            }
            i = line;
            if (ok) put(c, p + offset, size == 0 ? d & 0xFF : size == 1 ? d & 0xFFFF : d, size == 0 ? 1 : size == 1 ? 2 : 4);
            break;
        }
        case 7: {
            const int bytes = (d >> 20) & 1 ? 2 : 1; const uint32_t v = d & (bytes == 2 ? 0xFFFF : 0xFF), was = static_cast<uint32_t>(get(c, a, bytes));
            const uint32_t op = (d >> 21) & 3;
            if (op < 3) put(c, a, op == 0 ? was | v : op == 1 ? was & v : was ^ v, bytes);
            break;
        }
        case 0xC: if (get(c, a, 4) != d) return; break;      // the rest only if this is so
        case 0xD: {
            const bool byte = ((d >> 16) & 15) == 1;
            const uint32_t v = byte ? d & 0xFF : d & 0xFFFF, lines = d >> 24;
            if (!holds((d >> 20) & 15, static_cast<uint32_t>(get(c, a, byte ? 1 : 2)), v)) i += std::max(1u, lines);
            break;
        }
        case 0xE: {
            const bool byte = ((c.addr >> 24) & 15) == 1;
            const uint32_t v = c.addr & (byte ? 0xFF : 0xFFFF), lines = (c.addr >> 16) & 0xFF;
            if (!holds(d >> 28, static_cast<uint32_t>(get(c, d & 0x0FFFFFFF, byte ? 1 : 2)), v)) i += std::max(1u, lines);
            break;
        }
        default: break;                                      // the cheat devices' own hooks: not needed here
        }
    }
}

uint32_t programCrc(const std::vector<uint8_t>& elf) {
    uint32_t v = 0;
    for (size_t k = 0; k + 4 <= elf.size(); k += 4) v ^= static_cast<uint32_t>(le(&elf[k], 4));
    return v;
}

} // namespace ps2
