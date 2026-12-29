#pragma once
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// A manual on a list page: its address as the page has it (it can be relative), and its title.
@interface ManualLink : NSObject
@property (nonatomic, readonly) NSString *href;
@property (nonatomic, readonly) NSString *title;
@end

/// Finds manuals on web pages and plans booklets (ManualIndex.h does the work).
@interface ManualFinder : NSObject
+ (NSArray<ManualLink *> *)manualsIn:(NSString *)html NS_SWIFT_NAME(manuals(in:));
/// The pages for a game's letter that this one links to.
+ (NSArray<NSString *> *)pagesIn:(NSString *)html forGame:(NSString *)game NS_SWIFT_NAME(pages(in:game:));
/// 0...100; from 88 on it is that game's.
+ (NSInteger)likenessOf:(NSString *)title toGame:(NSString *)game serial:(NSString *)serial NS_SWIFT_NAME(likeness(of:game:serial:));
/// The booklet's pages for a file whose pages have these shapes (width / height): 3 * page, plus 1 for its left half or 2 for its right one.
+ (NSArray<NSNumber *> *)leavesForShapes:(NSArray<NSNumber *> *)shapes NS_SWIFT_NAME(leaves(shapes:));
@end

NS_ASSUME_NONNULL_END
