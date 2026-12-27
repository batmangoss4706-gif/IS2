#include "ps2core/packed.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ps2 {
namespace {

struct Damaged {};                                   // thrown by the decoders on bad data
struct Stopped {};                                   // the user (or a full disk) stopped it

#ifdef _WIN32
std::FILE* openFile(const std::string& path, const wchar_t* mode) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (n <= 0) return nullptr;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &w[0], n);
    return _wfopen(w.c_str(), mode);
}
std::FILE* openRead(const std::string& p) { return openFile(p, L"rb"); }
std::FILE* openWrite(const std::string& p) { return openFile(p, L"wb"); }
void removeFile(const std::string& path) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(n, 1)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &w[0], n);
    _wremove(w.c_str());
}
bool seekTo(std::FILE* f, uint64_t off) { return _fseeki64(f, static_cast<long long>(off), SEEK_SET) == 0; }
uint64_t fileLength(std::FILE* f) { _fseeki64(f, 0, SEEK_END); return static_cast<uint64_t>(_ftelli64(f)); }
#else
std::FILE* openRead(const std::string& p) { return std::fopen(p.c_str(), "rb"); }
std::FILE* openWrite(const std::string& p) { return std::fopen(p.c_str(), "wb"); }
void removeFile(const std::string& path) { std::remove(path.c_str()); }
bool seekTo(std::FILE* f, uint64_t off) { return fseeko(f, static_cast<off_t>(off), SEEK_SET) == 0; }
uint64_t fileLength(std::FILE* f) { fseeko(f, 0, SEEK_END); return static_cast<uint64_t>(ftello(f)); }
#endif

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint64_t le64(const uint8_t* p) { return le32(p) | static_cast<uint64_t>(le32(p + 4)) << 32; }
uint64_t be(const uint8_t* p, int n) { uint64_t v = 0; for (int i = 0; i < n; ++i) v = v << 8 | p[i]; return v; }

// Compressed bytes, from memory or a piece at a time from a file.
struct ByteIn {
    const uint8_t* p = nullptr; const uint8_t* end = nullptr;
    std::function<size_t(uint8_t*, size_t)> more;
    std::vector<uint8_t> buf;
    int past = 0;                                    // bytes asked for after the end
    ByteIn(const uint8_t* d, size_t n) : p(d), end(d + n) {}
    explicit ByteIn(std::function<size_t(uint8_t*, size_t)> m) : more(std::move(m)), buf(256 << 10) {}
    bool refill() {
        if (!more) return false;
        const size_t n = more(buf.data(), buf.size());
        p = buf.data(); end = p + n;
        return n != 0;
    }
    uint8_t next() {
        if (p == end && !refill()) { if (++past > 16) throw Damaged{}; return 0; }
        return *p++;
    }
};

// Decompressed bytes: the last `cap` of them are kept for the decoder to copy from.
struct Window {
    uint8_t* buf; size_t cap; size_t pos = 0; uint64_t total = 0;
    std::function<void(const uint8_t*, size_t)> sink;    // none: buf takes the whole output
    std::vector<uint8_t> own;
    Window(uint8_t* out, size_t n) : buf(out), cap(n) {}
    Window(size_t n, std::function<void(const uint8_t*, size_t)> s) : cap(n), sink(std::move(s)), own(n) { buf = own.data(); }
    void put(uint8_t b) {
        if (pos == cap) { if (!sink) throw Damaged{}; sink(buf, cap); pos = 0; }
        buf[pos++] = b; ++total;
    }
    uint8_t back(size_t dist) const { return buf[pos >= dist ? pos - dist : pos + cap - dist]; }
    void copy(size_t dist, size_t len) {
        if (!dist || dist > total || dist > cap) throw Damaged{};
        if (pos >= dist && pos + len <= cap) {
            uint8_t* d = buf + pos; const uint8_t* s = d - dist;
            if (dist >= len) std::memcpy(d, s, len); else for (size_t i = 0; i < len; ++i) d[i] = s[i];
            pos += len; total += len;
            return;
        }
        while (len--) put(back(dist));
    }
    void flush() { if (sink && pos) { sink(buf, pos); pos = 0; total = 0; } }
};

// ---------------------------------------------------------------- Deflate

struct Inflate {
    ByteIn& in; Window& out;
    uint64_t bits = 0; int have = 0;
    Inflate(ByteIn& i, Window& o) : in(i), out(o) {}

    void need(int n) { while (have < n) { bits |= static_cast<uint64_t>(in.next()) << have; have += 8; } }
    uint32_t take(int n) { need(n); const uint32_t v = static_cast<uint32_t>(bits & ((1ull << n) - 1)); bits >>= n; have -= n; return v; }

