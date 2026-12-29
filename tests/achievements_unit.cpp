// Achievements with a stand-in for the site: signing in, a set that is followed in the console's memory, unlocks
// with and without a connection, progress in save states, lists. Usage: achievements_unit DISC.iso HASH
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <thread>
#include "ps2core/achievements.h"
#include "ps2core/system.h"

using namespace ps2;

static int fails = 0;
static void check(bool ok, const char* what) { if (!ok) { ++fails; std::printf("FAILED: %s\n", what); } }

static const char* kNumber = "0123456789abcdef0123456789abcdef";
static const char* kFile = "achievements_unit.tmp";

static std::string ach(int id, const char* mem, const char* more = "") {
    char b[600];
    std::snprintf(b, sizeof b, "{\"ID\":%d,\"Title\":\"Title %d\",\"Description\":\"Do %d\",\"Flags\":3,\"Points\":5,\"MemAddr\":\"%s\",\"Author\":\"A\",\"BadgeName\":\"00%d\",\"Rarity\":12.5%s,\"Created\":1367266583,\"Modified\":1376929305}", id, id, id, mem, id, more);
    return b;
}

// The site: answers what it is asked, or not at all.
struct Site {
    bool up = true, later = false;
    std::map<std::string, int> asked;                            // how often, by the kind of question
    std::string lastUnlock;
    std::string unlocks = "[]", unlockIds = "[]";
    std::deque<std::function<void()>> waiting;                   // answers on their way (`later`)

    std::string answer(const std::string& post, int* status) {
        auto has = [&](const char* s) { return post.find(s) != std::string::npos; };
        const std::string kind = post.substr(2, post.find('&') - 2);
        ++asked[kind];
        *status = 200;
        if (kind == "login2") {
            if (has("p=right") || has("t=ApiToken")) return "{\"Success\":true,\"User\":\"Player\",\"AvatarUrl\":\"http://server/UserPic/Player.png\",\"Token\":\"ApiToken\",\"Score\":100,\"SoftcoreScore\":20,\"Messages\":0}";
            *status = 401;
            return "{\"Success\":false,\"Error\":\"Invalid user/password combination\",\"Code\":\"invalid_credentials\"}";
        }
        if (kind == "achievementsets") {
            if (!has(kNumber) && !has("g=77")) { *status = 404; return "{\"Success\":false,\"Error\":\"Unknown game\",\"Code\":\"not_found\",\"Status\":404}"; }
            return "{\"Success\":true,\"GameId\":77,\"Title\":\"A Game\",\"ConsoleId\":21,\"ImageIconUrl\":\"http://server/Images/77.png\",\"RichPresenceGameId\":77,\"RichPresencePatch\":\"Format:Number\\r\\nFormatType=VALUE\\r\\n\\r\\nDisplay:\\r\\nIn town @Number(0xH00100000)\",\"Sets\":["
                   "{\"AchievementSetId\":1,\"GameId\":77,\"Title\":null,\"Type\":\"core\",\"ImageIconUrl\":\"http://server/Images/77.png\",\"Achievements\":["
                   + ach(1, "0xH00100000=7") + ","                          // a byte in memory
                   + ach(2, "0xH02000010=9", ",\"Type\":\"win_condition\"") + ","      // in the scratchpad
                   + ach(3, "M:0xH00100004=1.10.") + ","                    // ten frames, counted
                   + ach(4, "0xX00100008=305419896", ",\"Type\":\"missable\"") + ","  // a word
                   + ach(101000001, "1=1.300.") + "],\"Leaderboards\":[]}]}";
        }
        if (kind == "startsession") return "{\"Success\":true,\"Unlocks\":" + unlocks + ",\"HardcoreUnlocks\":[],\"ServerNow\":1700000000}";
        if (kind == "awardachievement") { lastUnlock = post; return "{\"Success\":true,\"Score\":100,\"SoftcoreScore\":25,\"AchievementID\":" + post.substr(post.find("&a=") + 3, post.find('&', post.find("&a=") + 3) - post.find("&a=") - 3) + ",\"AchievementsRemaining\":2}"; }
        if (kind == "unlocks") return "{\"Success\":true,\"UserUnlocks\":" + unlockIds + ",\"GameID\":77,\"HardcoreMode\":false}";
        if (kind == "allprogress") return "{\"Success\":true,\"Response\":{\"77\":{\"Achievements\":4,\"Unlocked\":2},\"78\":{\"Achievements\":10},\"79\":{\"Achievements\":3,\"Unlocked\":3,\"UnlockedHardcore\":1}}}";
        if (kind == "gameinfolist") return "{\"Success\":true,\"Response\":[{\"ID\":77,\"Title\":\"A Game\",\"ImageIcon\":\"/Images/77.png\",\"ImageUrl\":\"http://server/Images/77.png\"},{\"ID\":79,\"Title\":\"Another\",\"ImageIcon\":\"/Images/79.png\"}]}";
        return "{\"Success\":true}";
    }

