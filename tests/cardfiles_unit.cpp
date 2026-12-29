// What is on a memory card: names and icons, single saves (.psu) and whole cards from elsewhere, and that nothing
// a file says can reach outside the card. With an argument: also writes pictures of the icon there.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>
#define private public
#include "ps2core/rawcard.h"
#undef private
#include "ps2core/cardfiles.h"
using namespace ps2;
namespace fs = std::filesystem;

static int bad = 0;
#define CHECK(x) do { if (!(x)) { ++bad; std::printf("line %d: %s\n", __LINE__, #x); } } while (0)
static void p16(std::vector<uint8_t>& v, uint32_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); }
static void p32(std::vector<uint8_t>& v, uint32_t x) { p16(v, x); p16(v, x >> 16); }
static void pf(std::vector<uint8_t>& v, float f) { uint32_t x; std::memcpy(&x, &f, 4); p32(v, x); }

static std::vector<uint8_t> iconSys(const std::string& title, uint32_t line) {
    std::vector<uint8_t> v{'P', 'S', '2', 'D'};
    p16(v, 0); p16(v, line); p32(v, 0); p32(v, 0x60);
    for (int i = 0; i < 16; ++i) p32(v, 64);
    const float dir[12] = {0.5f, 0.5f, 0.5f, 0, 0, -0.4f, -0.1f, 0, -0.5f, -0.5f, 0.5f, 0}, col[12] = {0.6f, 0.6f, 0.5f, 0, 0.3f, 0.3f, 0.5f, 0, 0.2f, 0.2f, 0.2f, 0};
    for (float f : dir) pf(v, f);
    for (float f : col) pf(v, f);
    for (float f : {0.35f, 0.35f, 0.35f, 0.0f}) pf(v, f);
    std::string t = title; t.resize(68); v.insert(v.end(), t.begin(), t.end());
    for (int i = 0; i < 3; ++i) { std::string n = "icon.icn"; n.resize(64); v.insert(v.end(), n.begin(), n.end()); }
    v.resize(964);
    return v;
}
// A ball that is squeezed in its second shape, with a checked picture on it.
static std::vector<uint8_t> icon(bool packed) {
    std::vector<uint8_t> v;
    const int A = 24, B = 12;
    p32(v, 0x10000); p32(v, 2); p32(v, packed ? 15 : 7); pf(v, 1); p32(v, A * B * 6);
    auto corner = [&](int a, int b) {
        const float t = float(a) / A * 6.2831853f, s = float(b) / B * 3.1415927f, x = std::sin(s) * std::cos(t), y = -std::cos(s), z = std::sin(s) * std::sin(t);
        for (float squeeze : {1.0f, 0.5f}) for (float f : {x * 2 / squeeze * 0.7f, (y * squeeze - squeeze) * 2, z * 2 / squeeze * 0.7f, 0.0f}) p16(v, uint32_t(int(f * 4096)));
        for (float f : {x, y, z, 0.0f}) p16(v, uint32_t(int(f * 4095)));
        p16(v, uint32_t(int(float(a) / A * 4096))); p16(v, uint32_t(int(float(b) / B * 4096)));
        v.insert(v.end(), {128, 128, 128, 128});
    };
    for (int a = 0; a < A; ++a) for (int b = 0; b < B; ++b)
        for (auto [da, db] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}}) corner(a + da, b + db);
    p32(v, 1); p32(v, 60); pf(v, 1); p32(v, 0); p32(v, 2);
    for (uint32_t s = 0; s < 2; ++s) { p32(v, s); p32(v, 1); pf(v, float(s)); pf(v, 1); }
    std::vector<uint16_t> t;
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) t.push_back(((x / 16 + y / 16) & 1) ? uint16_t(31 | 12 << 5) : uint16_t(6 | 14 << 5 | 30 << 10));
    if (!packed) { for (uint16_t c : t) p16(v, c); return v; }
    std::vector<uint8_t> z;
    for (size_t i = 0; i < t.size();) {                        // runs of 16, and now and then some as they are
        if (i % 256 == 0) { p16(z, 0x10000 - 16); for (int k = 0; k < 16; ++k) p16(z, t[i++]); continue; }
        size_t n = 1; while (i + n < t.size() && n < 16 && t[i + n] == t[i]) ++n;
        p16(z, uint32_t(n)); p16(z, t[i]); i += n;
    }
    p32(v, uint32_t(z.size())); v.insert(v.end(), z.begin(), z.end());
    return v;
}

