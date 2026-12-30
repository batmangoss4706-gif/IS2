#import "PS2Emulator.h"
#import "CrashLog.h"
#include "ps2core/achievements.h"
#include "ps2core/disc.h"
#include "ps2core/packed.h"
#include "ps2core/mods.h"
#include <mach/mach.h>
#include <mach/mach_time.h>
#import <AVFoundation/AVFoundation.h>
#include "ps2core/system.h"
#include "ps2core/audio_ring.h"
#include "ps2core/workpool.h"
#include "ps2core/easing.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// How fast the core this thread is on runs right now, in MHz: a chain of multiply-adds, three
// cycles each, takes about 25 microseconds. Shows a slowed-down chip or a small core in the log.
static double CoreMHz(void) {
    uint64_t x = mach_absolute_time() | 1;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 32768; ++i) { x = x * 0x9E3779B97F4A7C15ull + 0x1234567ull; __asm__ volatile("" : "+r"(x)); }
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return s > 0 ? 32768 * 3 / s / 1e6 : 0;
}

// The priority iOS gives this thread at the moment (46 unless it took some away).
static int CurrentPriority(void) {
    thread_extended_info_data_t info{};
    mach_msg_type_number_t count = THREAD_EXTENDED_INFO_COUNT;
    const mach_port_t self = mach_thread_self();
    const kern_return_t r = thread_info(self, THREAD_EXTENDED_INFO, (thread_info_t)&info, &count);
    mach_port_deallocate(mach_task_self(), self);
    return r == KERN_SUCCESS ? (int)info.pth_curpri : -1;
}

// What each of the app's threads used of a core since the last call, the busiest first: "drawing 41 ee 23...".
// (The rest of the status line only knows the emulator's own clocks. What cost the most in Budokai
// Tenkaichi 3 was a thread that none of them looked at.)
static std::string ThreadLoads(double secs, double *drawing) {
    static std::unordered_map<uint64_t, double> before;
    std::unordered_map<uint64_t, double> now;
    std::vector<std::pair<double, std::string>> loads;
    thread_act_array_t list = nullptr; mach_msg_type_number_t n = 0;
    if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return "";
    for (mach_msg_type_number_t i = 0; i < n; ++i) {
        thread_basic_info_data_t b{}; mach_msg_type_number_t bn = THREAD_BASIC_INFO_COUNT;
        thread_identifier_info_data_t d{}; mach_msg_type_number_t dn = THREAD_IDENTIFIER_INFO_COUNT;
        if (thread_info(list[i], THREAD_BASIC_INFO, (thread_info_t)&b, &bn) == KERN_SUCCESS &&
            thread_info(list[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&d, &dn) == KERN_SUCCESS) {
            const double t = b.user_time.seconds + b.system_time.seconds + (b.user_time.microseconds + b.system_time.microseconds) * 1e-6;
            now[d.thread_id] = t;
            const auto was = before.find(d.thread_id);
            const double share = 100 * (t - (was == before.end() ? t : was->second)) / secs;
            if (share >= 1) {
                thread_extended_info_data_t x{}; mach_msg_type_number_t xn = THREAD_EXTENDED_INFO_COUNT;
                const bool named = thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&x, &xn) == KERN_SUCCESS && x.pth_name[0];
                loads.emplace_back(share, i == 0 ? "main" : named ? std::string(x.pth_name, strnlen(x.pth_name, 24)) : "other");
            }
        }
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(thread_act_t));
    before.swap(now);
    *drawing = 0;
    for (const auto &l : loads) if (l.second == "drawing") *drawing = l.first;
    std::sort(loads.begin(), loads.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    std::string s;
    for (size_t k = 0; k < loads.size() && k < 9; ++k) { char b[60]; snprintf(b, sizeof b, " %s %.0f", loads[k].second.c_str(), loads[k].first); s += b; }
    return s;
}

static NSString *ToNSString(const std::string &s) {
    NSString *str = [NSString stringWithUTF8String:s.c_str()];
    if (!str) str = [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSISOLatin1StringEncoding];
    return str ?: @"";
}

// Sound ring buffer with smooth playback-rate control: see ps2core/audio_ring.h.
using ps2::AudioRing;

@implementation PS2Emulator {
    std::unique_ptr<ps2::System> _sys;
    std::shared_ptr<AudioRing> _audio;
    AVAudioEngine *_engine;
    std::atomic<bool> _stopFlag;
    std::atomic<uint32_t> _held[2], _tapped[2];  // by controller: buttons down now; pressed since the last vblank
    std::atomic<uint8_t> _pressure[2][16];
    uint32_t _motors[2];                         // what the motors were last told (the emulator's thread, or nobody runs)
    std::atomic<double> _mips, _fps, _speed;
    std::atomic<double> _pEe, _pVu, _pGs, _pIop, _pWait;
    NSThread *_thread;
    std::atomic<int> _pressLines;                // how many button changes are in the log for this game
    std::atomic<uint64_t> _shownVblank;
    std::mutex _cardMutex;
    std::vector<std::pair<int, std::string>> _cardRequests;   // applied between frames
    NSString *_cardFolder;
    BOOL _gpuFailed;
    BOOL _booted;                                // a game was loaded into this console
    BOOL _hadPicture;
    std::mutex _pictureMutex;                    // for the two below: the menu takes a copy
    size_t _lastW, _lastH;
    std::vector<uint32_t> _lastPicture;          // to tell new pictures from repeated ones
    uint64_t _newPictures;
    uint64_t _pictureVblank;                     // when the last new picture came
    double _vblanksPerPicture;                   // running average
}

- (instancetype)init {
    if ((self = [super init])) {
        self.analog = self.analog2 = 0x80808080u;   // sticks centred
        _display = [[GameDisplay alloc] initWithFrame:CGRectZero];
        // Memory card saves live in the app's Documents folder (visible in the Files app).
        NSString *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
        _cardFolder = [(docs ?: NSTemporaryDirectory()) stringByAppendingPathComponent:@"memcards"];
        [[NSFileManager defaultManager] createDirectoryAtPath:_cardFolder withIntermediateDirectories:YES attributes:nil error:nil];
        [self newMachine];
        _stopFlag = false;
        _mips = 0.0; _fps = 0.0; _speed = 0.0;
        self.multithreadedVU = YES;
        self.eeCycleRate = 2.0;
        self.gpuRenderer = YES;
        self.gpuRaster = YES;
        self.eeBlocks = YES;
        self.vuLag = YES;
        self.autoSkip = YES;
        self.coolWhenHot = YES;
        self.smallCores = YES;
        // iOS says memory runs short (and closes the app if it goes on): what holds it, for the log.
        __weak PS2Emulator *weakSelf = self;
        [[NSNotificationCenter defaultCenter] addObserverForName:@"UIApplicationDidReceiveMemoryWarningNotification" object:nil queue:nil usingBlock:^(NSNotification *note) {
            (void)note;
            PS2Emulator *me = weakSelf;
            if (!me || !me->_sys) return;
            task_vm_info_data_t vm{}; mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
            const bool ok = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &n) == KERN_SUCCESS;
            CrashLogAppend(("[app] memory " + std::to_string(ok ? vm.phys_footprint >> 20 : 0) + " MB: " + me->_sys->backlog() + "\n").c_str());
            CrashLogWriteSession();
        }];
    }
    return self;
}

