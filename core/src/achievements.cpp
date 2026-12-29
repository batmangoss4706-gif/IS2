#include "ps2core/achievements.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include "ps2core/system.h"
extern "C" {
#include "rc_api_info.h"
#include "rc_api_runtime.h"
#include "rc_api_user.h"
#include "rc_client.h"
#include "rc_consoles.h"
#include "rc_hash.h"
}

namespace ps2 {

namespace {

std::string str(const char* s) { return s ? s : ""; }
// The site can send "achievements" of its own: warnings about the emulator, with numbers from here up.
constexpr uint32_t kSitesOwn = 101000001;

rc_api_server_response_t answerOf(int status, const std::string& body) {
    rc_api_server_response_t r{};
    r.body = body.c_str(); r.body_length = body.size();
    r.http_status_code = status == Achievements::kNoConnection ? RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR : status;
    return r;
}

std::string trouble(int status, int result, const rc_api_response_t& r) {
    if (status == Achievements::kNoConnection) return "no connection";
    if (r.error_message && *r.error_message) return r.error_message;
    if (status >= 400) return "the site answered with error " + std::to_string(status);
    return result == RC_OK ? "" : rc_error_str(result);
}

std::string between(const std::string& post, const char* name) {   // a field of what is sent
    const std::string key = std::string(name) + "=";
    size_t at = post.compare(0, key.size(), key) == 0 ? 0 : post.find("&" + key);
    if (at == std::string::npos) return "";
    at = post.find('=', at) + 1;
    return post.substr(at, post.find('&', at) - at);
}

Trophy from(const rc_client_achievement_t& a) {
    Trophy t;
    t.id = a.id; t.points = a.points; t.title = str(a.title); t.description = str(a.description);
    char url[256];
    if (rc_client_achievement_get_image_url(&a, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, url, sizeof url) == RC_OK) t.picture = url;
    if (rc_client_achievement_get_image_url(&a, RC_CLIENT_ACHIEVEMENT_STATE_ACTIVE, url, sizeof url) == RC_OK) t.lockedPicture = url;
    t.unlocked = a.unlocked != RC_CLIENT_ACHIEVEMENT_UNLOCKED_NONE;
    t.when = t.unlocked ? static_cast<int64_t>(a.unlock_time) : 0;
    t.kind = a.type; t.rarity = a.rarity;
    if (!t.unlocked) { t.progress = a.measured_progress; t.percent = a.measured_percent; }
    return t;
}

TrophyUser from(const rc_client_user_t& u) {
    TrophyUser t;
    t.name = str(u.username); t.shownName = str(u.display_name); t.token = str(u.token); t.picture = str(u.avatar_url);
    t.points = u.score; t.casualPoints = u.score_softcore;
    return t;
}

} // namespace

// ---- what the library calls

struct Achievements::Bridge {
    static Achievements& of(const rc_client_t* c) { return *static_cast<Achievements*>(rc_client_get_userdata(c)); }

    // Addresses are the console's: 32 MB of memory, and the scratchpad right behind it.
    static uint32_t read(uint32_t address, uint8_t* to, uint32_t n, rc_client_t* c) {
        const Achievements& a = of(c);
        const uint8_t* from = address < 0x02000000 ? a.ram_ : a.scratch_;
        const uint32_t at = address < 0x02000000 ? address : address - 0x02000000, size = address < 0x02000000 ? 0x02000000 : 0x4000;
        if (!from || at >= size) return 0;
        n = std::min(n, size - at);
        std::memcpy(to, from + at, n);
        return n;
    }

    static void call(const rc_api_request_t* request, rc_client_server_callback_t callback, void* data, rc_client_t* c) {
        Achievements& a = of(c);
        const std::string post = str(request->post_data);
        // An unlock is written down until the site has it: the app may be closed before there is a connection.
        uint32_t unlock = 0;
        if (between(post, "r") == "awardachievement") {
            unlock = static_cast<uint32_t>(std::strtoul(between(post, "a").c_str(), nullptr, 10));
            a.addWaiting(unlock, between(post, "m"));
        }
        a.http_(str(request->url), post, str(request->content_type), [&a, unlock, callback, data](int status, const std::string& body) {
            const rc_api_server_response_t r = answerOf(status, body);
            if (unlock && a.settled(status, body)) a.doneWaiting(unlock);
            callback(&r, data);
        });
    }

