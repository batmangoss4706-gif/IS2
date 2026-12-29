// What is on a memory card, for the app's own screens (ps2core/cardfiles.h). A card is given by its folder's path.
// None of this is quick enough for the main thread when a card is full.
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface CardSaveInfo : NSObject
/// Its folder on the card: "BASLUS-21355GAME".
@property (nonatomic, readonly, copy) NSString *folder;
/// What the game calls it, in two lines; the folder's name if it says nothing.
@property (nonatomic, readonly, copy) NSString *title;
@property (nonatomic, readonly, copy) NSString *subtitle;
/// "SLUS-21355", or "".
@property (nonatomic, readonly, copy) NSString *serial;
@property (nonatomic, readonly) int64_t bytes;
@property (nonatomic, readonly) NSDate *modified;
/// It lies in the card file of a game with a card driver of its own: it can be looked at and copied, not deleted.
@property (nonatomic, readonly) BOOL locked;
@end

@interface CardReader : NSObject
/// The newest first.
+ (NSArray<CardSaveInfo *> *)savesOnCard:(NSString *)card NS_SWIFT_NAME(saves(onCard:));
/// Its 3D icon going round once, in so many pictures; empty if it has none that can be shown.
/// `seconds`: how long one round takes.
+ (NSArray<UIImage *> *)picturesOf:(CardSaveInfo *)save onCard:(NSString *)card size:(int)size count:(int)count NS_SWIFT_NAME(pictures(of:onCard:size:count:));
/// Copies it, in place of one with the same name.
+ (BOOL)copySave:(CardSaveInfo *)save fromCard:(NSString *)card toCard:(NSString *)other error:(NSError **)error NS_SWIFT_NAME(copy(_:fromCard:toCard:));
+ (BOOL)deleteSave:(CardSaveInfo *)save onCard:(NSString *)card NS_SWIFT_NAME(delete(_:onCard:));
/// As a .psu file, which other programs read too.
+ (nullable NSData *)fileOf:(CardSaveInfo *)save onCard:(NSString *)card NS_SWIFT_NAME(file(of:onCard:));
/// The names of the saves in a file from elsewhere: a single one (.psu) or a whole card (.ps2).
+ (nullable NSArray<NSString *> *)savesInFile:(NSString *)path error:(NSError **)error NS_SWIFT_NAME(names(inFile:));
/// Puts them on a card, in place of ones with the same names. Returns how many.
+ (nullable NSNumber *)addSavesInFile:(NSString *)path toCard:(NSString *)card error:(NSError **)error NS_SWIFT_NAME(add(fromFile:toCard:));
@end

NS_ASSUME_NONNULL_END
