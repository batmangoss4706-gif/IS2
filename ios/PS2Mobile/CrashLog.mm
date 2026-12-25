#import <Foundation/Foundation.h>
#include "CrashLog.h"
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <sys/ucontext.h>
#include <unistd.h>

// Everything the signal handler touches is fixed-size static storage, written
// with write(2) only: no allocation or locks once a crash is under way.
namespace {

constexpr int kLines = 160, kLineLen = 240, kStatusLen = 2048;
char gDir[1024];                       // .../Documents/CrashLogs
char gLines[kLines][kLineLen];
std::atomic<unsigned> gNext{0};
char gStatus[2][kStatusLen];           // double buffer: the handler reads the one not being written
std::atomic<int> gStatusIdx{0};
std::atomic<int> gInHandler{0};
struct sigaction gOld[32];
int gSessionFd = -1;                   // written with write(2), so nothing sits in a buffer at a crash
char gSessionPath[1200];
std::atomic<uint64_t> gSessionBytes{0};
constexpr uint64_t kSessionCap = 96ull << 20;   // stop growing past ~96 MB
pthread_mutex_t gSessionLock = PTHREAD_MUTEX_INITIALIZER;
const int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP};

void put(int fd, const char *s) { if (s) { ssize_t r = write(fd, s, strlen(s)); (void)r; } }
void putHex(int fd, uint64_t v) {
    char b[19] = "0x"; for (int i = 0; i < 16; ++i) b[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    b[18] = 0; put(fd, b);
}
// UTC date from the epoch without localtime (not async-signal-safe).
void stamp(char *out, time_t t) {
    int64_t days = t / 86400, s = t % 86400;
    days += 719468; const int64_t era = days / 146097, doe = days - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    const int64_t y = yoe + era * 400 + (m <= 2);
    const int64_t v[6] = {y, m, d, s / 3600, s / 60 % 60, s % 60};
    const int w[6] = {4, 2, 2, 2, 2, 2}; const char sep[6] = {'-', '-', '_', '-', '-', 0};
    int p = 0;
    for (int i = 0; i < 6; ++i) { for (int k = w[i] - 1; k >= 0; --k) { int64_t x = v[i]; for (int j = 0; j < k; ++j) x /= 10; out[p++] = char('0' + x % 10); } if (sep[i]) out[p++] = sep[i]; }
    out[p] = 0;
}
const char *sigName(int s) {
    switch (s) { case SIGSEGV: return "SIGSEGV (bad memory access)"; case SIGBUS: return "SIGBUS (bad memory access)";
        case SIGILL: return "SIGILL (illegal instruction)"; case SIGFPE: return "SIGFPE (arithmetic)";
        case SIGABRT: return "SIGABRT (abort)"; case SIGTRAP: return "SIGTRAP (trap / Swift error)"; }
    return "signal";
}

void writeTail(int fd) {
    put(fd, "\n--- emulator status ---\n");
    put(fd, gStatus[gStatusIdx.load() & 1]);
    put(fd, "\n\n--- recent log lines (oldest first) ---\n");
    const unsigned next = gNext.load();
    for (unsigned i = next > kLines ? next - kLines : 0; i < next; ++i) { put(fd, gLines[i % kLines]); put(fd, "\n"); }
}

int openNamed(const char *prefix) {
    char path[1200], ts[32]; stamp(ts, time(nullptr));
    size_t n = 0; auto add = [&](const char *s) { while (*s && n + 1 < sizeof path) path[n++] = *s++; };
    add(gDir); add("/"); add(prefix); add(ts); add(".txt"); path[n] = 0;
    return open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
}

void onSignal(int sig, siginfo_t *info, void *uap) {
    if (gInHandler.exchange(1) == 0) {
        const int fd = openNamed("crash-");
        if (fd >= 0) {
            char ts[32]; stamp(ts, time(nullptr));
            put(fd, "IS2 crash report\ntime (UTC): "); put(fd, ts);
            put(fd, "\nsignal: "); put(fd, sigName(sig));
            put(fd, "\nfault address: "); putHex(fd, (uint64_t)(uintptr_t)(info ? info->si_addr : nullptr));
            put(fd, "\nthread: "); putHex(fd, (uint64_t)(uintptr_t)pthread_self());
            char tname[64] = {0}; pthread_getname_np(pthread_self(), tname, sizeof tname);
            put(fd, " "); put(fd, tname[0] ? tname : (pthread_main_np() ? "main" : "(unnamed)"));
#if defined(__arm64__)
            if (uap) {
                auto *uc = static_cast<ucontext_t *>(uap);
                put(fd, "\npc: "); putHex(fd, uc->uc_mcontext->__ss.__pc);
                put(fd, "  lr: "); putHex(fd, uc->uc_mcontext->__ss.__lr);
                put(fd, "  sp: "); putHex(fd, uc->uc_mcontext->__ss.__sp);
                put(fd, "  far: "); putHex(fd, uc->uc_mcontext->__es.__far);
            }
#endif
            // Load address of the app, to turn the addresses below into code offsets.
            put(fd, "\napp image base: "); putHex(fd, (uint64_t)(uintptr_t)_dyld_get_image_header(0));
            put(fd, "\n\n--- backtrace ---\n");
            void *frames[64]; const int n = backtrace(frames, 64);
            backtrace_symbols_fd(frames, n, fd);
            writeTail(fd);
            close(fd);
        }
        if (gSessionFd >= 0) { put(gSessionFd, "\n*** CRASH: "); put(gSessionFd, sigName(sig)); put(gSessionFd, " (see CrashLogs) ***\n"); }
    }
    // Hand the signal back so iOS still records its own report and the app ends normally.
    sigaction(sig, &gOld[sig], nullptr);
    raise(sig);
}

void onException(NSException *e) {
    const int fd = openNamed("crash-");
    if (fd >= 0) {
        put(fd, "IS2 crash report\nObjective-C exception: ");
        put(fd, e.name.UTF8String); put(fd, "\nreason: "); put(fd, e.reason.UTF8String);
        put(fd, "\n\n--- backtrace ---\n");
        for (NSString *s in e.callStackSymbols) { put(fd, s.UTF8String); put(fd, "\n"); }
        writeTail(fd);
        close(fd);
        gInHandler = 1;                // the abort that follows needn't write a second file
    }
}

} // namespace