- (void)dealloc {
    _stopFlag = true;
}

// A console that was just switched on, with the memory cards of the last one. Every game gets its own:
// what the last game left behind in one (in the graphics and sound chips, the threads' queues, the
// translated code) made the next one misbehave, or the app close. Only while nothing runs.
- (void)newMachine {
    std::string folder[2];
    if (_sys) for (int i = 0; i < 2; ++i) folder[i] = _sys->memcards.cardFolder[i];
    _sys.reset();                                // first: two of them would need twice the memory
    _sys = std::make_unique<ps2::System>();
    _gpuFailed = NO;
    _booted = NO; _pressLines = 0; _shownVblank = 0;
    _sys->memcards.root = std::string(_cardFolder.fileSystemRepresentation);
    for (int i = 0; i < 2; ++i) _sys->memcards.insert(i, folder[i]);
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

- (uint32_t)buttons2 { return _held[1].load(); }
- (void)setButtons2:(uint32_t)now {
    const uint32_t before = _held[1].exchange(now);
    if (now & ~before) _tapped[1].fetch_or(now & ~before);
}
- (void)setPressure:(uint8_t)pressure ofButton:(int)bit port:(int)port { _pressure[port & 1][bit & 15].store(pressure, std::memory_order_relaxed); }

- (uint32_t)buttons { return _held[0].load(); }
- (void)setButtons:(uint32_t)now {
    const uint32_t before = _held[0].exchange(now);
    if (now & ~before) _tapped[0].fetch_or(now & ~before);
    // (In the log, so that a report shows whether a game that waits for a button got it.)
    if (now != before && _sys && self.running && _pressLines.fetch_add(1) < 600) {
        static const char *const names[16] = {"select", "L3", "R3", "start", "up", "right", "down", "left",
                                              "L2", "R2", "L1", "R1", "triangle", "circle", "cross", "square"};
        std::string line = "[pad] vblank " + std::to_string(_shownVblank.load()) + ":";
        for (int i = 0; i < 16; ++i) if (now >> i & 1) line += std::string(" ") + names[i];
        CrashLogAppend((line + (now ? "\n" : " nothing held\n")).c_str());
    }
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
    [self newMachine];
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

+ (BOOL)needsUnpackingAtPath:(NSString *)path {
    return ps2::needsUnpacking(path.fileSystemRepresentation);
}

+ (NSString *)unpackGameAtPath:(NSString *)path
                      toFolder:(NSString *)folder
                      progress:(NS_NOESCAPE BOOL (^)(uint64_t done, uint64_t total))progress
                         error:(NSError **)error {
    std::string why;
    const std::string made = ps2::unpackGame(path.fileSystemRepresentation, folder.fileSystemRepresentation,
                                             [&](uint64_t done, uint64_t total) { return progress(done, total) == YES; }, &why);
    if (made.empty()) {
        if (error) *error = [NSError errorWithDomain:@"PS2Mobile" code:3 userInfo:@{NSLocalizedDescriptionKey: ToNSString(why)}];
        return nil;
    }
    return [[NSFileManager defaultManager] stringWithFileSystemRepresentation:made.c_str() length:made.size()];
}

static std::string TextOfFile(NSString *path) {
    NSData *data = [NSData dataWithContentsOfFile:path];
    if (!data || data.length > (16u << 20)) return "";
    return std::string(static_cast<const char *>(data.bytes), data.length);
}

+ (NSString *)modKindAtPath:(NSString *)path { return ToNSString(ps2::modKind(path.fileSystemRepresentation)); }

+ (NSString *)applyPatchAtPath:(NSString *)patch
                        toGame:(NSString *)game
                        folder:(NSString *)folder
                      progress:(NS_NOESCAPE BOOL (^)(uint64_t done, uint64_t total))progress
                         error:(NSError **)error {
    std::string why;
    const std::string made = ps2::applyPatch(patch.fileSystemRepresentation, game.fileSystemRepresentation, folder.fileSystemRepresentation,
                                             [&](uint64_t done, uint64_t total) { return progress(done, total) == YES; }, &why);
    if (made.empty()) {
        if (error) *error = [NSError errorWithDomain:@"PS2Mobile" code:4 userInfo:@{NSLocalizedDescriptionKey: ToNSString(why)}];
        return nil;
    }
    return [[NSFileManager defaultManager] stringWithFileSystemRepresentation:made.c_str() length:made.size()];
}

+ (NSArray<NSDictionary<NSString *, NSString *> *> *)codeGroupsAtPath:(NSString *)path {
    NSMutableArray *all = [NSMutableArray array];
    const ps2::ModFile file = ps2::parsePnach(TextOfFile(path));
    for (const auto &g : file.groups)
        [all addObject:@{@"name": ToNSString(g.name), @"author": ToNSString(g.author), @"about": ToNSString(g.description)}];
    return all;
}

+ (NSString *)programNumberOfDiscAtPath:(NSString *)path {
    ps2::Disc disc;
    std::string why;
    if (!disc.open(path.fileSystemRepresentation, &why)) return @"";
    ps2::Iso9660 iso(disc);
    ps2::DiscFile cnf, exe;
    std::vector<uint8_t> data;
    ps2::BootInfo info;
    if (!iso.mount(&why) || !iso.find("SYSTEM.CNF", &cnf) || !iso.readFile(cnf, &data, 64 * 1024) ||
        !ps2::parseSystemCnf(std::string(data.begin(), data.end()), &info) || !iso.find(info.fileOnDisc, &exe) || !iso.readFile(exe, &data)) return @"";
    return [NSString stringWithFormat:@"%08X", ps2::programCrc(data)];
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
    CrashLogAppend("[app] new console\n");
    [self newMachine];
    _sys->recordTo = self.recordPath.length ? self.recordPath.fileSystemRepresentation : "";
    for (NSString *file in self.codes) {
        NSArray<NSString *> *wanted = self.codes[file];
        const ps2::ModFile parsed = ps2::parsePnach(TextOfFile(file));
        for (const auto &g : parsed.groups) {
            if (![wanted containsObject:ToNSString(g.name)]) continue;
            CrashLogAppend(("[mods] " + std::string(file.lastPathComponent.UTF8String ?: "") + ": " + (g.name.empty() ? "codes" : g.name) + "\n").c_str());
            _sys->modCodes.insert(_sys->modCodes.end(), g.codes.begin(), g.codes.end());
        }
    }
    if (!_sys->bootDisc(path.fileSystemRepresentation, &why)) {
        CrashLogAppend(("boot failed: " + why + "\n").c_str());
        if (error) {
            *error = [NSError errorWithDomain:@"PS2Emulator" code:2
                                     userInfo:@{NSLocalizedDescriptionKey: ToNSString(why)}];
        }
        return NO;
    }
    _booted = YES;
    return YES;
}

- (BOOL)changeDiscToPath:(NSString *)path quietly:(BOOL)quietly error:(NSError **)error {
    std::string why = "the game is running";
    if (!self.running && _sys && _booted && _sys->changeDisc(path.fileSystemRepresentation, quietly == YES, &why)) {
        CrashLogAppend(("[app] another disc: " + std::string(path.lastPathComponent.UTF8String ?: "") + "\n").c_str());
        return YES;
    }
    if (error) *error = [NSError errorWithDomain:@"PS2Mobile" code:7 userInfo:@{NSLocalizedDescriptionKey: ToNSString(why)}];
    return NO;
}
- (NSString *)discLabel { return _sys ? ToNSString(_sys->discLabel()) : @""; }
- (NSString *)wantsDisc { return _sys ? ToNSString(_sys->wantsDisc()) : @""; }

- (nullable NSData *)memoryImage {
    if (!_sys || !_booted) return nil;
    const BOOL was = self.running;
    [self stop];
    const std::vector<uint8_t> all = _sys->memoryImage();
    NSData *copy = [NSData dataWithBytes:all.data() length:all.size()];
    if (was) [self start];
    return copy;
}

// A copy of the console's memory at the moment a game stopped or hung, kept for a problem report that is
// made later (CrashLogs/memory-<game>.z, the last one of each game). On the emulator's thread, between frames.
- (void)keepMemory {
    const std::string gid = _sys->bootInfo().gameId;
    if (gid.empty()) return;
    const std::vector<uint8_t> all = _sys->memoryImage();
    NSData *copy = [NSData dataWithBytes:all.data() length:all.size()];
    NSString *name = [NSString stringWithFormat:@"memory-%@.z", ToNSString(gid)];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ @autoreleasepool {
        NSData *packed = [copy compressedDataUsingAlgorithm:NSDataCompressionAlgorithmZlib error:nil];
        NSString *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
        NSString *folder = [docs stringByAppendingPathComponent:@"CrashLogs"];
        [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil];
        if ([packed writeToFile:[folder stringByAppendingPathComponent:name] atomically:YES])
            CrashLogAppend("[app] kept the console's memory for a report\n");
    }});
}

