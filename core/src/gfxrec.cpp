// Graphics recordings: a snapshot of VU1 memory and registers, VIF1 state and the
// whole GS, followed by every VIF1 word, PATH3 quadword and GS display-register write
// of the recorded frames. Played back on its own, it reproduces the frames exactly
// without the EE, IOP or disc, which makes the GS and VU1 easy to time and tune.
#include <chrono>
#include <cstring>
#include <cstdlib>
#include "ps2core/system.h"

namespace ps2 {

namespace {
const char kMagic[8] = {'P', 'S', '2', 'G', 'F', 'X', '0', '1'};
enum : uint8_t { kEvVif1 = 1, kEvPath3 = 2, kEvPriv = 3, kEvFrame = 4 };
template <typename T> void put(std::string& o, const T& v) { o.append(reinterpret_cast<const char*>(&v), sizeof v); }
template <typename T> bool get(const char*& p, const char* end, T& v) {
    if (end - p < static_cast<std::ptrdiff_t>(sizeof v)) return false;
    std::memcpy(&v, p, sizeof v); p += sizeof v; return true;
}
}

void System::gfxEvent(uint8_t type, const void* data, uint32_t count, uint32_t bytes) {
    if (!gfxRec_) return;
    gfxRec_->put(static_cast<char>(type));
    gfxRec_->write(reinterpret_cast<const char*>(&count), 4);
    if (bytes) gfxRec_->write(reinterpret_cast<const char*>(data), bytes);
}

// Called at each vblank: starts, marks or ends the recording.
void System::gfxRecordFrame() {
    if (gfxRecPath_.empty()) return;
    if (gfxTrigSprites_) {                               // waiting for a busy scene
        if (vblanks_ % 8) return;
        const uint64_t n = gs_.stats.primsByType[6], d = n - gfxTrigLast_;
        gfxTrigLast_ = n;
        if (d <= gfxTrigSprites_ * 4) return;
        gfxTrigSprites_ = 0; gfxRecFrom_ = vblanks_; gfxRecTo_ = vblanks_ + gfxTrigCount_;
    }
    if (vuThreadOn_) setVuThread(false);                 // recordings are written from one thread
    if (gfxRec_) {
        gfxEvent(kEvFrame, nullptr, 0, 0);
        if (vblanks_ >= gfxRecTo_) { gfxRec_.reset(); gfxRecPath_.clear(); gfxRecDone_ = true; emit("[gfx] recording finished\n"); }
        return;
    }
    if (vblanks_ < gfxRecFrom_) return;
    gfxRec_ = std::make_unique<std::ofstream>(gfxRecPath_, std::ios::binary);
    if (!*gfxRec_) { gfxRec_.reset(); gfxRecPath_.clear(); return; }
    if (!vu1_) setupVu1();
    gs_.flush();
    std::string s(kMagic, 8);
    s.append(reinterpret_cast<const char*>(bus_.vu1Code.data()), 16384);
    s.append(reinterpret_cast<const char*>(bus_.vu1Data.data()), 16384);
    vu1_->saveState(s);
    const Vif& v = vif_[1];
    put(s, v.code); put(s, v.need);
    put(s, static_cast<uint32_t>(v.buf.size()));
    s.append(reinterpret_cast<const char*>(v.buf.data()), v.buf.size() * 4);
    put(s, v.cycle); put(s, v.mode); put(s, v.mask); put(s, v.row); put(s, v.col);
    put(s, v.base); put(s, v.offset); put(s, v.tops); put(s, v.top); put(s, v.itops); put(s, v.itop); put(s, v.mark); put(s, v.dbf);
    put(s, gsPriv_);
    gs_.saveState(s);
    const uint64_t len = s.size();
    gfxRec_->write(reinterpret_cast<const char*>(&len), 8);
    gfxRec_->write(s.data(), static_cast<std::streamsize>(s.size()));
    emit("[gfx] recording started\n");
}

bool System::replayGfx(const std::string& path, const std::function<void(uint64_t)>& onFrame, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "can't open " + path; return false; }
    f.seekg(0, std::ios::end);
    std::string data(static_cast<size_t>(f.tellg()), '\0');
    f.seekg(0);
    f.read(data.data(), static_cast<std::streamsize>(data.size()));
    const char* p = data.data();
    const char* end = p + data.size();
    uint64_t len = 0;
    if (data.size() < 16 || std::memcmp(p + 8, kMagic, 8) != 0) { if (err) *err = "not a graphics recording"; return false; }
    std::memcpy(&len, p, 8);
    p += 16;
    const char* snapEnd = p - 8 + len;
    if (snapEnd > end || end - p < 32768) { if (err) *err = "truncated snapshot"; return false; }
    resetDma();
    std::memcpy(bus_.vu1Code.data(), p, 16384); p += 16384;
    if (vu1_) vu1_->codeChanged();
    std::memcpy(bus_.vu1Data.data(), p, 16384); p += 16384;
    setupVu1();
    Vif& v = vif_[1];
    uint32_t bufSize = 0;
    bool ok = vu1_->loadState(p, snapEnd) && get(p, snapEnd, v.code) && get(p, snapEnd, v.need) && get(p, snapEnd, bufSize);
    if (ok && static_cast<size_t>(snapEnd - p) >= bufSize * 4ull) {
        v.buf.assign(reinterpret_cast<const uint32_t*>(p), reinterpret_cast<const uint32_t*>(p) + bufSize);
        p += bufSize * 4;
    } else ok = false;
    ok = ok && get(p, snapEnd, v.cycle) && get(p, snapEnd, v.mode) && get(p, snapEnd, v.mask) && get(p, snapEnd, v.row) &&
         get(p, snapEnd, v.col) && get(p, snapEnd, v.base) && get(p, snapEnd, v.offset) && get(p, snapEnd, v.tops) &&
         get(p, snapEnd, v.top) && get(p, snapEnd, v.itops) && get(p, snapEnd, v.itop) && get(p, snapEnd, v.mark) &&
         get(p, snapEnd, v.dbf) && get(p, snapEnd, gsPriv_) && gs_.loadState(p, snapEnd);
    if (!ok) { if (err) *err = "bad snapshot"; return false; }
    p = snapEnd;
    uint64_t frame = 0;
    std::vector<uint8_t> buf;
    // PS2_REPLAY_LAG=1: through the worker threads with a frame of slack, as a running game
    // does it (for timing). Otherwise each vblank is finished before the next begins.
    const char* lagEnv = std::getenv("PS2_REPLAY_LAG");
    const double eeMs = std::getenv("PS2_REPLAY_EE") ? std::atof(std::getenv("PS2_REPLAY_EE")) : 0;   // stands in for the game's own work per vblank
    const bool lag = lagEnv && lagEnv[0] == '1' && vuThreadOn_;
    while (p + 5 <= end) {
        const uint8_t type = static_cast<uint8_t>(*p++);
        uint32_t count; std::memcpy(&count, p, 4); p += 4;
        size_t bytes = 0;
        if (type == kEvVif1) bytes = count * 4ull;
        else if (type == kEvPath3) bytes = count * 16ull;
        else if (type == kEvPriv) bytes = 8;
        if (static_cast<size_t>(end - p) < bytes) break;
        buf.assign(p, p + bytes);
        p += bytes;
        switch (type) {
        case kEvVif1: if (lag) { vif1Data(reinterpret_cast<const uint32_t*>(buf.data()), count); break; } vifData(1, reinterpret_cast<const uint32_t*>(buf.data()), count); break;
        case kEvPath3: if (lag) { path3Data(reinterpret_cast<const uint64_t*>(buf.data()), count); break; } gifPath(reinterpret_cast<const uint64_t*>(buf.data()), count, 3); break;
        case kEvPriv: if (count < 0x80) std::memcpy(&gsPriv_[count], buf.data(), 8); break;
        case kEvFrame:
            if (lag) {
                if (eeMs > 0) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(eeMs));
                vqPush(3, gsPriv_, 0x80, sizeof gsPriv_);
                vqPublish();
                ++dispSent_;
                {
                    std::unique_lock<std::mutex> lk(dispMutex_);
                    dispCv_.wait(lk, [&] { return dispDone_.load(std::memory_order_acquire) + vuLagDepth_ >= dispSent_; });
                }
                applyVuEvents();
                takeAsyncFrame();
                if (onFrame) onFrame(++frame);
                break;
            }
            vuSync();                                               // the worker threads finish the frame first
            gs_.drewSinceRead = true; gs_.forgetDisplay();                               // show every frame, drawn or not
            showGsFrame();
            if (onFrame) onFrame(++frame);
            if (const char* lim = std::getenv("PS2_REPLAY_FRAMES"); lim && frame >= std::strtoull(lim, nullptr, 10)) return true;
            break;
        default: if (err) *err = "bad event"; return false;
        }
    }
    return true;
}

} // namespace ps2
