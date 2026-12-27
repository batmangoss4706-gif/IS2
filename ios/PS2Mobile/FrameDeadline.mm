#import <Foundation/Foundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <sched.h>
#include <os/workgroup.h>
#include <atomic>
#include <mutex>
#include "FrameDeadline.h"
#include "ps2core/workpool.h"

namespace {

std::atomic<bool> gOn{false};
std::atomic<int> gJoined{0}, gJoinError{0}, gStartError{0};
std::atomic<uint64_t> gFrames{0}, gRefused{0};

double TicksPerSecond(void) {
    static const double ticks = [] { mach_timebase_info_data_t t; mach_timebase_info(&t); return 1e9 * t.denom / t.numer; }();
    return ticks;
}

// The group with the deadline: made once, kept until the app ends.
os_workgroup_interval_t Group(void) {
    static os_workgroup_interval_t group = AudioWorkIntervalCreate("IS2 frame", OS_CLOCK_MACH_ABSOLUTE_TIME, NULL);
    return group;
}

// This thread's part in it. (A thread has to leave before it ends: the destructor sees to that.)
// iOS only takes real-time threads into such a group, ones that say how often they run, for how long at most
// and by when they must be through. Afterwards the thread gets back the priority it had.
struct Membership {
    bool joined = false, failed = false;
    os_workgroup_join_token_s token = {};
    int policy = 0;
    sched_param before = {};
    void join() {
        if (joined || failed) return;
        os_workgroup_interval_t group = Group();
        pthread_getschedparam(pthread_self(), &policy, &before);
        const double frame = TicksPerSecond() / 60;
        thread_time_constraint_policy_data_t rt = {};
        rt.period = (uint32_t)frame; rt.computation = (uint32_t)(frame * 0.6); rt.constraint = (uint32_t)frame; rt.preemptible = 1;
        const kern_return_t k = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                                                  (thread_policy_t)&rt, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
        const int e = !group ? ENOTSUP : k != KERN_SUCCESS ? 1000 + k : os_workgroup_join((os_workgroup_t)group, &token);
        if (e) { failed = true; gJoinError = e; pthread_setschedparam(pthread_self(), policy, &before); return; }
        joined = true; ++gJoined;
    }
    void leave() {
        failed = false;
        if (!joined) return;
        os_workgroup_leave((os_workgroup_t)Group(), &token);
        joined = false; --gJoined;
        pthread_setschedparam(pthread_self(), policy, &before);
    }
    ~Membership() { leave(); }
};
thread_local Membership tMember;
thread_local bool tStarted = false;

void Tick(void) { if (gOn.load(std::memory_order_relaxed)) tMember.join(); else tMember.leave(); }

} // namespace

void FrameDeadlineSet(bool on) {
    if (gOn.exchange(on) == on) return;
    gFrames = 0; gRefused = 0; gJoinError = 0; gStartError = 0;
    // (Stays set afterwards: it is how the threads find out that they are to leave.)
    ps2::threadTick.store(&Tick, std::memory_order_release);
}

void FrameDeadlineStart(double seconds) {
    Tick();
    if (!tMember.joined || tStarted) return;
    const uint64_t now = mach_absolute_time();
    const int e = os_workgroup_interval_start(Group(), now, now + (uint64_t)((seconds > 0.002 ? seconds : 0.002) * TicksPerSecond()), NULL);
    if (e) { ++gRefused; gStartError = e; return; }
    tStarted = true;
    ++gFrames;
}

void FrameDeadlineFinish(void) {
    if (!tStarted) return;
    tStarted = false;
    if (const int e = os_workgroup_interval_finish(Group(), NULL)) { ++gRefused; gStartError = e; }
}

std::string FrameDeadlineState(void) {
    if (!gOn) return "off";
    char b[160];
    snprintf(b, sizeof b, "on, %d threads, %llu frames", gJoined.load(), (unsigned long long)gFrames.load());
    std::string s = b;
    if (const int e = gJoinError) { snprintf(b, sizeof b, ", join error %d", e); s += b; }
    if (gRefused) { snprintf(b, sizeof b, ", %llu refused (%d)", (unsigned long long)gRefused.load(), gStartError.load()); s += b; }
    return s;
}
