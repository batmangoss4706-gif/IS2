// Memory the CPU writes and the GPU reads, handed out piece by piece and used over and over: a few
// segments, filled one after the other. Before a segment is filled again, the runs that read it
// have to be done. Pieces can be kept under a number (textures: written once, drawn with many times).
#pragma once
#include <cstdint>
#include <unordered_map>

namespace ps2 {

class GpuRing {
public:
    void init(uint32_t* mem, uint32_t wordsPerSegment) { mem_ = mem; seg_ = wordsPerSegment; }
    bool ready() const { return mem_ != nullptr; }
    static constexpr uint32_t kSegments = 4;
    uint32_t* memory() const { return mem_; }

    // Room for `words` in a row; `at` is its place in the ring. nullptr if it doesn't fit, or if the run being
    // put together already reads the segment that would have to go: that run must be sent off first.
    // wait(seq): returns once run `seq` is done.
    template <class Wait> uint32_t* take(uint32_t words, uint32_t& at, Wait wait) {
        words = (words + 63) & ~63u;
        if (!mem_ || words > seg_) return nullptr;
        if (used_ + words > seg_) {
            const uint32_t next = (cur_ + 1) % kSegments;
            if ((reading_ >> next) & 1) return nullptr;
            if (last_[next]) wait(last_[next]);
            last_[next] = 0;
            for (auto it = kept_.begin(); it != kept_.end();) it = it->second / seg_ == next ? kept_.erase(it) : ++it;
            cur_ = next; used_ = 0;
        }
        at = cur_ * seg_ + used_;
        used_ += words;
        reading_ |= 1u << cur_;
        return mem_ + at;
    }
    // Gives back what the newest piece doesn't need.
    void giveBack(uint32_t at, uint32_t words) { used_ = at - cur_ * seg_ + ((words + 63) & ~63u); }
    // The piece kept under `id`; `fresh`: it is new, and to be written now.
    template <class Wait> bool keep(uint64_t id, uint32_t words, uint32_t& at, bool& fresh, Wait wait) {
        const auto it = kept_.find(id);
        fresh = it == kept_.end();
        if (!fresh) { at = it->second; reading_ |= 1u << (at / seg_); return true; }
        if (!take(words, at, wait)) return false;
        kept_[id] = at;
        return true;
    }
    // The run put together since the last call is number `seq` (0: there won't be one).
    void sent(uint64_t seq) {
        for (uint32_t s = 0; s < kSegments; ++s) if ((reading_ >> s) & 1 && seq) last_[s] = seq;
        reading_ = 0;
    }

private:
    uint32_t* mem_ = nullptr;
    uint32_t seg_ = 1, cur_ = 0, used_ = 0, reading_ = 0;
    uint64_t last_[kSegments] = {};                          // the newest run that reads each
    std::unordered_map<uint64_t, uint32_t> kept_;
};

} // namespace ps2
