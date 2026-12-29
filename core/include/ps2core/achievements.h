// Achievements from RetroAchievements.org, through their library (third_party/rcheevos).
//
// The sets are made by players for the original discs: conditions on the console's memory that are looked at
// once a frame. This class signs in, follows the running game, and fetches lists for games that aren't
// running. It does no networking itself: the app gives it `Http`. Everything is in casual mode, as save states,
// codes and an emulator RetroAchievements hasn't approved go only with that.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct rc_client_t;

namespace ps2 {

class System;
class Disc;

struct Trophy {
    uint32_t id = 0, points = 0;
    std::string title, description;
    std::string picture, lockedPicture;           // web addresses
    bool unlocked = false;
    int64_t when = 0;                             // seconds since 1970, 0: not known
    int kind = 0;                                 // 1: can be missed, 2: part of the story, 3: finishes the game
    float rarity = 0;                             // percent of the players who have it
    std::string progress;                         // "12/40", when it counts something and the game is running
    float percent = 0;
};

struct TrophyGame {
    uint32_t id = 0;
    std::string title, picture;
    std::vector<Trophy> trophies;
    size_t unlocked() const { size_t n = 0; for (const Trophy& t : trophies) n += t.unlocked; return n; }
};

struct TrophyCount { uint32_t id = 0, total = 0, unlocked = 0; std::string title, picture; };

struct TrophyUser { std::string name, shownName, token, picture; uint32_t points = 0, casualPoints = 0; };

struct TrophyEvent {
    enum Kind {
        Ready,                                    // the running game's set is there (game)
        NoSet,                                    // there is none for this version of the game (text)
        Unlocked,                                 // (trophy)
        Progress, ProgressGone,                   // something that counts got further (trophy)
        Finished,                                 // the last one of the game
        Offline, Online,                          // unlocks wait for a connection; all of them have been sent
        Trouble,                                  // (text)
        SignedOut,                                // the saved sign-in isn't valid any more
    } kind = Ready;
    Trophy trophy;
    TrophyGame game;
    std::string text;
};

class Achievements {
public:
    // status: HTTP's, or kNoConnection. `post` is empty for a GET. `answer` is to be called exactly once, from any thread.
    static constexpr int kNoConnection = -2;
    using Answer = std::function<void(int status, const std::string& body)>;
    using Http = std::function<void(const std::string& url, const std::string& post, const std::string& type, Answer answer)>;

    // waitingFile: where unlocks are kept that the site doesn't know of yet, until it does ("": nowhere).
    Achievements(Http http, std::string waitingFile);
    ~Achievements();
    Achievements(const Achievements&) = delete;

    std::function<void(const TrophyEvent&)> onEvent;             // from any thread
    std::function<void(const std::string&)> onLog;
    static std::string libraryName();                            // for the User-Agent: "rcheevos/12.5"

    // The account. The password goes to the site and is forgotten; the token is for the next time (resume).
    using UserDone = std::function<void(const TrophyUser* user, const std::string& why)>;
    void signIn(const std::string& name, const std::string& password, UserDone done);
    void resume(const std::string& name, const std::string& token, UserDone done);
    void signOut();
    bool signedIn() const;

    // The running game. start: with its disc's number (discNumber); any thread but the emulator's.
    void start(const std::string& number);
    void stop();                                                 // (forgets a progress that hasn't been used, too)
    bool running(TrophyGame* game) const;                        // its list as it is now
    // Where the player is in the game, in the words of whoever made the set ("Racing in San Diego"); "" if they made none.
    std::string where() const;
    void frame(const System& sys);                               // after every frame, the emulator's thread
    void idle();                                                 // about once a second while the game is halted
    // How far counting achievements are goes into a save state. Set before the set is loaded, it is used once it is.
    std::string progress() const;
    void setProgress(const std::string& data);

    // Lists for looking at, without playing.
    using GameDone = std::function<void(const TrophyGame* game, const std::string& why)>;   // nullptr and "": no set
    void fetchGame(const std::string& number, GameDone done);
    void fetchGame(uint32_t id, GameDone done);
    using AllDone = std::function<void(const std::vector<TrophyCount>* games, const std::string& why)>;
    void fetchAll(AllDone done);                                 // every PS2 game the player has unlocked something in

    // By what RetroAchievements knows a disc: a hash of its program. "": not a PS2 disc.
    static std::string discNumber(Disc& disc);

    struct Bridge;                                               // the library's callbacks
private:
    friend struct Bridge;
    struct Waiting { uint32_t id; std::string number, user; int64_t when; bool old; };
    void emit(const TrophyEvent& e) { if (onEvent) onEvent(e); }
    void log(const std::string& s) { if (onLog) onLog("[achievements] " + s + "\n"); }
    void loadGame();
    void list(TrophyGame* game) const;
    void use(const std::string& progress);
    static bool settled(int status, const std::string& body);
    void sendWaiting();
    void addWaiting(uint32_t id, const std::string& number);
    void doneWaiting(uint32_t id);
    void keepWaiting();                                          // to the file; waitingMutex_ is held
    void fetchSet(uint32_t id, const std::string& number, GameDone done);
    void fetchUnlocks(std::shared_ptr<TrophyGame> game, std::vector<uint32_t> ids, const std::string& user, const std::string& token, GameDone done);
    void fetchTitles(std::shared_ptr<std::vector<TrophyCount>> games, size_t at, AllDone done);

    Http http_;
    std::string waitingFile_;
    rc_client_t* client_ = nullptr;
    mutable std::mutex mutex_;                                   // a frame on one thread, start and stop on another
    const uint8_t* ram_ = nullptr; const uint8_t* scratch_ = nullptr;      // while a frame is looked at
    std::string number_;                                         // of the running game
    std::string later_; bool hasLater_ = false;                  // progress for when its set is there
    std::string where_; int whereIn_ = 0;                        // the last answer, and frames until the next look
    std::atomic<int> retryIn_{0};                                // frames until the set is asked for again (no connection)
    mutable std::mutex userMutex_;
    std::string user_, token_;
    std::mutex waitingMutex_;
    std::vector<Waiting> waiting_;
};

} // namespace ps2
