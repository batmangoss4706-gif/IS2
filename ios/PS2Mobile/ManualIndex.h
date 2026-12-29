// Finds a game's manual on a web page that lists some, and works out how a scan's pages make a booklet.
// Plain C++, so that it can be tested away from the phone (tests/manual_unit.cpp).
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

namespace manual {

struct Link { std::string href, text; };

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
inline std::string lower(std::string s) { for (char& c : s) c = lower(c); return s; }
inline bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
inline int hexOf(char c) { return c >= '0' && c <= '9' ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ? lower(c) - 'a' + 10 : -1; }
inline bool endsWith(const std::string& s, const char* end) { const std::string e = end; return s.size() >= e.size() && s.compare(s.size() - e.size(), e.size(), e) == 0; }
inline std::string trimmed(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isSpace(s[a])) ++a;
    while (b > a && isSpace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

inline void addUtf8(std::string& to, uint32_t c) {
    if (c == 0 || c > 0x10FFFF) return;
    if (c < 0x80) to += static_cast<char>(c);
    else if (c < 0x800) { to += static_cast<char>(0xC0 | c >> 6); to += static_cast<char>(0x80 | (c & 63)); }
    else if (c < 0x10000) { to += static_cast<char>(0xE0 | c >> 12); to += static_cast<char>(0x80 | (c >> 6 & 63)); to += static_cast<char>(0x80 | (c & 63)); }
    else { to += static_cast<char>(0xF0 | c >> 18); to += static_cast<char>(0x80 | (c >> 12 & 63)); to += static_cast<char>(0x80 | (c >> 6 & 63)); to += static_cast<char>(0x80 | (c & 63)); }
}

/// "&amp;" -> "&" and the like.
inline std::string plain(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const size_t end = s[i] == '&' ? s.find(';', i) : std::string::npos;
        if (end == std::string::npos || end - i > 9 || end - i < 2) { out += s[i]; continue; }
        const std::string name = lower(s.substr(i + 1, end - i - 1));
        if (name[0] == '#') addUtf8(out, static_cast<uint32_t>(name.size() > 2 && name[1] == 'x' ? std::strtoul(name.c_str() + 2, nullptr, 16) : std::strtoul(name.c_str() + 1, nullptr, 10)));
        else if (name == "amp") out += '&';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "nbsp") out += ' ';
        else { out += s[i]; continue; }
        i = end;
    }
    return out;
}

/// Every link of a page, in order.
inline std::vector<Link> links(const std::string& html) {
    std::vector<Link> out;
    size_t at = 0;
    while ((at = html.find('<', at)) != std::string::npos) {
        if (html.compare(at, 4, "<!--") == 0) { at = html.find("-->", at); if (at == std::string::npos) break; continue; }
        if (at + 2 >= html.size() || lower(html[at + 1]) != 'a' || !isSpace(html[at + 2])) { ++at; continue; }
        // The tag's names and values.
        size_t i = at + 2; std::string href; bool has = false;
        while (i < html.size() && html[i] != '>') {
            while (i < html.size() && (isSpace(html[i]) || html[i] == '/')) ++i;
            const size_t name = i;
            while (i < html.size() && html[i] != '=' && html[i] != '>' && !isSpace(html[i])) ++i;
            const std::string key = lower(html.substr(name, i - name));
            while (i < html.size() && isSpace(html[i])) ++i;
            if (i >= html.size() || html[i] != '=') continue;
            ++i;
            while (i < html.size() && isSpace(html[i])) ++i;
            if (i >= html.size()) break;
            std::string value;
            if (html[i] == '"' || html[i] == '\'') {
                const size_t end = html.find(html[i], i + 1);
                if (end == std::string::npos) return out;
                value = html.substr(i + 1, end - i - 1); i = end + 1;
            } else { const size_t from = i; while (i < html.size() && html[i] != '>' && !isSpace(html[i])) ++i; value = html.substr(from, i - from); }
            if (key == "href" && !has) { href = trimmed(plain(value)); has = true; }
        }
        // What stands between it and its end, without other tags.
        std::string text;
        while (i < html.size()) {
            if (html[i] == '<') {
                if (i + 2 < html.size() && html[i + 1] == '/' && lower(html[i + 2]) == 'a') break;
                if (i + 2 < html.size() && lower(html[i + 1]) == 'a' && isSpace(html[i + 2])) break;       // (never closed)
                const size_t end = html.find('>', i); if (end == std::string::npos) break; i = end + 1; continue;
            }
            if (html[i] != '>') text += html[i];
            ++i;
        }
        if (has && !href.empty()) out.push_back({href, trimmed(plain(text))});
        at = std::max(i, at + 1);
    }
    return out;
}