    static void event(const rc_client_event_t* e, rc_client_t* c) {
        Achievements& a = of(c);
        TrophyEvent t;
        if (e->achievement) t.trophy = from(*e->achievement);
        switch (e->type) {
        case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
            if (e->achievement->id >= kSitesOwn) { a.log(t.trophy.title + ": " + t.trophy.description); return; }
            t.kind = TrophyEvent::Unlocked;
            a.log("unlocked " + std::to_string(t.trophy.id) + " " + t.trophy.title);
            break;
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE: t.kind = TrophyEvent::Progress; break;
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE: t.kind = TrophyEvent::ProgressGone; break;
        case RC_CLIENT_EVENT_GAME_COMPLETED: t.kind = TrophyEvent::Finished; break;
        case RC_CLIENT_EVENT_DISCONNECTED: t.kind = TrophyEvent::Offline; break;
        case RC_CLIENT_EVENT_RECONNECTED: t.kind = TrophyEvent::Online; break;
        case RC_CLIENT_EVENT_SERVER_ERROR:
            t.kind = TrophyEvent::Trouble; t.text = str(e->server_error->error_message);
            a.log(str(e->server_error->api) + ": " + t.text);
            break;
        default: return;
        }
        a.emit(t);
    }

    static void message(const char* text, const rc_client_t* c) { of(c).log(text); }

    struct SignIn { Achievements* self; UserDone done; bool again; };
    static void user(int result, const char* why, rc_client_t* c, void* data) {
        std::unique_ptr<SignIn> s(static_cast<SignIn*>(data));
        const rc_client_user_t* u = result == RC_OK ? rc_client_get_user_info(c) : nullptr;
        if (!u) {
            // A token the site doesn't take any more: only a new sign-in helps.
            const bool gone = result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN || result == RC_ACCESS_DENIED;
            if (s->again && gone) {
                { std::lock_guard<std::mutex> lk(s->self->userMutex_); s->self->user_.clear(); s->self->token_.clear(); }
                TrophyEvent e; e.kind = TrophyEvent::SignedOut; e.text = str(why); s->self->emit(e);
            }
            s->self->log("not signed in: " + str(why));
            if (s->done) s->done(nullptr, result == RC_NO_RESPONSE ? "no connection" : str(why));
            return;
        }
        const TrophyUser t = from(*u);
        { std::lock_guard<std::mutex> lk(s->self->userMutex_); s->self->user_ = t.name; s->self->token_ = t.token; }
        if (s->done) s->done(&t, "");
        s->self->sendWaiting();
    }

    static void game(int result, const char* why, rc_client_t* c, void* data) {
        Achievements& a = *static_cast<Achievements*>(data);
        (void)c;
        TrophyEvent e;
        if (result == RC_OK) {
            // (Comes in the middle of a frame, so the list is put together without the lock it holds.)
            e.kind = TrophyEvent::Ready;
            a.list(&e.game);
            a.log("game " + std::to_string(e.game.id) + " " + e.game.title + ": " + std::to_string(e.game.unlocked()) + " of " + std::to_string(e.game.trophies.size()) + " unlocked");
        } else if (result == RC_NO_GAME_LOADED) {
            e.kind = TrophyEvent::NoSet;
            a.log("no set for this disc");
        } else if (result == RC_ABORTED) return;
        else {
            e.kind = TrophyEvent::Trouble; e.text = result == RC_NO_RESPONSE ? "no connection" : str(why);
            a.log("the set can't be had: " + str(why));
            a.retryIn_ = 60 * 60;                                // in a minute
        }
        a.emit(e);
    }
};

// Whether that was the site's last word on an unlock (the rest is tried again).
bool Achievements::settled(int status, const std::string& body) {
    rc_api_award_achievement_response_t r;
    const rc_api_server_response_t raw = answerOf(status, body);
    const int result = rc_api_process_award_achievement_server_response(&r, &raw);
    const bool done = result == RC_OK && (r.response.succeeded || (status >= 200 && status < 300 && r.response.error_message));
    rc_api_destroy_award_achievement_response(&r);
    return done || status == 404 || status == 422;
}

Achievements::Achievements(Http http, std::string waitingFile) : http_(std::move(http)), waitingFile_(std::move(waitingFile)) {
    client_ = rc_client_create(&Bridge::read, &Bridge::call);
    rc_client_set_userdata(client_, this);
    rc_client_set_hardcore_enabled(client_, 0);
    rc_client_set_allow_background_memory_reads(client_, 0);     // memory is only looked at in frame()
    rc_client_set_event_handler(client_, &Bridge::event);
    rc_client_enable_logging(client_, RC_CLIENT_LOG_LEVEL_WARN, &Bridge::message);
    std::ifstream f(waitingFile_);
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        Waiting w{}; w.old = true;
        if (in >> w.id >> w.number >> w.when && std::getline(in >> std::ws, w.user)) waiting_.push_back(w);
    }
}

