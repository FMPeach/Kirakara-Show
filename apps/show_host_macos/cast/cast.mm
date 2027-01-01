#include "cast.hpp"
#include "cast_http.hpp"
#include "cast_video.hpp"
#include "../../show_host/cast/aac_adts_packetizer.h"
#include "../../show_host/cast/mpeg_ts_muxer.h"

#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>
#import <TargetConditionals.h>
#if TARGET_OS_IOS
#import <UIKit/UIKit.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace kirakara::show::macos {
namespace {

using Clock = std::chrono::steady_clock;
constexpr unsigned kSampleRate = 48000;
constexpr unsigned kPacketFrames = 1024;
constexpr int64_t kTicksPerSecond = 90000;
constexpr int64_t kPacketTicks = kPacketFrames * kTicksPerSecond / kSampleRate;
constexpr unsigned kPreferredFps = 60;
constexpr unsigned kFallbackFps = 30;
constexpr OSStatus kMorePcmNeeded = 'wait';

struct Input {
    std::array<float, kPacketFrames * 2> samples{};
    unsigned offset{};
};

OSStatus supply_pcm(AudioConverterRef, UInt32* count, AudioBufferList* buffers,
                    AudioStreamPacketDescription**, void* context) {
    auto& input = *static_cast<Input*>(context);
    *count = std::min(*count, kPacketFrames - input.offset);
    buffers->mNumberBuffers = 1;
    buffers->mBuffers[0] = {2, *count * 8, input.samples.data() + 2 * input.offset};
    input.offset += *count;
    return *count ? noErr : kMorePcmNeeded;
}

}

struct Cast::Impl {
    CastHttp http;
    std::mutex mutex;
    MpegTsMuxer mux;
    int64_t video_ticks{};
    std::atomic<Clock::time_point> last_video_output{};
    CastVideo video;
    AudioConverterRef audio{};
    std::atomic<bool> running{};
    std::thread worker;
#if TARGET_OS_IOS
    enum class State { pending, foreground, inactive, background };
    std::shared_ptr<std::atomic<State>> state = std::make_shared<std::atomic<State>>(State::pending);
    NSArray* observers{};

    void observe_background() {
        auto status = state;
        auto observe = ^id(NSNotificationName name, State next) {
            return [NSNotificationCenter.defaultCenter addObserverForName:name
                object:nil queue:nil usingBlock:^(NSNotification*) {
                    if (status->load() != State::background) status->store(next);
                }];
        };
        observers = @[
            observe(UIApplicationWillResignActiveNotification, State::inactive),
            observe(UIApplicationDidBecomeActiveNotification, State::foreground),
            observe(UIApplicationDidEnterBackgroundNotification, State::background)
        ];
        dispatch_async(dispatch_get_main_queue(), ^{
            auto pending = State::pending;
            auto initial = State::inactive;
            const auto application = UIApplication.sharedApplication.applicationState;
            if (application == UIApplicationStateActive) initial = State::foreground;
            if (application == UIApplicationStateBackground) initial = State::background;
            status->compare_exchange_strong(pending, initial);
        });
    }
#endif

    ~Impl() {
        running = false;
        if (worker.joinable()) worker.join();
#if TARGET_OS_IOS
        for (id observer in observers) [NSNotificationCenter.defaultCenter removeObserver:observer];
#endif
        if (audio) AudioConverterDispose(audio);
    }

    bool prepare_video(unsigned fps) {
        auto output = [this](std::vector<uint8_t> data, int64_t pts, bool keyframe) {
            last_video_output = Clock::now();
            std::lock_guard lock(mutex);
            std::vector<uint8_t> packets;
            mux.append_video_access_unit(data.data(), data.size(), pts, keyframe, packets);
#ifdef KIRAKARA_BUILD_IOS_HOST
            http.publish_video(std::move(packets), pts, keyframe);
#else
            http.publish(std::move(packets), keyframe);
#endif
        };
        if (!video.start(1920, 1080, fps, std::move(output))) {
            NSLog(@"Kirakara Cast: H.264 initialization failed");
            return false;
        }
#ifdef KIRAKARA_BUILD_IOS_HOST
        if (video_ticks) http.discard_partial_segment();
#endif
        video_ticks = kTicksPerSecond / (video.frame_rate() ? video.frame_rate() : fps);
        last_video_output = Clock::now();
        return true;
    }

    bool prepare_audio() {
        AudioStreamBasicDescription pcm{kSampleRate, kAudioFormatLinearPCM,
            kAudioFormatFlagsNativeFloatPacked, 8, 1, 8, 2, 32, 0};
        AudioStreamBasicDescription aac{};
        aac.mSampleRate = kSampleRate;
        aac.mFormatID = kAudioFormatMPEG4AAC;
        aac.mChannelsPerFrame = 2;
        UInt32 size = sizeof(aac);
        if (AudioFormatGetProperty(kAudioFormatProperty_FormatInfo, 0, nullptr, &size, &aac) ||
            AudioConverterNew(&pcm, &aac, &audio)) return false;
        UInt32 bitrate = 160000;
        return AudioConverterSetProperty(audio, kAudioConverterEncodeBitRate,
                                         sizeof(bitrate), &bitrate) == noErr;
    }

