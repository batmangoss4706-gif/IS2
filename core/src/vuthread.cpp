// The VU1 thread. VIF1 (and the VU1 microprograms it starts) and PATH3 feed the GS
// front end; none of that needs the EE once the data is handed over, so it runs on
// its own thread while the EE goes on with the game. DMA data is copied into a queue
// (the game may reuse its buffers as soon as the transfer "completes"), events the
// VU1 side raises (GS SIGNAL/FINISH, VIF interrupts) are passed back to the EE thread,
// and the EE waits for the queue to drain only where it looks at that hardware
// (vblank readout, GS_CSR, direct VU1 memory access, resets).
#include <chrono>
#include <cstdlib>
#include <cstring>
#include "ps2core/system.h"
#include "ps2core/workpool.h"

namespace ps2 {

namespace {
thread_local bool tOnVuThread = false, tOnGsThread = false;
constexpr int kDisplayMarker = 0x10;                 // gq "path" for a vblank display marker
}

bool System::onWorkerThread() { return tOnVuThread || tOnGsThread; }
bool System::onGsThread() { return tOnGsThread; }

bool System::onVuThread() { return tOnVuThread; }

System::~System() { setVuThread(false); }

void System::setVuThread(bool on) {
    if (on == vuThreadOn_) return;
    if (on) {
        vqQuit_ = gqQuit_ = false;
        vuThreadOn_ = true;
        gsThread_ = std::thread([this] { gsThreadLoop(); });
        vuThread_ = std::thread([this] { vuThreadLoop(); });
        return;
    }
    vuSync();
    { std::lock_guard<std::mutex> lk(vqMutex_); vqQuit_ = true; }
    vqWake_.notify_all();
    if (vuThread_.joinable()) vuThread_.join();
    { std::lock_guard<std::mutex> lk(gqMutex_); gqQuit_ = true; }
    gqWake_.notify_all();
    if (gsThread_.joinable()) gsThread_.join();
    vuThreadOn_ = false;
    applyVuEvents();
}

void System::gqPush(int path, const uint64_t* q, size_t count) {
    const size_t at = gqPending_.size(), bytes = count * 16;
    gqPending_.resize(at + 5 + bytes);
    gqPending_[at] = static_cast<uint8_t>(path);
    const uint32_t c = static_cast<uint32_t>(count);
    std::memcpy(&gqPending_[at + 1], &c, 4);
    std::memcpy(&gqPending_[at + 5], q, bytes);
    if (gqPending_.size() >= (128u << 10)) gqPublish();
}

void System::gqPublish() {
    if (gqPending_.empty()) return;
    {
        std::unique_lock<std::mutex> lk(gqMutex_);
        if (gq_.size() >= kMaxGq) gqDone_.wait(lk, [&] { return gq_.size() < kMaxGq; });
        ++chunksOut_;
        gq_.push_back(std::move(gqPending_));
    }
    gqPending_ = std::vector<uint8_t>();
    gqPending_.reserve(128u << 10);
    gqWake_.notify_one();
}

void System::gsSync() {
    // The producer (VU1 thread) is idle here, so its unpublished packets can be sent on.
    gqPublish();
    std::unique_lock<std::mutex> lk(gqMutex_);
    gqDone_.wait(lk, [&] { return gq_.empty() && !gqBusy_; });
}

void System::gsThreadLoop() {
    tOnGsThread = true;
    promoteThread(kGsThread);
    std::unique_lock<std::mutex> lk(gqMutex_);
    for (;;) {
        gqWake_.wait(lk, [&] { return gqQuit_ || !gq_.empty(); });
        if (gq_.empty() && gqQuit_) return;
        std::vector<uint8_t> chunk = std::move(gq_.front());
        gq_.pop_front();
        gqBusy_ = true;
        lk.unlock();
        tickThread();
        size_t p = 0;
        while (p + 5 <= chunk.size()) {
            const int path = chunk[p];
            uint32_t count; std::memcpy(&count, &chunk[p + 1], 4);
            if (path == kDisplayMarker) gsDisplayMarker(reinterpret_cast<const uint64_t*>(&chunk[p + 5]));
            else gifPath(reinterpret_cast<const uint64_t*>(&chunk[p + 5]), count, path);
            p += 5 + count * 16ull;
        }
        lk.lock();
        chunksOut_.fetch_sub(1, std::memory_order_release);
        gqBusy_ = false;
        if (gq_.empty() || gq_.size() == kMaxGq - 1) gqDone_.notify_all();
    }
}

void System::vif1Data(const uint32_t* w, size_t count) {
    if (!vuThreadOn_ || tOnVuThread) { vifData(1, w, count); return; }
    vqPush(1, w, static_cast<uint32_t>(count), static_cast<uint32_t>(count * 4));
}

void System::path3Data(const uint64_t* q, size_t count) {
    if (!vuThreadOn_ || tOnVuThread) { path3Arrive(q, count); return; }
    vqPush(2, q, static_cast<uint32_t>(count), static_cast<uint32_t>(count * 16));
}

void System::vqPush(uint8_t kind, const void* data, uint32_t count, uint32_t bytes) {
    const size_t at = vqPending_.size();
    vqPending_.resize(at + 5 + bytes);
    vqPending_[at] = kind;
    std::memcpy(&vqPending_[at + 1], &count, 4);
    std::memcpy(&vqPending_[at + 5], data, bytes);
    if (vqPending_.size() >= (256u << 10)) vqPublish();
}

void System::vqPublish() {
    if (vqPending_.empty()) return;
    {
        // A program that sends drawing faster than it can be drawn has to wait at some point.
        std::unique_lock<std::mutex> lk(vqMutex_);
        if (vq_.size() >= kMaxVq) vqDone_.wait(lk, [&] { return vq_.size() < kMaxVq; });
        ++chunksOut_;
        vq_.push_back(std::move(vqPending_));
    }
    vqPending_ = std::vector<uint8_t>();
    vqPending_.reserve(256u << 10);
    vqWake_.notify_one();
}

void System::vuSync(int reason) {
    if (!vuThreadOn_ || onWorkerThread()) return;
    // Nothing under way: programs that wait by reading GS_CSR come here a hundred thousand times a second.
    if (vqPending_.empty() && !chunksOut_.load(std::memory_order_acquire)) {
        if (vqIntc_.load(std::memory_order_relaxed) | vqCsr_.load(std::memory_order_relaxed)) applyVuEvents();
        return;
    }
    vqPublish();
    const auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(vqMutex_);
    vqDone_.wait(lk, [&] { return vq_.empty() && !vqBusy_; });
    lk.unlock();
    gsSync();                                            // ...and the GS thread after it
    const double w = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    addTime(hostWait_, w);
    ++vuSyncs[reason & 7]; vuSyncWait[reason & 7] += w;
    applyVuEvents();
}

void System::vuShowFrame(const uint64_t* priv) {
    gs_.noteShown(priv);
    // (a flip to a picture drawn some time ago counts too: a still screen after a loading screen)
    const bool fresh = !skipFrontStale_ && gs_.displayChanged(priv);
    // The picture queued at an earlier vblank should be drawn by now: hand it over. (Wait
    // for it only if there is another one to read out.)
    std::vector<uint32_t> pic;
    uint32_t w = 0, h = 0;
    { std::lock_guard<std::mutex> lock(fbMutex_); if (!fbSpare_.empty()) { pic = std::move(fbSpare_.back()); fbSpare_.pop_back(); } }
    if (gs_.takeDisplay(pic, w, h, fresh)) {
        std::lock_guard<std::mutex> lk(fbMutex_);
        if (fbNext_.size() >= 3) { fbSpare_.push_back(std::move(fbNext_.front().px)); fbNext_.pop_front(); ++picturesLost; }
        fbNext_.push_back({std::move(pic), w, h});
        fbNextReady_.store(static_cast<uint32_t>(fbNext_.size()), std::memory_order_release);
    }
    if (!fresh) return;
    gs_.drewSinceRead = false;
    gs_.queueDisplay(priv);
}

// A vblank, in drawing order: everything the game sent before it has reached the GS.
void System::gsDisplayMarker(const uint64_t* priv) {
    // Frame skip, one whole game frame at a time. A game frame spans every vblank between
    // two display flips (MC3 draws one over two vblanks), so the choice is only made at a
    // flip; toggling at every vblank skipped half of each frame, which made cars flicker.
    // While a skipped frame is the one on screen, the display isn't read (it would show a
    // stale picture); the last good picture stays up instead.
    const uint32_t fbp = static_cast<uint32_t>(priv[7] & 0x1FF);   // DISPFB1.FBP
    const bool flip = fbp != skipFbp_;
    skipFbp_ = fbp;
    if (!frameSkip_) { gs_.skipDraw = false; skipFrontStale_ = false; skipSince_ = 0; }
    else if (flip) {
        skipFrontStale_ = gs_.skipDraw;                // the buffer now shown wasn't drawn
        gs_.skipDraw = !gs_.skipDraw && gs_.primAttempts != 0;
        skipSince_ = 0;
    } else if (gs_.skipDraw && ++skipSince_ > 4) {
        gs_.skipDraw = false; skipFrontStale_ = false; // no flips (single-buffered screen): stop
    }
    gs_.primAttempts = 0;
    vuShowFrame(priv);
    { std::lock_guard<std::mutex> lk(dispMutex_); dispDone_.fetch_add(1); }
    dispCv_.notify_all();
}

void System::takeAsyncFrame() {
    if (!fbNextReady_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(fbMutex_);
    if (fbNext_.empty()) return;
    // A queue that never empties (a game with a new picture every vblank) would only be a
    // delay: after half a second, one is left out.
    fbBacklog_ = fbNext_.size() > 1 ? fbBacklog_ + 1 : 0;
    if (fbBacklog_ >= 30) { fbBacklog_ = 0; fbNext_.pop_front(); ++picturesLost; }
    fb_.swap(fbNext_.front().px); fbW_ = fbNext_.front().w; fbH_ = fbNext_.front().h;
    if (fbSpare_.size() < 4) fbSpare_.push_back(std::move(fbNext_.front().px));
    fbNext_.pop_front();
    fbNextReady_.store(static_cast<uint32_t>(fbNext_.size()), std::memory_order_relaxed);
    ++frames_;
    ++gsFramesShown_;
}

void System::applyVuEvents() {
    const uint32_t intc = vqIntc_.exchange(0), csr = vqCsr_.exchange(0);
    intcStat_ |= intc;
    if (csr & 1) { gsCsr_ |= 1; if (!(gsImr_ & (1u << 8))) intcStat_ |= 1; }
    if (csr & 2) { gsCsr_ |= 2; if (!(gsImr_ & (1u << 9))) intcStat_ |= 1; }
}

void System::vuThreadLoop() {
    tOnVuThread = true;
    promoteThread(kVuThread);
    std::unique_lock<std::mutex> lk(vqMutex_);
    for (;;) {
        vqWake_.wait(lk, [&] { return vqQuit_ || !vq_.empty(); });
        if (vq_.empty() && vqQuit_) return;
        std::vector<uint8_t> chunk = std::move(vq_.front());
        vq_.pop_front();
        vqBusy_ = true;
        lk.unlock();
        tickThread();
        size_t p = 0;
        while (p + 5 <= chunk.size()) {
            const uint8_t kind = chunk[p];
            uint32_t count; std::memcpy(&count, &chunk[p + 1], 4);
            const uint8_t* d = &chunk[p + 5];
            if (kind == 1) { vifData(1, reinterpret_cast<const uint32_t*>(d), count); p += 5 + count * 4ull; }
            else if (kind == 2) { path3Arrive(reinterpret_cast<const uint64_t*>(d), count); p += 5 + count * 16ull; }
            else if (kind == 4) { p3ModeMasked_ = count != 0; if (!count && !p3Masked_) path3Release(true); p += 5; }
            else {                                       // display marker: handled on the GS thread, in order
                uint64_t priv[0x80]; std::memcpy(priv, d, sizeof priv);
                if (!p3Held_.empty() && ++p3Age_ > 6) { ++dmaStats_.path3Late; path3Release(true); }
                gqPush(kDisplayMarker, priv, sizeof priv / 16);
                p += 5 + sizeof priv;
            }
        }
        gqPublish();                                     // hand this chunk's GIF packets on
        lk.lock();
        chunksOut_.fetch_sub(1, std::memory_order_release);        // (after its GIF packets were counted)
        vqBusy_ = false;
        if (vq_.empty() || vq_.size() == kMaxVq - 1) vqDone_.notify_all();
    }
}

} // namespace ps2
