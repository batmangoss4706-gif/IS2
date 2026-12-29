#import "ManualFinder.h"
#include "ManualIndex.h"

static std::string text(NSString *s) { const char *c = s.UTF8String; return c ? c : ""; }
static NSString *back(const std::string &s) { return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding]; }

@implementation ManualLink
- (instancetype)initWithHref:(NSString *)href title:(NSString *)title {
    if ((self = [super init])) { _href = [href copy]; _title = [title copy]; }
    return self;
}
@end

@implementation ManualFinder

+ (NSArray<ManualLink *> *)manualsIn:(NSString *)html {
    NSMutableArray<ManualLink *> *all = [NSMutableArray array];
    for (const manual::Link &l : manual::manuals(text(html))) {
        NSString *href = back(l.href), *title = back(l.text);
        if (href && title) [all addObject:[[ManualLink alloc] initWithHref:href title:title]];
    }
    return all;
}

+ (NSArray<NSString *> *)pagesIn:(NSString *)html forGame:(NSString *)game {
    NSMutableArray<NSString *> *all = [NSMutableArray array];
    for (const std::string &p : manual::pages(text(html), text(game))) if (NSString *s = back(p)) [all addObject:s];
    return all;
}

+ (NSInteger)likenessOf:(NSString *)title toGame:(NSString *)game serial:(NSString *)serial { return manual::likeness(text(title), text(game), text(serial)); }

+ (NSArray<NSNumber *> *)leavesForShapes:(NSArray<NSNumber *> *)shapes {
    std::vector<float> s;
    for (NSNumber *n in shapes) s.push_back(n.floatValue);
    NSMutableArray<NSNumber *> *all = [NSMutableArray array];
    for (const manual::Leaf &l : manual::leaves(s)) [all addObject:@(l.page * 3 + (l.half == manual::Leaf::Left ? 1 : l.half == manual::Leaf::Right ? 2 : 0))];
    return all;
}

@end