    bool encode_audio(const ReadAudio& read, int64_t pts) {
        Input input;
        read(input.samples.data(), kPacketFrames);
        std::array<uint8_t, 8192> bytes;
        AudioBufferList output{1, {{2, sizeof(bytes), bytes.data()}}};
        AudioStreamPacketDescription packet{};
        UInt32 count = 1;
        const auto status = AudioConverterFillComplexBuffer(audio, supply_pcm, &input,
                                                             &count, &output, &packet);
        if (status && status != kMorePcmNeeded) return false;
        if (!count) return true;
        std::vector<uint8_t> frame;
        if (!AacAdtsPacketizer::append_frame({kSampleRate, 2}, bytes.data(),
                                             output.mBuffers[0].mDataByteSize, frame)) return false;
        std::lock_guard lock(mutex);
        std::vector<uint8_t> packets;
        mux.append_audio_frame(frame.data(), frame.size(), pts, packets);
#ifdef KIRAKARA_BUILD_IOS_HOST
        http.publish_audio(std::move(packets), pts);
#else
        http.publish(std::move(packets), false);
#endif
        return true;
    }

    void run(const Render& render, const ReadAudio& read, const std::function<void()>& on_failure) {
#if TARGET_OS_IOS
        while (running && state->load() == State::pending) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
#endif
        const auto start = Clock::now();
        using Ticks = std::chrono::duration<int64_t, std::ratio<1, kTicksPerSecond>>;
        const auto elapsed = [start] {
            return std::chrono::duration_cast<Ticks>(Clock::now() - start).count();
        };
        int64_t next_video = 0;
        int64_t next_audio = 0;
        bool request_key = true;
        auto encoding_since = start;
#ifdef KIRAKARA_BUILD_IOS_HOST
        CVPixelBufferRef previous = nullptr;
        auto last_render = start;
#endif
        while (running) {
            @autoreleasepool {
#ifdef KIRAKARA_BUILD_IOS_HOST
                if (!http.port()) break;
#endif
#if TARGET_OS_IOS
                if (state->load() == State::background) break;
#endif
                const auto audio_now = elapsed();
                if (audio_now - next_audio > kTicksPerSecond / 10) {
                    next_audio = audio_now - audio_now % kPacketTicks;
                }
                bool audio_ok = true;
                while (running && audio_ok && audio_now >= next_audio) {
                    audio_ok = encode_audio(read, next_audio);
                    next_audio += kPacketTicks;
                }
                if (!audio_ok || !running) break;
                const auto now = elapsed();
                if (now >= next_video) {
                    next_video += (now - next_video) / video_ticks * video_ticks;
#if TARGET_OS_IOS
                    const auto activity = state->load();
                    if (activity == State::background) break;
                    if (activity == State::inactive) last_render = Clock::now();
                    auto pixels = activity == State::foreground ? render(previous) : nullptr;
#elif defined(KIRAKARA_BUILD_IOS_HOST)
                    auto pixels = render(previous);
#else
                    auto pixels = render();
#endif
#ifdef KIRAKARA_BUILD_IOS_HOST
                    if (pixels) {
                        last_render = Clock::now();
                        if (previous) CVPixelBufferRelease(previous);
                        previous = CVPixelBufferRetain(pixels);
                    } else if (Clock::now() - last_render >= std::chrono::seconds(5)) {
                        break;
                    } else if (previous) {
                        pixels = CVPixelBufferRetain(previous);
                    }
#endif
                    const bool rendered = pixels != nullptr;
                    if (pixels) {
                        request_key = !video.encode(pixels, next_video, request_key);
                        CVPixelBufferRelease(pixels);
                    }
                    {
                        const auto current = Clock::now();
                        const auto last_output = last_video_output.load();
                        if (!rendered) {
                            encoding_since = current;
                            request_key = true;
                        }
                        if (current - last_output >= std::chrono::seconds(5)) {
                            NSLog(@"Kirakara Cast: no video output for 5 seconds");
                            break;
                        }
                        if (current - std::max(encoding_since, last_output) >= std::chrono::seconds(1)) {
                            NSLog(@"Kirakara Cast: H.264 output stalled");
#ifdef KIRAKARA_BUILD_IOS_HOST
                            if (video_ticks >= kTicksPerSecond / kFallbackFps) break;
#endif
                            if (!running || video.using_software() || !prepare_video(kFallbackFps)) break;
                            request_key = true;
                        }
                    }
                    next_video += video_ticks;
                }
                std::this_thread::sleep_until(start + std::chrono::ceil<Clock::duration>(
                    Ticks(std::min(next_audio, next_video))));
            }
        }
#ifdef KIRAKARA_BUILD_IOS_HOST
        if (previous) CVPixelBufferRelease(previous);
#endif
        http.stop();
        if (running.exchange(false)) on_failure();
    }
};

Cast::Cast() : impl_(std::make_unique<Impl>()) {}
Cast::~Cast() = default;

bool Cast::start(uint16_t port, Render render, ReadAudio read, std::function<void()> on_failure) {
    auto* state = impl_.get();
    if (!state->prepare_audio() || !state->prepare_video(kPreferredFps) ||
        !state->http.start(port)) return false;
#if TARGET_OS_IOS
    state->observe_background();
#endif
    state->running = true;
    try {
        state->worker = std::thread(&Impl::run, state, std::move(render), std::move(read),
                                    std::move(on_failure));
    } catch (...) {
        state->running = false;
        state->http.stop();
        return false;
    }
    return true;
}

uint16_t Cast::port() const { return impl_->http.port(); }

}