    struct Codes {
        static constexpr int kFast = 10;
        uint16_t fast[1 << kFast], count[16], symbol[288];   // fast: length << 12 | symbol, 0 if longer
        void build(const uint8_t* len, int n) {
            std::memset(count, 0, sizeof count); std::memset(fast, 0, sizeof fast);
            for (int i = 0; i < n; ++i) ++count[len[i]];
            count[0] = 0;
            uint16_t at[16] = {}; uint32_t code = 0, first[16] = {};
            for (int l = 1; l < 16; ++l) { at[l] = static_cast<uint16_t>(at[l - 1] + count[l - 1]); code = (code + count[l - 1]) << 1; first[l] = code; }
            for (int i = 0; i < n; ++i) {
                const int l = len[i];
                if (!l) continue;
                symbol[at[l]++] = static_cast<uint16_t>(i);
                const uint32_t c = first[l]++;
                if (c >> l) throw Damaged{};
                if (l > kFast) continue;
                uint32_t r = 0;
                for (int b = 0; b < l; ++b) r |= ((c >> b) & 1) << (l - 1 - b);
                for (uint32_t k = r; k < (1u << kFast); k += 1u << l) fast[k] = static_cast<uint16_t>(l << 12 | i);
            }
        }
    };
    int decode(const Codes& c) {
        need(15);                                    // (reading past the end is allowed for: see ByteIn)
        if (const uint16_t f = c.fast[bits & ((1 << Codes::kFast) - 1)]) { bits >>= f >> 12; have -= f >> 12; return f & 0xFFF; }
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; ++l) {
            code |= static_cast<int>(bits & 1); bits >>= 1; --have;
            const int n = c.count[l];
            if (code - n < first) return c.symbol[index + code - first];
            index += n; first = (first + n) << 1; code <<= 1;
        }
        throw Damaged{};
    }
    Codes lit, dist;

    void run() {
        static constexpr uint16_t lbase[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
        static constexpr uint8_t lext[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
        static constexpr uint16_t dbase[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
        static constexpr uint8_t dext[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
        for (bool last = false; !last;) {
            last = take(1) != 0;
            const uint32_t type = take(2);
            if (type == 0) {
                take(have & 7);
                uint32_t n = take(16); const uint32_t inv = take(16);
                if ((n ^ inv) != 0xFFFF) throw Damaged{};
                while (n--) out.put(static_cast<uint8_t>(take(8)));
                continue;
            }
            uint8_t len[320] = {};
            if (type == 1) {
                for (int i = 0; i < 288; ++i) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                lit.build(len, 288);
                std::memset(len, 5, 30); dist.build(len, 30);
            } else if (type == 2) {
                static constexpr uint8_t order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
                const int nl = static_cast<int>(take(5)) + 257, nd = static_cast<int>(take(5)) + 1, nc = static_cast<int>(take(4)) + 4;
                if (nl > 286 || nd > 30) throw Damaged{};
                for (int i = 0; i < nc; ++i) len[order[i]] = static_cast<uint8_t>(take(3));
                lit.build(len, 19);
                std::memset(len, 0, sizeof len);
                for (int i = 0; i < nl + nd;) {
                    const int s = decode(lit);
                    if (s < 16) { len[i++] = static_cast<uint8_t>(s); continue; }
                    uint8_t v = 0; int rep;
                    if (s == 16) { if (!i) throw Damaged{}; v = len[i - 1]; rep = 3 + static_cast<int>(take(2)); }
                    else if (s == 17) rep = 3 + static_cast<int>(take(3));
                    else rep = 11 + static_cast<int>(take(7));
                    if (i + rep > nl + nd) throw Damaged{};
                    while (rep--) len[i++] = v;
                }
                dist.build(len + nl, nd);
                lit.build(len, nl);
            } else throw Damaged{};
            for (;;) {
                const int s = decode(lit);
                if (s < 256) { out.put(static_cast<uint8_t>(s)); continue; }
                if (s == 256) break;
                if (s > 285) throw Damaged{};
                const size_t n = lbase[s - 257] + take(lext[s - 257]);
                const int d = decode(dist);
                if (d > 29) throw Damaged{};
                out.copy(dbase[d] + take(dext[d]), n);
            }
        }
    }
};

// ---------------------------------------------------------------- LZMA

struct Lzma {
    ByteIn& in; Window& out;
    uint32_t range = 0, code = 0;
    int lc = 3, lp = 0, pb = 2;
    int state = 0; uint32_t rep[4] = {};
    uint64_t base = 0;                               // where the dictionary starts
    struct Len { uint16_t choice, choice2, low[16][8], mid[16][8], high[256]; };
    uint16_t isMatch[12][16], isRep[12], isRepG0[12], isRepG1[12], isRepG2[12], isRep0Long[12][16], slot[4][64], pos[128], align[16];
    Len lenC, repLen;
    std::vector<uint16_t> literal;
    Lzma(ByteIn& i, Window& o) : in(i), out(o) {}

    void setProps(uint8_t d) { if (d >= 225) throw Damaged{}; lc = d % 9; d /= 9; lp = d % 5; pb = d / 5; }
    void resetState() {
        auto fill = [](void* p, size_t bytes) { uint16_t* q = static_cast<uint16_t*>(p); for (size_t i = 0; i < bytes / 2; ++i) q[i] = 1024; };
        fill(isMatch, sizeof isMatch); fill(isRep, sizeof isRep); fill(isRepG0, sizeof isRepG0); fill(isRepG1, sizeof isRepG1);
        fill(isRepG2, sizeof isRepG2); fill(isRep0Long, sizeof isRep0Long); fill(slot, sizeof slot); fill(pos, sizeof pos);
        fill(align, sizeof align); fill(&lenC, sizeof lenC); fill(&repLen, sizeof repLen);
        literal.assign(static_cast<size_t>(0x300) << (lc + lp), 1024);
        state = 0; rep[0] = rep[1] = rep[2] = rep[3] = 0;
    }
    void startCoder() {
        range = 0xFFFFFFFFu; code = 0;
        if (in.next() != 0) throw Damaged{};
        for (int i = 0; i < 4; ++i) code = code << 8 | in.next();
    }
    void norm() { if (range < (1u << 24)) { range <<= 8; code = code << 8 | in.next(); } }
    uint32_t bit(uint16_t& p) {
        const uint32_t bound = (range >> 11) * p;
        uint32_t b;
        if (code < bound) { p = static_cast<uint16_t>(p + ((2048 - p) >> 5)); range = bound; b = 0; }
        else { p = static_cast<uint16_t>(p - (p >> 5)); code -= bound; range -= bound; b = 1; }
        norm();
        return b;
    }
    uint32_t direct(int n) {
        uint32_t r = 0;
        while (n--) { range >>= 1; code -= range; const uint32_t t = 0u - (code >> 31); code += range & t; norm(); r = (r << 1) + t + 1; }
        return r;
    }
    uint32_t tree(uint16_t* p, int n) { uint32_t m = 1; for (int i = 0; i < n; ++i) m = m << 1 | bit(p[m]); return m - (1u << n); }
    uint32_t treeBack(uint16_t* p, int n) { uint32_t m = 1, s = 0; for (int i = 0; i < n; ++i) { const uint32_t b = bit(p[m]); m = m << 1 | b; s |= b << i; } return s; }
    uint32_t length(Len& l, uint32_t ps) {
        // (the first entry of each table is unused by tree(): it starts at 1, up to 2^n - 1)
        if (!bit(l.choice)) return tree(l.low[ps], 3);
        if (!bit(l.choice2)) return 8 + tree(l.mid[ps], 3);
        return 16 + tree(l.high, 8);
    }
    // Decodes until `limit` more bytes are out, or to the end mark; false: end mark met.
    bool run(uint64_t limit) {
        const uint64_t until = out.total + limit;
        const uint32_t pbMask = (1u << pb) - 1, lpMask = (1u << lp) - 1;
        while (out.total < until) {
            const uint32_t ps = static_cast<uint32_t>(out.total - base) & pbMask;
            if (!bit(isMatch[state][ps])) {
                const uint32_t prev = out.total != base ? out.back(1) : 0;
                uint16_t* p = &literal[0x300ull * (((static_cast<uint32_t>(out.total - base) & lpMask) << lc) + (prev >> (8 - lc)))];
                uint32_t m = 1;
                if (state >= 7) {
                    if (rep[0] >= out.total - base) throw Damaged{};
                    uint32_t match = out.back(rep[0] + 1ull);
                    do {
                        const uint32_t mb = (match >> 7) & 1; match <<= 1;
                        const uint32_t b = bit(p[((1 + mb) << 8) + m]);
                        m = m << 1 | b;
                        if (mb != b) break;
                    } while (m < 0x100);
                }
                while (m < 0x100) m = m << 1 | bit(p[m]);
                out.put(static_cast<uint8_t>(m));
                state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
                continue;
            }
            uint32_t len;
            if (bit(isRep[state])) {
                if (!bit(isRepG0[state])) {
                    if (!bit(isRep0Long[state][ps])) {
                        state = state < 7 ? 9 : 11;
                        out.copy(rep[0] + 1ull, 1);
                        continue;
                    }
                } else {
                    uint32_t d;
                    if (!bit(isRepG1[state])) d = rep[1];
                    else { if (!bit(isRepG2[state])) d = rep[2]; else { d = rep[3]; rep[3] = rep[2]; } rep[2] = rep[1]; }
                    rep[1] = rep[0]; rep[0] = d;
                }
                len = length(repLen, ps);
                state = state < 7 ? 8 : 11;
            } else {
                rep[3] = rep[2]; rep[2] = rep[1]; rep[1] = rep[0];
                len = length(lenC, ps);
                state = state < 7 ? 7 : 10;
                const uint32_t s = tree(slot[std::min<uint32_t>(len, 3)], 6);
                if (s < 4) rep[0] = s;
                else {
                    const int n = static_cast<int>(s >> 1) - 1;
                    rep[0] = (2 | (s & 1)) << n;
                    if (s < 14) rep[0] += treeBack(&pos[rep[0] - s], n);
                    else { rep[0] += direct(n - 4) << 4; rep[0] += treeBack(align, 4); }
                    if (rep[0] == 0xFFFFFFFFu) return false;
                }
            }
            if (out.total + len + 2 > until) throw Damaged{};
            out.copy(rep[0] + 1ull, len + 2);
        }
        return true;
    }
};

// LZMA2: chunks, each with its own sizes and resets.
void lzma2(ByteIn& in, Window& out, uint64_t total, Lzma* going = nullptr) {
    Lzma fresh(in, out);
    Lzma& z = going ? *going : fresh;
    if (!going) z.resetState();
    const uint64_t until = out.total + total;
    while (out.total < until) {
        const uint8_t c = in.next();
        if (c == 0) break;
        if (c < 0x80) {                              // plain bytes (1: new dictionary, 2: not)
            if (c > 2) throw Damaged{};
            if (c == 1) z.base = out.total;
            uint32_t n = in.next() << 8; n = (n | in.next()) + 1;
            while (n--) out.put(in.next());
            continue;
        }
        uint32_t n = (c & 0x1Fu) << 16; n |= static_cast<uint32_t>(in.next()) << 8; n = (n | in.next()) + 1;
        in.next(); in.next();                        // compressed size: not needed
        const int reset = (c >> 5) & 3;
        if (reset == 3) z.base = out.total;
        if (reset >= 2) z.setProps(in.next());
        if (reset >= 1) z.resetState();
        z.startCoder();
        z.run(n);
    }
}

// ---------------------------------------------------------------- bits, highest first (CHD, FLAC)

struct BitsIn {
    const uint8_t* p; size_t n; size_t at = 0; uint64_t acc = 0; int have = 0;
    BitsIn(const uint8_t* d, size_t len) : p(d), n(len) {}
    void fill(int k) { while (have < k) { acc = acc << 8 | (at < n ? p[at] : 0); ++at; have += 8; } if (at > n + 8) throw Damaged{}; }
    uint32_t peek(int k) { if (!k) return 0; fill(k); return static_cast<uint32_t>((acc >> (have - k)) & ((1ull << k) - 1)); }
    void drop(int k) { have -= k; }
    uint32_t read(int k) { if (k > 24) { const uint32_t h = read(k - 16); return h << 16 | read(16); } const uint32_t v = peek(k); drop(k); return v; }
    int32_t readSigned(int k) { const uint32_t v = read(k); return k && (v >> (k - 1)) & 1 ? static_cast<int32_t>(v | (k < 32 ? ~0u << k : 0u)) : static_cast<int32_t>(v); }
    void align() { drop(have & 7); }
    size_t bytePos() const { return at - static_cast<size_t>(have / 8); }
};

// CHD's Huffman codes: longest codes get the lowest values.
struct ChdHuffman {
    int codes, most;
    std::vector<uint8_t> len; std::vector<uint32_t> table;           // table: symbol << 5 | length
    ChdHuffman(int n, int bits) : codes(n), most(bits), len(static_cast<size_t>(n)) {}
    void build() {
        uint32_t histo[33] = {};
        for (uint8_t l : len) { if (l > most) throw Damaged{}; ++histo[l]; }
        uint32_t start = 0;
        for (int l = 32; l > 0; --l) { const uint32_t next = (start + histo[l]) >> 1; histo[l] = start; start = next; }
        table.assign(1ull << most, 0);
        for (int i = 0; i < codes; ++i) {
            const int l = len[static_cast<size_t>(i)];
            if (!l) continue;
            const uint32_t c = histo[l]++, sh = static_cast<uint32_t>(most - l);
            for (uint32_t k = c << sh; k < (c + 1) << sh; ++k) { if (k >= table.size()) throw Damaged{}; table[k] = static_cast<uint32_t>(i) << 5 | static_cast<uint32_t>(l); }
        }
    }
    uint32_t get(BitsIn& b) const { const uint32_t e = table[b.peek(most)]; if (!e) throw Damaged{}; b.drop(static_cast<int>(e & 31)); return e >> 5; }
    void readRle(BitsIn& b) {
        const int w = most >= 16 ? 5 : most >= 8 ? 4 : 3;
        for (int i = 0; i < codes;) {
            uint32_t v = b.read(w);
            if (v != 1) { len[static_cast<size_t>(i++)] = static_cast<uint8_t>(v); continue; }
            v = b.read(w);
            if (v == 1) { len[static_cast<size_t>(i++)] = 1; continue; }
            for (uint32_t rep = b.read(w) + 3; rep-- && i < codes;) len[static_cast<size_t>(i++)] = static_cast<uint8_t>(v);
        }
        build();
    }
    void readHuffman(BitsIn& b) {
        ChdHuffman small(24, 6);
        small.len[0] = static_cast<uint8_t>(b.read(3));
        const int start = static_cast<int>(b.read(3)) + 1;
        uint32_t count = 0;
        for (int i = 1; i < 24; ++i) {
            if (i < start || count == 7) small.len[static_cast<size_t>(i)] = 0;
            else { count = b.read(3); small.len[static_cast<size_t>(i)] = static_cast<uint8_t>(count == 7 ? 0 : count); }
        }
        small.build();
        int full = 0;
        for (uint32_t t = static_cast<uint32_t>(codes) - 9; t; t >>= 1) ++full;
        uint8_t last = 0;
        for (int i = 0; i < codes;) {
            const uint32_t v = small.get(b);
            if (v) { len[static_cast<size_t>(i++)] = last = static_cast<uint8_t>(v - 1); continue; }
            uint32_t rep = b.read(3) + 2;
            if (rep == 9) rep += b.read(full);
            while (rep-- && i < codes) len[static_cast<size_t>(i++)] = last;
        }
        build();
    }
};

// ---------------------------------------------------------------- FLAC (stereo, 16 bits, as in CHDs)

// Decodes frames until `samples` stereo samples are out; returns the bytes used.
size_t flac(const uint8_t* in, size_t inLen, uint8_t* out, size_t samples, bool bigEndian) {
    BitsIn b(in, inLen);
    std::vector<int32_t> ch[2];
    size_t done = 0;
    while (done < samples) {
        if (b.read(14) != 0x3FFE) throw Damaged{};
        b.read(2);
        const uint32_t bs = b.read(4), sr = b.read(4), ca = b.read(4), ss = b.read(3);
        b.read(1);
        for (uint32_t first = b.read(8), k = 0x40; first >= 0xC0 && (first & k); k >>= 1) b.read(8);     // frame number (as in UTF-8)
        uint32_t n;
        if (bs == 1) n = 192; else if (bs >= 2 && bs <= 5) n = 576u << (bs - 2); else if (bs == 6) n = b.read(8) + 1;
        else if (bs == 7) n = b.read(16) + 1; else if (bs >= 8) n = 256u << (bs - 8); else throw Damaged{};
        if (sr == 12) b.read(8); else if (sr == 13 || sr == 14) b.read(16);
        b.read(8);                                                                                        // CRC
        static constexpr int sizes[8] = {16, 8, 12, 0, 16, 20, 24, 0};
        const int depth = sizes[ss];
        if (depth != 16 || (ca != 1 && (ca < 8 || ca > 10))) throw Damaged{};
        for (int c = 0; c < 2; ++c) {
            int bps = depth + ((ca == 8 && c == 1) || (ca == 9 && c == 0) || (ca == 10 && c == 1));
            std::vector<int32_t>& s = ch[c];
            s.assign(n, 0);
            b.read(1);
            const uint32_t type = b.read(6);
            int wasted = 0;
            if (b.read(1)) { wasted = 1; while (!b.read(1)) if (++wasted > 32) throw Damaged{}; bps -= wasted; }
            auto residual = [&](uint32_t order) {
                const uint32_t method = b.read(2);
                if (method > 1) throw Damaged{};
                const int w = method ? 5 : 4; const uint32_t esc = method ? 31 : 15, po = b.read(4), parts = 1u << po;
                uint32_t i = order;
                for (uint32_t p = 0; p < parts; ++p) {
                    const uint32_t k = b.read(w), end = (n >> po) * (p + 1);
                    if (end > n) throw Damaged{};
                    if (k == esc) { const int raw = static_cast<int>(b.read(5)); while (i < end) s[i++] = b.readSigned(raw); continue; }
                    while (i < end) {
                        uint32_t q = 0;
                        while (!b.read(1)) if (++q > (1u << 20)) throw Damaged{};
                        const uint32_t v = q << k | b.read(static_cast<int>(k));
                        s[i++] = static_cast<int32_t>(v >> 1) ^ -static_cast<int32_t>(v & 1);
                    }
                }
            };
            if (type == 0) { const int32_t v = b.readSigned(bps); std::fill(s.begin(), s.end(), v); }
            else if (type == 1) for (int32_t& v : s) v = b.readSigned(bps);
            else if (type >= 8 && type <= 12) {
                const uint32_t o = type - 8;
                if (o > n) throw Damaged{};
                for (uint32_t i = 0; i < o; ++i) s[i] = b.readSigned(bps);
                residual(o);
                for (uint32_t i = o; i < n; ++i) {
                    switch (o) {
                    case 1: s[i] += s[i - 1]; break;
                    case 2: s[i] += 2 * s[i - 1] - s[i - 2]; break;
                    case 3: s[i] += 3 * s[i - 1] - 3 * s[i - 2] + s[i - 3]; break;
                    case 4: s[i] += 4 * s[i - 1] - 6 * s[i - 2] + 4 * s[i - 3] - s[i - 4]; break;
                    default: break;
                    }
                }
            } else if (type >= 32) {
                const uint32_t o = (type & 31) + 1;
                if (o > n) throw Damaged{};
                for (uint32_t i = 0; i < o; ++i) s[i] = b.readSigned(bps);
                const int prec = static_cast<int>(b.read(4)) + 1, shift = b.readSigned(5);
                if (shift < 0) throw Damaged{};
                int32_t coef[32];
                for (uint32_t i = 0; i < o; ++i) coef[i] = b.readSigned(prec);
                residual(o);
                for (uint32_t i = o; i < n; ++i) {
                    int64_t sum = 0;
                    for (uint32_t k = 0; k < o; ++k) sum += static_cast<int64_t>(coef[k]) * s[i - 1 - k];
                    s[i] += static_cast<int32_t>(sum >> shift);
                }
            } else throw Damaged{};
            if (wasted) for (int32_t& v : s) v = static_cast<int32_t>(static_cast<uint32_t>(v) << wasted);
        }
        b.align(); b.read(16);
        for (uint32_t i = 0; i < n && done < samples; ++i, ++done) {
            int32_t l = ch[0][i], r = ch[1][i];
            if (ca == 8) r = l - r;
            else if (ca == 9) l += r;
            else if (ca == 10) { const int32_t m = l * 2 | (r & 1), side = r; l = (m + side) >> 1; r = (m - side) >> 1; }
            for (int k = 0; k < 2; ++k) {
                const uint16_t v = static_cast<uint16_t>(k ? r : l);
                out[done * 4 + static_cast<size_t>(k) * 2 + (bigEndian ? 0 : 1)] = static_cast<uint8_t>(v >> 8);
                out[done * 4 + static_cast<size_t>(k) * 2 + (bigEndian ? 1 : 0)] = static_cast<uint8_t>(v);
            }
        }
    }
    return b.bytePos();
}

// ---------------------------------------------------------------- images read in place

// Keeps the last few decoded blocks: games read the same areas again, and in pieces.
class BlockSource : public ImageSource {
public:
    uint64_t size() const override { return size_; }
    bool read(uint64_t off, uint8_t* out, size_t len) override {
        if (off + len > size_) return false;
        while (len) {
            const uint64_t block = off / blockSize_;
            const size_t in = static_cast<size_t>(off % blockSize_), n = std::min<size_t>(len, blockSize_ - in);
            const uint8_t* p = get(block);
            if (!p) return false;
            std::memcpy(out, p + in, n);
            out += n; off += n; len -= n;
        }
        return true;
    }
protected:
    virtual bool decode(uint64_t block, uint8_t* out) = 0;
    uint64_t size_ = 0; uint32_t blockSize_ = 0;
private:
    struct Entry { uint64_t block = ~0ull, used = 0; std::vector<uint8_t> data; };
    std::vector<Entry> cache_; uint64_t clock_ = 0;
    const uint8_t* get(uint64_t block) {
        if (cache_.empty()) cache_.resize(std::max<size_t>(8, std::min<size_t>(256, (2u << 20) / blockSize_)));
        Entry* oldest = &cache_[0];
        for (Entry& e : cache_) {
            if (e.block == block) { e.used = ++clock_; return e.data.data(); }
            if (e.used < oldest->used) oldest = &e;
        }
        oldest->data.resize(blockSize_);
        oldest->block = ~0ull; oldest->used = ++clock_;
        if (!decode(block, oldest->data.data())) return nullptr;
        oldest->block = block;
        return oldest->data.data();
    }
};

class CsoSource : public BlockSource {
public:
    bool open(const FileReader& read, uint64_t fileSize, const uint8_t* h) {
        read_ = read; lz4_ = h[0] == 'Z';
        size_ = le64(h + 8); blockSize_ = le32(h + 16); shift_ = h[21];
        if (h[20] > 1 || blockSize_ < 512 || blockSize_ > (1u << 20) || !size_ || shift_ > 31) return false;
        const uint64_t n = (size_ + blockSize_ - 1) / blockSize_ + 1;
        if (24 + n * 4 > fileSize) return false;
        std::vector<uint8_t> raw(static_cast<size_t>(n) * 4);
        if (!read_(24, raw.data(), raw.size())) return false;
        index_.resize(static_cast<size_t>(n));
        for (size_t i = 0; i < index_.size(); ++i) index_[i] = le32(&raw[i * 4]);
        return true;
    }
    const char* format() const override { return lz4_ ? "ZSO" : "CSO"; }
protected:
    bool decode(uint64_t block, uint8_t* out) override {
        const uint32_t a = index_[static_cast<size_t>(block)], b = index_[static_cast<size_t>(block) + 1];
        const uint64_t from = static_cast<uint64_t>(a & 0x7FFFFFFF) << shift_, to = static_cast<uint64_t>(b & 0x7FFFFFFF) << shift_;
        const size_t want = static_cast<size_t>(std::min<uint64_t>(blockSize_, size_ - block * blockSize_));
        if (a >> 31) return read_(from, out, want);
        if (to <= from || to - from > blockSize_ * 2ull + 64) return false;
        in_.resize(static_cast<size_t>(to - from));
        if (!read_(from, in_.data(), in_.size())) return false;
        return lz4_ ? lz4Block(in_.data(), in_.size(), out, want) : inflateBlock(in_.data(), in_.size(), out, want);
    }
private:
    FileReader read_; bool lz4_ = false; int shift_ = 0;
    std::vector<uint32_t> index_; std::vector<uint8_t> in_;
};

// A file stored in a ZIP without compression.
class SliceSource : public ImageSource {
public:
    SliceSource(FileReader r, uint64_t at, uint64_t n) : read_(std::move(r)), at_(at), size_(n) {}
    uint64_t size() const override { return size_; }
    bool read(uint64_t off, uint8_t* out, size_t len) override { return off + len <= size_ && read_(at_ + off, out, len); }
    const char* format() const override { return "ZIP"; }
private:
    FileReader read_; uint64_t at_, size_;
};

class ChdSource : public BlockSource {
public:
    bool open(const FileReader& read, uint64_t fileSize, std::string* error) {
        auto bad = [&](const char* why) { if (error) *error = why; return false; };
        read_ = read;
        uint8_t h[124];
        if (fileSize < sizeof h || !read(0, h, sizeof h)) return bad("this CHD file is incomplete");
        if (be(h + 12, 4) != 5) return bad("this CHD file is of an old kind. Make it again with a newer chdman");
        for (int i = 0; i < 4; ++i) codec_[i] = static_cast<uint32_t>(be(h + 16 + i * 4, 4));
        const uint64_t logical = be(h + 32, 8), mapAt = be(h + 40, 8);
        blockSize_ = static_cast<uint32_t>(be(h + 56, 4)); unit_ = static_cast<uint32_t>(be(h + 60, 4));
        for (int i = 0; i < 20; ++i) if (h[104 + i]) return bad("this CHD file only holds the differences to another one");
        if (blockSize_ < 512 || blockSize_ > (16u << 20) || !logical || !unit_) return bad("this CHD file is damaged");
        for (int i = 0; i < 4 && codec_[i]; ++i) {
            static const char* const known[] = {"zlib", "lzma", "huff", "flac", "cdzl", "cdlz", "cdfl"};
            bool ok = false;
            for (const char* k : known) ok |= be(reinterpret_cast<const uint8_t*>(k), 4) == codec_[i];
            if (!ok) {
                char name[5] = {}; for (int k = 0; k < 4; ++k) name[k] = static_cast<char>(codec_[i] >> (24 - k * 8));
                if (error) *error = std::string("this CHD file uses \"") + name + "\" compression, which the app can't read. Make it again with chdman's usual settings, or convert it to ISO";
                return false;
            }
        }
        size_ = logical;
        const uint64_t hunks = (logical + blockSize_ - 1) / blockSize_;
        if (hunks > (1u << 28)) return bad("this CHD file is damaged");
        map_.resize(static_cast<size_t>(hunks));
        try {
            if (!codec_[0]) {                                    // not compressed: a list of places
                std::vector<uint8_t> raw(static_cast<size_t>(hunks) * 4);
                if (!read(mapAt, raw.data(), raw.size())) return bad("this CHD file is incomplete");
                for (size_t i = 0; i < map_.size(); ++i) map_[i] = Hunk{be(&raw[i * 4], 4) * blockSize_, blockSize_, 4};
                return true;
            }
            uint8_t mh[16];
            if (!read(mapAt, mh, 16)) return bad("this CHD file is incomplete");
            const uint32_t bytes = static_cast<uint32_t>(be(mh, 4));
            if (bytes > fileSize) return bad("this CHD file is damaged");
            std::vector<uint8_t> raw(bytes);
            if (!read(mapAt + 16, raw.data(), raw.size())) return bad("this CHD file is incomplete");
            readMap(raw, be(mh + 4, 6), mh[12], mh[13], mh[14]);
        } catch (const Damaged&) { return bad("this CHD file is damaged"); }
        return true;
    }
    const char* format() const override { return "CHD"; }

protected:
    bool decode(uint64_t block, uint8_t* out) override { return hunk(block, out, 0); }

private:
    struct Hunk { uint64_t at = 0; uint32_t len = 0; uint8_t kind = 0; };       // kind 0-3: codec, 4: plain, 5: same as hunk `at`
    void readMap(const std::vector<uint8_t>& raw, uint64_t at, int lenBits, int selfBits, int parentBits) {
        BitsIn b(raw.data(), raw.size());
        ChdHuffman kinds(16, 8);
        kinds.readRle(b);
        uint8_t last = 0; uint32_t rep = 0;
        for (Hunk& h : map_) {
            if (rep) { h.kind = last; --rep; continue; }
            const uint32_t v = kinds.get(b);
            if (v == 7) { h.kind = last; rep = 2 + kinds.get(b); }
            else if (v == 8) { h.kind = last; rep = 2 + 16 + (kinds.get(b) << 4); rep += kinds.get(b); }
            else h.kind = last = static_cast<uint8_t>(v);
        }
        uint64_t same = 0;
        for (Hunk& h : map_) {
            h.at = at;
            switch (h.kind) {
            case 0: case 1: case 2: case 3: h.len = b.read(lenBits); at += h.len; b.read(16); break;
            case 4: h.len = blockSize_; at += h.len; b.read(16); break;
            case 5: h.at = same = b.read(selfBits); break;
            case 10: ++same; [[fallthrough]];
            case 9: h.kind = 5; h.at = same; break;
            case 6: b.read(parentBits); throw Damaged{};
            default: throw Damaged{};
            }
        }
    }
    bool hunk(uint64_t i, uint8_t* out, int depth) {
        if (i >= map_.size() || depth > 8) return false;
        const Hunk h = map_[static_cast<size_t>(i)];
        if (h.kind == 5) return hunk(h.at, out, depth + 1);
        if (h.kind == 4) return h.at ? read_(h.at, out, blockSize_) : (std::memset(out, 0, blockSize_), true);
        std::vector<uint8_t> in(h.len);
        if (!h.len || h.len > blockSize_ * 2ull || !read_(h.at, in.data(), in.size())) return false;
        try { return unpack(codec_[h.kind], in, out); } catch (const Damaged&) { return false; }
    }
    static constexpr uint32_t id(const char (&s)[5]) {
        return static_cast<uint32_t>(s[0]) << 24 | static_cast<uint32_t>(s[1]) << 16 | static_cast<uint32_t>(s[2]) << 8 | static_cast<uint32_t>(s[3]);
    }
    bool unpack(uint32_t codec, const std::vector<uint8_t>& in, uint8_t* out) {
        if (codec == id("zlib")) return inflateBlock(in.data(), in.size(), out, blockSize_);
        if (codec == id("lzma")) return lzmaBlock(in.data(), in.size(), out, blockSize_);
        if (codec == id("huff")) {
            BitsIn b(in.data(), in.size());
            ChdHuffman h(256, 16);
            h.readHuffman(b);
            for (uint32_t i = 0; i < blockSize_; ++i) out[i] = static_cast<uint8_t>(h.get(b));
            return true;
        }
        if (codec == id("flac")) {
            if (in[0] != 'L' && in[0] != 'B') return false;
            flac(in.data() + 1, in.size() - 1, out, blockSize_ / 4, in[0] == 'B');
            return true;
        }
        // CD kinds: the sectors' 2352 bytes together, then their 96 bytes of subcode (which nothing here needs).
        constexpr uint32_t kData = 2352, kFrame = 2448;
        const uint32_t frames = blockSize_ / kFrame;
        std::vector<uint8_t> tmp(static_cast<size_t>(frames) * kData);
        if (codec == id("cdfl")) flac(in.data(), in.size(), tmp.data(), tmp.size() / 4, true);
        else {
            const uint32_t ecc = (frames + 7) / 8, lenBytes = blockSize_ < 65536 ? 2 : 3;
            if (in.size() < ecc + lenBytes) return false;
            const uint32_t n = static_cast<uint32_t>(be(&in[ecc], static_cast<int>(lenBytes)));
            if (ecc + lenBytes + n > in.size()) return false;
            const uint8_t* p = in.data() + ecc + lenBytes;
            if (!(codec == id("cdlz") ? lzmaBlock(p, n, tmp.data(), tmp.size()) : inflateBlock(p, n, tmp.data(), tmp.size()))) return false;
        }
        std::memset(out, 0, blockSize_);
        for (uint32_t f = 0; f < frames; ++f) std::memcpy(out + f * kFrame, &tmp[static_cast<size_t>(f) * kData], kData);
        return true;
    }
    FileReader read_; uint32_t codec_[4] = {}, unit_ = 0;
    std::vector<Hunk> map_;
};

// ---------------------------------------------------------------- archives

struct Member { std::string name; uint64_t at = 0, packed = 0, size = 0; int method = 0; bool encrypted = false; };

bool looksLikeDisc(const std::string& name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos) return false;
    std::string e = name.substr(dot + 1);
    for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* k : {"iso", "bin", "img", "mdf", "nrg", "chd", "cso", "zso"}) if (e == k) return true;
    return false;
}
// The game in the archive: the biggest disc image, or else the biggest file.
const Member* pick(const std::vector<Member>& all) {
    const Member* best = nullptr;
    for (const Member& m : all) {
        if (!m.size) continue;
        const bool a = looksLikeDisc(m.name), b = best && looksLikeDisc(best->name);
        if (!best || (a != b ? a : m.size > best->size)) best = &m;
    }
    return best;
}
std::string baseName(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool readZip(const FileReader& read, uint64_t size, std::vector<Member>& out) {
    // The list of files is found from the end of the file (a comment may follow it).
    const size_t tail = static_cast<size_t>(std::min<uint64_t>(size, 66000));
    std::vector<uint8_t> end(tail);
    if (tail < 22 || !read(size - tail, end.data(), tail)) return false;
    size_t e = tail - 22;
    while (le32(&end[e]) != 0x06054B50u) if (e-- == 0) return false;
    uint64_t dir = le32(&end[e + 16]), dirSize = le32(&end[e + 12]);
    if (e >= 20 && le32(&end[e - 20]) == 0x07064B50u) {          // more than 4 GB: the numbers are elsewhere
        uint8_t z[56];
        if (!read(le64(&end[e - 12]), z, sizeof z) || le32(z) != 0x06064B50u) return false;
        dirSize = le64(z + 40); dir = le64(z + 48);
    }
    if (dirSize > (64u << 20) || dir + dirSize > size) return false;
    std::vector<uint8_t> d(static_cast<size_t>(dirSize));
    if (!read(dir, d.data(), d.size())) return false;
    for (size_t p = 0; p + 46 <= d.size() && le32(&d[p]) == 0x02014B50u;) {
        const uint32_t name = le16(&d[p + 28]), extra = le16(&d[p + 30]), note = le16(&d[p + 32]);
        if (p + 46 + name + extra > d.size()) return false;
        Member m;
        m.name.assign(reinterpret_cast<const char*>(&d[p + 46]), name);
        m.method = le16(&d[p + 10]); m.encrypted = d[p + 8] & 1;
        m.packed = le32(&d[p + 20]); m.size = le32(&d[p + 24]); m.at = le32(&d[p + 42]);
        for (size_t x = p + 46 + name, xe = x + extra; x + 4 <= xe;) {
            const uint32_t id = le16(&d[x]), n = le16(&d[x + 2]);
            if (id == 1) {
                size_t q = x + 4; const size_t qe = std::min<size_t>(xe, x + 4 + n);
                for (uint64_t* v : {&m.size, &m.packed, &m.at}) if (*v == 0xFFFFFFFFu && q + 8 <= qe) { *v = le64(&d[q]); q += 8; }
            }
            x += 4 + n;
        }
        out.push_back(m);
        p += 46 + name + extra + note;
    }
    for (Member& m : out) {                                      // the data comes after a header of its own
        uint8_t h[30];
        if (!read(m.at, h, sizeof h) || le32(h) != 0x04034B50u) { m.size = 0; continue; }
        m.at += 30ull + le16(h + 26) + le16(h + 28);
    }
    return true;
}

// 7-Zip: enough of its header to find each file and how its folder is packed.
struct SevenZip {
    struct Folder { std::vector<uint8_t> method, props; int coders = 0; uint64_t size = 0, packAt = 0, packSize = 0; };
    std::vector<Folder> folders;
    std::vector<Member> files;                                   // at: offset in the folder, method: folder number
    const uint8_t* p = nullptr; const uint8_t* e = nullptr;
    uint8_t byte() { if (p >= e) throw Damaged{}; return *p++; }
    uint64_t number() {
        const uint8_t first = byte(); uint8_t mask = 0x80; uint64_t v = 0;
        for (int i = 0; i < 8; ++i, mask >>= 1) {
            if (!(first & mask)) return v | static_cast<uint64_t>(first & (mask - 1)) << (8 * i);
            v |= static_cast<uint64_t>(byte()) << (8 * i);
        }
        return v;
    }
    void skip(uint64_t n) { if (n > static_cast<uint64_t>(e - p)) throw Damaged{}; p += n; }
    std::vector<bool> flags(uint64_t n, bool shortForm) {
        std::vector<bool> v(static_cast<size_t>(n), true);
        if (shortForm && byte()) return v;
        for (size_t i = 0; i < v.size(); i += 8) { const uint8_t b = byte(); for (size_t k = 0; k < 8 && i + k < v.size(); ++k) v[i + k] = b >> (7 - k) & 1; }
        return v;
    }
    void digests(uint64_t n) { for (bool f : flags(n, true)) if (f) skip(4); }
    std::vector<std::vector<uint64_t>> parts;                    // sizes of the files in each folder
    void streams() {
        std::vector<uint64_t> packs; uint64_t packAt = 0; size_t used = 0;
        folders.clear(); parts.clear();
        for (;;) {
            const uint64_t id = number();
            if (id == 0) break;
            if (id == 6) {
                packAt = number() + 32;
                const uint64_t n = number(); if (n > 100000) throw Damaged{};
                for (uint64_t t; (t = number()) != 0;) {
                    if (t == 9) for (uint64_t i = 0; i < n; ++i) packs.push_back(number());
                    else if (t == 10) digests(n);
                    else throw Damaged{};
                }
            } else if (id == 7) {
                if (number() != 11) throw Damaged{};
                const uint64_t n = number(); if (n > 100000 || byte()) throw Damaged{};
                std::vector<uint64_t> outs;
                for (uint64_t i = 0; i < n; ++i) {
                    Folder f; const uint64_t coders = number(); if (!coders || coders > 8) throw Damaged{};
                    uint64_t ins = 0, os = 0;
                    for (uint64_t c = 0; c < coders; ++c) {
                        const uint8_t flag = byte(); std::vector<uint8_t> m, pr;
                        for (int k = 0; k < (flag & 15); ++k) m.push_back(byte());
                        uint64_t ni = 1, no = 1;
                        if (flag & 0x10) { ni = number(); no = number(); }
                        if (flag & 0x20) { uint64_t k = number(); if (k > 64) throw Damaged{}; while (k--) pr.push_back(byte()); }
                        ins += ni; os += no;
                        if (!c) { f.method = m; f.props = pr; }
                    }
                    f.coders = static_cast<int>(coders);
                    for (uint64_t k = 0; k + 1 < os; ++k) { number(); number(); }
                    const uint64_t packed = ins - (os - 1);
                    if (packed > 1 && packed < 64) for (uint64_t k = 0; k < packed; ++k) number();
                    if (used >= packs.size()) throw Damaged{};
                    f.packAt = packAt; f.packSize = packs[used];
                    for (uint64_t k = 0; k < packed && used < packs.size(); ++k) packAt += packs[used++];
                    folders.push_back(f); outs.push_back(os);
                }
                for (uint64_t t; (t = number()) != 0;) {
                    if (t == 12) { for (size_t i = 0; i < folders.size(); ++i) for (uint64_t k = 0; k < outs[i]; ++k) { const uint64_t v = number(); if (!k) folders[i].size = v; } }
                    else if (t == 10) digests(n);
                    else throw Damaged{};
                }
            } else if (id == 8) {
                std::vector<uint64_t> n(folders.size(), 1);
                uint64_t t = number();
                if (t == 13) { for (uint64_t& v : n) { v = number(); if (v > 1000000) throw Damaged{}; } t = number(); }
                for (size_t i = 0; i < folders.size(); ++i) {
                    std::vector<uint64_t> s; uint64_t rest = folders[i].size;
                    for (uint64_t k = 0; k + 1 < n[i]; ++k) { if (t != 9) throw Damaged{}; s.push_back(number()); rest -= s.back(); }
                    if (n[i]) s.push_back(rest);
                    parts.push_back(s);
                }
                if (t == 9) t = number();
                for (; t; t = number()) {
                    if (t != 10) throw Damaged{};
                    uint64_t unknown = 0; for (uint64_t v : n) unknown += v;
                    // (folders of one file have their checksum above, if it was given there)
                    const uint8_t* keep = p;
                    try { digests(unknown); if (p < e && *p != 0) throw Damaged{}; }
                    catch (const Damaged&) { p = keep; uint64_t some = 0; for (uint64_t v : n) if (v != 1) some += v; digests(some); }
                }
            } else throw Damaged{};
        }
        if (parts.empty()) for (const Folder& f : folders) parts.push_back({f.size});
    }
    void header() {
        for (;;) {
            const uint64_t id = number();
            if (id == 0) return;
            if (id == 4) { streams(); continue; }
            if (id == 2) { while (const uint64_t t = number()) { (void)t; skip(number()); } continue; }
            if (id != 5) throw Damaged{};
            const uint64_t n = number(); if (n > 1000000) throw Damaged{};
            std::vector<bool> empty(static_cast<size_t>(n), false);
            std::vector<std::string> names(static_cast<size_t>(n));
            for (uint64_t t; (t = number()) != 0;) {
                const uint64_t size = number(); const uint8_t* next = p + size;
                if (size > static_cast<uint64_t>(e - p)) throw Damaged{};
                if (t == 14) empty = flags(n, false);
                else if (t == 17 && byte() == 0)
                    for (std::string& s : names) for (;;) {
                        const uint32_t c = byte() | static_cast<uint32_t>(byte()) << 8;
                        if (!c) break;
                        if (c < 0x80) s += static_cast<char>(c);
                        else if (c < 0x800) { s += static_cast<char>(0xC0 | c >> 6); s += static_cast<char>(0x80 | (c & 63)); }
                        else { s += static_cast<char>(0xE0 | c >> 12); s += static_cast<char>(0x80 | (c >> 6 & 63)); s += static_cast<char>(0x80 | (c & 63)); }
                    }
                p = next;
            }
            size_t folder = 0, part = 0; uint64_t at = 0;
            for (size_t i = 0; i < names.size(); ++i) {
                if (empty[i]) continue;
                while (folder < parts.size() && part >= parts[folder].size()) { ++folder; part = 0; at = 0; }
                if (folder >= parts.size()) throw Damaged{};
                Member m; m.name = names[i]; m.size = parts[folder][part++]; m.at = at; m.method = static_cast<int>(folder);
                at += m.size;
                files.push_back(m);
            }
        }
    }
};

// Unpacks a 7-Zip folder; `sink` gets its bytes in order.
void unpackFolder(const SevenZip::Folder& f, const FileReader& read, const std::function<void(const uint8_t*, size_t)>& sink) {
    uint64_t at = f.packAt, left = f.packSize;
    ByteIn in([&](uint8_t* b, size_t n) -> size_t {
        n = static_cast<size_t>(std::min<uint64_t>(n, left));
        if (n && !read(at, b, n)) throw Damaged{};
        at += n; left -= n;
        return n;
    });
    const std::vector<uint8_t>& m = f.method;
    if (f.coders != 1) throw Damaged{};
    if (m == std::vector<uint8_t>{0x00}) {
        std::vector<uint8_t> b(256 << 10);
        while (left) { const size_t n = in.more(b.data(), b.size()); sink(b.data(), n); }
    } else if (m == std::vector<uint8_t>{0x03, 0x01, 0x01} && f.props.size() >= 5) {
        const uint64_t dict = std::min<uint64_t>(std::max<uint64_t>(le32(&f.props[1]), 4096), f.size + 1);
        Window w(static_cast<size_t>(std::max<uint64_t>(dict, 64 << 10)), sink);
        Lzma z(in, w);
        z.setProps(f.props[0]); z.resetState(); z.startCoder(); z.run(f.size);
        w.flush();
    } else if (m == std::vector<uint8_t>{0x21} && !f.props.empty()) {
        const uint8_t d = f.props[0];
        const uint64_t dict = d >= 40 ? 0xFFFFFFFFull : (2ull | (d & 1)) << (d / 2 + 11);
        Window w(static_cast<size_t>(std::max<uint64_t>(std::min<uint64_t>(dict, f.size + 1), 64 << 10)), sink);
        lzma2(in, w, f.size);
        w.flush();
    } else if (m == std::vector<uint8_t>{0x04, 0x01, 0x08}) {
        Window w(64 << 10, sink);
        Inflate(in, w).run();
        w.flush();
    } else throw Damaged{};
}

FileReader readerFor(std::FILE* f) {
    return [f](uint64_t off, uint8_t* out, size_t len) { return seekTo(f, off) && std::fread(out, 1, len, f) == len; };
}

} // namespace

bool inflateBlock(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen) {
    try { ByteIn i(in, inLen); Window w(out, outLen); Inflate(i, w).run(); return w.total == outLen; } catch (const Damaged&) { return false; }
}

bool lzmaBlock(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen) {
    try { ByteIn i(in, inLen); Window w(out, outLen); Lzma z(i, w); z.resetState(); z.startCoder(); z.run(outLen); return w.total == outLen; }
    catch (const Damaged&) { return false; }
}

struct XzSections::State {
    ByteIn in{nullptr, 0};
    std::unique_ptr<Window> window; std::unique_ptr<Lzma> z;
    uint8_t* to = nullptr; size_t room = 0, taken = 0;       // taken: how far of the window was handed out
    void hand(const uint8_t* buf, size_t end) {
        const size_t n = end - taken;
        if (n > room) throw Damaged{};
        if (n) std::memcpy(to, buf + taken, n);
        to += n; room -= n; taken = end;
    }
};
XzSections::XzSections() = default;
XzSections::~XzSections() = default;

bool XzSections::next(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen) {
    try {
        size_t at = 0;
        if (!s_) {                                           // the stream's header and the block's
            static const uint8_t magic[6] = {0xFD, '7', 'z', 'X', 'Z', 0};
            if (inLen < 24 || std::memcmp(in, magic, 6)) return false;
            const size_t head = (in[12] + 1u) * 4;
            size_t p = 14;
            const uint8_t flags = in[13];
            if (!in[12] || 12 + head > inLen || (flags & 3)) return false;
            for (int k = 6; k < 8; ++k) if ((flags >> k) & 1) { while (p < 12 + head && (in[p] & 128)) ++p; ++p; }     // sizes, if given
            if (p + 3 > 12 + head || in[p] != 0x21 || in[p + 1] != 1 || in[p + 2] > 40) return false;
            const uint32_t d = in[p + 2];
            const uint64_t dict = d == 40 ? 0xFFFFFFFFull : (2ull | (d & 1)) << (d / 2 + 11);
            if (dict > (1u << 28)) return false;
            s_ = std::make_unique<State>();
            State* const s = s_.get();
            s->window = std::make_unique<Window>(static_cast<size_t>(std::max<uint64_t>(dict, 64 << 10)), [s](const uint8_t* b, size_t n) { s->hand(b, n); s->taken = 0; });
            s->z = std::make_unique<Lzma>(s->in, *s->window);
            s->z->resetState();
            at = 12 + head;
        }
        s_->in.p = in + at; s_->in.end = in + inLen; s_->in.past = 0;
        s_->to = out; s_->room = outLen;
        const uint64_t before = s_->window->total;
        lzma2(s_->in, *s_->window, outLen, s_->z.get());
        s_->hand(s_->window->buf, s_->window->pos);
        return s_->window->total - before == outLen && !s_->room;
    } catch (const Damaged&) { return false; }
}

PlainFile::PlainFile(const std::string& path, bool create, bool change) {
#ifdef _WIN32
    f_ = openFile(path, create ? L"w+b" : change ? L"r+b" : L"rb");
#else
    f_ = std::fopen(path.c_str(), create ? "w+b" : change ? "r+b" : "rb");
#endif
    if (f_) size_ = fileLength(f_);
}
PlainFile::~PlainFile() { if (f_) std::fclose(f_); }
bool PlainFile::read(uint64_t off, uint8_t* out, size_t n) {
    at_ = ~0ull;
    return f_ && seekTo(f_, off) && std::fread(out, 1, n, f_) == n;
}
bool PlainFile::write(uint64_t off, const uint8_t* d, size_t n) {
    if (!f_ || (off != at_ && !seekTo(f_, off)) || std::fwrite(d, 1, n, f_) != n) { at_ = ~0ull; return false; }
    at_ = off + n; size_ = std::max(size_, at_);
    return true;
}
bool PlainFile::close() { std::FILE* f = f_; f_ = nullptr; return f && std::fclose(f) == 0; }
void removePlainFile(const std::string& path) { removeFile(path); }

bool lz4Block(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen) {
    size_t i = 0, o = 0;
    while (i < inLen && o < outLen) {
        const uint8_t t = in[i++];
        size_t n = t >> 4;
        if (n == 15) { uint8_t b; do { if (i >= inLen) return false; b = in[i++]; n += b; } while (b == 255); }
        if (n > inLen - i || n > outLen - o) return false;
        std::memcpy(out + o, in + i, n); i += n; o += n;
        if (o == outLen) return true;                            // (padding may follow)
        if (i + 2 > inLen) return false;
        const size_t d = le16(in + i); i += 2;
        n = (t & 15);
        if (n == 15) { uint8_t b; do { if (i >= inLen) return false; b = in[i++]; n += b; } while (b == 255); }
        n += 4;
        if (!d || d > o || n > outLen - o) return false;
        for (; n; --n, ++o) out[o] = out[o - d];
    }
    return o == outLen;
}

std::unique_ptr<ImageSource> openPackedImage(const FileReader& read, uint64_t size, std::string* error) {
    if (error) error->clear();
    uint8_t h[24] = {};
    if (size < sizeof h || !read(0, h, sizeof h)) return nullptr;
    if (!std::memcmp(h, "CISO", 4) || !std::memcmp(h, "ZISO", 4)) {
        auto s = std::make_unique<CsoSource>();
        if (s->open(read, size, h)) return s;
        if (error) *error = h[20] > 1 ? "this CSO file is of a kind the app can't read (version 2). Convert it to ISO first" : "this CSO file is incomplete or damaged";
        return nullptr;
    }
    if (!std::memcmp(h, "MComprHD", 8)) {
        auto s = std::make_unique<ChdSource>();
        if (s->open(read, size, error)) return s;
        return nullptr;
    }
    if (!std::memcmp(h, "PK\x03\x04", 4)) {
        std::vector<Member> all;
        if (!readZip(read, size, all)) { if (error) *error = "this ZIP file is incomplete or damaged"; return nullptr; }
        const Member* m = pick(all);
        if (m && m->method == 0 && !m->encrypted && m->packed == m->size) return std::make_unique<SliceSource>(read, m->at, m->size);
    }
    return nullptr;
}

bool needsUnpacking(const std::string& path) {
    std::FILE* f = openRead(path);
    if (!f) return false;
    uint8_t h[6] = {};
    const bool got = std::fread(h, 1, 6, f) == 6;
    bool yes = got && (!std::memcmp(h, "7z\xBC\xAF\x27\x1C", 6) || !std::memcmp(h, "\x1F\x8B\x08", 3));
    if (got && !std::memcmp(h, "PK\x03\x04", 4)) {
        std::string why;
        const uint64_t size = fileLength(f);
        yes = !openPackedImage(readerFor(f), size, &why) && why.empty();
    }
    std::fclose(f);
    return yes;
}

std::string unpackGame(const std::string& path, const std::string& folder,
                       const std::function<bool(uint64_t, uint64_t)>& progress, std::string* error) {
    std::string why, target;
    std::FILE* f = openRead(path);
    if (!f) { if (error) *error = "couldn't open the file"; return ""; }
    const uint64_t size = fileLength(f);
    const FileReader read = readerFor(f);
    std::FILE* out = nullptr;
    bool full = false;
    uint64_t done = 0, total = 0, reported = 0;
    auto start = [&](std::string name) {
        name = baseName(name);
        for (char& c : name) if (static_cast<unsigned char>(c) < 32 || std::strchr("<>:\"|?*", c)) c = '_';
        if (name.empty() || name == "." || name == "..") name = "game.iso";
        target = folder + "/" + name;
        // Never over another file: "Game.iso", "Game 2.iso"...
        const size_t dot = name.rfind('.');
        const std::string stem = dot == std::string::npos ? name : name.substr(0, dot), ext = dot == std::string::npos ? "" : name.substr(dot);
        for (int n = 2; n < 1000; ++n) {
            std::FILE* there = openRead(target);
            if (!there) break;
            std::fclose(there);
            target = folder + "/" + stem + " " + std::to_string(n) + ext;
        }
        out = openWrite(target);
        if (!out) { why = "couldn't write to the app's folder"; throw Stopped{}; }
    };
    auto write = [&](const uint8_t* d, size_t n) {
        if (!n) return;
        if (std::fwrite(d, 1, n, out) != n) { full = true; throw Stopped{}; }
        done += n;
        if (done - reported >= (4u << 20) || done == total) { reported = done; if (progress && !progress(done, total)) throw Stopped{}; }
    };
    auto fileBytes = [&](uint64_t at, uint64_t left) {
        return [&read, at, left](uint8_t* b, size_t n) mutable -> size_t {
            n = static_cast<size_t>(std::min<uint64_t>(n, left));
            if (n && !read(at, b, n)) throw Damaged{};
            at += n; left -= n;
            return n;
        };
    };
    try {
        uint8_t h[32] = {};
        read(0, h, sizeof h);
        if (!std::memcmp(h, "PK\x03\x04", 4)) {
            std::vector<Member> all;
            if (!readZip(read, size, all)) throw Damaged{};
            const Member* m = pick(all);
            if (!m) { why = "there's no game in this ZIP file"; throw Stopped{}; }
            if (m->encrypted) { why = "this ZIP file needs a password. Unpack it yourself first"; throw Stopped{}; }
            if (m->method != 8 && m->method != 0) { why = "this ZIP file is packed in a way the app can't read. Unpack it yourself first"; throw Stopped{}; }
            total = m->size;
            start(m->name);
            ByteIn in(fileBytes(m->at, m->packed));
            if (m->method == 0) { std::vector<uint8_t> b(256 << 10); for (size_t n; (n = in.more(b.data(), b.size())) != 0;) write(b.data(), n); }
            else { Window w(256 << 10, write); Inflate(in, w).run(); w.flush(); }
        } else if (!std::memcmp(h, "\x1F\x8B\x08", 3)) {
            uint8_t last[4] = {}; read(size - 4, last, 4);
            total = std::max<uint64_t>(le32(last), size);        // (only right below 4 GB)
            ByteIn in(fileBytes(10, size - 10));
            std::string name;
            if (h[3] & 4) { uint32_t n = in.next(); n |= static_cast<uint32_t>(in.next()) << 8; while (n--) in.next(); }
            if (h[3] & 8) while (const uint8_t c = in.next()) name += static_cast<char>(c);
            if (h[3] & 16) while (in.next()) {}
            if (h[3] & 2) { in.next(); in.next(); }
            if (name.empty()) { name = baseName(path); if (name.size() > 3 && name[name.size() - 3] == '.') name.resize(name.size() - 3); }
            start(name);
            total = 0;                                           // unknown until it's done
            Window w(256 << 10, write);
            Inflate(in, w).run(); w.flush();
        } else if (!std::memcmp(h, "7z\xBC\xAF\x27\x1C", 6)) {
            const uint64_t at = le64(h + 12) + 32, n = le64(h + 20);
            if (!n || n > (256u << 20) || at + n > size) throw Damaged{};
            std::vector<uint8_t> hd(static_cast<size_t>(n));
            if (!read(at, hd.data(), hd.size())) throw Damaged{};
            SevenZip z;
            for (int guard = 0; guard < 4; ++guard) {
                z.p = hd.data(); z.e = z.p + hd.size();
                const uint64_t id = z.number();
                if (id == 1) { z.header(); break; }
                if (id != 23) throw Damaged{};
                z.streams();                                     // the header itself is packed
                if (z.folders.empty() || z.folders[0].size > (256u << 20)) throw Damaged{};
                std::vector<uint8_t> next;
                unpackFolder(z.folders[0], read, [&](const uint8_t* d, size_t k) { next.insert(next.end(), d, d + k); });
                hd = std::move(next);
            }
            const Member* m = pick(z.files);
            if (!m) { why = "there's no game in this 7-Zip file"; throw Stopped{}; }
            const SevenZip::Folder& fo = z.folders[static_cast<size_t>(m->method)];
            const bool known = fo.coders == 1 && (fo.method == std::vector<uint8_t>{0x00} || fo.method == std::vector<uint8_t>{0x21} ||
                                                  fo.method == std::vector<uint8_t>{0x03, 0x01, 0x01} || fo.method == std::vector<uint8_t>{0x04, 0x01, 0x08});
            if (!known) { why = "this 7-Zip file is packed in a way the app can't read (or needs a password). Unpack it yourself first"; throw Stopped{}; }
            total = m->size;
            start(m->name);
            uint64_t skip = m->at, left = m->size;
            struct Enough {};
            try {
                unpackFolder(fo, read, [&](const uint8_t* d, size_t k) {
                    const size_t s = static_cast<size_t>(std::min<uint64_t>(skip, k));
                    skip -= s; d += s; k -= s;
                    k = static_cast<size_t>(std::min<uint64_t>(k, left));
                    write(d, k); left -= k;
                    if (!left) throw Enough{};
                });
            } catch (const Enough&) {}
        } else { why = "this isn't a ZIP, 7-Zip or GZIP file"; throw Stopped{}; }
        if (total && done != total) throw Damaged{};
        if (std::fclose(out) != 0) { out = nullptr; full = true; throw Stopped{}; }
        out = nullptr;
        std::fclose(f);
        return target;
    } catch (const Damaged&) { why = "the file is incomplete or damaged"; }
    catch (const Stopped&) { if (full) why = "there isn't enough free storage to unpack it"; else if (why.empty()) why = "stopped"; }
    catch (const std::bad_alloc&) { why = "there isn't enough memory to unpack it. Unpack it yourself first"; }
    if (out) std::fclose(out);
    if (!target.empty()) removeFile(target);
    std::fclose(f);
    if (error) *error = why;
    return "";
}

} // namespace ps2
