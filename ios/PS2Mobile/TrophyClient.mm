#import "TrophyClient.h"
#import "CrashLog.h"
#include <memory>
#include <string>
#include "ps2core/achievements.h"
#include "ps2core/disc.h"

static NSString *Text(const std::string &s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }
static std::string Plain(NSString *s) { return s.UTF8String ?: ""; }

static NSDictionary *Fields(const ps2::Trophy &t) {
    return @{@"id": @(t.id), @"points": @(t.points), @"title": Text(t.title), @"details": Text(t.description), @"picture": Text(t.picture),
             @"lockedPicture": Text(t.lockedPicture), @"unlocked": @(t.unlocked ? YES : NO), @"when": @((double)t.when), @"kind": @(t.kind),
             @"rarity": @((double)t.rarity), @"progress": Text(t.progress), @"percent": @((double)t.percent)};
}
static NSDictionary *Fields(const ps2::TrophyGame &g) {
    NSMutableArray *all = [NSMutableArray arrayWithCapacity:g.trophies.size()];
    for (const ps2::Trophy &t : g.trophies) [all addObject:Fields(t)];
    return @{@"id": @(g.id), @"title": Text(g.title), @"picture": Text(g.picture), @"trophies": all};
}
static NSDictionary *Fields(const ps2::TrophyUser &u) {
    return @{@"name": Text(u.name), @"shownName": Text(u.shownName), @"token": Text(u.token), @"picture": Text(u.picture),
             @"points": @(u.points), @"casualPoints": @(u.casualPoints)};
}
static NSData *Json(id fields) { return [NSJSONSerialization dataWithJSONObject:fields options:0 error:nil]; }

static void Answer(TrophyAnswer completion, NSData *json, const std::string &why) {
    NSString *text = Text(why);
    dispatch_async(dispatch_get_main_queue(), ^{ completion(json, text); });
}

@implementation TrophyClient {
    std::unique_ptr<ps2::Achievements> _core;
    NSURLSession *_session;
}

- (instancetype)init {
    if ((self = [super init])) {
        NSURLSessionConfiguration *how = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        how.timeoutIntervalForRequest = 20;
        how.timeoutIntervalForResource = 60;
        how.HTTPShouldSetCookies = NO;
        NSOperatingSystemVersion os = NSProcessInfo.processInfo.operatingSystemVersion;
        NSString *version = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"0.0.0";
        how.HTTPAdditionalHeaders = @{@"User-Agent": [NSString stringWithFormat:@"IS2/%@ (iOS %ld.%ld) %@", version, (long)os.majorVersion, (long)os.minorVersion,
                                                      Text(ps2::Achievements::libraryName())]};
        NSURLSession *session = [NSURLSession sessionWithConfiguration:how];
        _session = session;

        NSURL *folder = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject;
        [NSFileManager.defaultManager createDirectoryAtURL:folder withIntermediateDirectories:YES attributes:nil error:nil];
        const std::string waiting = folder ? std::string([folder URLByAppendingPathComponent:@"unlocks-waiting.txt"].fileSystemRepresentation) : std::string();
        _core = std::make_unique<ps2::Achievements>([session](const std::string &url, const std::string &post, const std::string &type, ps2::Achievements::Answer answer) {
            NSURL *to = [NSURL URLWithString:Text(url)];
            // (Only ever over a secure connection: the player's token is in what is sent.)
            if (!to || ![to.scheme isEqualToString:@"https"]) { answer(ps2::Achievements::kNoConnection, ""); return; }
            NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:to];
            if (!post.empty()) {
                request.HTTPMethod = @"POST";
                request.HTTPBody = [NSData dataWithBytes:post.data() length:post.size()];
                [request setValue:Text(type.empty() ? "application/x-www-form-urlencoded" : type) forHTTPHeaderField:@"Content-Type"];
            }
            [[session dataTaskWithRequest:request completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
                if (error || ![response isKindOfClass:NSHTTPURLResponse.class]) {
                    answer(ps2::Achievements::kNoConnection, error ? Plain(error.localizedDescription) : std::string());
                    return;
                }
                answer((int)((NSHTTPURLResponse *)response).statusCode, data.length ? std::string((const char *)data.bytes, data.length) : std::string());
            }] resume];
        }, waiting);
        _core->onLog = [](const std::string &s) { CrashLogAppend(s.c_str()); };
        __weak TrophyClient *weakSelf = self;
        _core->onEvent = [weakSelf](const ps2::TrophyEvent &e) {
            using K = ps2::TrophyEvent;
            NSString *kind = @"";
            NSData *json = nil;
            switch (e.kind) {
            case K::Ready: kind = @"ready"; json = Json(Fields(e.game)); break;
            case K::NoSet: kind = @"noSet"; break;
            case K::Unlocked: kind = @"unlocked"; json = Json(Fields(e.trophy)); break;
            case K::Progress: kind = @"progress"; json = Json(Fields(e.trophy)); break;
            case K::ProgressGone: kind = @"progressGone"; break;
            case K::Finished: kind = @"finished"; break;
            case K::Offline: kind = @"offline"; break;
            case K::Online: kind = @"online"; break;
            case K::Trouble: kind = @"trouble"; break;
            case K::SignedOut: kind = @"signedOut"; break;
            }
            NSString *text = Text(e.text);
            dispatch_async(dispatch_get_main_queue(), ^{
                TrophyClient *me = weakSelf;
                if (me.eventHandler) me.eventHandler(kind, json, text);
            });
        };
    }
    return self;
}

