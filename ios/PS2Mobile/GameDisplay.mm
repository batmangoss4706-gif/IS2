#import "GameDisplay.h"
#import "CrashLog.h"
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include "DisplayShader.h"

namespace {
struct DisplayInfo { float srcW, srcH, dstW, dstH, sharp, style, time, amount, bands; };   // as in the shader
constexpr int kSlots = 3;
}

@implementation GameDisplay {
    id<MTLDevice> _device;
    id<MTLCommandQueue> _commands;
    id<MTLRenderPipelineState> _smoothPipe, _enlargePipe, _sharpenPipe, _plainPipe, _softPipe, _retroPipe;
    id<MTLTexture> _frames[kSlots];              // pictures from the emulator, used in turn
    id<MTLTexture> _clean, _big;                 // after smoothEdges; after enlarge
    dispatch_queue_t _queue;                     // encodes; may wait for the screen
    dispatch_semaphore_t _free;                  // free slots in _frames
    int _next, _last;                            // _last: the slot shown most recently, -1 at first
    std::atomic<bool> _bands;                    // a 16-bit picture: its colour steps need smoothing out
    std::atomic<bool> _background;
    std::atomic<int> _economy, _filter;
    std::atomic<float> _amount;
    std::atomic<uint64_t> _shown, _dropped, _gpuMicros;
    std::mutex _paceMutex;                       // for the three below
    double _lastOnScreen, _longest;
    int _even, _total;
}

+ (Class)layerClass { return [CAMetalLayer class]; }

- (instancetype)initWithFrame:(CGRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.smooth = YES;
    _amount = 1; _last = -1;
    self.opaque = YES;
    self.backgroundColor = UIColor.blackColor;
    self.userInteractionEnabled = NO;
    _queue = dispatch_queue_create("ps2.display", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    _free = dispatch_semaphore_create(kSlots);
    _device = MTLCreateSystemDefaultDevice();
    _commands = [_device newCommandQueue];
    CAMetalLayer *layer = (CAMetalLayer *)self.layer;
    layer.device = _device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    layer.opaque = YES;
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    layer.colorspace = space;
    CGColorSpaceRelease(space);
    NSError *err = nil;
    MTLCompileOptions *opt = [MTLCompileOptions new];
    id<MTLLibrary> lib = [_device newLibraryWithSource:[NSString stringWithUTF8String:kDisplayShader] options:opt error:&err];
    if (!lib) { CrashLogAppend((std::string("[display] shader: ") + (err.localizedDescription.UTF8String ?: "?") + "\n").c_str()); return self; }
    auto pipe = [&](NSString *name, MTLPixelFormat format) -> id<MTLRenderPipelineState> {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"fullScreen"];
        d.fragmentFunction = [lib newFunctionWithName:name];
        d.colorAttachments[0].pixelFormat = format;
        NSError *e = nil;
        id<MTLRenderPipelineState> p = [self->_device newRenderPipelineStateWithDescriptor:d error:&e];
        if (!p) CrashLogAppend((std::string("[display] ") + name.UTF8String + ": " + (e.localizedDescription.UTF8String ?: "?") + "\n").c_str());
        return p;
    };
    _smoothPipe = pipe(@"smoothPass", MTLPixelFormatRGB10A2Unorm);
    _enlargePipe = pipe(@"enlargePass", MTLPixelFormatRGB10A2Unorm);
    _sharpenPipe = pipe(@"sharpenPass", MTLPixelFormatBGRA8Unorm);
    _softPipe = pipe(@"softPass", MTLPixelFormatBGRA8Unorm);
    _retroPipe = pipe(@"retroPass", MTLPixelFormatBGRA8Unorm);
    _plainPipe = pipe(@"plainPass", MTLPixelFormatBGRA8Unorm);
    // iOS stops apps that use the GPU while in the background.
    NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
    [nc addObserver:self selector:@selector(wentToBackground) name:UIApplicationDidEnterBackgroundNotification object:nil];
    [nc addObserver:self selector:@selector(cameBack) name:UIApplicationWillEnterForegroundNotification object:nil];
    return self;
}

