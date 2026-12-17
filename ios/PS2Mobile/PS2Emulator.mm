#import "PS2Emulator.h"
#import "CrashLog.h"
#include "ps2core/disc.h"
#include <mach/mach.h>
#import <AVFoundation/AVFoundation.h>
#include "ps2core/system.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

static NSString *ToNSString(const std::string &s) {
    NSString *str = [NSString stringWithUTF8String:s.c_str()];
    if (!str) str = [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSISOLatin1StringEncoding];
    return str ?: @"";
}

// Sound from the emulated SPU2 (48 kHz stereo) goes through this single-producer /
// single-consumer ring: the emulator thread writes, the audio render callback reads.
struct AudioRing {
    static constexpr size_t kSize = 48000 * 2 * 2;   // ~2 s of interleaved stereo
    std::vector<int16_t> data = std::vector<int16_t>(kSize);
    std::atomic<size_t> readPos{0}, writePos{0};
    void push(const std::vector<int16_t> &in) {
        size_t w = writePos.load(std::memory_order_relaxed);
        const size_t r = readPos.load(std::memory_order_acquire);
        for (int16_t s : in) {
            if (w - r >= kSize) break;               // full: drop the rest
            data[w % kSize] = s;
            ++w;
        }
        writePos.store(w, std::memory_order_release);
    }
    // Fills `frames` stereo frames. When the emulator runs below full speed the ring
    // drains; rather than alternating sound and silence (a harsh flicker), playback slows
    // down in proportion to how much is buffered, and fades out gently if it runs dry.
    double frac = 0.0;           // fractional read position between two stereo frames
    float lastL = 0, lastR = 0;  // for a short fade instead of a click on underrun
    void pull(float *left, float *right, size_t frames) {
        size_t r = readPos.load(std::memory_order_relaxed);
        const size_t w = writePos.load(std::memory_order_acquire);
        const double target = 48000 * 2 * 0.10;           // aim to keep ~100 ms queued
        double avail = static_cast<double>(w - r);
        double rate = avail >= target ? (avail > 4 * target ? 1.03 : 1.0)   // too far behind: catch up gently
                                      : std::max(0.35, avail / target);
        for (size_t i = 0; i < frames; ++i) {
            if (w - r >= 4) {
                const float l0 = data[r % kSize] / 32768.0f, r0 = data[(r + 1) % kSize] / 32768.0f;
                const float l1 = data[(r + 2) % kSize] / 32768.0f, r1 = data[(r + 3) % kSize] / 32768.0f;
                const float t = static_cast<float>(frac);
                lastL = left[i] = l0 + (l1 - l0) * t;
                lastR = right[i] = r0 + (r1 - r0) * t;
                frac += rate;
                while (frac >= 1.0 && w - r >= 4) { frac -= 1.0; r += 2; }
            } else {
                lastL *= 0.995f; lastR *= 0.995f;            // ~5 ms fade to silence
                left[i] = lastL; right[i] = lastR;
            }
        }
        readPos.store(r, std::memory_order_release);
    }
};

@implementation PS2Emulator {
    std::unique_ptr<ps2::System> _sys;
    std::shared_ptr<AudioRing> _audio;
    AVAudioEngine *_engine;
    std::atomic<bool> _stopFlag;
    std::atomic<double> _mips, _fps, _speed;
    std::atomic<double> _pEe, _pVu, _pGs, _pIop, _pWait;
    NSThread *_thread;
    std::mutex _cardMutex;
    std::vector<std::pair<int, std::string>> _cardRequests;   // applied between frames
    NSString *_cardFolder;
    BOOL _gpuFailed;
}

- (instancetype)init {
    if ((self = [super init])) {
        self.analog = 0x80808080u;   // sticks centred
        _sys = std::make_unique<ps2::System>();
        // Memory card saves live in the app's Documents folder (visible in the Files app).
        NSString *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
        _cardFolder = [(docs ?: NSTemporaryDirectory()) stringByAppendingPathComponent:@"memcards"];
        [[NSFileManager defaultManager] createDirectoryAtPath:_cardFolder withIntermediateDirectories:YES attributes:nil error:nil];
        _sys->memcards.root = std::string(_cardFolder.fileSystemRepresentation);
        _sys->memcards.insert(0, "");
        _sys->memcards.insert(1, "");
        _stopFlag = false;
        _mips = 0.0; _fps = 0.0; _speed = 0.0;
        self.multithreadedVU = YES;
        self.eeCycleRate = 2.0;
        self.gpuRenderer = YES;
        self.eeBlocks = NO;
        self.vuLag = YES;
        __weak PS2Emulator *weakSelf = self;
        _sys->onLog = [weakSelf](const std::string &s) {
            CrashLogNote(s.c_str());
            CrashLogAppend(s.c_str());
            NSString *text = ToNSString(s);
            dispatch_async(dispatch_get_main_queue(), ^{
                PS2Emulator *strongSelf = weakSelf;
                if (strongSelf.logHandler) strongSelf.logHandler(text);
            });
        };
    }
    return self;
}

