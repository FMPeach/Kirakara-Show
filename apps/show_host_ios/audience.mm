#include "../show_host_macos/stage/audience.hpp"

#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

@interface KirakaraAudienceView : UIView
@end

@implementation KirakaraAudienceView
+ (Class)layerClass { return AVSampleBufferDisplayLayer.class; }
@end

namespace kirakara::show::macos {
namespace {

void present(AVSampleBufferDisplayLayer* layer, CVPixelBufferRef pixels) {
    if (!pixels) return;
    CMVideoFormatDescriptionRef format = nullptr;
    CMSampleBufferRef sample = nullptr;
    CMSampleTimingInfo timing{kCMTimeInvalid, CMClockGetTime(CMClockGetHostTimeClock()), kCMTimeInvalid};
    if (CMVideoFormatDescriptionCreateForImageBuffer(nullptr, pixels, &format) == noErr) {
        CMSampleBufferCreateReadyWithImageBuffer(nullptr, pixels, format, &timing, &sample);
        CFRelease(format);
    }
    CVPixelBufferRelease(pixels);
    if (!sample) return;
    auto attachments = CMSampleBufferGetSampleAttachmentsArray(sample, true);
    auto flags = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
    CFDictionarySetValue(flags, kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
    [layer enqueueSampleBuffer:sample];
    CFRelease(sample);
}

struct Output : std::enable_shared_from_this<Output> {
    std::function<CVPixelBufferRef()> render;
    UIWindow* window = nil;
    id disconnectObserver = nil;
    dispatch_source_t timer = nil;
    NSInteger screen = 0;

    void hide() {
        if (disconnectObserver) {
            [NSNotificationCenter.defaultCenter removeObserver:disconnectObserver];
            disconnectObserver = nil;
        }
        if (timer) dispatch_source_cancel(timer);
        timer = nil;
        window.hidden = YES;
        window = nil;
    }

    void show() {
        UIWindowScene* target = nil;
        for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
            if (![scene isKindOfClass:UIWindowScene.class] ||
                ![scene.session.role isEqualToString:UIWindowSceneSessionRoleExternalDisplayNonInteractive]) continue;
            if (scene.session.persistentIdentifier.hash % INT32_MAX == screen) {
                if (target) {
                    hide();
                    return;
                }
                target = (UIWindowScene*)scene;
            }
        }
        if (target && window.windowScene == target) return;
        hide();
        if (!target) return;
        window = [[UIWindow alloc] initWithWindowScene:target];
        auto weak = weak_from_this();
        disconnectObserver = [NSNotificationCenter.defaultCenter
            addObserverForName:UISceneDidDisconnectNotification
                        object:target
                         queue:NSOperationQueue.mainQueue
                    usingBlock:^(NSNotification*) {
                        if (auto output = weak.lock()) output->hide();
                    }];
        auto controller = [UIViewController new];
        controller.view = [[KirakaraAudienceView alloc] initWithFrame:window.bounds];
        controller.view.backgroundColor = UIColor.blackColor;
        auto layer = (AVSampleBufferDisplayLayer*)controller.view.layer;
        layer.videoGravity = AVLayerVideoGravityResizeAspect;
        window.rootViewController = controller;
        window.hidden = NO;
        auto queue = dispatch_queue_create("com.kirakara.audience", DISPATCH_QUEUE_SERIAL);
        timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
        auto draw = render;
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, NSEC_PER_SEC / 30, NSEC_PER_MSEC * 2);
        dispatch_source_set_event_handler(timer, ^{
            @autoreleasepool {
                if (layer.status == AVQueuedSampleBufferRenderingStatusFailed) [layer flush];
                if (layer.readyForMoreMediaData) present(layer, draw());
            }
        });
        dispatch_resume(timer);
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

void Audience::set_rect(int x, int, unsigned, unsigned) {
    auto output = impl_->output;
    dispatch_async(dispatch_get_main_queue(), ^{
        output->screen = x;
        if (output->window) output->show();
    });
}

void Audience::set_visible(bool visible) {
    auto output = impl_->output;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (visible) output->show();
        else output->hide();
    });
}

}
