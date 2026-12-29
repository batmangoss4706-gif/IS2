#import "DiscPainter.h"
#import <CoreGraphics/CoreGraphics.h>
#include "DiscOptics.h"

namespace {

CGColorSpaceRef rgb() {
    static CGColorSpaceRef s = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    return s;
}

optics::V3 way(DiscWay w) { return {static_cast<float>(w.x), static_cast<float>(w.y), static_cast<float>(w.z)}; }

/// Takes over the pixels (RGBA).
UIImage *picture(NSMutableData *px, NSInteger n, CGImageAlphaInfo alpha) {
    CGDataProviderRef from = CGDataProviderCreateWithCFData((__bridge CFDataRef)px);
    if (!from) return nil;
    CGImageRef image = CGImageCreate((size_t)n, (size_t)n, 8, 32, (size_t)n * 4, rgb(), (CGBitmapInfo)alpha | kCGBitmapByteOrder32Big, from, nullptr, true, kCGRenderingIntentDefault);
    CGDataProviderRelease(from);
    if (!image) return nil;
    UIImage *made = [UIImage imageWithCGImage:image scale:1 orientation:UIImageOrientationUp];
    CGImageRelease(image);
    return made;
}

/// A picture made small, upright, as RGBA.
struct Small {
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    optics::Photo photo() const { return {px.data(), w, h}; }
};
Small small(UIImage *image, CGFloat wide) {
    Small out;
    const CGSize size = image.size;
    if (size.width < 1 || size.height < 1) return out;
    const CGFloat k = MIN(1.0, wide / size.width);
    out.w = MAX(1, (int)lround(size.width * k)); out.h = MAX(1, MIN(4096, (int)lround(size.height * k)));
    out.px.assign((size_t)out.w * (size_t)out.h * 4, 0);
    CGContextRef c = CGBitmapContextCreate(out.px.data(), (size_t)out.w, (size_t)out.h, 8, (size_t)out.w * 4, rgb(),
                                           (CGBitmapInfo)kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    if (!c) return Small{};
    CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
    // UIKit draws from the top down.
    CGContextTranslateCTM(c, 0, out.h);
    CGContextScaleCTM(c, 1, -1);
    UIGraphicsPushContext(c);
    [image drawInRect:CGRectMake(0, 0, out.w, out.h)];
    UIGraphicsPopContext();
    CGContextRelease(c);
    return out;
}

} // namespace

@implementation DiscPainter

+ (UIImage *)undersideRight:(DiscWay)right down:(DiscWay)down blue:(BOOL)blue size:(NSInteger)size {
    NSMutableData *px = size > 0 ? [NSMutableData dataWithLength:(NSUInteger)(size * size * 4)] : nil;
    if (!px) return nil;
    optics::discBack(static_cast<uint8_t *>(px.mutableBytes), (int)size, way(right), way(down), blue);
    return picture(px, size, kCGImageAlphaNoneSkipLast);
}

+ (UIImage *)glossRight:(DiscWay)right down:(DiscWay)down size:(NSInteger)size {
    NSMutableData *px = size > 0 ? [NSMutableData dataWithLength:(NSUInteger)(size * size * 4)] : nil;
    if (!px) return nil;
    optics::gloss(static_cast<uint8_t *>(px.mutableBytes), (int)size, way(right), way(down));
    return picture(px, size, kCGImageAlphaPremultipliedLast);
}

+ (DiscSpot)discIn:(UIImage *)picture {
    const Small s = small(picture, 220);
    if (s.px.empty()) return {0.5, 0.5, 0.5, false};
    const optics::Circle c = optics::findDisc(s.photo());
    return {c.x, c.y, c.r, c.sure};
}

+ (PaperSpot)paperIn:(UIImage *)picture {
    const Small s = small(picture, 1000);
    if (s.px.empty()) return {0, 0, 1, 1, 0.4744, 0.5256, false};
    const optics::Photo p = s.photo();
    const optics::Box b = optics::findPaper(p);
    const optics::Folds f = optics::findFolds(p, b);
    return {b.x0, b.y0, b.x1, b.y1, f.from, f.to, f.sure};
}

@end