Achievements::~Achievements() { rc_client_destroy(client_); }

std::string Achievements::libraryName() {
    char b[64];
    rc_client_get_user_agent_clause(nullptr, b, sizeof b);
    return b;
}

// ---- the account

void Achievements::signIn(const std::string& name, const std::string& password, UserDone done) {
    rc_client_begin_login_with_password(client_, name.c_str(), password.c_str(), &Bridge::user, new Bridge::SignIn{this, std::move(done), false});
}

void Achievements::resume(const std::string& name, const std::string& token, UserDone done) {
    { std::lock_guard<std::mutex> lk(userMutex_); user_ = name; token_ = token; }
    rc_client_begin_login_with_token(client_, name.c_str(), token.c_str(), &Bridge::user, new Bridge::SignIn{this, std::move(done), true});
}

void Achievements::signOut() {
    stop();
    { std::lock_guard<std::mutex> lk(userMutex_); user_.clear(); token_.clear(); }
    rc_client_logout(client_);
}

bool Achievements::signedIn() const { return rc_client_get_user_info(client_) != nullptr; }

// ---- the running game

void Achievements::start(const std::string& number) {
    std::lock_guard<std::mutex> lk(mutex_);
    rc_client_unload_game(client_);
    number_ = number;
    retryIn_ = 0;
    if (!number_.empty()) loadGame();
}

void Achievements::loadGame() {
    retryIn_ = 0;
    if (!signedIn()) {
        // Signed in before, but there was no connection when the app started. (The library waits for it.)
        std::string name, token;
        { std::lock_guard<std::mutex> lk(userMutex_); name = user_; token = token_; }
        if (name.empty()) return;
        resume(name, token, nullptr);
    }
    rc_client_begin_load_game(client_, number_.c_str(), &Bridge::game, this);
}

void Achievements::stop() {
    std::lock_guard<std::mutex> lk(mutex_);
    number_.clear();
    where_.clear(); whereIn_ = 0;
    later_.clear(); hasLater_ = false;
    retryIn_ = 0;
    rc_client_unload_game(client_);
}

void Achievements::frame(const System& sys) {
    std::unique_lock<std::mutex> lk(mutex_, std::try_to_lock);
    if (!lk.owns_lock()) return;                                 // being started or stopped
    if (number_.empty()) return;
    if (retryIn_ > 0 && --retryIn_ == 0) loadGame();
    ram_ = sys.bus().ram.data(); scratch_ = sys.bus().scratch.data();
    rc_client_do_frame(client_);
    if (hasLater_ && rc_client_is_game_loaded(client_)) { use(later_); later_.clear(); hasLater_ = false; }
    if (--whereIn_ <= 0) {
        whereIn_ = 120;
        char text[256];
        where_ = rc_client_has_rich_presence(client_) && rc_client_get_rich_presence_message(client_, text, sizeof text) ? text : "";
    }
    ram_ = scratch_ = nullptr;
}

std::string Achievements::where() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return number_.empty() ? std::string() : where_;
}

void Achievements::idle() { rc_client_idle(client_); }

void Achievements::list(TrophyGame* game) const {
    *game = {};
    const rc_client_game_t* g = rc_client_get_game_info(client_);
    if (!g) return;
    game->id = g->id; game->title = str(g->title); game->picture = str(g->badge_url);
    rc_client_achievement_list_t* l = rc_client_create_achievement_list(client_, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    for (uint32_t b = 0; l && b < l->num_buckets; ++b)
        for (uint32_t i = 0; i < l->buckets[b].num_achievements; ++i)
            if (l->buckets[b].achievements[i]->id < kSitesOwn) game->trophies.push_back(from(*l->buckets[b].achievements[i]));
    if (l) rc_client_destroy_achievement_list(l);
}

bool Achievements::running(TrophyGame* game) const {
    std::lock_guard<std::mutex> lk(mutex_);
    if (number_.empty() || !rc_client_is_game_loaded(client_)) return false;
    list(game);
    return game->id != 0;
}

std::string Achievements::progress() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::string s(rc_client_progress_size(client_), '\0');
    if (s.empty() || rc_client_serialize_progress_sized(client_, reinterpret_cast<uint8_t*>(s.data()), s.size()) != RC_OK) return "";
    return s;
}

