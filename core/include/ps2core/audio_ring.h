#pragma once
// Sound from the emulated SPU2 (48 kHz stereo) goes through this single-producer /
// single-consumer ring: the emulator thread writes, the audio render callback reads.
//
// When the emulator runs below full speed, less than a second of sound arrives each
// second, so playback has to stretch it. Simply playing it slower lowers the pitch
// (and steering that rate from the bursty queue level made it wobble, which sounded
// robotic). Instead the sound is time-stretched with WSOLA: overlapping 21 ms pieces
// of the input are laid down at the normal spacing, each one picked (within +-7 ms) to
// line up with the waveform already playing, so the pitch and tone stay as recorded
// and only the tempo follows the emulator.
//
// How much to stretch follows how fast sound actually arrives (measured over ~2 s),
// plus a small nudge that keeps ~150 ms queued, and it drifts slowly.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ps2 {

struct AudioRing {
    static constexpr size_t kSize = 48000 * 2 * 2;   // ~2 s of interleaved stereo
    static constexpr double kRate = 48000.0;
    std::vector<int16_t> data = std::vector<int16_t>(kSize);
    std::atomic<size_t> readPos{0}, writePos{0};      // in int16 samples (2 per frame)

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

    // ---- consumer side (audio callback thread only) ----
    static constexpr int kN = 1024;          // piece length (21 ms)
    static constexpr int kHs = kN / 2;       // output spacing between pieces
    static constexpr int kD = 336;           // alignment search, +- frames (7 ms)
    static constexpr int kStride = 3;        // correlation uses every 3rd frame
    float win[kN];
    float olaL[kN] = {}, olaR[kN] = {};      // overlap-add accumulator
    float outL[kHs] = {}, outR[kHs] = {};
    int outIdx = kHs;                        // next unread frame in outL/outR
    bool running = false;
    double anaPos = 0;                       // where the next piece nominally starts (frames)
    size_t lastStart = 0;                    // where the previous piece started (frames)
    float lastL = 0, lastR = 0;              // for a short fade on underrun

    double fill = -1.0;                      // averaged queue level, frames
    double inRate = 1.0;                     // averaged speed sound arrives (1 = full speed)
    static constexpr size_t kHist = 256;
    size_t histW[kHist] = {}; double histT[kHist] = {}; size_t histN = 0;
    double clock = 0;                        // frames played so far
    double rate = 1.0;                       // input frames used per output frame
    size_t underruns = 0;                    // frames played as fade/silence