- (ps2::Achievements *)achievements { return static_cast<ps2::Achievements *>(self.trophies.core); }

- (BOOL)halted { return !_sys || _sys->halted(); }

// The emulator needs more stack than most threads have.
static void OnBigStack(NS_NOESCAPE void (^work)(void)) {
    void (^kept)(void) = [work copy];
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    NSThread *thread = [[NSThread alloc] initWithBlock:^{
        @autoreleasepool { kept(); }
        dispatch_semaphore_signal(done);
    }];
    thread.stackSize = 8 << 20;
    thread.qualityOfService = NSQualityOfServiceUserInteractive;
    [thread start];
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
}

static BOOL StateError(NSError **error, const std::string &why) {
    CrashLogAppend(("[state] " + why + "\n").c_str());
    if (error) *error = [NSError errorWithDomain:@"PS2Mobile" code:5 userInfo:@{NSLocalizedDescriptionKey: ToNSString(why)}];
    return NO;
}

- (BOOL)saveStateToPath:(NSString *)path error:(NSError **)error {
    if (self.running || !_sys || !_booted) return StateError(error, "no game to save");
    ps2::System *sys = _sys.get();
    ps2::Achievements *trophies = [self achievements];
    std::string trouble;
    std::string *why = &trouble;                 // (blocks copy what they use; this thread waits meanwhile)
    const std::string file = path.fileSystemRepresentation;
    OnBigStack(^{
        // Something may be under way that can't be written down: that passes within a few frames.
        int frames = 0;
        for (; !sys->snapshotReady() && !sys->halted() && frames < 300; ++frames) { sys->runFrame(); sys->takeAudio(); if (trophies) trophies->frame(*sys); }
        sys->alongside = trophies ? trophies->progress() : std::string();
        std::vector<uint8_t> state;
        if (sys->halted()) *why = "the game has stopped, so there is nothing to save";
        else if (!sys->saveSnapshot(state)) *why = "the game is busy loading. Try again in a moment";
        else if (ps2::writeStateFile(file, sys->stateInfo(), state, why))
            CrashLogAppend(("[state] saved at vblank " + std::to_string(sys->vblankCount()) + ", " + std::to_string(frames) + " frames later\n").c_str());
    });
    return trouble.empty() ? YES : StateError(error, trouble);
}

