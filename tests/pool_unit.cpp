// WorkPool: many tiny jobs one right after the other. Every piece is done exactly once, and run() comes back.
#include "ps2core/workpool.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>

int main() {
    setenv("PS2_WORKERS", "3", 1);
    std::atomic<bool> over{false};
    std::atomic<long> at{0};
    std::thread watch([&] {                                  // says so instead of hanging for hours
        long last = -1;
        for (int still = 0; !over;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            still = at == last ? still + 1 : 0; last = at;
            if (still > 200) { std::printf("FAILED: stuck in job %ld\n", last); std::fflush(stdout); std::_Exit(1); }
        }
    });
    auto& pool = ps2::WorkPool::get();
    long wrong = 0;
    for (long k = 0; k < 400000; ++k) {
        const int n = 2 + static_cast<int>(k * 7 % 9);
        auto did = std::make_unique<std::atomic<int>[]>(static_cast<size_t>(n));      // (its own memory: a late piece would write to what is gone)
        for (int i = 0; i < n; ++i) did[static_cast<size_t>(i)] = 0;
        pool.run(n, [&](int i) { for (volatile int w = 0; w < (k + i) % 40;) w = w + 1; did[static_cast<size_t>(i)].fetch_add(1); });
        for (int i = 0; i < n; ++i) wrong += did[static_cast<size_t>(i)] != 1;
        at = k;
    }
    over = true; watch.join();
    if (wrong) { std::printf("FAILED: %ld pieces not done once\n", wrong); return 1; }
    std::puts("pool: every piece once");
}
