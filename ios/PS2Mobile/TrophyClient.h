#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN

typedef void (^TrophyAnswer)(NSData *_Nullable json, NSString *why);

/// Achievements from RetroAchievements.org for the app's screens; the work is in core/src/achievements.cpp.
/// Answers and events come on the main thread, games and lists as JSON.
@interface TrophyClient : NSObject

/// ready (json), noSet, unlocked (json: one trophy), progress (the same), progressGone, finished, offline, online, trouble, signedOut
@property (nonatomic, copy, nullable) void (^eventHandler)(NSString *kind, NSData *_Nullable json, NSString *text);

/// json: {name, shownName, token, picture, points, casualPoints}. The password isn't kept anywhere.
- (void)signInWithName:(NSString *)name password:(NSString *)password completion:(TrophyAnswer)completion;
- (void)resumeWithName:(NSString *)name token:(NSString *)token completion:(TrophyAnswer)completion;
- (void)signOut;

/// The running game, by its disc's number.
- (void)startDisc:(NSString *)number;
- (void)stopDisc;
- (nullable NSData *)runningGame;
/// Where the player is in it ("Racing in San Diego"), or "".
- (NSString *)whereInGame;
/// About once a second while no game runs.
- (void)idle;

/// A game's list without playing it. No json and an empty `why`: there is no set for it.
- (void)fetchDisc:(NSString *)number completion:(TrophyAnswer)completion;
- (void)fetchGame:(uint32_t)identifier completion:(TrophyAnswer)completion;
/// Every PS2 game the player has unlocked something in.
- (void)fetchAllWithCompletion:(TrophyAnswer)completion;

/// What RetroAchievements knows a disc by. Reads some MB of it: not on the main thread. "" if it isn't a PS2 disc.
+ (NSString *)numberOfDiscAtPath:(NSString *)path;

/// For the emulator (a ps2::Achievements).
@property (nonatomic, readonly) void *core;
@end

NS_ASSUME_NONNULL_END