void Achievements::setProgress(const std::string& s) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (rc_client_is_game_loaded(client_)) { use(s); return; }
    later_ = s; hasLater_ = true;
}

void Achievements::use(const std::string& s) {
    rc_client_deserialize_progress_sized(client_, s.empty() ? nullptr : reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// ---- unlocks the site doesn't have yet

void Achievements::keepWaiting() {
    if (waitingFile_.empty()) return;
    if (waiting_.empty()) { std::remove(waitingFile_.c_str()); return; }
    const std::string part = waitingFile_ + ".part";
    {
        std::ofstream f(part, std::ios::trunc);
        for (const Waiting& w : waiting_) f << w.id << ' ' << w.number << ' ' << w.when << ' ' << w.user << '\n';
        if (!f.flush()) return;
    }
    std::rename(part.c_str(), waitingFile_.c_str());
}

void Achievements::addWaiting(uint32_t id, const std::string& number) {
    std::string user;
    { std::lock_guard<std::mutex> lk(userMutex_); user = user_; }
    std::lock_guard<std::mutex> lk(waitingMutex_);
    for (const Waiting& w : waiting_) if (w.id == id && w.user == user) return;
    waiting_.push_back({id, number, user, static_cast<int64_t>(std::time(nullptr)), false});
    keepWaiting();
}

void Achievements::doneWaiting(uint32_t id) {
    std::string user;
    { std::lock_guard<std::mutex> lk(userMutex_); user = user_; }
    std::lock_guard<std::mutex> lk(waitingMutex_);
    waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(), [&](const Waiting& w) { return w.id == id && w.user == user; }), waiting_.end());
    keepWaiting();
}

// Those from an earlier run of the app (the library sees to the ones of this run).
void Achievements::sendWaiting() {
    std::string user, token;
    { std::lock_guard<std::mutex> lk(userMutex_); user = user_; token = token_; }
    std::vector<Waiting> send;
    {
        std::lock_guard<std::mutex> lk(waitingMutex_);
        for (Waiting& w : waiting_) if (w.old && w.user == user) { send.push_back(w); w.old = false; }
    }
    for (const Waiting& w : send) {
        rc_api_award_achievement_request_t p{};
        p.username = user.c_str(); p.api_token = token.c_str(); p.achievement_id = w.id; p.game_hash = w.number.c_str();
        p.seconds_since_unlock = static_cast<uint32_t>(std::max<int64_t>(0, static_cast<int64_t>(std::time(nullptr)) - w.when));
        rc_api_request_t r;
        if (rc_api_init_award_achievement_request(&r, &p) == RC_OK) {
            log("sending unlock " + std::to_string(w.id) + " from before");
            http_(str(r.url), str(r.post_data), str(r.content_type), [this, w](int status, const std::string& body) {
                if (settled(status, body)) { doneWaiting(w.id); return; }
                std::lock_guard<std::mutex> lk(waitingMutex_);   // the next time
                for (Waiting& o : waiting_) if (o.id == w.id && o.user == w.user) o.old = true;
            });
        }
        rc_api_destroy_request(&r);
    }
}

// ---- lists for looking at

void Achievements::fetchGame(const std::string& number, GameDone done) { fetchSet(0, number, std::move(done)); }
void Achievements::fetchGame(uint32_t id, GameDone done) { fetchSet(id, "", std::move(done)); }

