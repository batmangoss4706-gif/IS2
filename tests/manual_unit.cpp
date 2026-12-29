// A game's manual has to be found on a page that lists many, and not another game's; and scans have to become booklets.
#include "../ios/PS2Mobile/ManualIndex.h"
#include <cstdio>

static int bad = 0;
static void is(bool ok, const char* what) { if (!ok) { ++bad; std::printf("wrong: %s\n", what); } }

int main() {
    const std::string page = R"(<html><!-- <a href="old.pdf">old</a> --><body><a href="https://example.com"><img src=logo.gif></a>
        <a href="1.htm">#</a> <A HREF='A.htm'>A</A> <a class=x href=C.htm >C</a><a href="G.htm"><b>G</b></a><a href="T.htm">T</a> <a href="index.html">[all]</a><a name="top">
        <a href="Star%20Kitchen%20%28USA%29.pdf"><img src="thumb/Star Kitchen (USA)_01.png"><br>Star Kitchen (USA)</a>
        <a href="Star Kitchen 2 (USA).pdf">two</a><a href="Star Kitchen II- Night Shift (USA).pdf">x</a>
        <a href="Tom &amp; Jo's Race- Nitro Cup %5Bre-issue%5D %28USA%29.pdf">Tom</a> <a href="Tom & Jo's Race- Nitro Cup (USA).pdf">Tom</a>
        <a href="Tom & Jo's Race- Nitro Cup [mini strategy guide] (USA).pdf">Tom</a><a href="Quiet Road, The (USA).pdf">q</a><a href="Quiet Road, The (USA).pdf">again</a>
        <a href="NightFire Squad (USA).PDF">n</a><a href="mailto:a@example.com">C</a></body>)";
    const auto all = manual::manuals(page);
    is(all.size() == 8, "how many manuals");
    for (const auto& m : all) is(m.href.find(' ') == std::string::npos && m.href.find('[') == std::string::npos && m.href.find('\'') == std::string::npos && m.href.find("%25") == std::string::npos, m.href.c_str());
    auto best = [&](const char* game, const char* serial = "SLUS-20000") {
        int most = 0; std::string name;
        for (const auto& m : all) { const int k = manual::likeness(m.text, game, serial); if (k > most) { most = k; name = m.text; } }
        return most >= 88 ? name : "(" + std::to_string(most) + ")";
    };
    is(best("Star Kitchen") == "Star Kitchen (USA)", "the first one");
    is(best("Star Kitchen II") == "Star Kitchen 2 (USA)", "II is 2");
    is(best("Star Kitchen 2 - Night Shift") == "Star Kitchen II- Night Shift (USA)", "with its second name");
    is(best("Star Kitchen 3")[0] == '(', "3 isn't there");
    is(best("Tom and Jo's Race: Nitro Cup") == "Tom & Jo's Race- Nitro Cup (USA)", "the manual itself, not a guide or a later edition");
    is(best("The Quiet Road") == "Quiet Road, The (USA)", "The at the end");
    is(best("Night Fire Squad") == "NightFire Squad (USA)", "written together");
    is(best("Kitchen")[0] == '(', "one word of a name");
    is(best("Star Kitchen", "SLES-50000") == "Star Kitchen (USA)", "another country's is better than none");
    is(manual::likeness("Pok\xC3\xA9 Caf\xC3\xA9 (Europe)", "Poke Cafe", "SLES-1") == 100, "accents");
    is(manual::words("\xE2\x80\x99")  .empty(), "only a sign");
    auto pages = [&](const char* game) { std::string s; for (const auto& p : manual::pages(page, game)) s += p + " "; return s; };
    is(pages("Cold River") == "C.htm ", "the letter's page");
    is(pages("The Getaway Car") == "G.htm T.htm ", "The: two pages");
    is(pages("24 Hours") == "1.htm ", "numbers");
    is(pages("Zebra").empty(), "no such page");
    // Booklets: R1 = page 1's right half.
    auto plan = [](std::vector<float> s) { std::string o; for (const auto& l : manual::leaves(s)) { o += l.half == manual::Leaf::Whole ? 'W' : l.half == manual::Leaf::Left ? 'L' : 'R'; o += std::to_string(l.page); } return o; };
    is(plan({.7f, .7f, .71f, .7f}) == "W0W1W2W3", "single pages");
    is(plan({.7f, 1.41f, 1.4f, .7f}) == "W0L1R1L2R2W3", "spreads between covers");
    is(plan({1.41f, 1.41f, 1.42f}) == "R0L1R1L2R2L0", "cover opened out");
    is(plan({1.41f, .7f, .7f}) == "R0W1W2L0", "cover opened out, single pages");
    is(plan({.7f, 2.9f, .7f}) == "W0W1W2", "a fold-out map stays whole");
    is(plan({}).empty() && plan({.7f}) == "W0", "next to nothing");
    // Broken pages must not break it.
    for (size_t cut = 0; cut < page.size(); ++cut) { const std::string part = page.substr(0, cut); manual::manuals(part); manual::pages(part, "Cold River"); }
    for (const char* s : {"<a", "<a ", "<a href", "<a href=", "<a href=\"", "<a href=x", "&#99999999999;", "<!--", "<a href=%>%</a>", "<a href=a%2.pdf>"}) { manual::manuals(s); manual::plain(s); manual::pages(s, ""); manual::likeness(s, s, s); }
    std::printf(bad ? "manual_unit: %d wrong\n" : "manual_unit: ok\n", bad);
    return bad != 0;
}