    AudioRing() {
        for (int i = 0; i < kN; ++i)
            win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * i / kN));
    }

    float monoAt(size_t f) const {
        const size_t i = (f * 2) % kSize;
        return static_cast<float>(data[i]) + static_cast<float>(data[(i + 1) % kSize]);
    }

    // Lays down one more piece; false if not enough input has arrived.
    bool hop(size_t wFrames) {
        const size_t rFrames = readPos.load(std::memory_order_relaxed) / 2;
        size_t chosen;
        if (!running) {
            anaPos = static_cast<double>(rFrames + kD);
            chosen = rFrames + kD;
            if (chosen + kN + kD > wFrames) return false;
            std::fill(olaL, olaL + kN, 0.0f); std::fill(olaR, olaR + kN, 0.0f);
        } else {
            const size_t nominal = static_cast<size_t>(anaPos);
            if (nominal + kN + kD > wFrames) return false;
            // Find the piece whose start best continues what is already playing.
            const size_t natural = lastStart + kHs;
            const size_t lo = std::max(nominal > static_cast<size_t>(kD) ? nominal - kD : 0, rFrames);
            // Copy the search range and the natural continuation out of the ring once.
            const size_t hi = nominal + kD;
            const size_t span = hi - lo + kHs;
            float buf[2 * kD + kHs + 1];
            for (size_t i = 0; i < span; ++i) buf[i] = monoAt(lo + i);
            float nat[kHs / kStride + 1];
            int m = 0;
            for (int i = 0; i < kHs; i += kStride) nat[m++] = monoAt(natural + i);
            float best = -1e30f; chosen = nominal;
            for (size_t c = lo; c <= hi; ++c) {
                const float* x = buf + (c - lo);
                float xy = 0, xx = 1e-3f;
                int j = 0;
                for (int i = 0; i < kHs; i += kStride, ++j) { xy += x[i] * nat[j]; xx += x[i] * x[i]; }
                const float score = xy / std::sqrt(xx);
                if (score > best) { best = score; chosen = c; }
            }
        }
        for (int i = 0; i < kN; ++i) {
            const size_t idx = ((chosen + i) * 2) % kSize;
            olaL[i] += win[i] * (data[idx] / 32768.0f);
            olaR[i] += win[i] * (data[(idx + 1) % kSize] / 32768.0f);
        }
        std::copy(olaL, olaL + kHs, outL); std::copy(olaR, olaR + kHs, outR);
        std::copy(olaL + kHs, olaL + kN, olaL); std::fill(olaL + kHs, olaL + kN, 0.0f);
        std::copy(olaR + kHs, olaR + kN, olaR); std::fill(olaR + kHs, olaR + kN, 0.0f);
        outIdx = 0;
        if (!running) {                       // first piece: fade in instead of a half-window bump
            for (int i = 0; i < kHs; ++i) { outL[i] = 0; outR[i] = 0; }
            running = true;
        }
        lastStart = chosen;
        anaPos += kHs * rate;
        // Everything before both the next search window and the natural continuation is done.
        const double keep = std::min(anaPos - kD, static_cast<double>(lastStart + kHs));
        const size_t newR = static_cast<size_t>(std::max(keep, static_cast<double>(rFrames))) * 2;
        readPos.store(std::max(newR, readPos.load(std::memory_order_relaxed)), std::memory_order_release);
        return true;
    }

    void steer(size_t wFrames, size_t frames) {
        const double target = kRate * 0.15;                     // aim to keep ~150 ms queued
        const double avail = running ? static_cast<double>(wFrames) - anaPos
                                     : static_cast<double>(wFrames - readPos.load(std::memory_order_relaxed) / 2);
        const double dt = static_cast<double>(frames);
        if (fill < 0) fill = avail;
        clock += dt;
        histW[histN % kHist] = wFrames; histT[histN % kHist] = clock; ++histN;
        if (histN > 8) {                                         // arrival speed over ~2 s
            size_t back = std::min<size_t>(histN - 1, kHist - 1);
            while (back > 8 && clock - histT[(histN - 1 - back) % kHist] > kRate * 2.0) --back;
            const size_t k = (histN - 1 - back) % kHist;
            const double span = clock - histT[k];
            if (span > 0) inRate = std::clamp(static_cast<double>(wFrames - histW[k]) / span, 0.3, 1.5);
        }
        fill += (avail - fill) * std::min(1.0, dt / (kRate * 0.3));
        double want = inRate * (1.0 + 0.2 * (fill - target) / target);
        if (avail < target * 0.3) want = std::min(want, inRate * 0.85);   // nearly dry
        if (avail > target * 4) want = std::max(want, 1.15);              // far behind: catch up
        want = std::clamp(want, 0.4, 1.25);
        const double maxStep = 1.0 * dt / kRate;                 // tempo drifts <= 1.0/s
        rate += std::clamp(want - rate, -maxStep, maxStep);
        // A huge backlog (app paused, emulator burst) is skipped rather than played fast.
        if (running && avail > kRate * 0.8) { anaPos = static_cast<double>(wFrames) - target; }
    }

    void pull(float* left, float* right, size_t frames) {
        const size_t wFrames = writePos.load(std::memory_order_acquire) / 2;
        steer(wFrames, frames);
        for (size_t i = 0; i < frames; ++i) {
            if (outIdx >= kHs && !hop(wFrames)) {
                if (running) {                                    // ran dry: fade from the tail
                    running = false;
                }
                lastL *= 0.995f; lastR *= 0.995f;
                left[i] = lastL; right[i] = lastR;
                ++underruns;
                continue;
            }
            lastL = left[i] = outL[outIdx];
            lastR = right[i] = outR[outIdx];
            ++outIdx;
        }
    }
};

}  // namespace ps2
