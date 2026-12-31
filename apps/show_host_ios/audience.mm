#include "../show_host_macos/stage/audience.hpp"

#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

namespace {

using RenderFrame = std::function<CVPixelBufferRef()>;

bool activeController(UIScene* scene) {
    if (![scene.session.role isEqualToString:UIWindowSceneSessionRoleApplication] ||
        scene.activationState != UISceneActivationStateForegroundActive) return false;
    id<UIWindowSceneDelegate> delegate = (id<UIWindowSceneDelegate>)scene.delegate;
    return [delegate respondsToSelector:@selector(window)] && delegate.window.rootViewController != nil;
}

bool present(id<AVQueuedSampleBufferRendering> renderer, CVPixelBufferRef pixels) {
    CMVideoFormatDescriptionRef format = nullptr;
    CMSampleBufferRef sample = nullptr;
    CMSampleTimingInfo timing{kCMTimeInvalid, CMClockGetTime(CMClockGetHostTimeClock()), kCMTimeInvalid};
    if (CMVideoFormatDescriptionCreateForImageBuffer(nullptr, pixels, &format) == noErr) {
        CMSampleBufferCreateReadyWithImageBuffer(nullptr, pixels, format, &timing, &sample);
        CFRelease(format);
    }
    if (!sample) return false;
    auto attachments = CMSampleBufferGetSampleAttachmentsArray(sample, true);
    auto flags = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
    CFDictionarySetValue(flags, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
    [renderer enqueueSampleBuffer:sample];
    CFRelease(sample);
    return true;
}

}

@interface KirakaraAudienceView : UIView
- (void)start:(const RenderFrame&)render;
- (void)stop;
@end

@implementation KirakaraAudienceView {
    RenderFrame _render;
    CADisplayLink* _link;
    dispatch_block_t _pending;
    id<AVQueuedSampleBufferRendering> _renderer;
    CVPixelBufferRef _displayed;
}

+ (Class)layerClass { return AVSampleBufferDisplayLayer.class; }

- (void)start:(const RenderFrame&)render {
    if (_link) return;
    UIWindowScene* scene = self.window.windowScene;
    if (!scene) return;
    auto layer = (AVSampleBufferDisplayLayer*)self.layer;
    if (@available(iOS 17.0, *)) {
        _renderer = layer.sampleBufferRenderer;
    } else {
        _renderer = layer;
    }
    _render = render;
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 270000
    if (@available(iOS 27.0, *)) {
        _link = [scene displayLinkWithTarget:self selector:@selector(tick:)];
    } else
#endif
    {
        _link = [scene.screen displayLinkWithTarget:self selector:@selector(tick:)];
    }
    if (!_link) _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick:)];
    _link.preferredFrameRateRange = CAFrameRateRangeMake(30, 60, 60);
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}

- (void)flush {
    [_renderer flush];
    if (_displayed) CVPixelBufferRelease(_displayed);
    _displayed = nullptr;
}

- (void)stop {
    [_link invalidate];
    _link = nil;
    if (_pending) {
        dispatch_block_cancel(_pending);
        dispatch_block_wait(_pending, DISPATCH_TIME_FOREVER);
        _pending = nil;
    }
    [self flush];
    _renderer = nil;
    _render = {};
}

- (void)tick:(CADisplayLink*)link {
    if (link != _link || _pending) return;
    if (UIApplication.sharedApplication.applicationState != UIApplicationStateActive ||
        self.window.windowScene.activationState != UISceneActivationStateForegroundActive) {
        [self stop];
        return;
    }
    auto layer = (AVSampleBufferDisplayLayer*)self.layer;
    AVQueuedSampleBufferRenderingStatus status;
    if (@available(iOS 17.0, *)) {
        status = layer.sampleBufferRenderer.status;
    } else {
        status = layer.status;
    }
    if (status == AVQueuedSampleBufferRenderingStatusFailed) [self flush];
    if (!_renderer.readyForMoreMediaData) return;
    auto draw = _render;
    _pending = dispatch_block_create(dispatch_block_flags_t{}, ^{
        @autoreleasepool {
            auto pixels = draw();
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->_link == link) {
                    self->_pending = nil;
                    if (pixels && pixels != self->_displayed && present(self->_renderer, pixels)) {
                        if (self->_displayed) CVPixelBufferRelease(self->_displayed);
                        self->_displayed = pixels;
                        return;
                    }
                }
                if (pixels) CVPixelBufferRelease(pixels);
            });
        }
    });
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), _pending);
}
@end

namespace kirakara::show::macos {
namespace {

struct Output : std::enable_shared_from_this<Output> {
    RenderFrame render;
    UIWindow* window = nil;
    KirakaraAudienceView* view = nil;
    NSMutableArray* observers = nil;
    NSInteger screen = -1;

    void detach() {
        [view stop];
        view = nil;
        window.hidden = YES;
        window = nil;
    }