void CrashLogInstall(void) {
    static bool done = false;
    if (done) return;
    done = true;
    NSString *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject ?: NSTemporaryDirectory();
    NSString *dir = [docs stringByAppendingPathComponent:@"CrashLogs"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    strlcpy(gDir, dir.fileSystemRepresentation, sizeof gDir);
    // Keep the newest 20 crash files.
    NSArray<NSString *> *names = [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:nil]
        sortedArrayUsingSelector:@selector(compare:)];
    NSMutableArray<NSString *> *crashes = [NSMutableArray array];
    for (NSString *n in names) if ([n hasPrefix:@"crash-"]) [crashes addObject:n];
    while (crashes.count > 20) {
        [[NSFileManager defaultManager] removeItemAtPath:[dir stringByAppendingPathComponent:crashes.firstObject] error:nil];
        [crashes removeObjectAtIndex:0];
    }
    // A small stack of its own, so even a stack overflow on the main thread can be written up.
    static char altStack[64 * 1024];
    stack_t ss{}; ss.ss_sp = altStack; ss.ss_size = sizeof altStack; sigaltstack(&ss, nullptr);
    for (int s : kSignals) {
        struct sigaction sa{};
        sa.sa_sigaction = onSignal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        sigaction(s, &sa, &gOld[s]);
    }
    NSSetUncaughtExceptionHandler(&onException);

    NSString *logs = [docs stringByAppendingPathComponent:@"Logs"];
    [[NSFileManager defaultManager] createDirectoryAtPath:logs withIntermediateDirectories:YES attributes:nil error:nil];
    NSMutableArray<NSString *> *sessions = [NSMutableArray array];
    for (NSString *n in [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:logs error:nil] sortedArrayUsingSelector:@selector(compare:)])
        if ([n hasPrefix:@"session-"]) [sessions addObject:n];
    while (sessions.count > 5) {          // with this run's file: the newest 6
        [[NSFileManager defaultManager] removeItemAtPath:[logs stringByAppendingPathComponent:sessions.firstObject] error:nil];
        [sessions removeObjectAtIndex:0];
    }
    char ts[32]; stamp(ts, time(nullptr));
    snprintf(gSessionPath, sizeof gSessionPath, "%s/session-%s.txt", logs.fileSystemRepresentation, ts);
    gSessionFd = open(gSessionPath, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    NSDictionary *info = NSBundle.mainBundle.infoDictionary;
    char head[512];
    // (Which version this is: the build puts the first digits of its commit into BuildId.txt.)
    NSString *buildFile = [NSBundle.mainBundle pathForResource:@"BuildId" ofType:@"txt"];
    NSString *buildId = buildFile ? [NSString stringWithContentsOfFile:buildFile encoding:NSUTF8StringEncoding error:nil] : nil;
    buildId = [buildId stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    snprintf(head, sizeof head, "IS2 session log\nstarted (UTC): %s\nbuild: %s, %s (%s)\niOS: %s\n\n", ts, buildId.length ? buildId.UTF8String : "?",
             [info[@"CFBundleShortVersionString"] UTF8String] ?: "?", [info[@"CFBundleVersion"] UTF8String] ?: "?",
             NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String);
    CrashLogAppend(head);
    // App events worth seeing next to the emulator's lines.
    NSDictionary<NSString *, NSString *> *events = @{
        @"UIApplicationDidReceiveMemoryWarningNotification": @"[app] iOS memory warning\n",
        @"UIApplicationDidEnterBackgroundNotification": @"[app] went to the background\n",
        @"UIApplicationWillEnterForegroundNotification": @"[app] back in the foreground\n",
        @"UIApplicationWillTerminateNotification": @"[app] closing\n",
    };
    for (NSString *name in events) {
        NSString *text = events[name];
        [[NSNotificationCenter defaultCenter] addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification *note) { (void)note;
            CrashLogAppend(text.UTF8String);
            CrashLogWriteSession();
        }];
    }
    strlcpy(gStatus[0], "(the emulator hasn't started)", kStatusLen);
    CrashLogNote("app started");
}

