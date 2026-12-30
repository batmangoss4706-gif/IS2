// Which of the emulator's threads can do with the phone's small cores? Those take about twice as long for the same
// work and need far less energy for it. A thread that is done after three milliseconds of the sixteen it has may just
// as well take seven. So, step by step while there is time to spare: first the threads that draw, then VU1, then the EE.
// The moment time gets short everything is back on the big cores, before a picture comes late, and the next try has
// to wait, twice as long each time. And since the phone tells how much energy it used, a step that doesn't save any
// is taken back.
#pragma once
#include <algorithm>
#include <cstdio>

namespace ps2 {

class Easing {
public:
    static constexpr int kLevels = 3;                        // 1: drawing and GS; 2: VU1 as well; 3: the EE too
    struct Second {                                          // what is known of the last second
        double speed = 100;                                  // percent
        double ee = 0, vu = 0, gs = 0, draw = 0;             // what each thread needed, percent of a core
        double watts = -1;                                   // of the processor; below 0: not known
        double even = -1;                                    // share of the pictures that were shown on time; below 0: not known
        bool allowed = true;
    };
    int level() const { return level_; }
    const char* news() { const char* s = said_ ? text_ : nullptr; said_ = false; return s; }

    // After every vblank: the seconds left of it (below 0: late). half: the game makes 30 pictures a second, so two of
    // them count together. Returns whether the level has changed.
    bool vblank(double spare, bool half) {
        const double s = half ? std::max(spare, last_) : spare;
        last_ = spare;
        low_ = std::min(low_, s);
        if (level_ == 0 || s > kTight) return false;
        fail("time got short");
        return true;
    }

    // Once a second. Returns whether the level has changed.
    bool second(const Second& t) {
        ++now_;
        const double low = low_; low_ = 1;
        if (!t.allowed || t.speed < 97) {
            good_ = 0;
            if (level_ == 0) return false;
            if (t.allowed) { fail("too slow"); return true; }
            go(0, "off");
            return true;
        }
        if (level_ > 0 && t.even >= 0 && t.even < 0.8 && evenBefore_ >= 0.9) { fail("pictures uneven"); return true; }
        // Did the step save energy? The seconds before it against those after it (the first two don't count).
        if (level_ > 0 && t.watts > 0 && !judged_ && ++since_ > 2) {
            after_ += t.watts;
            if (since_ == 2 + kJudge) {
                judged_ = true;
                after_ /= kJudge;
                if (before_ > 0 && after_ > before_ * 0.99) {
                    const int to = level_ - 1;
                    closed_[level_] = now_ + std::min(kNoGain << vain_[level_], kLongest);    // (it may just have been another scene)
                    vain_[level_] = std::min(vain_[level_] + 1, 6);
                    char why[80]; std::snprintf(why, sizeof why, "%.2f W before, %.2f W after: not worth it", before_, after_);
                    go(to, why);
                    judged_ = true;
                    return true;
                }
                char why[80]; std::snprintf(why, sizeof why, "%.2f W before, %.2f W after", before_, after_);
                say(why);
            }
        }
        if (t.watts > 0) { recent_[now_ % kJudge] = t.watts; }
        if (t.even >= 0 && level_ == 0) evenBefore_ = evenBefore_ < 0 ? t.even : evenBefore_ * 0.8 + t.even * 0.2;
        const int next = level_ + 1;
        const bool room = next <= kLevels && low > kNeed[next] && fits(next, t);
        good_ = room ? good_ + 1 : 0;
        if (!room || good_ < kGood[next] || now_ < closed_[next] || (level_ > 0 && t.watts > 0 && !judged_)) return false;
        double sum = 0; int n = 0;
        for (double w : recent_) if (w > 0) { sum += w; ++n; }
        if (n > 0 && n < kJudge) return false;               // nothing to compare with yet
        go(next, "time to spare");
        before_ = n == kJudge ? sum / n : -1;
        return true;
    }

private:
    static constexpr double kTight = 0.0015;                 // less than this left: back at once
    static constexpr double kNeed[kLevels + 1] = {0, 0.004, 0.005, 0.0065};   // that much has to be left, always
    static constexpr int kGood[kLevels + 1] = {0, 5, 5, 10}; // for so many seconds
    static constexpr int kJudge = 8, kNoGain = 120, kFirstWait = 30, kLongest = 1800;
    // On a small core everything takes some two and a half times as long; it has to stay well below a full one.
    bool fits(int level, const Second& t) const {
        const double lines = level_ >= 1 ? 70 : 28, vu = level_ >= 2 ? 70 : 28;      // (those that are there already show what they need)
        return t.gs < lines && t.draw < lines && (level < 2 || t.vu < vu) && (level < 3 || t.ee < 26);
    }
    void say(const char* why) { std::snprintf(text_, sizeof text_, "[app] small cores: %s (%s)\n", kNames[level_], why); said_ = true; }
    void go(int to, const char* why) { level_ = to; good_ = 0; since_ = 0; after_ = 0; judged_ = false; for (double& w : recent_) w = 0; say(why); }
    void fail(const char* why) {
        // Whatever went too far last isn't tried again for a while; everything goes back at once.
        const int at = level_;
        fails_[at] = std::min(fails_[at] + 1, 8);
        for (int l = at; l <= kLevels; ++l) closed_[l] = std::max(closed_[l], now_ + std::min(kFirstWait << (fails_[at] - 1), kLongest));
        for (int l = 1; l < at; ++l) closed_[l] = std::max(closed_[l], now_ + 5);
        go(0, why);
    }
    static constexpr const char* kNames[kLevels + 1] = {"none", "drawing", "drawing, VU1", "drawing, VU1, EE"};
    int level_ = 0, good_ = 0, since_ = 0;
    int now_ = 0, closed_[kLevels + 1] = {}, fails_[kLevels + 1] = {}, vain_[kLevels + 1] = {};
    bool judged_ = false, said_ = false;
    double last_ = 1, low_ = 1, before_ = -1, after_ = 0, evenBefore_ = -1;
    double recent_[kJudge] = {};
    char text_[160] = {};
};

} // namespace ps2
