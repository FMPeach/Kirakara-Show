#include "audience.hpp"

#import <Cocoa/Cocoa.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <Dispatch/dispatch.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

@interface KirakaraAudienceWindow : NSWindow
@end

@implementation KirakaraAudienceWindow

- (BOOL)canBecomeKeyWindow {
    return NO;
}

- (BOOL)canBecomeMainWindow {
    return NO;
}

- (NSRect)constrainFrameRect:(NSRect)frameRect toScreen:(NSScreen*)screen {
    (void)screen;
    return frameRect;
}

@end

@interface KirakaraAudienceView : NSView
@property(nonatomic, strong, readonly) CALayer* displayLayer;
@end

@implementation KirakaraAudienceView {
    CALayer* _displayLayer;
}

- (instancetype)initWithFrame:(NSRect)frameRect {
    self = [super initWithFrame:frameRect];
    if (self != nil) {
        self.wantsLayer = YES;
        CALayer* rootLayer = self.layer;
        if (rootLayer != nil) {
            rootLayer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
            rootLayer.opaque = YES;
        }
        _displayLayer = [CALayer layer];
        _displayLayer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
        _displayLayer.contentsGravity = kCAGravityResizeAspect;
        _displayLayer.opaque = YES;
        _displayLayer.magnificationFilter = kCAFilterLinear;
        _displayLayer.minificationFilter = kCAFilterLinear;
        _displayLayer.needsDisplayOnBoundsChange = NO;
        _displayLayer.actions = @{
            @"contents": [NSNull null],
            @"bounds": [NSNull null],
            @"position": [NSNull null],
            @"frame": [NSNull null],
            @"contentsScale": [NSNull null],
        };
        _displayLayer.frame = self.bounds;
        if (rootLayer != nil) {
            [rootLayer addSublayer:_displayLayer];
        }
    }
    return self;
}

- (BOOL)isOpaque {
    return YES;
}

- (CALayer*)displayLayer {
    return _displayLayer;
}

- (void)attachDisplayLayerIfNeeded {
    CALayer* rootLayer = self.layer;
    if (rootLayer != nil && _displayLayer.superlayer == nil) {
        rootLayer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
        rootLayer.opaque = YES;
        [rootLayer addSublayer:_displayLayer];
    }
}

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    [self attachDisplayLayerIfNeeded];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _displayLayer.frame = self.bounds;
    if (self.window != nil && self.window.backingScaleFactor > 0.0) {
        _displayLayer.contentsScale = self.window.backingScaleFactor;
    }
    [CATransaction commit];
}

- (void)layout {
    [super layout];
    [self attachDisplayLayerIfNeeded];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _displayLayer.frame = self.bounds;
    if (self.window != nil && self.window.backingScaleFactor > 0.0) {
        _displayLayer.contentsScale = self.window.backingScaleFactor;
    }
    [CATransaction commit];
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (self.window != nil && self.window.backingScaleFactor > 0.0) {
        _displayLayer.contentsScale = self.window.backingScaleFactor;
    }
    [CATransaction commit];
}

@end