    Achievements::Http http() {
        return [this](const std::string& url, const std::string& post, const std::string&, Achievements::Answer done) {
            check(url.rfind("https://", 0) == 0, "only over a secure connection");
            check(url.find("ApiToken") == std::string::npos && url.find("right") == std::string::npos, "nothing secret in an address");
            auto send = [this, post, done] {
                if (!up) { done(Achievements::kNoConnection, "offline"); return; }
                int status = 0;
                const std::string body = answer(post, &status);
                done(status, body);
            };
            if (later) waiting.push_back(send); else send();
        };
    }
    void deliver() { while (!waiting.empty()) { auto f = waiting.front(); waiting.pop_front(); f(); } }
};

struct Player {
    Site& site;
    Achievements a;
    std::vector<TrophyEvent> events;
    explicit Player(Site& s) : site(s), a(s.http(), kFile) { a.onEvent = [this](const TrophyEvent& e) { events.push_back(e); }; }
    int count(TrophyEvent::Kind k) const { int n = 0; for (const auto& e : events) n += e.kind == k; return n; }
    void frames(const System& sys, int n) { for (int i = 0; i < n; ++i) a.frame(sys); }
};

static bool written() { return static_cast<bool>(std::ifstream(kFile)); }

int main(int argc, char** argv) {
    std::remove(kFile);
    auto sys = std::make_unique<System>();
    uint8_t* ram = sys->bus().ram.data();
    auto clear = [&] { std::memset(ram + 0x100000, 0, 16); sys->bus().scratch[0x10] = 0; };

    {   // signing in, and a wrong password
        Site site; Player p(site);
        std::string why; TrophyUser who;
        p.a.signIn("Player", "wrong", [&](const TrophyUser* u, const std::string& w) { check(!u, "a wrong password doesn't sign in"); why = w; });
        check(why.find("Invalid") != std::string::npos && !p.a.signedIn(), "and says so");
        p.a.signIn("Player", "right", [&](const TrophyUser* u, const std::string&) { if (u) who = *u; });
        check(who.token == "ApiToken" && who.casualPoints == 20 && who.points == 100 && p.a.signedIn(), "the right one does");
        p.a.signOut();
        check(!p.a.signedIn(), "signed out");
        site.up = false;
        p.a.signIn("Player", "right", [&](const TrophyUser* u, const std::string& w) { check(!u && w == "no connection", "no connection is told apart"); });
        p.a.start(kNumber); p.frames(*sys, 5);
        check(p.events.empty(), "nobody signed in: nothing happens");
    }
    {   // a game followed in memory
        Site site; Player p(site);
        site.unlocks = "[{\"ID\":4,\"When\":1600000000}]";
        p.a.resume("Player", "ApiToken", nullptr);
        p.a.start(kNumber);
        p.frames(*sys, 2);
        check(p.count(TrophyEvent::Ready) == 1, "the set is loaded");
        TrophyGame g;
        check(p.a.running(&g) && g.id == 77 && g.title == "A Game" && g.trophies.size() == 4 && g.unlocked() == 1, "its list, without the site's own entry");
        for (const Trophy& t : g.trophies) if (t.id == 4) check(t.unlocked && t.when == 1600000000 && t.kind == 1 && !t.picture.empty() && t.picture != t.lockedPicture, "one the player had");
        p.frames(*sys, 400);
        check(p.count(TrophyEvent::Unlocked) == 0, "nothing by itself, and the site's own entry isn't a trophy");
        ram[0x100000] = 7; p.frames(*sys, 3);
        check(p.count(TrophyEvent::Unlocked) == 1 && p.events.back().trophy.id == 1, "a byte in memory");
        check(site.lastUnlock.find("&a=1&h=0&m=" + std::string(kNumber)) != std::string::npos, "sent as casual");
        p.frames(*sys, 125);
        check(p.a.where() == "In town 7", "where the player is");
        sys->bus().scratch[0x10] = 9; p.frames(*sys, 3);
        check(p.count(TrophyEvent::Unlocked) == 2 && p.events.back().trophy.id == 2, "a byte in the scratchpad");
        check(!written(), "nothing is waiting");
        // Six of ten, saved; go on to nine, back to six: four more are needed.
        ram[0x100004] = 1; p.frames(*sys, 6);
        const std::string six = p.a.progress();
        check(!six.empty(), "progress can be saved");
        check(p.count(TrophyEvent::Progress) > 0, "progress is shown");
        p.frames(*sys, 3);
        p.a.setProgress(six);
        p.frames(*sys, 3);
        check(p.count(TrophyEvent::Unlocked) == 2, "a loaded state takes the count back");
        p.frames(*sys, 1);
        check(p.count(TrophyEvent::Unlocked) == 3, "and it goes on from there");
        p.a.setProgress(""); p.a.setProgress("rubbish");
        Player q(site);                                          // a state loaded into a game that is only starting
        q.a.resume("Player", "ApiToken", nullptr); q.a.setProgress(six); q.a.start(kNumber);
        q.frames(*sys, 4); check(q.count(TrophyEvent::Ready) == 1 && q.count(TrophyEvent::Unlocked) == 0, "its set is there");
        q.frames(*sys, 2); check(q.count(TrophyEvent::Unlocked) == 1, "its count goes on");       // (ten from the start otherwise)
        p.frames(*sys, 3);
        p.a.running(&g); check(g.unlocked() == 4, "all of them");
        p.a.stop();
        check(!p.a.running(&g), "the game is out");
        check(p.a.where().empty(), "and nobody is anywhere");
        clear();
    }
    {   // no connection when it happens; the app is closed; the next time it is sent
        Site site;
        {
            Player p(site);
            p.a.resume("Player", "ApiToken", nullptr); p.a.start(kNumber); p.frames(*sys, 2);
            site.up = false;
            ram[0x100000] = 7; p.frames(*sys, 3);
            check(p.count(TrophyEvent::Unlocked) == 1 && p.count(TrophyEvent::Offline) == 1 && written(), "unlocked without a connection: kept");
            site.up = true;
            p.a.fetchGame(kNumber, [&](const TrophyGame* g, const std::string&) { check(g && g->unlocked() == 1, "a list knows of it already"); });
        }
        clear();
        site.asked.clear();
        Player q(site);
        check(written(), "still there after the app was closed");
        q.a.resume("Player", "ApiToken", nullptr);
        check(site.asked["awardachievement"] == 1 && site.lastUnlock.find("&a=1&") != std::string::npos && !written(), "sent at the next start, once");
        Player r(site);
        r.a.resume("Player", "ApiToken", nullptr);
        check(site.asked["awardachievement"] == 1, "and not again");
    }
    {   // the connection comes back after the game was closed
        Site site; Player p(site);
        p.a.resume("Player", "ApiToken", nullptr); p.a.start(kNumber); p.frames(*sys, 2);
        site.up = false;
        ram[0x100000] = 7; p.frames(*sys, 3);
        p.a.stop();
        site.up = true;
        for (int i = 0; i < 40 && written(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); p.a.idle(); }
        check(!written() && site.lastUnlock.find("&a=1&h=0&m=" + std::string(kNumber)) != std::string::npos, "sent when there is one, though the game is out");
        clear();
    }
    {   // the connection comes only after the game has started
        Site site; site.up = false; Player p(site);
        p.a.resume("Player", "ApiToken", nullptr);
        p.a.start(kNumber); p.frames(*sys, 10);
        check(p.count(TrophyEvent::Trouble) >= 1 && p.count(TrophyEvent::Ready) == 0 && p.count(TrophyEvent::SignedOut) == 0, "no connection at the start");
        site.up = true;
        p.frames(*sys, 60 * 60 + 5);
        check(p.count(TrophyEvent::Ready) == 1, "a minute later it is tried again");
    }
    {   // answers that take their time, and a game that is gone by then
        Site site; site.later = true; Player p(site);
        p.a.resume("Player", "ApiToken", nullptr);
        p.a.start(kNumber); p.frames(*sys, 5);
        check(p.events.empty(), "waiting");
        p.a.stop(); site.deliver(); p.frames(*sys, 5);
        check(p.count(TrophyEvent::Ready) == 0, "too late");
        p.a.start(kNumber); site.deliver(); p.frames(*sys, 5);
        check(p.count(TrophyEvent::Ready) == 1, "the next one is there");
        p.a.start("ffffffffffffffffffffffffffffffff"); site.deliver(); p.frames(*sys, 2);
        check(p.count(TrophyEvent::NoSet) == 1, "a disc nobody made a set for");
    }
    {   // a sign-in that isn't valid any more
        Site site; Player p(site);
        p.a.resume("Player", "OldToken", nullptr);
        check(p.count(TrophyEvent::SignedOut) == 1 && !p.a.signedIn(), "an old token");
    }
    {   // lists
        Site site; Player p(site);
        p.a.fetchGame(kNumber, [&](const TrophyGame* g, const std::string& w) { check(!g && w == "not signed in", "lists are for players"); });
        p.a.resume("Player", "ApiToken", nullptr);
        site.unlockIds = "[2,4]";
        int answers = 0;
        p.a.fetchGame(kNumber, [&](const TrophyGame* g, const std::string&) { ++answers; check(g && g->trophies.size() == 4 && g->unlocked() == 2 && g->trophies[1].unlocked && g->trophies[1].kind == 3 && g->trophies[0].rarity == 12.5f, "a game's list"); });
        p.a.fetchGame(77, [&](const TrophyGame* g, const std::string&) { ++answers; check(g && g->title == "A Game", "by its number at the site"); });
        p.a.fetchGame("ffffffffffffffffffffffffffffffff", [&](const TrophyGame* g, const std::string& w) { ++answers; check(!g && w.empty(), "no set isn't an error"); });
        p.a.fetchAll([&](const std::vector<TrophyCount>* all, const std::string&) { ++answers; check(all && all->size() == 2 && (*all)[0].title == "A Game" && (*all)[1].unlocked == 3 && !(*all)[1].picture.empty(), "all the player's games"); });
        site.up = false;
        p.a.fetchAll([&](const std::vector<TrophyCount>* all, const std::string& w) { ++answers; check(!all && w == "no connection", "no connection"); });
        check(answers == 5, "everybody gets an answer");
        check(site.asked["startsession"] == 0, "looking isn't playing");
    }
    if (argc > 2) {
        Disc disc; std::string why;
        check(disc.open(argv[1], &why), "the disc opens");
        const std::string number = Achievements::discNumber(disc);
        check(number == argv[2], ("the disc's number: " + number).c_str());
    }
    check(Achievements::libraryName().rfind("rcheevos/", 0) == 0, "the library's name");
    std::remove(kFile);
    std::printf(fails ? "%d checks failed\n" : "achievements: all checks passed\n", fails);
    return fails ? 1 : 0;
}