void CrashLogAppend(const char *text) {
    if (gSessionFd < 0 || !text) return;
    const size_t n = strlen(text);
    if (gSessionBytes.load() > kSessionCap) return;
    pthread_mutex_lock(&gSessionLock);
    if (gSessionBytes.fetch_add(n) + n > kSessionCap) put(gSessionFd, "\n[log] session log is full: later lines are not kept\n");
    else { ssize_t r = write(gSessionFd, text, n); (void)r; }
    pthread_mutex_unlock(&gSessionLock);
}

const char *CrashLogSessionPath(void) { return gSessionPath; }

void CrashLogNote(const char *line) {
    if (!line) return;
    const unsigned i = gNext.fetch_add(1) % kLines;
    char ts[32]; stamp(ts, time(nullptr));
    snprintf(gLines[i], kLineLen, "%s  %s", ts + 11, line);   // time of day, then the line
    for (char *p = gLines[i]; *p; ++p) if (*p == '\n') *p = ' ';
}

void CrashLogSetStatus(const char *status) {
    const int w = (gStatusIdx.load() + 1) & 1;
    strlcpy(gStatus[w], status ? status : "", kStatusLen);
    gStatusIdx.store(w);
}

void CrashLogWriteSession(void) {
    char path[1200];
    snprintf(path, sizeof path, "%s/last-session.txt", gDir);
    char tmp[1210];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    char ts[32]; stamp(ts, time(nullptr));
    put(fd, "IS2 session snapshot (rewritten every few seconds while the emulator runs)\nlast update (UTC): ");
    put(fd, ts); put(fd, "\nIf the app froze or closed without a crash file, this shows where it was.\n");
    writeTail(fd);
    close(fd);
    rename(tmp, path);
}