namespace kirakara::show::macos {
namespace {

constexpr std::uint64_t kFrameIntervalNs = NSEC_PER_SEC / 60;
constexpr std::uint64_t kFrameLeewayNs = 2 * NSEC_PER_MSEC;

struct DisplayRect {
    int x{0};
    int y{0};
    unsigned width{0};
    unsigned height{0};
};

struct MatchedScreen {
    NSScreen* screen{nil};
    CGDirectDisplayID display_id{kCGNullDirectDisplay};
};

bool valid_rect(const DisplayRect& rect) noexcept {
    return rect.width > 0U && rect.height > 0U;
}

CGDirectDisplayID screen_display_id(NSScreen* screen) {
    if (screen == nil) {
        return kCGNullDirectDisplay;
    }
    id value = screen.deviceDescription[@"NSScreenNumber"];
    if (![value isKindOfClass:[NSNumber class]]) {
        return kCGNullDirectDisplay;
    }
    return static_cast<CGDirectDisplayID>([(NSNumber*)value unsignedIntValue]);
}

CGFloat primary_display_height(NSArray<NSScreen*>* screens) {
    const CGDirectDisplayID main_id = CGMainDisplayID();
    if (main_id != kCGNullDirectDisplay) {
        const CGRect main_bounds = CGDisplayBounds(main_id);
        if (main_bounds.size.height > 0.0) {
            return main_bounds.size.height;
        }
    }
    if (screens.count > 0U) {
        return screens[0].frame.size.height;
    }
    return 0.0;
}

NSRect cg_rect_to_appkit_rect(const DisplayRect& rect, NSArray<NSScreen*>* screens) {
    const CGFloat main_height = primary_display_height(screens);
    const CGFloat x = static_cast<CGFloat>(rect.x);
    const CGFloat y = static_cast<CGFloat>(rect.y);
    const CGFloat w = static_cast<CGFloat>(rect.width);
    const CGFloat h = static_cast<CGFloat>(rect.height);
    return NSMakeRect(x, main_height - (y + h), w, h);
}

MatchedScreen find_matching_screen(const DisplayRect& rect, NSArray<NSScreen*>* screens) {
    MatchedScreen result;
    if (!valid_rect(rect) || screens.count == 0U) {
        return result;
    }
    const CGRect target_cg = CGRectMake(
        static_cast<CGFloat>(rect.x),
        static_cast<CGFloat>(rect.y),
        static_cast<CGFloat>(rect.width),
        static_cast<CGFloat>(rect.height));
    const NSRect target_ns = cg_rect_to_appkit_rect(rect, screens);

    CGFloat best_area = 0.0;
    for (NSScreen* screen in screens) {
        const CGDirectDisplayID display_id = screen_display_id(screen);
        CGRect intersection = CGRectNull;
        if (display_id != kCGNullDirectDisplay) {
            const CGRect bounds = CGDisplayBounds(display_id);
            intersection = CGRectIntersection(target_cg, bounds);
        } else {
            intersection = CGRectIntersection(
                NSRectToCGRect(target_ns),
                NSRectToCGRect(screen.frame));
        }
        if (CGRectIsNull(intersection) || CGRectIsEmpty(intersection)) {
            continue;
        }
        const CGFloat area = intersection.size.width * intersection.size.height;
        if (area > best_area) {
            best_area = area;
            result.screen = screen;
            result.display_id = display_id;
        }
    }
    return result;
}

bool display_is_attached(CGDirectDisplayID display_id, NSArray<NSScreen*>* screens) {
    if (display_id == kCGNullDirectDisplay) {
        return false;
    }
    for (NSScreen* screen in screens) {
        if (screen_display_id(screen) == display_id) {
            return true;
        }
    }
    return false;
}

id make_layer_contents(CVPixelBufferRef buffer) {
    if (buffer == nullptr) {
        return nil;
    }
    IOSurfaceRef surface = CVPixelBufferGetIOSurface(buffer);
    if (surface != nullptr) {
        return (__bridge id)surface;
    }
    if (CVPixelBufferGetPixelFormatType(buffer) != kCVPixelFormatType_32BGRA) {
        return nil;
    }
    if (CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        return nil;
    }
    id image_obj = nil;
    void* base = CVPixelBufferGetBaseAddress(buffer);
    const std::size_t width = CVPixelBufferGetWidth(buffer);
    const std::size_t height = CVPixelBufferGetHeight(buffer);
    const std::size_t bytes_per_row = CVPixelBufferGetBytesPerRow(buffer);
    if (base != nullptr && width > 0U && height > 0U && bytes_per_row >= width * 4U) {
        CGColorSpaceRef color_space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        if (color_space == nullptr) {
            color_space = CGColorSpaceCreateDeviceRGB();
        }
        if (color_space != nullptr) {
            const CGBitmapInfo bitmap_info =
                static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedFirst)
                | static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Little);
            CGContextRef ctx = CGBitmapContextCreate(
                base,
                width,
                height,
                8,
                bytes_per_row,
                color_space,
                bitmap_info);
            if (ctx != nullptr) {
                CGImageRef cg_image = CGBitmapContextCreateImage(ctx);
                if (cg_image != nullptr) {
                    image_obj = CFBridgingRelease(cg_image);
                }
                CGContextRelease(ctx);
            }
            CGColorSpaceRelease(color_space);
        }
    }
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    return image_obj;
}