- (void *)core { return _core.get(); }

static ps2::Achievements::UserDone UserAnswer(TrophyAnswer completion) {
    TrophyAnswer kept = [completion copy];
    return [kept](const ps2::TrophyUser *user, const std::string &why) { Answer(kept, user ? Json(Fields(*user)) : nil, why); };
}
static ps2::Achievements::GameDone GameAnswer(TrophyAnswer completion) {
    TrophyAnswer kept = [completion copy];
    return [kept](const ps2::TrophyGame *game, const std::string &why) { Answer(kept, game ? Json(Fields(*game)) : nil, why); };
}

- (void)signInWithName:(NSString *)name password:(NSString *)password completion:(TrophyAnswer)completion {
    _core->signIn(Plain(name), Plain(password), UserAnswer(completion));
}
- (void)resumeWithName:(NSString *)name token:(NSString *)token completion:(TrophyAnswer)completion {
    _core->resume(Plain(name), Plain(token), UserAnswer(completion));
}
- (void)signOut { _core->signOut(); }
- (void)startDisc:(NSString *)number { _core->start(Plain(number)); }
- (void)stopDisc { _core->stop(); }
- (void)idle { _core->idle(); }

- (NSData *)runningGame {
    ps2::TrophyGame game;
    return _core->running(&game) ? Json(Fields(game)) : nil;
}

- (NSString *)whereInGame { return Text(_core->where()); }

- (void)fetchDisc:(NSString *)number completion:(TrophyAnswer)completion { _core->fetchGame(Plain(number), GameAnswer(completion)); }
- (void)fetchGame:(uint32_t)identifier completion:(TrophyAnswer)completion { _core->fetchGame(identifier, GameAnswer(completion)); }

- (void)fetchAllWithCompletion:(TrophyAnswer)completion {
    TrophyAnswer kept = [completion copy];
    _core->fetchAll([kept](const std::vector<ps2::TrophyCount> *games, const std::string &why) {
        NSMutableArray *all = nil;
        if (games) {
            all = [NSMutableArray array];
            for (const ps2::TrophyCount &g : *games)
                [all addObject:@{@"id": @(g.id), @"total": @(g.total), @"unlocked": @(g.unlocked), @"title": Text(g.title), @"picture": Text(g.picture)}];
        }
        Answer(kept, all ? Json(all) : nil, why);
    });
}

+ (NSString *)numberOfDiscAtPath:(NSString *)path {
    ps2::Disc disc;
    std::string why;
    if (!disc.open(path.fileSystemRepresentation, &why)) return @"";
    return Text(ps2::Achievements::discNumber(disc));
}

@end
