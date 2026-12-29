#import "CardReader.h"
#include "ps2core/cardfiles.h"
#include <cmath>
#include <string>
#include <vector>

// Titles are in Shift-JIS, mostly with letters as wide as the Japanese ones: those become ordinary ones.
static NSString *Words(const std::string &bytes) {
    if (bytes.empty()) return @"";
    NSString *s = [[NSString alloc] initWithBytes:bytes.data() length:bytes.size() encoding:NSShiftJISStringEncoding];
    if (!s) s = [[NSString alloc] initWithBytes:bytes.data() length:bytes.size() encoding:NSISOLatin1StringEncoding];
    if (!s) return @"";
    NSMutableString *out = [NSMutableString stringWithCapacity:s.length];
    for (NSUInteger i = 0; i < s.length; ++i) {
        unichar c = [s characterAtIndex:i];
        if (c >= 0xFF01 && c <= 0xFF5E) c = (unichar)(c - 0xFEE0);
        else if (c == 0x3000 || c < 32) c = ' ';
        [out appendFormat:@"%C", c];
    }
    return [out stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}
static NSError *Trouble(const std::string &why) {
    NSString *text = [NSString stringWithUTF8String:why.c_str()] ?: @"it couldn't be read";
    return [NSError errorWithDomain:@"PS2Mobile" code:6 userInfo:@{NSLocalizedDescriptionKey: text}];
}

@implementation CardSaveInfo {
@public
    ps2::CardSave _save;
}
- (instancetype)initWithSave:(const ps2::CardSave &)save {
    if ((self = [super init])) {
        _save = save;
        _folder = [NSString stringWithUTF8String:save.folder.c_str()] ?: @"";
        const size_t line = save.line > 0 && save.line < save.title.size() ? save.line : save.title.size();
        NSString *first = Words(save.title.substr(0, line)), *second = Words(save.title.substr(line));
        _title = first.length ? first : second.length ? second : _folder;
        _subtitle = first.length ? second : @"";
        _serial = [NSString stringWithUTF8String:save.serial().c_str()] ?: @"";
        _bytes = (int64_t)save.bytes;
        _modified = [NSDate dateWithTimeIntervalSince1970:(NSTimeInterval)save.modified];
        _locked = save.raw;
    }
    return self;
}
@end

@implementation CardReader

+ (NSArray<CardSaveInfo *> *)savesOnCard:(NSString *)card {
    NSMutableArray<CardSaveInfo *> *all = [NSMutableArray array];
    for (const ps2::CardSave &s : ps2::listSaves(card.fileSystemRepresentation)) [all addObject:[[CardSaveInfo alloc] initWithSave:s]];
    return all;
}

+ (NSArray<UIImage *> *)picturesOf:(CardSaveInfo *)save onCard:(NSString *)card size:(int)size count:(int)count {
    ps2::WholeSave whole;
    ps2::SaveIcon icon;
    if (save->_save.icon.empty() || !ps2::readSave(card.fileSystemRepresentation, save->_save, &whole)) return @[];
    const std::vector<uint8_t> *model = nullptr, *sys = nullptr;
    for (const ps2::SaveFile &f : whole.files) {
        if (f.name == save->_save.icon) model = &f.data;
        if (f.name == "icon.sys") sys = &f.data;
    }
    if (!model || !sys || !ps2::parseIcon(*model, *sys, &icon)) return @[];
    NSMutableArray<UIImage *> *all = [NSMutableArray array];
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    // One round takes six seconds; whatever moves on the icon goes round a whole number of times meanwhile.
    const float times = icon.seconds > 0 ? std::fmax(1.0f, std::round(6.0f / icon.seconds)) : 0.0f;
    for (int i = 0; i < count; ++i) {
        const float part = (float)i / (float)count;
        const std::vector<uint32_t> px = ps2::drawIcon(icon, size, part * 6.2831853f, part * times);
        CFDataRef data = CFDataCreate(NULL, reinterpret_cast<const UInt8 *>(px.data()), (CFIndex)(px.size() * 4));
        CGDataProviderRef from = data ? CGDataProviderCreateWithCFData(data) : NULL;
        CGImageRef image = from ? CGImageCreate((size_t)size, (size_t)size, 8, 32, (size_t)size * 4, space,
                                                (CGBitmapInfo)((uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapByteOrder32Big), from, NULL, true, kCGRenderingIntentDefault) : NULL;
        if (image) [all addObject:[UIImage imageWithCGImage:image]];
        if (image) CGImageRelease(image);
        if (from) CGDataProviderRelease(from);
        if (data) CFRelease(data);
    }
    CGColorSpaceRelease(space);
    return all;
}

+ (BOOL)copySave:(CardSaveInfo *)save fromCard:(NSString *)card toCard:(NSString *)other error:(NSError **)error {
    ps2::WholeSave whole;
    std::string why = "the save couldn't be read";
    if (ps2::readSave(card.fileSystemRepresentation, save->_save, &whole) && ps2::writeSave(other.fileSystemRepresentation, whole, &why)) return YES;
    if (error) *error = Trouble(why);
    return NO;
}

+ (BOOL)deleteSave:(CardSaveInfo *)save onCard:(NSString *)card {
    return !save.locked && ps2::removeSave(card.fileSystemRepresentation, save->_save.folder);
}

+ (NSData *)fileOf:(CardSaveInfo *)save onCard:(NSString *)card {
    ps2::WholeSave whole;
    if (!ps2::readSave(card.fileSystemRepresentation, save->_save, &whole)) return nil;
    const std::vector<uint8_t> file = ps2::toPsu(whole);
    return [NSData dataWithBytes:file.data() length:file.size()];
}

+ (NSArray<NSString *> *)savesInFile:(NSString *)path error:(NSError **)error {
    std::vector<ps2::WholeSave> all;
    std::string why;
    if (!ps2::savesInFile(path.fileSystemRepresentation, &all, &why)) { if (error) *error = Trouble(why); return nil; }
    NSMutableArray<NSString *> *names = [NSMutableArray array];
    for (const ps2::WholeSave &w : all) [names addObject:[NSString stringWithUTF8String:w.folder.c_str()] ?: @"?"];
    return names;
}

+ (NSNumber *)addSavesInFile:(NSString *)path toCard:(NSString *)card error:(NSError **)error {
    std::vector<ps2::WholeSave> all;
    std::string why;
    NSInteger done = 0;
    if (ps2::savesInFile(path.fileSystemRepresentation, &all, &why))
        for (const ps2::WholeSave &w : all) { if (ps2::writeSave(card.fileSystemRepresentation, w, &why)) ++done; }
    if (!done) { if (error) *error = Trouble(why); return nil; }
    return @(done);
}

@end