- (void)dealloc {
    _stopFlag = true;
}

- (double)mips { return _mips.load(); }
- (double)fps { return _fps.load(); }
- (double)speedPercent { return _speed.load(); }
- (NSString *)breakdown {
    return [NSString stringWithFormat:@"CPU %.0f%% (EE %.0f IOP %.0f wait %.0f) · VU %.0f%% (VU1 %.0f GS %.0f%@)",
            _pEe.load() + _pIop.load() + _pWait.load(), _pEe.load(), _pIop.load(), _pWait.load(),
            _pVu.load() + _pGs.load(), _pVu.load(), _pGs.load(), _gpuActive ? @" Metal" : @""];
}
- (NSString *)memoryCardFolder { return _cardFolder; }

- (void)insertMemoryCard:(NSString *)name intoSlot:(int)slot {
    std::string folder = name.length ? std::string(name.UTF8String) : std::string();
    if (!folder.empty())
        [[NSFileManager defaultManager] createDirectoryAtPath:[_cardFolder stringByAppendingPathComponent:name]
                                  withIntermediateDirectories:YES attributes:nil error:nil];
    if (!self.running) { _sys->memcards.insert(slot & 1, folder); return; }
    std::lock_guard<std::mutex> lock(_cardMutex);
    _cardRequests.emplace_back(slot & 1, folder);
}

- (BOOL)isRunning { return _thread != nil && !_thread.finished; }

- (BOOL)loadBIOSData:(NSData *)data {
    [self stop];
    const uint8_t *p = static_cast<const uint8_t *>(data.bytes);
    return _sys->loadBios(std::vector<uint8_t>(p, p + data.length));
}

- (BOOL)loadELFData:(NSData *)data error:(NSError **)error {
    [self stop];
    const uint8_t *p = static_cast<const uint8_t *>(data.bytes);
    std::vector<uint8_t> bytes(p, p + data.length);
    std::string why;
    if (!_sys->loadElf(bytes, &why)) {
        if (error) {
            *error = [NSError errorWithDomain:@"PS2Emulator" code:1
                                     userInfo:@{NSLocalizedDescriptionKey: ToNSString(why)}];
        }
        return NO;
    }
    return YES;
}

+ (NSDictionary<NSString *, NSString *> *)inspectDiscAtPath:(NSString *)path error:(NSError **)error {
    auto fail = [&](const std::string &why) -> NSDictionary<NSString *, NSString *> * {
        if (error) *error = [NSError errorWithDomain:@"PS2Mobile" code:2
                                            userInfo:@{NSLocalizedDescriptionKey: [NSString stringWithUTF8String:why.c_str()]}];
        return nil;
    };
    ps2::Disc disc;
    std::string why;
    if (!disc.open(path.fileSystemRepresentation, &why)) return fail(why);
    ps2::Iso9660 iso(disc);
    if (!iso.mount(&why)) return fail(why);
    ps2::DiscFile cnf;
    if (!iso.find("SYSTEM.CNF", &cnf)) return fail("no SYSTEM.CNF on this disc, so it isn't a PlayStation game disc");
    std::vector<uint8_t> data;
    if (!iso.readFile(cnf, &data, 64 * 1024)) return fail("couldn't read SYSTEM.CNF");
    ps2::BootInfo info;
    if (!ps2::parseSystemCnf(std::string(data.begin(), data.end()), &info)) return fail("SYSTEM.CNF has no boot line");
    return @{
        @"gameID": [NSString stringWithUTF8String:info.gameId.c_str()] ?: @"",
        @"volume": [NSString stringWithUTF8String:iso.volumeId().c_str()] ?: @"",
        @"platform": info.isPs2 ? @"PS2" : @"PS1",
    };
}

- (BOOL)bootDiscAtPath:(NSString *)path error:(NSError **)error {
    [self stop];
    std::string why;
    {
        NSDictionary *attrs = [[NSFileManager defaultManager] attributesOfItemAtPath:path error:nil];
        char b[1400];
        snprintf(b, sizeof b, "\n=== booting disc: %s (%.2f GB) ===\n", path.fileSystemRepresentation,
                 [attrs fileSize] / 1073741824.0);
        CrashLogAppend(b);
    }
    if (!_sys->bootDisc(path.fileSystemRepresentation, &why)) {
        CrashLogAppend(("boot failed: " + why + "\n").c_str());
        if (error) {
            *error = [NSError errorWithDomain:@"PS2Emulator" code:2
                                     userInfo:@{NSLocalizedDescriptionKey: ToNSString(why)}];
        }
        return NO;
    }
    return YES;
}