void Achievements::fetchSet(uint32_t id, const std::string& number, GameDone done) {
    std::string user, token;
    { std::lock_guard<std::mutex> lk(userMutex_); user = user_; token = token_; }
    if (user.empty()) { done(nullptr, "not signed in"); return; }
    rc_api_fetch_game_sets_request_t p{};
    p.username = user.c_str(); p.api_token = token.c_str(); p.game_id = id; p.game_hash = id ? nullptr : number.c_str();
    rc_api_request_t r;
    if (rc_api_init_fetch_game_sets_request(&r, &p) != RC_OK) { rc_api_destroy_request(&r); done(nullptr, "the request couldn't be made"); return; }
    http_(str(r.url), str(r.post_data), str(r.content_type), [this, user, token, done](int status, const std::string& body) {
        rc_api_fetch_game_sets_response_t a;
        const rc_api_server_response_t raw = answerOf(status, body);
        const int result = rc_api_process_fetch_game_sets_server_response(&a, &raw);
        auto game = std::make_shared<TrophyGame>();
        std::vector<uint32_t> ids;
        std::string why;
        if (result == RC_OK && a.response.succeeded) {
            game->id = a.id; game->title = str(a.title); game->picture = str(a.image_url);
            for (uint32_t s = 0; s < a.num_sets; ++s) {
                const auto& set = a.sets[s];
                if (std::find(ids.begin(), ids.end(), set.game_id) == ids.end()) ids.push_back(set.game_id);
                for (uint32_t i = 0; i < set.num_achievements; ++i) {
                    const auto& d = set.achievements[i];
                    if (d.category != RC_ACHIEVEMENT_CATEGORY_CORE || d.id >= kSitesOwn) continue;
                    Trophy t;
                    t.id = d.id; t.points = d.points; t.title = str(d.title); t.description = str(d.description);
                    t.picture = str(d.badge_url); t.lockedPicture = str(d.badge_locked_url);
                    t.kind = static_cast<int>(d.type); t.rarity = d.rarity;
                    game->trophies.push_back(t);
                }
            }
        } else why = trouble(status, result, a.response);
        const bool unknown = result == RC_NOT_FOUND || status == 404;
        rc_api_destroy_fetch_game_sets_response(&a);
        if (unknown || (why.empty() && !game->id)) { done(nullptr, ""); return; }
        if (!why.empty()) { done(nullptr, why); return; }
        fetchUnlocks(game, ids, user, token, done);
    });
    rc_api_destroy_request(&r);
}

// Which of them the player has: a question for each set, one after the other.
void Achievements::fetchUnlocks(std::shared_ptr<TrophyGame> game, std::vector<uint32_t> ids, const std::string& user, const std::string& token, GameDone done) {
    if (ids.empty()) {
        std::string now;
        { std::lock_guard<std::mutex> lk(userMutex_); now = user_; }
        std::lock_guard<std::mutex> lk(waitingMutex_);           // and what the site will hear of later
        for (Trophy& t : game->trophies) for (const Waiting& w : waiting_) if (w.id == t.id && w.user == now) { t.unlocked = true; t.when = w.when; }
    }
    if (ids.empty()) { done(game.get(), ""); return; }
    rc_api_fetch_user_unlocks_request_t p{};
    p.username = user.c_str(); p.api_token = token.c_str(); p.game_id = ids.back();
    ids.pop_back();
    rc_api_request_t r;
    if (rc_api_init_fetch_user_unlocks_request(&r, &p) != RC_OK) { rc_api_destroy_request(&r); done(nullptr, "the request couldn't be made"); return; }
    http_(str(r.url), str(r.post_data), str(r.content_type), [this, game, ids, user, token, done](int status, const std::string& body) {
        rc_api_fetch_user_unlocks_response_t a;
        const rc_api_server_response_t raw = answerOf(status, body);
        const int result = rc_api_process_fetch_user_unlocks_server_response(&a, &raw);
        const std::string why = result == RC_OK && a.response.succeeded ? "" : trouble(status, result, a.response);
        if (result == RC_OK)
            for (Trophy& t : game->trophies)
                if (std::find(a.achievement_ids, a.achievement_ids + a.num_achievement_ids, t.id) != a.achievement_ids + a.num_achievement_ids) t.unlocked = true;
        rc_api_destroy_fetch_user_unlocks_response(&a);
        if (!why.empty()) done(nullptr, why); else fetchUnlocks(game, ids, user, token, done);
    });
    rc_api_destroy_request(&r);
}

