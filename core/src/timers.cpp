// EE timers 0-3. Each has COUNT/MODE/COMP/HOLD registers at 0x10000000 + n*0x800.
// Counts are computed from the CPU's cycle counter instead of ticking every cycle;
// compare and overflow events are scheduled ahead and raise INTC causes 9-12.
#include <algorithm>
#include "ps2core/system.h"

namespace ps2 {

namespace {
constexpr uint32_t kCue = 1u << 7, kZret = 1u << 6, kCmpe = 1u << 8, kOvfe = 1u << 9;
constexpr uint32_t kEquf = 1u << 10, kOvff = 1u << 11;
}

uint64_t System::timerDivider(uint32_t mode) {
    // BUSCLK (half the EE clock), BUSCLK/16, BUSCLK/256, or one tick per H-blank.
    static const uint64_t div[4] = {2, 32, 512, 18743};
    return div[mode & 3];
}

uint32_t System::timerCount(int i) const {
    const Timer& t = timers_[i];
    if (!(t.mode & kCue)) return t.countAtStart;
    return t.countAtStart + static_cast<uint32_t>((now() - t.startCycle) / timerDivider(t.mode));
}

void System::timerRebase(int i) {
    Timer& t = timers_[i];
    t.countAtStart = timerCount(i) & 0xFFFF;
    t.startCycle = now();
}

void System::timerSchedule(int i) {
    Timer& t = timers_[i];
    t.eventCycle = ~0ull;
    if (!(t.mode & kCue)) return;
    const uint32_t cur = timerCount(i);
    uint32_t target = 0x10000;                                  // overflow
    if ((t.mode & (kCmpe | kZret)) && t.comp > cur && t.comp < target) target = t.comp;
    t.eventCycle = t.startCycle + static_cast<uint64_t>(target - t.countAtStart) * timerDivider(t.mode);
}

void System::timerEvents() {
    for (int i = 0; i < 4; ++i) {
        Timer& t = timers_[i];
        while (now() >= t.eventCycle) {
            const uint64_t at = t.eventCycle;
            const uint32_t count = t.countAtStart + static_cast<uint32_t>((at - t.startCycle) / timerDivider(t.mode));
            if (count < 0x10000) {                              // reached COMP
                t.mode |= kEquf;
                if (t.mode & kZret) { t.countAtStart = 0; t.startCycle = at; }
                if (t.mode & kCmpe) raiseIntc(9 + i);
            } else {                                            // wrapped past 0xFFFF
                t.mode |= kOvff;
                t.countAtStart = 0;
                t.startCycle = at;
                if (t.mode & kOvfe) raiseIntc(9 + i);
            }
            timerSchedule(i);
            if (t.eventCycle == at) break;                      // safety: never spin on one cycle
        }
    }
}

uint64_t System::nextTimerEvent() const {
    uint64_t next = ~0ull;
    for (const Alarm& a : alarms_) if (a.due > now()) next = std::min(next, a.due);
    for (const Timer& t : timers_) next = std::min(next, t.eventCycle);
    return next;
}

} // namespace ps2
