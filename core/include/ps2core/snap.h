// Writing the state of the machine to bytes and reading it back (save states).
//
// Every class lists what it keeps once, in its snapshot() function, and the same list is used both ways,
// so the two can't get out of step. The sizes of what goes through are summed up on the side and checked at
// each section's end: a state made by a build whose structures differ isn't mistaken for a good one.
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ps2 {

class Snap {
public:
    explicit Snap(std::vector<uint8_t>& out) : out_(&out) {}
    Snap(const uint8_t* p, size_t n) : at_(p), end_(p + n) {}
    bool saving() const { return out_ != nullptr; }
    bool loading() const { return !out_; }
    bool ok() const { return ok_; }
    bool atEnd() const { return at_ == end_; }
    void fail() { ok_ = false; }

    // Any number of values, one after the other.
    template <class... T> void io(T&... v) { (one(v), ...); }

    // Memory whose size and place are fixed (other parts of the emulator hold pointers to it).
    template <class T, class A> void memory(std::vector<T, A>& v) {
        uint64_t n = v.size();
        raw(&n, sizeof n);
        if (n != v.size()) { ok_ = false; return; }
        raw(v.data(), v.size() * sizeof(T));
    }

    // Ends a section.
    void section(const char* name) {
        for (const char* c = name; *c; ++c) mix(static_cast<uint8_t>(*c));
        uint32_t s = shape_;
        raw(&s, sizeof s);
        if (s != shape_ && ok_) { ok_ = false; failedAt = name; }
    }
    const char* failedAt = nullptr;

private:
    void mix(uint32_t v) { shape_ = (shape_ ^ v) * 16777619u; }
    void raw(void* p, size_t n) {
        if (out_) { const uint8_t* b = static_cast<const uint8_t*>(p); out_->insert(out_->end(), b, b + n); return; }
        if (!ok_ || static_cast<size_t>(end_ - at_) < n) { ok_ = false; return; }
        if (n) std::memcpy(p, at_, n);
        at_ += n;
    }
    size_t count(size_t have, size_t least) {                    // of a list; when loading, never more than the data can hold
        uint64_t n = have;
        raw(&n, sizeof n);
        if (loading() && (!ok_ || n > static_cast<size_t>(end_ - at_) / (least ? least : 1))) { ok_ = false; return 0; }
        return static_cast<size_t>(n);
    }
    template <class T> void one(T& v) {
        if constexpr (std::is_trivially_copyable_v<T>) {
            static_assert(!std::is_pointer_v<T>, "a pointer means nothing in another run");
            mix(static_cast<uint32_t>(sizeof(T)));
            raw(&v, sizeof v);
        } else v.fields(*this);
    }
    template <class T, size_t N> void one(T (&v)[N]) {
        if constexpr (std::is_trivially_copyable_v<T>) { mix(static_cast<uint32_t>(sizeof v)); raw(v, sizeof v); }
        else for (T& e : v) one(e);
    }
    template <class A, class B> void one(std::pair<A, B>& v) { one(v.first); one(v.second); }
    void one(std::string& v) {
        v.resize(count(v.size(), 1));
        raw(v.data(), v.size());
    }
    template <class T, class A> void one(std::vector<T, A>& v) {
        constexpr bool plain = std::is_trivially_copyable_v<T>;
        v.resize(count(v.size(), plain ? sizeof(T) : 1));
        if constexpr (plain) raw(v.data(), v.size() * sizeof(T));
        else for (T& e : v) one(e);
    }
    template <class T> void one(std::deque<T>& v) {
        const size_t n = count(v.size(), 1);
        if (loading()) { v.clear(); for (size_t i = 0; i < n && ok_; ++i) { v.emplace_back(); one(v.back()); } return; }
        for (T& e : v) one(e);
    }
    template <class K, class V> void one(std::map<K, V>& v) {
        const size_t n = count(v.size(), 1);
        if (saving()) { for (auto& [k, e] : v) { K key = k; one(key); one(e); } return; }
        v.clear();
        for (size_t i = 0; i < n && ok_; ++i) { K key{}; one(key); one(v[key]); }
    }

    std::vector<uint8_t>* out_ = nullptr;
    const uint8_t* at_ = nullptr; const uint8_t* end_ = nullptr;
    bool ok_ = true;
    uint32_t shape_ = 2166136261u;
};

// ---- the files

struct StateInfo {
    uint32_t version = 0, programCrc = 0;
    std::string game;                             // its number (SLUS-...)
    uint64_t vblanks = 0;                         // how long it had been running
    uint64_t size = 0;                            // of the state, unpacked
};
// Packs a state and writes it (to a temporary file first, so that a full disk or a crash never leaves half a
// state where a good one was). Needs nothing of the machine: can run on any thread.
bool writeStateFile(const std::string& path, const StateInfo& info, const std::vector<uint8_t>& state, std::string* error);
bool readStateInfo(const std::string& path, StateInfo* info);
bool readStateFile(const std::string& path, StateInfo* info, std::vector<uint8_t>* state, std::string* error);

} // namespace ps2