void Achievements::fetchAll(AllDone done) {
    std::string user, token;
    { std::lock_guard<std::mutex> lk(userMutex_); user = user_; token = token_; }
    if (user.empty()) { done(nullptr, "not signed in"); return; }
    rc_api_fetch_all_user_progress_request_t p{};
    p.username = user.c_str(); p.api_token = token.c_str(); p.console_id = RC_CONSOLE_PLAYSTATION_2;
    rc_api_request_t r;
    if (rc_api_init_fetch_all_user_progress_request(&r, &p) != RC_OK) { rc_api_destroy_request(&r); done(nullptr, "the request couldn't be made"); return; }
    http_(str(r.url), str(r.post_data), str(r.content_type), [this, done](int status, const std::string& body) {
        rc_api_fetch_all_user_progress_response_t a;
        const rc_api_server_response_t raw = answerOf(status, body);
        const int result = rc_api_process_fetch_all_user_progress_server_response(&a, &raw);
        const std::string why = result == RC_OK && a.response.succeeded ? "" : trouble(status, result, a.response);
        auto games = std::make_shared<std::vector<TrophyCount>>();
        if (result == RC_OK)
            for (uint32_t i = 0; i < a.num_entries; ++i) {
                const auto& e = a.entries[i];
                if (e.num_achievements && e.num_unlocked_achievements) games->push_back({e.game_id, e.num_achievements, e.num_unlocked_achievements, "", ""});
            }
        rc_api_destroy_fetch_all_user_progress_response(&a);
        if (!why.empty()) { done(nullptr, why); return; }
        fetchTitles(games, 0, done);
    });
    rc_api_destroy_request(&r);
}

void Achievements::fetchTitles(std::shared_ptr<std::vector<TrophyCount>> games, size_t at, AllDone done) {
    std::vector<uint32_t> ids;
    for (size_t i = at; i < games->size() && ids.size() < 100; ++i) ids.push_back((*games)[i].id);
    if (ids.empty()) { done(games.get(), ""); return; }
    rc_api_fetch_game_titles_request_t p{};
    p.game_ids = ids.data(); p.num_game_ids = static_cast<uint32_t>(ids.size());
    rc_api_request_t r;
    if (rc_api_init_fetch_game_titles_request(&r, &p) != RC_OK) { rc_api_destroy_request(&r); done(nullptr, "the request couldn't be made"); return; }
    http_(str(r.url), str(r.post_data), str(r.content_type), [this, games, next = at + ids.size(), done](int status, const std::string& body) {
        rc_api_fetch_game_titles_response_t a;
        const rc_api_server_response_t raw = answerOf(status, body);
        const int result = rc_api_process_fetch_game_titles_server_response(&a, &raw);
        const std::string why = result == RC_OK && a.response.succeeded ? "" : trouble(status, result, a.response);
        if (result == RC_OK)
            for (uint32_t i = 0; i < a.num_entries; ++i)
                for (TrophyCount& g : *games) if (g.id == a.entries[i].id) { g.title = str(a.entries[i].title); g.picture = str(a.entries[i].image_url); }
        rc_api_destroy_fetch_game_titles_response(&a);
        if (!why.empty()) done(nullptr, why); else fetchTitles(games, next, done);
    });
    rc_api_destroy_request(&r);
}

// ---- discs

std::string Achievements::discNumber(Disc& disc) {
    // The library asks for tracks and sectors; ours are the disc's own reader, which knows every format the app opens.
    rc_hash_iterator_t it;
    rc_hash_initialize_iterator(&it, "game.iso", nullptr, 0);
    it.userdata = &disc;
    it.callbacks.cdreader.open_track_iterator = [](const char*, uint32_t, const rc_hash_iterator_t* i) -> void* { return i->userdata; };
    it.callbacks.cdreader.open_track = nullptr;
    it.callbacks.cdreader.read_sector = [](void* track, uint32_t sector, void* to, size_t n) -> size_t {
        uint8_t data[Disc::kSectorSize];
        size_t got = 0;
        while (got < n && static_cast<Disc*>(track)->readSectors(sector, 1, data)) {
            const size_t part = std::min(n - got, sizeof data);
            std::memcpy(static_cast<uint8_t*>(to) + got, data, part);
            got += part; ++sector;
        }
        return got;
    };
    it.callbacks.cdreader.close_track = [](void*) {};
    it.callbacks.cdreader.first_track_sector = [](void*) -> uint32_t { return 0; };
    char hash[33] = "";
    const bool ok = rc_hash_generate(hash, RC_CONSOLE_PLAYSTATION_2, &it) != 0;
    rc_hash_destroy_iterator(&it);
    return ok ? hash : "";
}

} // namespace ps2