- (BOOL)loadStateFromPath:(NSString *)path error:(NSError **)error {
    if (self.running || !_sys || !_booted) return StateError(error, "start the game first");
    ps2::System *sys = _sys.get();
    std::string trouble;
    std::string *why = &trouble;
    const std::string file = path.fileSystemRepresentation;
    OnBigStack(^{
        ps2::StateInfo info;
        std::vector<uint8_t> state;
        if (ps2::readStateFile(file, &info, &state, why) && sys->fitsGame(info, why)) sys->loadSnapshot(state, why);
    });
    if (!trouble.empty()) return StateError(error, trouble);
    if (ps2::Achievements *trophies = [self achievements]) trophies->setProgress(sys->alongside);
    _pictureVblank = sys->vblankCount();
    [self deliverFrame];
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

- (nullable NSData *)snapshotJPEG {
    std::vector<uint32_t> px;
    size_t w = 0, h = 0;
    {
        std::lock_guard<std::mutex> lock(_pictureMutex);
        px = _lastPicture; w = _lastW; h = _lastH;
    }
    if (!w || !h || px.size() != w * h) return nil;
    uint64_t light = 0;                          // loading screens and fades aren't worth keeping
    for (size_t i = 0; i < px.size(); i += 37) light += (px[i] & 255) + ((px[i] >> 8) & 255) + ((px[i] >> 16) & 255);
    if (light / (px.size() / 37 + 1) < 18) return nil;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef from = CGBitmapContextCreate(px.data(), w, h, 8, w * 4, space, (CGBitmapInfo)kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big);
    CGImageRef image = from ? CGBitmapContextCreateImage(from) : NULL;
    NSData *data = nil;
    if (image) {
        const CGSize size = CGSizeMake(round(h * 4.0 / 3.0), h);     // PS2 pixels aren't square
        UIGraphicsImageRendererFormat *format = [UIGraphicsImageRendererFormat preferredFormat];
        format.scale = 1; format.opaque = YES;
        UIGraphicsImageRenderer *renderer = [[UIGraphicsImageRenderer alloc] initWithSize:size format:format];
        UIImage *picture = [UIImage imageWithCGImage:image];
        data = [renderer JPEGDataWithCompressionQuality:0.86 actions:^(UIGraphicsImageRendererContext *context) {
            (void)context;
            [picture drawInRect:CGRectMake(0, 0, size.width, size.height)];
        }];
        CGImageRelease(image);
    }
    if (from) CGContextRelease(from);
    CGColorSpaceRelease(space);
    return data;
}

- (void)start {
    if (self.running) return;
    {
        std::lock_guard<std::mutex> lock(_pictureMutex);
        _lastPicture.clear();                    // never the last game's picture for this one
    }
    [self startAudio];
    _stopFlag = false;
    _hadPicture = NO;
    _pictureVblank = 0; _vblanksPerPicture = 2; _display.frameTime = 0;
    _thread = [[NSThread alloc] initWithTarget:self selector:@selector(runLoop) object:nil];
    _thread.name = @"PS2 Emotion Engine";
    _thread.qualityOfService = NSQualityOfServiceUserInteractive;
    _thread.stackSize = 8 << 20;                 // (512 KB otherwise)
    [_thread start];
}

- (void)stop {
    _stopFlag = true;
    while (_thread && !_thread.finished) usleep(1000);
    _thread = nil;
    for (int port = 0; port < 2; ++port) [self motorsOf:port are:0];
}

- (void)motorsOf:(int)port are:(uint32_t)now {
    if (now == _motors[port]) return;
    _motors[port] = now;
    if (self.motorHandler) self.motorHandler(port, (int)(now & 0xFF), (now & 0x100) != 0);
}

- (void)runLoop {
    ps2::promoteThread(ps2::kEeThread);
    using Clock = std::chrono::steady_clock;
    TrophyClient *trophyClient = self.trophies;        // (kept as long as this thread runs)
    ps2::Achievements *const trophies = static_cast<ps2::Achievements *>(trophyClient.core);
    auto nextFrame = Clock::now();
    auto statTime = Clock::now();
    uint64_t statCount = _sys->instructionCount();
    uint64_t shownFrames = _sys->framesPresented();
    uint64_t statFrames = _newPictures, statVblanks = _sys->vblankCount();
    auto statHost = _sys->hostTimes();
    unsigned sessionTick = 0;
    std::string lastCfg;
    double busy = 0;                                   // seconds spent emulating (not sleeping) since the last report
    // Pacing: how much of late the emulator thread waits for drawing (seconds per vblank).
    double drawWait = 0, lastWait = statHost.wait + statHost.disp;
    bool behind = false;
    // Help for a phone that can't keep up (it runs its chip slower when it is hot). `relief` is added to the
    // EE's cycle rate: the game then finds itself on a somewhat slower processor and leaves out pictures of its
    // own, as it does on the console, instead of everything running slow with stretched sound.
    double relief = 0; int slowFor = 0, easyFor = 0;
    bool cool = false; int coolBad = 0;                // every other picture, while the phone is hot
    int coolGood = 0, coolNeed = 4;                    // seconds at 60 in a row, and how many it takes (more each time it didn't last)
    // The GPU's share of the time, twice a second: skipping frames only helps if that is the limit.
    double gpuShare = 0, gsShare = 0, gsBusy0 = _sys->hostTimes().gs, gpuBusy0 = _sys->gpuBusySeconds(), filter0 = _display.gpuSeconds; auto gpuTime = Clock::now();
    double drawShare = 0; uint64_t starts0 = 0;
    uint64_t energy0 = 0; double filterStat = filter0, all0 = 0, fast0 = 0;
    ps2::Easing ease;                                  // which threads run on the small cores
    int calmBad = 0;                                   // seconds until the GPU may take its time again
    auto easeNow = [&] {
        ps2::easeThreads(ease.level());
        if (const char *s = ease.news()) CrashLogAppend(s);
    };
    ps2::easeThreads(0);
    int coolFor = 0;                                   // seconds since the phone was last hot
    uint32_t tapBits[2] = {}; int tapLeft[2] = {};     // short presses being held a little longer
    double mhzLow = 0, mhzHigh = 0;                    // this thread's core, measured a few times a second

    while (!_stopFlag) {
        @autoreleasepool {
            {
                std::lock_guard<std::mutex> lock(_cardMutex);
                for (auto &req : _cardRequests) _sys->memcards.insert(req.first, req.second);
                _cardRequests.clear();
            }
            {
                // Record each settings change in the session log.
                char cfg[520];
                snprintf(cfg, sizeof cfg, "[settings] VU thread %s | EE %.1fx | frame skip %s | EE blocks %s | GPU %s%s | frame overlap %s | disc %s | pad driver %s | picture %s%s | filter %d%s%s\n",
                         self.multithreadedVU ? "on" : "off", self.eeCycleRate, self.autoSkip ? "auto" : "off",
                         self.eeBlocks ? "on" : "off", self.gpuRenderer ? "on" : "off", self.gpuRaster ? " (3D hardware)" : "", self.vuLag ? "on" : "off",
                         self.originalDiscSpeed ? "as on the console" : "quick", self.ownPadDriver ? "from the disc" : "built in",
                         _display.smooth ? "smooth" : "pixels", _display.economy >= 2 ? " (light, phone is hot)" : _display.economy ? " (lighter, phone is warm)" : "", _display.filter, self.saver ? " | battery saver" : "", self.smallCores ? "" : " | small cores off");
                if (lastCfg != cfg) { lastCfg = cfg; CrashLogAppend(cfg); }
            }
            if (_sys->vuThreadOn() != (bool)self.multithreadedVU) _sys->setVuThread(self.multithreadedVU);
            if (const double rate = self.eeCycleRate + relief; _sys->eeCycleRate() != rate) _sys->setEeCycleRate(rate);
            if (_sys->eeBlocks() != (bool)self.eeBlocks) _sys->setEeBlocks(self.eeBlocks);
            if (_sys->vuLag() != (bool)self.vuLag) _sys->setVuLag(self.vuLag);
            _sys->setGpuRaster(self.gpuRaster);
            _sys->setDiscSpeedLikeConsole(self.originalDiscSpeed);
            _sys->setOwnPadDriver(self.ownPadDriver);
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
            // The game reads the pad once per game frame (two vblanks or more): keep every press
            // up for three, even if the finger is gone already.
            for (int i = 0; i < 2; ++i) {
                if (const uint32_t fresh = _tapped[i].exchange(0)) { tapBits[i] |= fresh; tapLeft[i] = 3; }
                (i ? _sys->pad2State : _sys->padState) = _held[i].load() | tapBits[i];
                if (tapLeft[i] > 0 && --tapLeft[i] == 0) tapBits[i] = 0;
                for (int b = 0; b < 16; ++b) _sys->padPressure[i][b].store(_pressure[i][b].load(std::memory_order_relaxed), std::memory_order_relaxed);
            }
            _sys->padAnalog = self.analog;
            _sys->pad2Analog = self.analog2;
            _sys->pad2Connected = (bool)self.secondPad;
            _shownVblank.store(_sys->vblankCount(), std::memory_order_relaxed);
            const auto runStart = Clock::now();
            ps2::StopReason r = _sys->runFrame();
            busy += std::chrono::duration<double>(Clock::now() - runStart).count();
            for (int i = 0; i < 2; ++i) [self motorsOf:i are:_sys->padMotors[i].load(std::memory_order_relaxed)];
            if (_sys->vblankCount() % 12 == 0) {
                const double mhz = CoreMHz();
                mhzLow = mhzLow > 0 ? std::min(mhzLow, mhz) : mhz;
                mhzHigh = std::max(mhzHigh, mhz);
            }
            if (_audio) _audio->push(_sys->takeAudio());
            // A new picture: from a homebrew "present" call or read out of the GS at vblank.
            if (_sys->framesPresented() != shownFrames) {
                shownFrames = _sys->framesPresented();
                [self deliverFrame];
            }

            if (_sys->halted()) {
                [self keepMemory];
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
                const uint64_t frames = _newPictures, vbl = _sys->vblankCount();
                _fps = (frames - statFrames) / secs;
                _speed = (vbl - statVblanks) / secs / _sys->fieldRate() * 100.0;
                statFrames = frames;
                statVblanks = vbl;
                statTime = now;
                const auto ht = _sys->hostTimes();
                // Per thread, as a share of wall time: the EE thread (EE, IOP, waiting for
                // the VU thread) and the VU thread (VU1, GS front end).
                const double gs = ht.gs - statHost.gs, vu = ht.vu1 - statHost.vu1, iop = ht.iop - statHost.iop;
                const double wait = ht.wait - statHost.wait + ht.disp - statHost.disp;   // for the VU thread, and for the picture
                _pGs = 100 * gs / secs; _pVu = 100 * vu / secs; _pIop = 100 * iop / secs; _pWait = 100 * wait / secs;
                const double eeOnly = _sys->vuThreadOn() ? busy - iop - wait : busy - iop - gs - vu;
                _pEe = std::max(0.0, 100 * eeOnly / secs);
                statHost = ht;
                busy = 0;
                // What the crash and session logs report (Documents/CrashLogs).
                char status[2400];
                snprintf(status, sizeof status,
                         "game %s | vblank %llu | frames %llu | %.1f fps | speed %.0f%% | EE pc %08x | GPU %s | EE blocks %s | EE %.0f%% VU1 %.0f%% GS %.0f%% IOP %.0f%%\n%s",
                         _sys->bootInfo().gameId.c_str(), (unsigned long long)vbl, (unsigned long long)frames, _fps.load(), _speed.load(),
                         _sys->cpu().pc, _sys->gpuOn() ? "on" : "off", _sys->eeBlocks() ? "on" : "off",
                         _pEe.load(), _pVu.load(), _pGs.load(), _pIop.load(), _sys->dmaSummary(false).c_str());
                // Memory the app is charged for (what iOS kills apps over).
                task_vm_info_data_t vm{}; mach_msg_type_number_t vmCount = TASK_VM_INFO_COUNT;
                const double footMb = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &vmCount) == KERN_SUCCESS
                    ? vm.phys_footprint / 1048576.0 : -1.0;
                const std::string dbg = _sys->debugState() + "\n" + _sys->gsTimingSummary();
                // heat: 0 normal, 1 warm, 2 hot (iOS starts slowing the chip down), 3 critical.
                const int heat = (int)NSProcessInfo.processInfo.thermalState;
                // While the phone is hot, the picture filter does less. Back after a minute of cooler running.
                const int light = std::max(std::min(heat, 2), self.saver ? 1 : 0);
                // The EE thread is what takes too long: two slow seconds in a row, one step of relief. Back again
                // when there would be room for it for ten seconds.
                {
                    const double rate = self.eeCycleRate + relief, share = _pEe.load() + _pIop.load();
                    slowFor = self.autoSkip && _speed < 96 && share > 86 ? slowFor + 1 : 0;
                    easyFor = relief > 0 && _speed > 98.5 && share * rate / (rate - 0.25) < 82 ? easyFor + 1 : 0;
                    const double before = relief;
                    if (slowFor >= 2 && rate < 3.0) { relief += 0.25; slowFor = 0; }
                    if (easyFor >= 10) { relief -= 0.25; easyFor = 0; }
                    if (!self.autoSkip) relief = 0;
                    if (relief != before) {
                        char b[100]; snprintf(b, sizeof b, "[app] the phone %s: EE rate %.2f\n", relief > before ? "can't keep up" : "has room again", self.eeCycleRate + relief);
                        CrashLogAppend(b);
                    }
                }
                // Hot, and a game with 60 pictures a second: every other one. (While that is on, half of the
                // game's pictures are seen, so its own rate is twice the number.)
                {
                    const double own = (cool ? 2 * _fps : _fps.load()) * 59.94 / _sys->fieldRate();      // (as if it had 60)
                    const bool want = (self.saver || (self.coolWhenHot && heat >= 2)) && !(behind && !cool);
                    if (!want) { cool = false; coolBad = coolGood = 0; }
                    else if (!cool) {
                        // (A game that is at 60 for a moment and at 40 the next shouldn't be switched back and forth.)
                        coolGood = own > 55 ? coolGood + 1 : 0;
                        if (coolGood >= coolNeed) { cool = true; coolBad = coolGood = 0; CrashLogAppend(heat >= 2 ? "[app] hot: every other picture\n" : "[app] battery saver: every other picture\n"); }
                    }
                    else if (own < 50) { if (++coolBad >= 2) { cool = false; coolNeed = std::min(coolNeed * 2, 64); CrashLogAppend("[app] every picture again\n"); } }
                    else coolBad = 0;
                }
                if (light >= _display.economy) { coolFor = 0; _display.economy = light; }
                else if (++coolFor > 60) { coolFor = 0; _display.economy = _display.economy - 1; }
                // Energy the app's processor cores used (watts) and their time on the fast cores.
                task_power_info_v2_data_t pw{}; mach_msg_type_number_t pwCount = TASK_POWER_INFO_V2_COUNT;
                double watts = -1, fast = -1;
                if (task_info(mach_task_self(), TASK_POWER_INFO_V2, (task_info_t)&pw, &pwCount) == KERN_SUCCESS) {
                    if (energy0 && pw.task_energy >= energy0) watts = (pw.task_energy - energy0) * 1e-9 / secs;
                    energy0 = pw.task_energy;
                    const double all = double(pw.cpu_energy.total_user + pw.cpu_energy.total_system);
                    if (all > all0) fast = 100.0 * (pw.task_ptime - fast0) / (all - all0);     // of the last second
                    all0 = all; fast0 = double(pw.task_ptime);
                }
                const double filter = _display.gpuSeconds;
                int even = 0, total = 0, longest = 0;
                [_display takePaceEven:&even total:&total longest:&longest];
                {
                    ps2::Easing::Second s;
                    s.speed = _speed; s.ee = _pEe.load() + _pIop.load(); s.vu = _pVu.load(); s.gs = _pGs.load(); s.draw = drawShare;
                    s.watts = watts; s.even = total > 10 ? double(even) / total : -1;
                    s.allowed = self.smallCores && !behind && relief == 0;
                    if (ease.second(s)) easeNow(); else if (const char *n = ease.news()) CrashLogAppend(n);
                    // The GPU gets its work in few big portions while it has less to do than it could.
                    if (calmBad > 0) --calmBad;
                    _sys->setCalm(self.smallCores && !behind && calmBad == 0 && _speed > 97 && gpuShare < 0.65);
                }
                char mem[460]; snprintf(mem, sizeof mem, " | memory %.0f MB | heat %d%s | core %.0f-%.0f MHz | cpu %.2f W, fast cores %.0f%% | gpu %.0f%% + filter %.1f%% | screen shown=%llu dropped=%llu | pace %d of %d pictures on time, longest %d ms (wanted %.0f) | priority %d",
                                               footMb, heat, NSProcessInfo.processInfo.lowPowerModeEnabled ? " LOW POWER MODE" : "", mhzLow, mhzHigh, watts, fast,
                                               100 * gpuShare, 100 * (filter - filterStat) / secs,
                                               (unsigned long long)_display.shown, (unsigned long long)_display.dropped,
                                               even, total, longest, _display.frameTime * 1000, CurrentPriority());
                filterStat = filter; mhzLow = mhzHigh = 0;
                std::string full = std::string(status) + "\nstate: " + dbg + mem;
                char eased[40]; snprintf(eased, sizeof eased, " | small cores %d | gpu starts %.0f", ease.level(), (double)(int64_t)(_sys->gpuStarts() - starts0) / secs);
                starts0 = _sys->gpuStarts();
                full += eased;
                full += " | threads" + ThreadLoads(secs, &drawShare);
                CrashLogSetStatus(full.c_str());
                std::string line = "[status] " + std::string(status) + "\n[status] state: " + full.substr(full.find("\nstate: ") + 8) + "\n";
                CrashLogAppend(line.c_str());
                if (const std::string stuck = _sys->stuckReport(frames); !stuck.empty()) {
                    CrashLogAppend(stuck.c_str());
                    if (_sys->stuckSeconds() == 15) [self keepMemory];
                }
                if (++sessionTick % 4 == 0) CrashLogWriteSession();
            }

            // Keep to real time: pace on the program's own frames if it presents them,
            // otherwise on the emulated 60 Hz vertical blank.
            bool frameDone = r == ps2::StopReason::Present ||
                             (r == ps2::StopReason::VBlank && !_sys->usesHostPresent());
            if (frameDone) {
                if (trophies) trophies->frame(*_sys);
                // Work comes in lumps (a game frame spans two vblanks, and some are heavier), so
                // being late now and then is made up for by the next light one. Only a delay of
                // more than a few vblanks is written off.
                nextFrame += std::chrono::microseconds(_sys->pal() ? 20000 : 16667);    // European pictures come 50 times a second
                now = Clock::now();
                const auto ht = _sys->hostTimes();
                drawWait += ((ht.wait + ht.disp - lastWait) - drawWait) * 0.15;
                lastWait = ht.wait + ht.disp;
                const double late = std::chrono::duration<double>(now - nextFrame).count();
                if (ease.vblank(-late, _vblanksPerPicture > 1.6)) easeNow();
                if (late > 0.004 && calmBad == 0) { calmBad = 5; _sys->setCalm(false); }
                const double gt = std::chrono::duration<double>(now - gpuTime).count();
                if (gt >= 0.5) {
                    const double busy = _sys->gpuBusySeconds(), filter = _display.gpuSeconds;
                    gpuShare = (busy - gpuBusy0 + filter - filter0) / gt;
                    gsShare = (ht.gs - gsBusy0) / gt;
                    gpuBusy0 = busy; filter0 = filter; gsBusy0 = ht.gs; gpuTime = now;
                }
                // Too slow, and the GPU has no time left, or the thread that feeds it and waits for it
                // (Shadow of the Colossus: many small triangles): skip some drawing. That halves the
                // number of new pictures, so never when something else is what takes long.
                // (While skipping, the GPU does a little over half the work.)
                if (!behind) behind = self.autoSkip && late > 0.012 && drawWait > 0.001 && (gpuShare > 0.92 || gsShare > 0.88);
                else if ((gpuShare < 0.55 && gsShare < 0.45) || !self.autoSkip) behind = false;
                _sys->setBehind(behind || cool);
                if (late < 0) std::this_thread::sleep_until(nextFrame);
                else if (late > 0.066) nextFrame = now - std::chrono::milliseconds(66);
            }
        }
    }
    // Given up on a game that had stopped: the log gets to see where.
    if (const std::string stuck = _sys->stuckReport(_newPictures, true); !stuck.empty()) CrashLogAppend(stuck.c_str());
    CrashLogWriteSession();
}

