#pragma once
#import <UIKit/UIKit.h>
#include <stdbool.h>

NS_ASSUME_NONNULL_BEGIN

/// A direction in the room as the player sees it: x to the right, y down, z towards the player.
typedef struct { double x, y, z; } DiscWay;
/// A disc in a picture: its middle and radius as parts of the picture's width. `sure`: it was really seen.
typedef struct { double x, y, r; bool sure; } DiscSpot;
/// A sheet of paper in a picture (parts of the picture), and the folds beside its spine (parts of the paper's width).
typedef struct { double left, top, right, bottom, from, to; bool folded; } PaperSpot;

/// Light on a disc, and where discs and covers are in the pictures the player adds (DiscOptics.h does the work).
@interface DiscPainter : NSObject
/// The rainbow side, `size` pixels wide, for a disc whose picture's right and down point there.
+ (nullable UIImage *)undersideRight:(DiscWay)right down:(DiscWay)down blue:(BOOL)blue size:(NSInteger)size NS_SWIFT_NAME(underside(right:down:blue:size:));
/// The shine on the printed side.
+ (nullable UIImage *)glossRight:(DiscWay)right down:(DiscWay)down size:(NSInteger)size NS_SWIFT_NAME(gloss(right:down:size:));
/// Both take a moment: not on the main thread.
+ (DiscSpot)discIn:(UIImage *)picture NS_SWIFT_NAME(disc(in:));
+ (PaperSpot)paperIn:(UIImage *)picture NS_SWIFT_NAME(paper(in:));
@end

NS_ASSUME_NONNULL_END
