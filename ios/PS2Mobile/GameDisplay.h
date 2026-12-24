// The game's picture on screen: a Metal layer the emulator hands its frames to directly
// (no images, no SwiftUI updates per frame), with smoothing, enlarging and sharpening on
// the GPU (DisplayShader.h).
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface GameDisplay : UIView
/// YES: smooth edges, no colour bands, sharpened. NO: the picture in plain squares.
@property (atomic) BOOL smooth;
/// Retro look: 0 none, 1 old TV, 2 arcade monitor, 3 video tape, 4 16-bit console, 5 pocket
/// console, 6 black and white TV, 7 CRT TV. It takes the place of enlarging and sharpening.
@property (atomic) int filter;
/// How strong the look is, 0 to 1.
@property (atomic) float filterAmount;
/// Shows a picture (32-bit RGBX). Any thread; the pixels are copied. Returns at once: if the
/// screen is still busy with earlier ones, this one is dropped.
- (void)showPixels:(const uint32_t *)pixels width:(size_t)width height:(size_t)height;
/// Seconds each picture stays up at least (1/30 for a 30 fps game). Pictures that come in a
/// burst after a slow one are then shown evenly instead of faster than the game runs, and the
/// ones waiting cover for the next slow one. 0: as they come.
@property (atomic) double frameTime;
/// How even the pictures were since the last call: how many stayed up for the right time, how
/// many in all, and the longest any stayed up (milliseconds).
- (void)takePaceEven:(int *)even total:(int *)total longest:(int *)longestMs;
/// Pictures put on screen and dropped so far.
@property (atomic, readonly) uint64_t shown;
@property (atomic, readonly) uint64_t dropped;
/// How warm the phone is: 0 the full picture filter at the screen's own resolution; 1 (warm) the
/// same filter at two thirds of it, less than half the work; 2 (hot) plain blending on top of that.
@property (atomic) int economy;
/// Seconds the GPU has spent on the picture filter so far.
@property (nonatomic, readonly) double gpuSeconds;
@end

NS_ASSUME_NONNULL_END
