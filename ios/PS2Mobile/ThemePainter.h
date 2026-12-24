#pragma once
#import <Foundation/Foundation.h>
#include <stdbool.h>

NS_ASSUME_NONNULL_BEGIN

/// What a theme looks like. Colours are 0xRRGGBB.
typedef struct {
    uint32_t shell;            ///< console, controller, buttons
    uint32_t light;            ///< light strips, signs, glow of a pressed button
    uint32_t wallLeft, wallRight;
    uint32_t ink;              ///< signs on pale buttons
    float plain, metal, clear; ///< what the shell is made of
    bool pale;                 ///< light buttons with printed signs
} ThemeLook;

/// Paints the app's own pictures in a theme's colours (ThemePaint.h does the work).
@interface ThemePainter : NSObject
/// The finished picture file (JPEG or PNG) that takes the place of `name`, or nil. Slow: not on the main thread.
+ (nullable NSData *)picture:(NSString *)name look:(ThemeLook)look;
@end

NS_ASSUME_NONNULL_END