- (NSString *)gameID {
    const std::string &gid = _sys->bootInfo().gameId;
    return gid.empty() ? nil : ToNSString(gid);
}

- (void)startAudio {
    if (_engine) return;
    _audio = std::make_shared<AudioRing>();
    [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryPlayback error:nil];
    [[AVAudioSession sharedInstance] setActive:YES error:nil];
    _engine = [[AVAudioEngine alloc] init];
    AVAudioFormat *fmt = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:48000 channels:2];
    std::shared_ptr<AudioRing> ring = _audio;
    AVAudioSourceNode *node = [[AVAudioSourceNode alloc] initWithFormat:fmt
        renderBlock:^OSStatus(BOOL *isSilence, const AudioTimeStamp *ts, AVAudioFrameCount frames, AudioBufferList *out) {
            float *l = (float *)out->mBuffers[0].mData;
            float *r = out->mNumberBuffers > 1 ? (float *)out->mBuffers[1].mData : l;
            ring->pull(l, r, frames);
            return noErr;
        }];
    [_engine attachNode:node];
    [_engine connect:node to:_engine.mainMixerNode format:fmt];
    NSError *err = nil;
    if (![_engine startAndReturnError:&err]) { _engine = nil; }
}

- (void)start {
    if (self.running) return;
    [self startAudio];
    _stopFlag = false;
    _thread = [[NSThread alloc] initWithTarget:self selector:@selector(runLoop) object:nil];
    _thread.name = @"PS2 Emotion Engine";
    _thread.qualityOfService = NSQualityOfServiceUserInteractive;
    [_thread start];
}

- (void)stop {
    _stopFlag = true;
    while (_thread && !_thread.finished) usleep(1000);
    _thread = nil;
}