struct State {
    std::mutex mutex;
    bool destroyed{false};
    bool desired_visible{false};
    bool has_rect{false};
    DisplayRect rect{};
    std::uint64_t rect_revision{0};
    bool sync_scheduled{false};
    bool rendering_active{false};
    dispatch_source_t timer{nil};
    CVPixelBufferRef pending_frame{nullptr};
    bool present_scheduled{false};

    std::function<CVPixelBufferRef()> render_cb;
    dispatch_queue_t render_queue{nil};
    void* queue_key{nullptr};

    KirakaraAudienceWindow* window{nil};
    KirakaraAudienceView* view{nil};
    id<NSObject> screen_observer{nil};
    CVPixelBufferRef displayed_frame{nullptr};
    std::uint64_t applied_rect_revision{0};
    CGDirectDisplayID matched_display_id{kCGNullDirectDisplay};
    bool has_matched_display{false};
    bool window_shown{false};

    ~State() {
        if (pending_frame != nullptr) {
            CVPixelBufferRelease(pending_frame);
            pending_frame = nullptr;
        }
        if (displayed_frame != nullptr) {
            CVPixelBufferRelease(displayed_frame);
            displayed_frame = nullptr;
        }
    }
};

void sync_on_main(const std::shared_ptr<State>& state, bool from_screen_change);
void present_pending_on_main(const std::shared_ptr<State>& state);

void schedule_sync(const std::shared_ptr<State>& state) {
    std::weak_ptr<State> weak_state = state;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (auto locked = weak_state.lock()) {
            sync_on_main(locked, false);
        }
    });
}

void render_tick(const std::shared_ptr<State>& state) {
    {
        std::lock_guard lock(state->mutex);
        if (state->destroyed || !state->rendering_active) {
            return;
        }
    }
    if (!state->render_cb) {
        return;
    }

    CVPixelBufferRef frame = nullptr;
    @autoreleasepool {
        frame = state->render_cb();
    }
    if (frame == nullptr) {
        return;
    }

    CVPixelBufferRef dropped_frame = nullptr;
    bool should_present = false;
    {
        std::lock_guard lock(state->mutex);
        if (state->destroyed || !state->rendering_active) {
            dropped_frame = frame;
        } else {
            dropped_frame = state->pending_frame;
            state->pending_frame = frame;
            if (!state->present_scheduled) {
                state->present_scheduled = true;
                should_present = true;
            }
        }
    }
    if (dropped_frame != nullptr) {
        CVPixelBufferRelease(dropped_frame);
    }
    if (should_present) {
        std::weak_ptr<State> weak_state = state;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (auto locked = weak_state.lock()) {
                present_pending_on_main(locked);
            }
        });
    }
}