// Puts saves on an empty card image, as a console would (clusters one after the other, but in a mixed-up order).
static std::vector<uint8_t> cardWith(const std::vector<WholeSave>& saves) {
    std::vector<uint8_t> im;
    RawCard::format(im);
    auto page = [&](uint32_t cluster, uint32_t p) { return im.data() + size_t(cluster * 2 + p) * RawCard::kRaw; };
    auto put = [&](uint32_t cluster, uint32_t at, const void* d, size_t n) { for (size_t i = 0; i < n; ++i) page(cluster, uint32_t((at + i) / 512))[(at + i) % 512] = static_cast<const uint8_t*>(d)[i]; };
    auto fat = [&](uint32_t n, uint32_t v) { put(9 + n / 256, (n % 256) * 4, &v, 4); };
    uint32_t next = 1;
    auto take = [&] { const uint32_t n = next++; return (n % 2 ? n + 1 : n - 1); };       // 2, 1, 4, 3...
    auto store = [&](const std::vector<uint8_t>& d) -> uint32_t {
        uint32_t first = 0xFFFFFFFFu, before = 0;
        for (size_t at = 0; at < d.size(); at += 1024) {
            const uint32_t c = take();
            if (at) fat(before, c | 0x80000000u); else first = c;
            std::vector<uint8_t> part(1024); std::memcpy(part.data(), &d[at], std::min<size_t>(1024, d.size() - at));
            put(41 + c, 0, part.data(), 1024); fat(c, 0xFFFFFFFFu); before = c;
        }
        return first;
    };
    auto entry = [&](uint32_t mode, uint32_t length, uint32_t cluster, const std::string& name) {
        std::vector<uint8_t> e; p32(e, mode); p32(e, length); p32(e, 0); p32(e, 0); p32(e, cluster); p32(e, 0);
        const uint8_t when[8] = {0, 5, 4, 12, 24, 12, 2026 & 255, 2026 >> 8}; e.insert(e.end(), when, when + 8);
        e.resize(64); e.insert(e.end(), name.begin(), name.end()); e.resize(512); return e;
    };
    std::vector<uint8_t> root;
    auto add = [](std::vector<uint8_t>& to, const std::vector<uint8_t>& e) { to.insert(to.end(), e.begin(), e.end()); };
    add(root, entry(0x8427, uint32_t(saves.size() + 3), 0, ".")); add(root, entry(0xA426, 0, 0, ".."));
    add(root, entry(0x0427, 2, 0, "GONE"));                    // deleted: not there any more
    for (const WholeSave& s : saves) {
        std::vector<uint8_t> dir;
        add(dir, entry(0x8427, 0, 0, ".")); add(dir, entry(0x8427, 0, 0, ".."));
        for (const SaveFile& f : s.files) add(dir, entry(0x8497, uint32_t(f.data.size()), store(f.data), f.name));
        add(root, entry(0x8427, uint32_t(s.files.size() + 2), store(dir), s.folder));
    }
    put(41, 0, root.data(), std::min<size_t>(1024, root.size()));
    if (root.size() > 1024) fat(0, store({root.begin() + 1024, root.end()}) | 0x80000000u);
    return im;
}
static bool same(const WholeSave& a, const WholeSave& b) {
    if (a.folder != b.folder || a.files.size() != b.files.size()) return false;
    for (size_t i = 0; i < a.files.size(); ++i) if (a.files[i].name != b.files[i].name || a.files[i].data != b.files[i].data) return false;
    return true;
}

