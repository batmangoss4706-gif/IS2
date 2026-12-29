#import "ThemePainter.h"
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#include "ThemePad.h"

namespace {

/// A picture from the app, unpacked to RGBA with its numbers as they are.
struct Loaded {
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    operator theme::Picture() const { return px.empty() ? theme::Picture{} : theme::Picture{px.data(), w, h}; }
};

CGColorSpaceRef rgb() {
    static CGColorSpaceRef s = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    return s;
}

Loaded load(NSString *name) {
    Loaded out;
    NSString *path = [NSBundle.mainBundle pathForResource:name ofType:nil];
    CGImageSourceRef source = path ? CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:path], nullptr) : nullptr;
    CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
    if (source) CFRelease(source);
    if (!image) return out;
    // The numbers are light, not colours: nothing may convert them on the way.
    if (CGColorSpaceGetModel(CGImageGetColorSpace(image)) == kCGColorSpaceModelRGB) {
        if (CGImageRef raw = CGImageCreateCopyWithColorSpace(image, rgb())) { CGImageRelease(image); image = raw; }
    }
    out.w = (int)CGImageGetWidth(image); out.h = (int)CGImageGetHeight(image);
    out.px.assign((size_t)out.w * (size_t)out.h * 4, 0);
    CGContextRef c = CGBitmapContextCreate(out.px.data(), (size_t)out.w, (size_t)out.h, 8, (size_t)out.w * 4, rgb(),
                                           (CGBitmapInfo)kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    if (c) {
        CGContextSetBlendMode(c, kCGBlendModeCopy);
        CGContextSetInterpolationQuality(c, kCGInterpolationNone);
        CGContextDrawImage(c, CGRectMake(0, 0, out.w, out.h), image);
        CGContextRelease(c);
    } else out = Loaded{};
    CGImageRelease(image);
    return out;
}

NSData *file(std::vector<uint8_t> &px, int w, int h, bool png) {
    CGContextRef c = CGBitmapContextCreate(px.data(), (size_t)w, (size_t)h, 8, (size_t)w * 4, rgb(),
                                           (CGBitmapInfo)(png ? kCGImageAlphaPremultipliedLast : kCGImageAlphaNoneSkipLast) | kCGBitmapByteOrder32Big);
    CGImageRef image = c ? CGBitmapContextCreateImage(c) : nullptr;
    if (c) CGContextRelease(c);
    if (!image) return nil;
    NSMutableData *data = [NSMutableData data];
    CGImageDestinationRef to = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data, png ? CFSTR("public.png") : CFSTR("public.jpeg"), 1, nullptr);
    bool ok = false;
    if (to) {
        CGImageDestinationAddImage(to, image, (__bridge CFDictionaryRef)@{(__bridge NSString *)kCGImageDestinationLossyCompressionQuality : @0.92});
        ok = CGImageDestinationFinalize(to);
        CFRelease(to);
    }
    CGImageRelease(image);
    return ok ? data : nil;
}

/// Which layers a picture is made of, and where the console's part of them starts.
struct Room { const char *name, *layers; bool studio; int x, y, rows; float devices; int logo; };
constexpr Room kRooms[] = {
#include "ThemeRooms.h"
};

}  // namespace

@implementation ThemePainter

+ (NSData *)picture:(NSString *)name look:(ThemeLook)l {
    theme::Look look;
    look.shell = l.shell; look.light = l.light; look.wallLeft = l.wallLeft; look.wallRight = l.wallRight; look.ink = l.ink;
    look.plain = l.plain; look.metal = l.metal; look.clear = l.clear; look.pale = l.pale;
    for (const Room &room : kRooms) if ([name isEqualToString:@(room.name)]) return [self room:room look:look];
    if ([name isEqualToString:@"PadGlass.png"]) return [self pad:look];
    // Small pictures with a little purple print.
    Loaded small = load(name);
    if (small.px.empty()) return nil;
    theme::tint(small.px.data(), small.px.size() / 4, look);
    return file(small.px, small.w, small.h, true);
}

+ (NSData *)room:(const Room &)room look:(const theme::Look &)look {
    auto layer = [&](const char *part) { return load([NSString stringWithFormat:@"Lay%s%s.jpg", room.layers, part]); };
    const Loaded table = load(room.studio ? @"FilmStudio.png" : @"FilmRoom.png"), base = layer("Base"), devices = layer("Devices"), left = layer("Left"), right = layer("Right"),
                 plain = layer("Plain"), metal = look.metal > 0 ? layer("Metal") : Loaded{}, clear = look.clear > 0 ? layer("Clear") : Loaded{};
    const theme::Film film(table);
    if (!film.ok() || base.px.empty()) return nil;
    // Every layer of the whole picture has to be as large as the first, and those of the console the same as each other.
    for (const Loaded *p : {&devices, &left, &right}) if (!p->px.empty() && (p->w != base.w || p->h != base.h)) return nil;
    for (const Loaded *p : {&metal, &clear}) if (!p->px.empty() && (p->w != plain.w || p->h != plain.h)) return nil;
    theme::Scene scene;
    scene.base = base; scene.devices = devices; scene.wallLeft = left; scene.wallRight = right;
    scene.plain = plain; scene.metal = metal; scene.clear = clear;
    scene.x = room.x; scene.y = room.y; scene.deviceLight = room.devices; scene.logo = room.logo;
    std::vector<uint8_t> out((size_t)base.w * (size_t)base.h * 4, 0);
    uint8_t *px = out.data();
    const int rows = room.rows > 0 ? MIN(room.rows, base.h) : base.h, bands = 16;
    dispatch_apply(bands, DISPATCH_APPLY_AUTO, ^(size_t i) {
        theme::paint(scene, look, film, px, rows * (int)i / bands, rows * ((int)i + 1) / bands);
    });
    return file(out, base.w, base.h, false);
}

+ (NSData *)pad:(const theme::Look &)look {
    const Loaded table = load(@"FilmRoom.png"), shape = load(@"LayPadShape.png"), signs = load(@"LayPadSigns.png"), base = load(@"LayPadBase.jpg"),
                 plain = load(@"LayPadPlain.jpg"), metal = load(@"LayPadMetal.jpg"), held = load(@"LayPadHeld.jpg");
    const theme::Film film(table);
    if (!film.ok() || base.px.empty()) return nil;
    for (const Loaded *p : {&shape, &signs, &plain, &metal, &held}) if (p->w != base.w || p->h != base.h) return nil;
    theme::Pad pad;
    pad.shape = shape; pad.signs = signs; pad.base = base; pad.plain = plain; pad.metal = metal; pad.held = held;
    std::vector<uint8_t> out((size_t)theme::kPadWidth * (size_t)theme::kPadHeight * 4, 0);
    uint8_t *px = out.data();
    dispatch_apply(sizeof theme::kControls / sizeof theme::kControls[0], DISPATCH_APPLY_AUTO, ^(size_t i) {
        theme::paint(pad, theme::kControls[i], look, film, px, theme::kPadWidth);
    });
    return file(out, theme::kPadWidth, theme::kPadHeight, true);
}

@end
