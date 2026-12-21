#pragma once
// Sound from the emulated SPU2 (48 kHz stereo) goes through this single-producer /
// single-consumer ring: the emulator thread writes, the audio render callback reads.
//
// When the emulator runs below full speed the ring drains, so playback has to slow
// down a little. The emulator pushes sound in bursts (one emulated frame at a time),
// so the amount queued is a saw-tooth. Steering the playback rate straight from it
// (the old way) wobbled the pitch 20-30 times a second, which sounds robotic. Here the
// queue level is averaged over about half a second and the rate is only allowed to
// drift slowly, so the pitch stays steady. The rate follows how fast sound actually arrives
// (measured over ~2 s), plus a small nudge that keeps ~150 ms queued.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ps2 {

struct AudioRing {
    static constexpr size_t kSize = 48000 * 2 * 2;   // ~2 s of interleaved stereo
    static constexpr double kRate = 48000.0;
    std::vector<int16_t> data = std::vector<int16_t>(kSize);
    std::atomic<size_t> readPos{0}, writePos{0};

    void push(const int16_t* in, size_t n) {
        size_t w = writePos.load(std::memory_order_relaxed);
        const size_t r = readPos.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            if (w - r >= kSize) break;               // full: drop the rest
            data[w % kSize] = in[i];
            ++w;
        }
        writePos.store(w, std::memory_order_release);
    }
    void push(const std::vector<int16_t>& in) { push(in.data(), in.size()); }

    double frac = 0.0;           // fractional read position between two stereo frames
    float lastL = 0, lastR = 0;  // for a short fade instead of a click on underrun
    double fill = -1.0;          // averaged queue level, stereo frames
    double inRate = 1.0;         // averaged speed of the emulator's sound (1 = full speed)
    static constexpr size_t kHist = 256;   // past callbacks remembered (~2-3 s)
    size_t histW[kHist] = {}; double histT[kHist] = {}; size_t histN = 0;
    double clock = 0;            // stereo frames played so far
    double rate = 1.0;           // current playback rate (1 = normal pitch)
    size_t underruns = 0;        // samples played as fade/silence

    void pull(float* left, float* right, size_t frames) {
        size_t r = readPos.load(std::memory_order_relaxed);
        const size_t w = writePos.load(std::memory_order_acquire);
        const double target = kRate * 0.15;                    // aim to keep ~120 ms queued
        const double avail = static_cast<double>(w - r) / 2.0;
        const double dt = static_cast<double>(frames);
        if (fill < 0) fill = avail;
        // How fast is sound arriving? Measured over the last ~2 s so the bursts cancel.
        clock += dt;
        histW[histN % kHist] = w; histT[histN % kHist] = clock; ++histN;
        if (histN > 8) {
            size_t back = std::min<size_t>(histN - 1, kHist - 1);
            while (back > 8 && clock - histT[(histN - 1 - back) % kHist] > kRate * 2.0) --back;
            const size_t k = (histN - 1 - back) % kHist;
            const double span = clock - histT[k];
            if (span > 0) inRate = std::clamp((static_cast<double>(w - histW[k]) / 2.0) / span, 0.3, 1.5);
        }
        const double af = std::min(1.0, dt / (kRate * 0.3));
        fill += (avail - fill) * af;
        // Play at the arrival speed, nudged to hold the queue near the target.
        double want = inRate * (1.0 + 0.12 * (fill - target) / target);
        if (avail < target * 0.2) want = std::min(want, inRate * 0.9);   // nearly dry
        want = std::clamp(want, 0.5, 1.05);
        const double maxStep = 0.6 * dt / kRate;               // pitch drifts <=0.6/s
        const double r0 = rate;
        const double r1 = r0 + std::clamp(want - r0, -maxStep, maxStep);
        rate = r1;
        for (size_t i = 0; i < frames; ++i) {
            const double cur = r0 + (r1 - r0) * (static_cast<double>(i) / frames);
            if (w - r >= 4) {
                const float l0 = data[r % kSize] / 32768.0f, rr0 = data[(r + 1) % kSize] / 32768.0f;
                const float l1 = data[(r + 2) % kSize] / 32768.0f, rr1 = data[(r + 3) % kSize] / 32768.0f;
                const float t = static_cast<float>(frac);
                lastL = left[i] = l0 + (l1 - l0) * t;
                lastR = right[i] = rr0 + (rr1 - rr0) * t;
                frac += cur;
                while (frac >= 1.0 && w - r >= 4) { frac -= 1.0; r += 2; }
            } else {
                lastL *= 0.995f; lastR *= 0.995f;            // ~5 ms fade to silence
                left[i] = lastL; right[i] = lastR;
                ++underruns;
            }
        }
        readPos.store(r, std::memory_order_release);
    }
};

}  // namespace ps2