/// An address as it is written in pages (spaces, brackets...) -> one that can be asked for. What is encoded already stays.
inline std::string encoded(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    const std::string fine = "-_.~/:?#@!$&*+,;=";
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const bool kept = c == '%' && i + 2 < s.size() && hexOf(s[i + 1]) >= 0 && hexOf(s[i + 2]) >= 0;
        if (kept || (static_cast<unsigned char>(c) < 128 && std::isalnum(static_cast<unsigned char>(c))) || fine.find(c) != std::string::npos) { out += c; continue; }
        out += '%'; out += hex[static_cast<unsigned char>(c) >> 4]; out += hex[static_cast<unsigned char>(c) & 15];
    }
    return out;
}
inline std::string decoded(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hexOf(s[i + 1]) >= 0 && hexOf(s[i + 2]) >= 0) { out += static_cast<char>(hexOf(s[i + 1]) * 16 + hexOf(s[i + 2])); i += 2; }
        else out += s[i];
    }
    return out;
}
/// "PS2/Some%20Game%20(USA).pdf?x" -> "Some Game (USA).pdf"
inline std::string fileOf(const std::string& href) {
    std::string s = href.substr(0, href.find_first_of("?#"));
    const size_t cut = s.rfind('/');
    return decoded(cut == std::string::npos ? s : s.substr(cut + 1));
}

/// The PDFs a page links to: address (as in the page, encoded) and the file's name without its ending. Each once.
inline std::vector<Link> manuals(const std::string& html) {
    std::vector<Link> out;
    for (const Link& l : links(html)) {
        const std::string file = fileOf(l.href);
        if (file.size() < 5 || !endsWith(lower(file), ".pdf")) continue;
        const std::string href = encoded(l.href);
        if (std::none_of(out.begin(), out.end(), [&](const Link& o) { return o.href == href; })) out.push_back({href, file.substr(0, file.size() - 4)});
    }
    return out;
}

/// A title's words: small, without "the", tags in brackets and signs; II -> 2.
inline std::vector<std::string> words(const std::string& title) {
    std::string s; int deep = 0;
    for (size_t i = 0; i < title.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(title[i]);
        if (c == '(' || c == '[') { ++deep; s += ' '; continue; }
        if (c == ')' || c == ']') { deep = std::max(0, deep - 1); s += ' '; continue; }
        if (deep) continue;
        if (c == '\'' || c == '`' || c == '.') continue;                    // Tony Hawk's, Dr. -> tony hawks, dr
        if (c == '&') { s += " and "; continue; }
        if (c == 0xE2 && i + 2 < title.size()) { const unsigned char d = static_cast<unsigned char>(title[i + 2]); if (!(static_cast<unsigned char>(title[i + 1]) == 0x80 && (d == 0x98 || d == 0x99))) s += ' '; i += 2; continue; }
        if (c == 0xC3 && i + 1 < title.size()) {                            // letters with accents
            static const char* plainOnes = "aaaaaaaceeeeiiiidnooooo ouuuuypsaaaaaaaceeeeiiiidnooooo ouuuuypy";
            s += plainOnes[static_cast<unsigned char>(title[++i]) & 63]; continue;
        }
        if (c == 0xC5 && i + 1 < title.size() && (static_cast<unsigned char>(title[i + 1]) | 1) == 0x8D) { s += 'o'; ++i; continue; }
        s += c < 128 && std::isalnum(c) ? lower(static_cast<char>(c)) : ' ';
    }
    static const char* roman[] = {"ii", "iii", "iv", "vi", "vii", "viii", "ix", "xi", "xii", "xiii"};
    static const char* number[] = {"2", "3", "4", "6", "7", "8", "9", "11", "12", "13"};
    std::vector<std::string> out; std::string w;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i < s.size() && s[i] != ' ') { w += s[i]; continue; }
        for (int k = 0; k < 10; ++k) if (w == roman[k]) w = number[k];
        if (!w.empty() && w != "the" && w != "a" && w != "an") out.push_back(w);
        w.clear();
    }
    return out;
}

/// "U", "E", "J" or 0: where a game was sold, from its ID or from the tag in a title.
inline char region(const std::string& text) {
    const std::string s = lower(text);
    if (s.compare(0, 4, "slus") == 0 || s.compare(0, 4, "scus") == 0 || s.find("(us") != std::string::npos || s.find("(north am") != std::string::npos) return 'U';
    if (s.compare(0, 4, "sles") == 0 || s.compare(0, 4, "sces") == 0 || s.find("(eu") != std::string::npos || s.find("(uk") != std::string::npos || s.find("(pal") != std::string::npos) return 'E';
    if (s.compare(0, 4, "slps") == 0 || s.compare(0, 4, "slpm") == 0 || s.compare(0, 4, "scps") == 0 || s.find("(jap") != std::string::npos || s.find("(jp") != std::string::npos) return 'J';
    return 0;
}