int main(int argc, char** argv) {
    const fs::path at = fs::temp_directory_path() / "cardfiles_unit";
    fs::remove_all(at);
    const std::string one = (at / "One").string(), two = (at / "Two").string();
    fs::create_directories(one); fs::create_directories(two);

    WholeSave s;
    s.folder = "BASLUS-21355GAME";
    s.files.push_back({"BASLUS-21355GAME", std::vector<uint8_t>(5000, 7), 1700000000});
    s.files.push_back({"empty", {}, 1700000100});
    s.files.push_back({"icon.icn", icon(false), 1700000200});
    s.files.push_back({"icon.sys", iconSys("Sunset RunnerProfile 1", 13), 1700000300});
    std::string why;
    CHECK(writeSave(one, s, &why));

    // Listing
    std::vector<CardSave> l = listSaves(one);
    CHECK(l.size() == 1);
    if (l.empty()) return 1;
    CHECK(l[0].title == "Sunset RunnerProfile 1" && l[0].line == 13); CHECK(l[0].serial() == "SLUS-21355");
    CHECK(l[0].icon == "icon.icn"); CHECK(l[0].files == 4); CHECK(l[0].modified == 1700000300);
    CHECK(CardSave{"BESLES_502.10X"}.serial() == "SLES-50210"); CHECK(CardSave{"MYSAVE"}.serial().empty()); CHECK(CardSave{"BADATA-SYSTEM"}.serial().empty());

    // To another card and back, in place of an older one; the times stay
    WholeSave r;
    CHECK(readSave(one, l[0], &r) && same(r, s));
    WholeSave older = r; older.files.pop_back();
    CHECK(writeSave(two, older, &why)); CHECK(writeSave(two, r, &why));
    CHECK(listSaves(two).size() == 1 && listSaves(two)[0].modified == 1700000300 && listSaves(two)[0].files == 4);
    CHECK(removeSave(two, s.folder) && listSaves(two).empty());

    // .psu
    const std::vector<uint8_t> psu = toPsu(r);
    size_t whole = 3 * 512;
    for (const SaveFile& f : r.files) whole += 512 + (f.data.size() + 1023) / 1024 * 1024;
    CHECK(psu.size() == whole);
    WholeSave p;
    CHECK(fromPsu(psu, &p) && same(p, s)); CHECK(p.files[0].modified == 1700000000);
    for (size_t cut = 0; cut < psu.size(); cut += 511) { WholeSave x; fromPsu({psu.begin(), psu.begin() + std::ptrdiff_t(cut)}, &x); }
    // Names that lead somewhere else
    for (const char* name : {"../../evil", "..", "a/b", ".card.ps2", "c:x"}) {
        WholeSave x = s; x.files[0].name = name;
        CHECK(!writeSave(two, x, &why));
        x = s; x.folder = name;
        CHECK(!writeSave(two, x, &why)); CHECK(!removeSave(two, name));
        WholeSave y; CHECK(!fromPsu(toPsu(x), &y));
    }
    CHECK(fs::is_empty(two));

    // A whole card, with the spare bytes and without
    WholeSave s2 = s; s2.folder = "BESLES-50210B"; s2.files[0].data.assign(200000, 3); s2.files[0].data[150000] = 9;
    const std::vector<uint8_t> im = cardWith({s, s2});
    std::vector<uint8_t> bare;
    for (size_t i = 0; i < im.size(); i += RawCard::kRaw) bare.insert(bare.end(), im.begin() + std::ptrdiff_t(i), im.begin() + std::ptrdiff_t(i + 512));
    for (const std::vector<uint8_t>* card : {&im, const_cast<const std::vector<uint8_t>*>(&bare)}) {
        std::vector<WholeSave> in;
        CHECK(fromCardImage(*card, &in)); CHECK(in.size() == 2);
        if (in.size() == 2) { CHECK(same(in[0], s)); CHECK(same(in[1], s2)); }
    }
    { std::ofstream o(at / "card.ps2", std::ios::binary); o.write(reinterpret_cast<const char*>(im.data()), std::streamsize(im.size())); }
    std::vector<WholeSave> in;
    CHECK(savesInFile((at / "card.ps2").string(), &in, &why) && in.size() == 2);
    { std::ofstream o(at / "junk", std::ios::binary); o << "hello"; }
    CHECK(!savesInFile((at / "junk").string(), &in, &why) && !why.empty());
    // The card file beside a card's folders
    fs::copy_file(at / "card.ps2", fs::path(one) / ".card.ps2");
    l = listSaves(one);
    CHECK(l.size() == 3); int raw = 0;
    for (const CardSave& c : l) if (c.raw) { ++raw; CHECK(readSave(one, c, &r)); CHECK(c.title == "Sunset RunnerProfile 1"); }
    CHECK(raw == 2);
    // Damaged ones must only fail
    std::vector<uint8_t> hurt = im;
    for (uint32_t k = 0, x = 1; k < 4000; ++k) { x = x * 1103515245 + 12345; hurt[0x30 + (x >> 8) % (k < 2000 ? 60000 : hurt.size() - 0x30)] ^= uint8_t(x >> 16); if (k % 40 == 0) fromCardImage(hurt, &in); }

    // Icons
    const std::vector<uint8_t> sys = iconSys("x", 0);
    SaveIcon a, b;
    CHECK(parseIcon(icon(false), sys, &a)); CHECK(parseIcon(icon(true), sys, &b));
    CHECK(a.shapes == 2 && a.corners.size() == 24 * 12 * 6 && std::fabs(a.seconds - 1) < 0.01f);
    CHECK(a.texture.size() == 128 * 128); CHECK(a.texture == b.texture);
    const std::vector<uint32_t> d = drawIcon(a, 160, 0.4f, 0);
    size_t covered = 0, edge = 0;
    for (size_t i = 0; i < d.size(); ++i) { covered += d[i] >> 24 == 255; if (i % 160 == 0 || i % 160 == 159 || i < 160 || i >= 159 * 160) edge += d[i] >> 24; }
    CHECK(covered > 4000 && covered < 160 * 160 * 9 / 10); CHECK(edge == 0);
    std::vector<uint8_t> ic = icon(true);
    for (uint32_t k = 0, x = 7; k < 300; ++k) { std::vector<uint8_t> h = ic; for (int j = 0; j < 6; ++j) { x = x * 1103515245 + 12345; h[(x >> 8) % (j < 3 ? 20 : h.size())] = uint8_t(x >> 20); } h.resize(h.size() - (x >> 9) % h.size() * (k & 1)); SaveIcon q; if (parseIcon(h, sys, &q)) drawIcon(q, 24, 1, 0.3f); }
    if (argc > 1) for (int i = 0; i < 6; ++i) {
        const auto px = drawIcon(a, 256, float(i) * 1.05f, float(i) / 6);
        std::ofstream o(std::string(argv[1]) + "/icon" + std::to_string(i) + ".pam", std::ios::binary);
        o << "P7\nWIDTH 256\nHEIGHT 256\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n"; o.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size() * 4));
    }
    fs::remove_all(at);
    std::printf(bad ? "card files: %d FAILED\n" : "card files passed\n", bad);
    return bad ? 1 : 0;
}