- (void)runLoop {
    using Clock = std::chrono::steady_clock;
    const auto frameTime = std::chrono::microseconds(16667); // 60 Hz
    auto nextFrame = Clock::now();
    auto statTime = Clock::now();
    uint64_t statCount = _sys->instructionCount();
    uint64_t shownFrames = _sys->framesPresented();
    uint64_t statFrames = shownFrames, statVblanks = _sys->vblankCount();
    auto statHost = _sys->hostTimes();
    unsigned sessionTick = 0;
    std::string lastCfg;
    double busy = 0;                                   // seconds spent emulating (not sleeping) since the last report

    while (!_stopFlag) {
        @autoreleasepool {
            {
                std::lock_guard<std::mutex> lock(_cardMutex);
                for (auto &req : _cardRequests) _sys->memcards.insert(req.first, req.second);
                _cardRequests.clear();
            }
            {
                // Record each settings change in the session log.
                char cfg[200];
                snprintf(cfg, sizeof cfg, "[settings] VU thread %s | EE %.1fx | frame skip %s | EE blocks %s | GPU %s | frame overlap %s\n",
                         self.multithreadedVU ? "on" : "off", self.eeCycleRate, self.frameSkip ? "on" : "off",
                         self.eeBlocks ? "on" : "off", self.gpuRenderer ? "on" : "off", self.vuLag ? "on" : "off");
                if (lastCfg != cfg) { lastCfg = cfg; CrashLogAppend(cfg); }
            }
            if (_sys->vuThreadOn() != (bool)self.multithreadedVU) _sys->setVuThread(self.multithreadedVU);
            if (_sys->eeCycleRate() != self.eeCycleRate) _sys->setEeCycleRate(self.eeCycleRate);
            _sys->setFrameSkip(self.frameSkip);
            if (_sys->eeBlocks() != (bool)self.eeBlocks) _sys->setEeBlocks(self.eeBlocks);
            if (_sys->vuLag() != (bool)self.vuLag) _sys->setVuLag(self.vuLag);
            if (self.gpuRenderer && !_sys->gpuOn() && !_gpuFailed) {
                std::string why;
                if (!_sys->setGpu(true, &why)) {
                    _gpuFailed = YES;                           // don't retry every frame
                    NSString *msg = [NSString stringWithFormat:@"GPU drawing unavailable: %s\n", why.c_str()];
                    dispatch_async(dispatch_get_main_queue(), ^{ if (self.logHandler) self.logHandler(msg); });
                }
            }
            if (!self.gpuRenderer) {
                if (_sys->gpuOn()) _sys->setGpu(false);
                _gpuFailed = NO;
            }
            _gpuActive = _sys->gpuOn();
            _sys->padState = self.buttons;
            _sys->padAnalog = self.analog;
            const auto runStart = Clock::now();
            ps2::StopReason r = _sys->runFrame();
            busy += std::chrono::duration<double>(Clock::now() - runStart).count();
            if (_audio) _audio->push(_sys->takeAudio());
            // A new picture: from a homebrew "present" call or read out of the GS at vblank.
            if (_sys->framesPresented() != shownFrames) {
                shownFrames = _sys->framesPresented();
                [self deliverFrame];
            }

            if (_sys->halted()) {
                NSString *reason = r == ps2::StopReason::Exit ? @"Program exited."
                                                              : ToNSString(_sys->lastError());
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (self.stoppedHandler) self.stoppedHandler(reason);
                });
                break;
            }

            auto now = Clock::now();
            double secs = std::chrono::duration<double>(now - statTime).count();
            if (secs >= 1.0) {
                uint64_t count = _sys->instructionCount();
                _mips = (count - statCount) / secs / 1e6;
                statCount = count;
                const uint64_t frames = _sys->framesPresented(), vbl = _sys->vblankCount();
                _fps = (frames - statFrames) / secs;
                _speed = (vbl - statVblanks) / secs / 59.94 * 100.0;
                statFrames = frames;
                statVblanks = vbl;
                statTime = now;
                const auto ht = _sys->hostTimes();
                // Per thread, as a share of wall time: the EE thread (EE, IOP, waiting for
                // the VU thread) and the VU thread (VU1, GS front end).
                const double gs = ht.gs - statHost.gs, vu = ht.vu1 - statHost.vu1, iop = ht.iop - statHost.iop;
                const double wait = ht.wait - statHost.wait;
                _pGs = 100 * gs / secs; _pVu = 100 * vu / secs; _pIop = 100 * iop / secs; _pWait = 100 * wait / secs;
                const double eeOnly = _sys->vuThreadOn() ? busy - iop - wait : busy - iop - gs - vu;
                _pEe = std::max(0.0, 100 * eeOnly / secs);
                statHost = ht;
                busy = 0;
                // What the crash and session logs report (Documents/CrashLogs).
                char status[2048];
                snprintf(status, sizeof status,
                         "game %s | vblank %llu | frames %llu | %.1f fps | speed %.0f%% | EE pc %08x | GPU %s | EE blocks %s | EE %.0f%% VU1 %.0f%% GS %.0f%% IOP %.0f%%\n%s",
                         _sys->bootInfo().gameId.c_str(), (unsigned long long)vbl, (unsigned long long)frames, _fps.load(), _speed.load(),
                         _sys->cpu().pc, _sys->gpuOn() ? "on" : "off", _sys->eeBlocks() ? "on" : "off",
                         _pEe.load(), _pVu.load(), _pGs.load(), _pIop.load(), _sys->dmaSummary().c_str());
                // Memory the app is charged for (what iOS kills apps over).
                task_vm_info_data_t vm{}; mach_msg_type_number_t vmCount = TASK_VM_INFO_COUNT;
                const double footMb = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &vmCount) == KERN_SUCCESS
                    ? vm.phys_footprint / 1048576.0 : -1.0;
                const std::string dbg = _sys->debugState() + "\n" + _sys->gsTimingSummary();
                char mem[64]; snprintf(mem, sizeof mem, " | memory %.0f MB", footMb);
                std::string full = std::string(status) + "\nstate: " + dbg + mem;
                CrashLogSetStatus(full.c_str());
                std::string line = "[status] " + std::string(status) + "\n[status] state: " + dbg + mem + "\n";
                CrashLogAppend(line.c_str());
                if (++sessionTick % 2 == 0) CrashLogWriteSession();
            }

            // Keep to real time: pace on the program's own frames if it presents them,
            // otherwise on the emulated 60 Hz vertical blank.
            bool frameDone = r == ps2::StopReason::Present ||
                             (r == ps2::StopReason::VBlank && !_sys->usesHostPresent());
            if (frameDone) {
                nextFrame += frameTime;
                if (nextFrame > now) std::this_thread::sleep_until(nextFrame);
                else nextFrame = now;
            }
        }
    }
}

- (void)deliverFrame {
    const std::vector<uint32_t> &fb = _sys->framebuffer();
    const size_t w = _sys->frameWidth(), h = _sys->frameHeight();
    if (!w || !h) return;

    CFDataRef data = CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(fb.data()), fb.size() * 4);
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate(w, h, 8, 32, w * 4, space,
                                     static_cast<CGBitmapInfo>(kCGBitmapByteOrderDefault) |
                                         static_cast<CGBitmapInfo>(kCGImageAlphaNoneSkipLast),
                                     provider, nullptr, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(data);
    if (!image) return;

    dispatch_async(dispatch_get_main_queue(), ^{
        if (self.frameHandler) self.frameHandler(image);
        CGImageRelease(image);
    });
}

@end