- (void)dealloc { [NSNotificationCenter.defaultCenter removeObserver:self]; }
- (void)wentToBackground { _background = true; }
- (void)cameBack { _background = false; }
- (uint64_t)shown { return _shown.load(); }
- (uint64_t)dropped { return _dropped.load(); }
- (double)gpuSeconds { return _gpuMicros.load() * 1e-6; }

- (void)onScreenAt:(double)time wanted:(double)wanted {
    if (time <= 0) return;                       // never made it to the screen
    std::lock_guard<std::mutex> lock(_paceMutex);
    const double up = time - _lastOnScreen;
    _lastOnScreen = time;
    if (up <= 0 || up > 1 || wanted <= 0) return;    // the first one, or after a pause
    ++_total;
    if (std::fabs(up - wanted) < 0.006) ++_even;
    if (up > _longest) _longest = up;
}

- (void)takePaceEven:(int *)even total:(int *)total longest:(int *)longestMs {
    std::lock_guard<std::mutex> lock(_paceMutex);
    *even = _even; *total = _total; *longestMs = (int)std::lround(_longest * 1000);
    _even = _total = 0; _longest = 0;
}

- (int)filter { return _filter.load(); }
- (float)filterAmount { return _amount.load(); }
- (void)setFilter:(int)look { if (_filter.exchange(look) != look) [self showAgain]; }
- (void)setFilterAmount:(float)amount { if (_amount.exchange(amount) != amount) [self showAgain]; }

// The last picture once more, for a look chosen while the game is paused. (A running game
// brings the next one by itself; if this one finds no free slot, that is why.)
- (void)showAgain {
    if (!_plainPipe || _background || dispatch_semaphore_wait(_free, DISPATCH_TIME_NOW) != 0) return;
    dispatch_async(_queue, ^{ @autoreleasepool {
        id<MTLTexture> t = self->_last >= 0 ? self->_frames[self->_last] : nil;
        if (t) [self draw:t]; else dispatch_semaphore_signal(self->_free);
    } });
}

- (int)economy { return _economy.load(); }
- (void)setEconomy:(int)level {
    if (_economy.exchange(level) == level) return;
    dispatch_async(dispatch_get_main_queue(), ^{ [self setNeedsLayout]; });
}

- (void)layoutSubviews {
    [super layoutSubviews];
    const CGFloat native = self.window ? self.window.screen.nativeScale : 3.0;
    self.contentScaleFactor = native;
    const CGFloat scale = _economy > 0 ? MIN(native, 2.0) : native;      // iOS stretches it the rest of the way
    const CGSize size = CGSizeMake(MAX(1, round(self.bounds.size.width * scale)), MAX(1, round(self.bounds.size.height * scale)));
    CAMetalLayer *layer = (CAMetalLayer *)self.layer;
    if (!CGSizeEqualToSize(layer.drawableSize, size)) layer.drawableSize = size;
}

- (id<MTLTexture>)textureLike:(id<MTLTexture>)old width:(NSUInteger)w height:(NSUInteger)h format:(MTLPixelFormat)format target:(BOOL)target {
    if (old && old.width == w && old.height == h) return old;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
    d.usage = target ? (MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead) : MTLTextureUsageShaderRead;
    d.storageMode = target ? MTLStorageModePrivate : MTLStorageModeShared;
    return [_device newTextureWithDescriptor:d];
}