    void hide() {
        for (id observer in observers) [NSNotificationCenter.defaultCenter removeObserver:observer];
        observers = nil;
        detach();
    }

    void observe() {
        observers = [NSMutableArray array];
        auto weak = weak_from_this();
        for (NSNotificationName name in @[
            UIApplicationWillResignActiveNotification, UIApplicationDidEnterBackgroundNotification,
            UIApplicationDidBecomeActiveNotification, UISceneWillConnectNotification,
            UISceneDidActivateNotification, UISceneWillDeactivateNotification,
            UISceneDidEnterBackgroundNotification, UISceneDidDisconnectNotification
        ]) {
            id observer = [NSNotificationCenter.defaultCenter addObserverForName:name object:nil
                queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification* notification) {
                    if (auto output = weak.lock()) output->changed(notification);
                }];
            [observers addObject:observer];
        }
    }

    void changed(NSNotification* notification) {
        UIScene* scene = [notification.object isKindOfClass:UIScene.class] ? notification.object : nil;
        auto name = notification.name;
        if ([name isEqualToString:UISceneDidDisconnectNotification] && scene == window.windowScene) {
            detach();
            return;
        }
        if ([name isEqualToString:UIApplicationWillResignActiveNotification] ||
            [name isEqualToString:UIApplicationDidEnterBackgroundNotification]) {
            [view stop];
            return;
        }
        if ([name isEqualToString:UISceneWillDeactivateNotification] ||
            [name isEqualToString:UISceneDidEnterBackgroundNotification] ||
            [name isEqualToString:UISceneDidDisconnectNotification]) {
            if (scene == window.windowScene) {
                [view stop];
                return;
            }
            if (![scene.session.role isEqualToString:UIWindowSceneSessionRoleApplication]) return;
            for (UIScene* other in UIApplication.sharedApplication.connectedScenes) {
                if (other != scene && activeController(other)) return;
            }
            [view stop];
            return;
        }
        auto weak = weak_from_this();
        dispatch_async(dispatch_get_main_queue(), ^{
            if (auto output = weak.lock()) output->sync();
        });
    }

    void sync() {
        if (!observers || screen < 0) {
            detach();
            return;
        }
        auto application = UIApplication.sharedApplication;
        bool controllerActive = false;
        UIWindowScene* target = nil;
        for (UIScene* scene in application.connectedScenes) {
            if (activeController(scene)) controllerActive = true;
            if (![scene isKindOfClass:UIWindowScene.class] ||
                ![scene.session.role isEqualToString:UIWindowSceneSessionRoleExternalDisplayNonInteractive] ||
                scene.session.persistentIdentifier.hash % INT32_MAX != (NSUInteger)screen) continue;
            if (target) {
                detach();
                return;
            }
            target = (UIWindowScene*)scene;
        }
        if (!target || window.windowScene != target) detach();
        if (!target) return;
        if (!controllerActive || application.applicationState != UIApplicationStateActive) {
            [view stop];
            return;
        }
        if (!window) {
            window = [[UIWindow alloc] initWithWindowScene:target];
            auto controller = [UIViewController new];
            view = [[KirakaraAudienceView alloc] initWithFrame:window.bounds];
            view.backgroundColor = UIColor.blackColor;
            view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
            ((AVSampleBufferDisplayLayer*)view.layer).videoGravity = AVLayerVideoGravityResizeAspect;
            controller.view = view;
            window.rootViewController = controller;
            window.hidden = NO;
        }
        CGRect bounds;
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 260000
        if (@available(iOS 26.0, *)) {
            bounds = target.effectiveGeometry.coordinateSpace.bounds;
        } else
#endif
        {
            bounds = target.coordinateSpace.bounds;
        }
        if (!CGRectIsEmpty(bounds) && !CGRectEqualToRect(window.frame, bounds)) window.frame = bounds;
        if (target.activationState == UISceneActivationStateForegroundActive && !CGRectIsEmpty(bounds)) {
            [view start:render];
        } else {
            [view stop];
        }
    }
};

}

struct Audience::Impl {
    std::shared_ptr<Output> output = std::make_shared<Output>();
    ~Impl() {
        auto current = output;
        dispatch_async(dispatch_get_main_queue(), ^{ current->hide(); });
    }
};

Audience::Audience(std::function<CVPixelBufferRef()> render) : impl_(std::make_unique<Impl>()) {
    impl_->output->render = std::move(render);
}
Audience::~Audience() = default;
Audience::Audience(Audience&&) noexcept = default;
Audience& Audience::operator=(Audience&&) noexcept = default;

void Audience::set_rect(int x, int, unsigned width, unsigned height) {
    auto output = impl_->output;
    dispatch_async(dispatch_get_main_queue(), ^{
        output->screen = width && height ? x : -1;
        if (output->observers) output->sync();
    });
}

void Audience::set_visible(bool visible) {
    auto output = impl_->output;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (visible) {
            if (output->observers) return;
            output->observe();
            output->sync();
        } else {
            output->hide();
        }
    });
}

}