void set_rendering_active(const std::shared_ptr<State>& state, bool active) {
    dispatch_source_t started_timer = nil;
    dispatch_source_t cancelled_timer = nil;
    CVPixelBufferRef dropped_frame = nullptr;
    bool hide_window_now = false;
    {
        std::lock_guard lock(state->mutex);
        if (state->destroyed || !state->desired_visible) {
            active = false;
            hide_window_now = true;
        }
        if (active == state->rendering_active) {
            if (!active) {
                dropped_frame = state->pending_frame;
                state->pending_frame = nullptr;
            }
        } else if (active) {
            state->rendering_active = true;
            dispatch_source_t timer = dispatch_source_create(
                DISPATCH_SOURCE_TYPE_TIMER,
                0,
                0,
                state->render_queue);
            if (timer != nil) {
                dispatch_source_set_timer(
                    timer,
                    DISPATCH_TIME_NOW,
                    kFrameIntervalNs,
                    kFrameLeewayNs);
                std::weak_ptr<State> weak_state = state;
                dispatch_source_set_event_handler(timer, ^{
                    if (auto locked = weak_state.lock()) {
                        render_tick(locked);
                    }
                });
                state->timer = timer;
                started_timer = timer;
            } else {
                state->rendering_active = false;
            }
        } else {
            state->rendering_active = false;
            cancelled_timer = state->timer;
            state->timer = nil;
            dropped_frame = state->pending_frame;
            state->pending_frame = nullptr;
        }
    }
    if (hide_window_now && state->window != nil && state->window_shown) {
        [state->window orderOut:nil];
        state->window_shown = false;
    }
    if (cancelled_timer != nil) {
        dispatch_source_cancel(cancelled_timer);
    }
    if (dropped_frame != nullptr) {
        CVPixelBufferRelease(dropped_frame);
    }
    if (started_timer != nil) {
        dispatch_resume(started_timer);
    }
}

void apply_frame_on_main(const std::shared_ptr<State>& state, CVPixelBufferRef frame) {
    if (frame == nullptr) {
        return;
    }
    if (state->view == nil ||
        (state->displayed_frame == frame && state->view.displayLayer.contents != nil)) {
        CVPixelBufferRelease(frame);
        return;
    }
    id contents = make_layer_contents(frame);
    if (contents == nil) {
        CVPixelBufferRelease(frame);
        return;
    }
    CALayer* layer = state->view.displayLayer;
    if (layer == nil) {
        CVPixelBufferRelease(frame);
        return;
    }
    const bool same_contents = (layer.contents == contents);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (same_contents) {
        layer.contents = nil;
    }
    layer.contents = contents;
    [CATransaction commit];

    CVPixelBufferRef previous = state->displayed_frame;
    state->displayed_frame = frame;
    if (previous != nullptr) {
        CVPixelBufferRelease(previous);
    }
}

void present_pending_on_main(const std::shared_ptr<State>& state) {
    CVPixelBufferRef frame = nullptr;
    bool can_present = false;
    {
        std::lock_guard lock(state->mutex);
        state->present_scheduled = false;
        frame = state->pending_frame;
        state->pending_frame = nullptr;
        can_present = !state->destroyed && state->rendering_active;
    }
    if (frame == nullptr) {
        return;
    }
    if (!can_present || !state->window_shown) {
        CVPixelBufferRelease(frame);
        return;
    }
    @autoreleasepool {
        apply_frame_on_main(state, frame);
    }
}

void ensure_screen_observer_on_main(const std::shared_ptr<State>& state) {
    if (state->screen_observer != nil) {
        return;
    }
    std::weak_ptr<State> weak_state = state;
    state->screen_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:NSApplicationDidChangeScreenParametersNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification* notification) {
                    (void)notification;
                    if (auto locked = weak_state.lock()) {
                        sync_on_main(locked, true);
                    }
                }];
}