- (void)showPixels:(const uint32_t *)pixels width:(size_t)w height:(size_t)h {
    if (!_plainPipe || _background || !w || !h) return;
    if (dispatch_semaphore_wait(_free, DISPATCH_TIME_NOW) != 0) { ++_dropped; return; }
    const int slot = _next;
    _next = (_next + 1) % kSlots;
    id<MTLTexture> t = _frames[slot] = [self textureLike:_frames[slot] width:w height:h format:MTLPixelFormatRGBA8Unorm target:NO];
    if (!t) { dispatch_semaphore_signal(_free); return; }
    uint32_t bits = 0;
    for (size_t k = 0; k < w * h; k += 61) bits |= pixels[k];
    _bands = !(bits & 0x070707);
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:pixels bytesPerRow:w * 4];
    dispatch_async(_queue, ^{ @autoreleasepool { self->_last = slot; [self draw:t]; } });
}

- (void)draw:(id<MTLTexture>)frame {
    dispatch_semaphore_t freeSlots = _free;
    CAMetalLayer *layer = (CAMetalLayer *)self.layer;
    // Not on screen yet (no size), or in the background: nothing to draw to.
    const bool visible = !_background && layer.drawableSize.width >= 2 && layer.drawableSize.height >= 2;
    id<CAMetalDrawable> drawable = visible ? [layer nextDrawable] : nil;
    id<MTLCommandBuffer> cb = drawable ? [_commands commandBuffer] : nil;
    if (!cb) { ++_dropped; dispatch_semaphore_signal(freeSlots); return; }
    const NSUInteger W = drawable.texture.width, H = drawable.texture.height;
    DisplayInfo info{(float)frame.width, (float)frame.height, (float)W, (float)H, 0.7f, 0, 0, 0, _bands.load() ? 1.0f : 0.0f};
    const int look = _retroPipe ? _filter.load() : 0;
    if (look > 0) {
        info.style = (float)look;
        info.amount = MIN(1.0f, MAX(0.0f, _amount.load()));
        info.time = (float)fmod(CACurrentMediaTime(), 600.0);
        info.sharp = _economy >= 2 ? 0 : 1;      // hot: without the glow
    }
    auto pass = [&](id<MTLRenderPipelineState> pipe, id<MTLTexture> from, id<MTLTexture> to) {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
        d.colorAttachments[0].texture = to;
        d.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        d.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:d];
        [e setRenderPipelineState:pipe];
        [e setFragmentTexture:from atIndex:0];
        [e setFragmentBytes:&info length:sizeof info atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [e endEncoding];
    };
    BOOL smooth = self.smooth && _smoothPipe && _enlargePipe && _sharpenPipe;
    const BOOL soft = smooth && _economy >= 2 && _softPipe;
    if (smooth) {
        _clean = [self textureLike:_clean width:frame.width height:frame.height format:MTLPixelFormatRGB10A2Unorm target:YES];
        if (!soft && !look) _big = [self textureLike:_big width:W height:H format:MTLPixelFormatRGB10A2Unorm target:YES];
        smooth = _clean && (soft || look || _big);
    }
    if (look > 0) {                              // (the two with big pixels take the picture as it is)
        const bool clean = smooth && look != 4 && look != 5;
        if (clean) pass(_smoothPipe, frame, _clean);
        pass(_retroPipe, clean ? _clean : frame, drawable.texture);
    } else if (smooth && soft) {
        pass(_smoothPipe, frame, _clean);
        pass(_softPipe, _clean, drawable.texture);
    } else if (smooth) {
        pass(_smoothPipe, frame, _clean);
        pass(_enlargePipe, _clean, _big);
        pass(_sharpenPipe, _big, drawable.texture);
    } else pass(_plainPipe, frame, drawable.texture);
    const double hold = self.frameTime;
    __weak GameDisplay *weakSelf = self;
    [drawable addPresentedHandler:^(id<MTLDrawable> d) { [weakSelf onScreenAt:d.presentedTime wanted:hold]; }];
    if (hold > 0) [cb presentDrawable:drawable afterMinimumDuration:hold];
    else [cb presentDrawable:drawable];
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        self->_gpuMicros += (uint64_t)(MAX(0.0, done.GPUEndTime - done.GPUStartTime) * 1e6);
        dispatch_semaphore_signal(freeSlots);
    }];
    [cb commit];
    ++_shown;
}
@end
