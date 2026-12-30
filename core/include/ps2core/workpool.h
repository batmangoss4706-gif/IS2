// A small pool of worker threads for splitting big jobs (e.g. drawing a large
// primitive) across CPU cores. run() hands out job indices 0..n-1 to the workers
// and the calling thread, and returns when all are done.
#pragma once
#if defined(__APPLE__)
#include <pthread.h>
#include <sched.h>
#include <sys/qos.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace ps2 {

// Threads ask for the fast cores (on Apple chips, user-interactive QoS threads are scheduled
// on the performance cores first). An iPhone has only two of those, and iOS takes priority
// away from the threads that work hardest, which are the very ones a frame waits for. The
// threads of the frame's main line therefore get a fixed priority, most needed first: the
// EE, then VU1, then the GS. They sleep between frames, as fixed priorities require.
enum ThreadRole { kHelperThread = 0, kGsRenderThread = 42, kGsThread = 44, kVuThread = 45, kEeThread = 46 };
#if defined(__APPLE__)
// The threads that have a part of their own, so that their priority can be changed from outside.
struct RoleThreads {
    std::mutex m;
    struct { int role = 0; pthread_t thread{}; } at[4];
    static RoleThreads& all() { static RoleThreads& r = *new RoleThreads; return r; }   // (outlives every thread)
    static int slot(int role) { return role == kEeThread ? 0 : role == kVuThread ? 1 : role == kGsThread ? 2 : 3; }
};
struct RoleHolder {                                          // takes the thread out again when it ends
    int role = 0;
    ~RoleHolder() {
        if (!role) return;
        RoleThreads& r = RoleThreads::all(); std::lock_guard<std::mutex> lock(r.m);
        auto& a = r.at[RoleThreads::slot(role)];
        if (a.role && pthread_equal(a.thread, pthread_self())) a.role = 0;
    }
};
#endif
// Which threads can do with the small cores (easing.h: 0 none, 1 drawing and GS, 2 VU1 too, 3 the EE too). iOS puts
// threads up to priority 20 ("utility") there. Unlike a QoS class, a fixed priority can be changed back at any time.
inline void easeThreads([[maybe_unused]] int level) {
#if defined(__APPLE__)
    RoleThreads& r = RoleThreads::all(); std::lock_guard<std::mutex> lock(r.m);
    for (auto& a : r.at) {
        if (!a.role) continue;
        const int from = a.role == kEeThread ? 3 : a.role == kVuThread ? 2 : 1;
        sched_param sp{};
        sp.sched_priority = level >= from ? 20 : a.role;
        pthread_setschedparam(a.thread, SCHED_RR, &sp);
    }
#endif
}
inline void promoteThread([[maybe_unused]] ThreadRole role = kHelperThread) {
#if defined(__APPLE__)
    pthread_setname_np(role == kEeThread ? "ee" : role == kVuThread ? "vu1" : role == kGsThread ? "gs" : role == kGsRenderThread ? "drawing" : "helper");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    if (role == kHelperThread) return;
    sched_param sp{};
    sp.sched_priority = role;
    pthread_setschedparam(pthread_self(), SCHED_RR, &sp);          // on failure the QoS stays
    static thread_local RoleHolder holder;
    holder.role = role;
    RoleThreads& r = RoleThreads::all(); std::lock_guard<std::mutex> lock(r.m);
    r.at[RoleThreads::slot(role)] = {role, pthread_self()};
#endif
}

class WorkPool {
public:
    static WorkPool& get() {
        static WorkPool pool;
        return pool;
    }
    int threads() const { return static_cast<int>(workers_.size()) + 1; }

    void run(int n, const std::function<void(int)>& job) {
        if (n <= 1 || workers_.empty()) { for (int i = 0; i < n; ++i) job(i); return; }
        uint64_t mine;
        {
            std::lock_guard<std::mutex> lock(m_);
            job_ = &job; count_ = n; pending_ = n;
            mine = ++generation_;
            next_.store(mine << 32);
        }
        cv_.notify_all();
        work(&job, n, mine);                                     // the caller helps too
        std::unique_lock<std::mutex> lock(m_);
        done_.wait(lock, [&] { return pending_ == 0; });
        job_ = nullptr;
    }

    ~WorkPool() {
        { std::lock_guard<std::mutex> lock(m_); quit_ = true; ++generation_; }
        cv_.notify_all();
        for (auto& t : workers_) t.join();
    }

private:
    WorkPool() {
        const unsigned hw = std::thread::hardware_concurrency();
        // Leave a core for the emulated CPU thread; a few helpers are plenty.
        int n = hw > 2 ? static_cast<int>(std::min(hw - 1, 4u)) - 1 : 0;
        if (const char* env = std::getenv("PS2_WORKERS")) n = std::max(0, std::atoi(env));   // testing override
        for (int i = 0; i < n; ++i) workers_.emplace_back([this] { loop(); });
    }
    // Takes pieces of run `gen`, and of no other: next_ holds the run's number above the next piece's. (A worker that
    // came late used to take one of the run after it. That piece was lost or done twice, and run() waited for ever.)
    void work(const std::function<void(int)>* job, int count, uint64_t gen) {
        int done = 0;
        for (uint64_t at = next_.load();;) {
            if ((at >> 32) != (gen & 0xFFFFFFFFu) || static_cast<int>(at & 0xFFFFFFFFu) >= count) break;
            if (!next_.compare_exchange_weak(at, at + 1)) continue;
            (*job)(static_cast<int>(at & 0xFFFFFFFFu));
            ++done;
            at = next_.load();
        }
        if (done) {
            std::lock_guard<std::mutex> lock(m_);
            pending_ -= done;
            if (pending_ == 0) done_.notify_all();
        }
    }
    void loop() {
        promoteThread();
        uint64_t seen = 0;
        for (;;) {
            const std::function<void(int)>* job; int count;
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [&] { return generation_ != seen; });
                seen = generation_;
                if (quit_) return;
                if (!job_) continue;
                job = job_; count = count_;
            }
            work(job, count, seen);
        }
    }
    std::vector<std::thread> workers_;
    std::mutex m_;
    std::condition_variable cv_, done_;
    const std::function<void(int)>* job_ = nullptr;
    int count_ = 0, pending_ = 0;
    std::atomic<uint64_t> next_{0};
    uint64_t generation_ = 0;
    bool quit_ = false;
};

} // namespace ps2