void ensure_window_on_main(const std::shared_ptr<State>& state, NSRect frame) {
    if (state->window != nil) {
        return;
    }
    KirakaraAudienceWindow* window = [[KirakaraAudienceWindow alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskBorderless
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (window == nil) {
        return;
    }
    [window setReleasedWhenClosed:NO];
    [window setLevel:NSMainMenuWindowLevel + 1];
    [window setCollectionBehavior:
        NSWindowCollectionBehaviorCanJoinAllSpaces
        | NSWindowCollectionBehaviorFullScreenAuxiliary
        | NSWindowCollectionBehaviorStationary
        | NSWindowCollectionBehaviorIgnoresCycle];
    [window setOpaque:YES];
    [window setHasShadow:NO];
    [window setBackgroundColor:[NSColor blackColor]];
    [window setHidesOnDeactivate:NO];
    [window setMovable:NO];
    [window setMovableByWindowBackground:NO];
    [window setIgnoresMouseEvents:YES];
    [window setAcceptsMouseMovedEvents:NO];
    [window setAnimationBehavior:NSWindowAnimationBehaviorNone];

    KirakaraAudienceView* view = [[KirakaraAudienceView alloc]
        initWithFrame:NSMakeRect(0.0, 0.0, frame.size.width, frame.size.height)];
    [view setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    [window setContentView:view];
    [window setFrame:frame display:YES];

    state->window = window;
    state->view = view;
}

void sync_on_main(const std::shared_ptr<State>& state, bool from_screen_change) {
    DisplayRect rect{};
    bool has_rect = false;
    bool desired_visible = false;
    std::uint64_t rect_revision = 0;
    {
        std::lock_guard lock(state->mutex);
        if (!from_screen_change) {
            state->sync_scheduled = false;
        }
        if (state->destroyed) {
            return;
        }
        rect = state->rect;
        has_rect = state->has_rect;
        desired_visible = state->desired_visible;
        rect_revision = state->rect_revision;
    }

    @autoreleasepool {
        ensure_screen_observer_on_main(state);

        NSArray<NSScreen*>* screens = [NSScreen screens];
        const bool rect_changed = (rect_revision != state->applied_rect_revision);
        if (rect_changed) {
            state->applied_rect_revision = rect_revision;
            if (has_rect && valid_rect(rect)) {
                const MatchedScreen matched = find_matching_screen(rect, screens);
                state->has_matched_display = (matched.screen != nil);
                state->matched_display_id = matched.display_id;
            } else {
                state->has_matched_display = false;
                state->matched_display_id = kCGNullDirectDisplay;
            }
        }

        bool display_ok = false;
        if (has_rect && valid_rect(rect) && state->has_matched_display) {
            if (state->matched_display_id != kCGNullDirectDisplay) {
                if (display_is_attached(state->matched_display_id, screens)) {
                    const CGRect target_cg = CGRectMake(
                        static_cast<CGFloat>(rect.x),
                        static_cast<CGFloat>(rect.y),
                        static_cast<CGFloat>(rect.width),
                        static_cast<CGFloat>(rect.height));
                    const CGRect bounds = CGDisplayBounds(state->matched_display_id);
                    const CGRect intersection = CGRectIntersection(target_cg, bounds);
                    display_ok = !CGRectIsNull(intersection) && !CGRectIsEmpty(intersection);
                }
            } else {
                display_ok = (find_matching_screen(rect, screens).screen != nil);
            }
        }

        const bool should_show = desired_visible && display_ok;
        if (!should_show) {
            if (state->window != nil && state->window_shown) {
                [state->window orderOut:nil];
                state->window_shown = false;
            }
            set_rendering_active(state, false);
            return;
        }

        const NSRect frame = cg_rect_to_appkit_rect(rect, screens);
        ensure_window_on_main(state, frame);
        if (state->window == nil) {
            set_rendering_active(state, false);
            return;
        }

        if (!NSEqualRects(state->window.frame, frame)) {
            [state->window setFrame:frame display:YES];
        }
        if (!state->window_shown) {
            [state->window orderFrontRegardless];
            state->window_shown = true;
        }
        set_rendering_active(state, true);
    }
}

void teardown_ui_on_main(const std::shared_ptr<State>& state) {
    @autoreleasepool {
        if (state->screen_observer != nil) {
            [[NSNotificationCenter defaultCenter] removeObserver:state->screen_observer];
            state->screen_observer = nil;
        }
        if (state->view != nil) {
            CALayer* layer = state->view.displayLayer;
            if (layer != nil) {
                [CATransaction begin];
                [CATransaction setDisableActions:YES];
                layer.contents = nil;
                [CATransaction commit];
                [CATransaction flush];
            }
        }
        if (state->displayed_frame != nullptr) {
            CVPixelBufferRelease(state->displayed_frame);
            state->displayed_frame = nullptr;
        }
        if (state->window != nil) {
            [state->window orderOut:nil];
            [state->window close];
            state->window.contentView = nil;
            state->window = nil;
        }
        state->view = nil;
        state->window_shown = false;
        state->has_matched_display = false;
        state->matched_display_id = kCGNullDirectDisplay;
    }
}

}

struct Audience::Impl {
    std::shared_ptr<State> state;

    explicit Impl(std::function<CVPixelBufferRef()> render)
        : state(std::make_shared<State>()) {
        state->render_cb = std::move(render);
        dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
            DISPATCH_QUEUE_SERIAL,
            QOS_CLASS_USER_INTERACTIVE,
            0);
        state->render_queue = dispatch_queue_create("com.kirakara.show.audience.render", attr);
        state->queue_key = state.get();
        dispatch_queue_set_specific(
            state->render_queue,
            state->queue_key,
            state->queue_key,
            nullptr);
    }

    ~Impl() {
        if (!state) {
            return;
        }
        dispatch_source_t cancelled_timer = nil;
        CVPixelBufferRef dropped_frame = nullptr;
        {
            std::lock_guard lock(state->mutex);
            state->destroyed = true;
            state->desired_visible = false;
            state->rendering_active = false;
            cancelled_timer = state->timer;
            state->timer = nil;
            dropped_frame = state->pending_frame;
            state->pending_frame = nullptr;
        }
        if (cancelled_timer != nil) {
            dispatch_source_cancel(cancelled_timer);
        }
        if (dropped_frame != nullptr) {
            CVPixelBufferRelease(dropped_frame);
        }
        if (state->render_queue != nil && dispatch_get_specific(state->queue_key) == nullptr) {
            dispatch_sync(state->render_queue, ^{});
            state->render_cb = nullptr;
        }

        std::shared_ptr<State> cleanup_state = std::move(state);
        if ([NSThread isMainThread]) {
            teardown_ui_on_main(cleanup_state);
        } else {
            dispatch_async(dispatch_get_main_queue(), ^{
                teardown_ui_on_main(cleanup_state);
            });
        }
    }

    void set_rect(int x, int y, unsigned width, unsigned height) {
        if (!state) {
            return;
        }
        bool should_schedule = false;
        {
            std::lock_guard lock(state->mutex);
            if (state->destroyed) {
                return;
            }
            state->rect = DisplayRect{x, y, width, height};
            state->has_rect = true;
            ++state->rect_revision;
            if (!state->sync_scheduled) {
                state->sync_scheduled = true;
                should_schedule = true;
            }
        }
        if (should_schedule) {
            schedule_sync(state);
        }
    }

    void set_visible(bool visible) {
        if (!state) {
            return;
        }
        bool should_schedule = false;
        CVPixelBufferRef dropped_frame = nullptr;
        dispatch_source_t cancelled_timer = nil;
        {
            std::lock_guard lock(state->mutex);
            if (state->destroyed) {
                return;
            }
            state->desired_visible = visible;
            if (!visible) {
                state->rendering_active = false;
                cancelled_timer = state->timer;
                state->timer = nil;
                dropped_frame = state->pending_frame;
                state->pending_frame = nullptr;
            }
            if (!state->sync_scheduled) {
                state->sync_scheduled = true;
                should_schedule = true;
            }
        }
        if (cancelled_timer != nil) {
            dispatch_source_cancel(cancelled_timer);
        }
        if (dropped_frame != nullptr) {
            CVPixelBufferRelease(dropped_frame);
        }
        if (should_schedule) {
            schedule_sync(state);
        }
    }
};

Audience::Audience(std::function<CVPixelBufferRef()> render)
    : impl_(std::make_unique<Impl>(std::move(render))) {}

Audience::~Audience() = default;

Audience::Audience(Audience&&) noexcept = default;

Audience& Audience::operator=(Audience&&) noexcept = default;

void Audience::set_rect(int x, int y, unsigned width, unsigned height) {
    if (impl_) {
        impl_->set_rect(x, y, width, height);
    }
}

void Audience::set_visible(bool visible) {
    if (impl_) {
        impl_->set_visible(visible);
    }
}

}