/// How well a manual's title fits a game's: 0...100. From 88 on it is that game's.
inline int likeness(const std::string& title, const std::string& game, const std::string& serial) {
    const std::vector<std::string> a = words(game), b = words(title);
    if (a.empty() || b.empty()) return 0;
    std::string ja, jb; for (const auto& w : a) ja += w; for (const auto& w : b) jb += w;
    int points;
    if (a == b) points = 100;
    else if (ja == jb) points = 98;
    else {
        std::vector<std::string> sa = a, sb = b, both;
        std::sort(sa.begin(), sa.end()); std::sort(sb.begin(), sb.end());
        std::set_intersection(sa.begin(), sa.end(), sb.begin(), sb.end(), std::back_inserter(both));
        // "Warriors, The" and other orders are the same words.
        if (both.size() == sa.size() && sa.size() == sb.size()) points = 96;
        else {
            points = static_cast<int>(82 * both.size() / (sa.size() + sb.size() - both.size()));
            // Another number is another game.
            auto digits = [](const std::vector<std::string>& v) { std::vector<std::string> d; for (const auto& w : v) if (std::isdigit(static_cast<unsigned char>(w[0]))) d.push_back(w); return d; };
            if (digits(sa) != digits(sb)) points = points * 6 / 10;
        }
    }
    const std::string t = lower(title);
    if (t.find("guide") != std::string::npos && lower(game).find("guide") == std::string::npos) points -= 25;       // a booklet of hints
    else if (t.find('[') != std::string::npos) points -= 3;                                                         // a later edition
    const char where = region(serial), sold = region(title);
    if (where && sold && where != sold) points -= 6;
    return std::clamp(points, 0, 100);
}

/// Lists are often split up by letters. The pages (as linked in this one, encoded) where a game would be.
inline std::vector<std::string> pages(const std::string& html, const std::string& game) {
    // "The Getaway" can be under G or T.
    std::string first;
    const std::vector<std::string> w = words(game);
    auto add = [&](char c) { c = lower(c); if (std::isdigit(static_cast<unsigned char>(c))) c = '#'; if (first.find(c) == std::string::npos) first += c; };
    if (!w.empty()) add(w[0][0]);
    for (char c : game) if (std::isalnum(static_cast<unsigned char>(c))) { add(c); break; }
    std::vector<std::string> out;
    const std::vector<Link> all = links(html);
    for (char c : first)
        for (const Link& l : all) {
            std::string stem = lower(fileOf(l.href)); const size_t dot = stem.rfind('.');
            if (l.href[0] == '#' || endsWith(stem, ".pdf") || lower(l.href).compare(0, 7, "mailto:") == 0) continue;
            if (dot != std::string::npos) stem.resize(dot);
            const std::string text = lower(l.text);
            auto is = [&](const std::string& s) { return c == '#' ? s == "#" || s == "0-9" || s == "123" || s == "num" : s.size() == 1 && s[0] == c; };
            if (!is(text) && !is(stem) && !(c == '#' && (stem == "1" || stem == "0"))) continue;
            const std::string href = encoded(l.href);
            if (std::find(out.begin(), out.end(), href) == out.end()) out.push_back(href);
            break;
        }
    return out;
}

/// One page of the booklet: a page of the file, or half of one that shows two side by side.
struct Leaf { int page; enum Half { Whole, Left, Right } half; };

/// `shapes`: width / height of the file's pages.
inline std::vector<Leaf> leaves(const std::vector<float>& shapes) {
    std::vector<float> tall;
    for (float s : shapes) if (s > 0.4f && s < 1.0f) tall.push_back(s);
    std::sort(tall.begin(), tall.end());
    const float one = tall.empty() ? 0 : tall[tall.size() / 2];
    // Two side by side: twice as wide as the single ones; without any of those, the shape two upright pages have.
    auto two = [&](float s) { return one > 0 ? s > one * 1.6f && s < one * 2.5f && s > 1.0f : s > 1.18f && s < 1.8f; };
    std::vector<Leaf> out;
    bool wrapped = false;
    for (size_t i = 0; i < shapes.size(); ++i) {
        const int p = static_cast<int>(i);
        if (!two(shapes[i])) { out.push_back({p, Leaf::Whole}); continue; }
        // A booklet begins with one page alone: two on the first one are its cover opened out, the front on the right.
        if (i == 0) { out.push_back({p, Leaf::Right}); wrapped = true; continue; }
        out.push_back({p, Leaf::Left}); out.push_back({p, Leaf::Right});
    }
    if (wrapped) out.push_back({0, Leaf::Left});
    return out;
}

} // namespace manual