- (void)deliverFrame {
    const std::vector<uint32_t> &fb = _sys->framebuffer();
    const size_t w = _sys->frameWidth(), h = _sys->frameHeight();
    if (!w || !h || fb.size() < w * h) return;
    // The same picture again: nothing new to show, and it doesn't count as a frame.
    if (_lastPicture.size() == w * h && memcmp(_lastPicture.data(), fb.data(), w * h * 4) == 0) return;
    {
        std::lock_guard<std::mutex> lock(_pictureMutex);
        _lastPicture.assign(fb.begin(), fb.begin() + w * h);
        _lastW = w; _lastH = h;
    }
    ++_newPictures;
    // A game that makes a new picture every second vblank runs at 30: each then stays up for
    // two refreshes, however unevenly they are finished.
    const uint64_t vbl = _sys->vblankCount();
    const double gap = std::min<double>(double(vbl - _pictureVblank), 4);
    _pictureVblank = vbl;
    _vblanksPerPicture += (gap - _vblanksPerPicture) * 0.08;
    _display.frameTime = _vblanksPerPicture > 1.6 ? 1.0 / 30 : _vblanksPerPicture < 1.4 ? 1.0 / 60 : _display.frameTime;
    [_display showPixels:fb.data() width:w height:h];
    if (!_hadPicture) {
        _hadPicture = YES;
        dispatch_async(dispatch_get_main_queue(), ^{ if (self.firstPictureHandler) self.firstPictureHandler(); });
    }
}

@end
