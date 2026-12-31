#include "media.hpp"
#include "video_refill.hpp"
#include "signalsmith-stretch.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreAudioTypes/CoreAudioTypes.h>
#import <CoreImage/CoreImage.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <MediaToolbox/MediaToolbox.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <array>
#include <mutex>

namespace kirakara::show::macos {
namespace {

constexpr int kClockAudioMaster = 0;
constexpr int kClockVideoMaster = 1;
constexpr int kTrackVocal = 0;
constexpr int kTrackAccompaniment = 1;
constexpr int kMinKeySemitones = -6;
constexpr int kMaxKeySemitones = 6;
constexpr double kVideoMasterDriftThresholdSeconds = 0.18;
constexpr double kAudioMasterDriftThresholdSeconds = 0.25;
constexpr auto kVideoMasterSyncInterval = std::chrono::milliseconds(350);
constexpr auto kAudioMasterSyncInterval = std::chrono::milliseconds(400);
constexpr int kJointStartLeadMs = 600;
constexpr int64_t kLocalLoadTimeoutSeconds = 8;
constexpr int64_t kRemoteLoadTimeoutSeconds = 15;
constexpr CMItemCount kTrackSwitchRampFrames = 64;

struct CallbackState {
    std::atomic<bool> active{true};
    std::atomic<bool> video_ended{false};
    std::atomic<bool> audio_ended{false};
    std::atomic<bool> secondary_audio_ended{false};
    std::atomic<bool> failed[3]{};
    std::atomic<bool> video_drift_seek_in_flight{false};
    std::atomic<std::uint64_t> seek_generation{0};
    std::atomic<std::uint64_t> completed_video_seek_generation{0};
    std::atomic<std::uint64_t> completed_audio_seek_generation{0};
    std::atomic<std::uint64_t> completed_secondary_seek_generation{0};
};

struct JointStart {
    bool preroll_started{false};
    std::atomic<int> pending{0};
    std::atomic<bool> interrupted{false};
    CMTime scheduled{kCMTimeInvalid};
};

struct CastSamples {
    static constexpr int rate = 48000;
    struct Sample {
        int64_t time{-1};
        float left{}, right{};
    };
    std::array<Sample, rate> ring;
    std::mutex mutex;
    int64_t cursor{-1};
#ifdef KIRAKARA_BUILD_IOS_HOST
    int64_t last_position{-1};
#endif
    std::atomic<bool> enabled{};

    void capture(const AudioBufferList& buffers, CMItemCount frames,
                 const AudioStreamBasicDescription& format, CMTime start) {
        if (!enabled.load() || !CMTIME_IS_NUMERIC(start) || !buffers.mNumberBuffers) return;
        std::unique_lock lock(mutex, std::try_to_lock);
        if (!lock) return;
        const bool planar = format.mFormatFlags & kAudioFormatFlagIsNonInterleaved;
        const auto channels = format.mChannelsPerFrame;
        const unsigned stride = planar ? 1 : channels;
        const auto& first = buffers.mBuffers[0];
        const auto& second = buffers.mBuffers[planar && buffers.mNumberBuffers > 1 ? 1 : 0];
        if (!first.mData || !second.mData ||
            std::min(first.mDataByteSize, second.mDataByteSize) < frames * stride * sizeof(float)) return;
        const auto* left = static_cast<const float*>(first.mData);
        const auto* right = static_cast<const float*>(second.mData) + (stride > 1 ? 1 : 0);
        const double begin = CMTimeGetSeconds(start) * rate;
        const double step = format.mSampleRate / rate;
        const auto end = std::llround(begin + frames / step);
        for (auto t = std::max(0LL, std::llround(begin)); t < end; ++t) {
            const double index = std::clamp((t - begin) * step, 0.0, double(frames - 1));
            const auto base = static_cast<CMItemCount>(index);
            const auto next = std::min(base + 1, frames - 1);
            auto interpolate = [&](const float* data) {
                const float value = data[base * stride];
                return value + float(index - base) * (data[next * stride] - value);
            };
            ring[t % rate] = {t, interpolate(left), interpolate(right)};
        }
    }

    void reset() {
        std::lock_guard lock(mutex);
        cursor = -1;
#ifdef KIRAKARA_BUILD_IOS_HOST
        last_position = -1;
#endif
        for (auto& sample : ring) sample.time = -1;
    }

    void read(double position, float gain, float* output, unsigned frames) {
        std::lock_guard lock(mutex);
        const auto now = std::max(0LL, std::llround(position * rate));
#ifdef KIRAKARA_BUILD_IOS_HOST
        if (now <= last_position) return;
        last_position = now;
        if (cursor > now + rate / 15) return;
#endif
        if (cursor < 0 || std::abs(now - cursor) > rate / 15) cursor = now;
        for (unsigned i = 0; i < frames; ++i, ++cursor) {
            const auto& sample = ring[cursor % rate];
            if (sample.time == cursor) {
                output[2 * i] = sample.left * gain;
                output[2 * i + 1] = sample.right * gain;
            }
        }
    }
};

struct AudioTapSharedState {
    CastSamples cast;
    std::atomic<int> key{};
    std::atomic<int> active_track{kTrackVocal};
    std::atomic<std::uint64_t> reset_generation{0};
};

struct AudioTapContext {
    std::shared_ptr<AudioTapSharedState> shared;
    int track_index{-1};
    AudioStreamBasicDescription format{};
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    std::vector<float> samples;
    std::vector<float*> input;
    std::vector<float*> output;
    CMItemCount capacity{};
    bool was_active{};
    int last_key{};
    std::uint64_t last_reset_generation{};
};

void update_atomic_max(std::atomic<std::uint64_t>& target, std::uint64_t value) {
    std::uint64_t current = target.load(std::memory_order_relaxed);
    while (current < value
           && !target.compare_exchange_weak(
               current, value, std::memory_order_release, std::memory_order_relaxed)) {
    }
}

bool starts_with_ci(const std::string& text, const char* prefix) {
    const std::size_t n = std::strlen(prefix);
    if (text.size() < n) return false;
    for (std::size_t i = 0; i < n; ++i) {
        unsigned char a = static_cast<unsigned char>(text[i]);
        unsigned char b = static_cast<unsigned char>(prefix[i]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

NSURL* make_asset_url(const std::string& path, bool& is_remote) {
    is_remote = false;
    if (path.empty()) return nil;
    NSString* str = [[NSString alloc] initWithBytes:path.data()
                                             length:path.size()
                                           encoding:NSUTF8StringEncoding];
    if (!str || str.length == 0) return nil;

    if (starts_with_ci(path, "http://") || starts_with_ci(path, "https://")) {
        is_remote = true;
        NSURL* url = [NSURL URLWithString:str];
        if (!url) {
            NSString* encoded = [str stringByAddingPercentEncodingWithAllowedCharacters:
                                         [NSCharacterSet URLFragmentAllowedCharacterSet]];
            if (encoded) {
                url = [NSURL URLWithString:encoded];
            }
        }
        return url;
    }

    if (starts_with_ci(path, "file://")) {
        NSURL* url = [NSURL URLWithString:str];
        if (!url || !url.isFileURL || !url.path) return nil;
        BOOL is_dir = NO;
        if (![[NSFileManager defaultManager] fileExistsAtPath:url.path isDirectory:&is_dir] || is_dir) {
            return nil;
        }
        return url;
    }

    BOOL is_dir = NO;
    if (![[NSFileManager defaultManager] fileExistsAtPath:str isDirectory:&is_dir] || is_dir) {
        return nil;
    }
    return [NSURL fileURLWithPath:str];
}

double cmtime_to_seconds(CMTime time) {
    if (!CMTIME_IS_NUMERIC(time)) return 0.0;
    const double sec = CMTimeGetSeconds(time);
    if (!std::isfinite(sec) || sec < 0.0) return 0.0;
    return sec;
}

bool transform_needs_correction(CGAffineTransform t) {
    constexpr CGFloat kEps = 1e-4;
    return std::fabs(t.a - 1.0) > kEps
        || std::fabs(t.b) > kEps
        || std::fabs(t.c) > kEps
        || std::fabs(t.d - 1.0) > kEps;
}

void compute_oriented_dimensions(CGSize natural_size,
                                 CGAffineTransform transform,
                                 unsigned& out_width,
                                 unsigned& out_height) {
    if (natural_size.width <= 0.0 || natural_size.height <= 0.0) {
        out_width = 0;
        out_height = 0;
        return;
    }
    const CGRect transformed = CGRectApplyAffineTransform(
        CGRectMake(0.0, 0.0, natural_size.width, natural_size.height),
        transform);
    const double w = std::round(std::fabs(transformed.size.width));
    const double h = std::round(std::fabs(transformed.size.height));
    out_width = w > 0.0 ? static_cast<unsigned>(w) : 0U;
    out_height = h > 0.0 ? static_cast<unsigned>(h) : 0U;
}

UInt32 resolve_bytes_per_frame(const AudioStreamBasicDescription& format) {
    if (format.mBytesPerFrame > 0) return format.mBytesPerFrame;
    const UInt32 bytes_per_sample = std::max<UInt32>(1U, format.mBitsPerChannel / 8U);
    if ((format.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0) {
        return bytes_per_sample;
    }
    return bytes_per_sample * std::max<UInt32>(1U, format.mChannelsPerFrame);
}

void zero_buffer_list(AudioBufferList* list, CMItemCount frames, const AudioStreamBasicDescription& format) {
    if (!list) return;
    const std::size_t bytes = static_cast<std::size_t>(frames) * resolve_bytes_per_frame(format);
    for (UInt32 b = 0; b < list->mNumberBuffers; ++b) {
        if (list->mBuffers[b].mData) {
            const std::size_t clear_len = std::min<std::size_t>(bytes, list->mBuffers[b].mDataByteSize);
            std::memset(list->mBuffers[b].mData, 0, clear_len);
        }
    }
}

void apply_float_ramp(AudioBufferList* list,
                      CMItemCount frames,
                      const AudioStreamBasicDescription& format,
                      bool fade_in) {
    if (!list || frames <= 0) return;
    if ((format.mFormatFlags & kAudioFormatFlagIsFloat) == 0 || format.mBitsPerChannel != 32) {
        if (!fade_in) {
            zero_buffer_list(list, frames, format);
        }
        return;
    }
    const CMItemCount ramp = std::min(frames, kTrackSwitchRampFrames);
    const bool non_interleaved = (format.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
    for (UInt32 b = 0; b < list->mNumberBuffers; ++b) {
        auto* data = static_cast<float*>(list->mBuffers[b].mData);
        if (!data) continue;
        const UInt32 channels = non_interleaved ? 1U : std::max<UInt32>(1U, list->mBuffers[b].mNumberChannels);
        const std::size_t available_frames =
            list->mBuffers[b].mDataByteSize / (sizeof(float) * channels);
        const std::size_t total_frames = std::min<std::size_t>(static_cast<std::size_t>(frames), available_frames);
        const std::size_t ramp_count = std::min<std::size_t>(static_cast<std::size_t>(ramp), total_frames);
        for (std::size_t i = 0; i < ramp_count; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(std::max<std::size_t>(1U, ramp_count));
            const float gain = fade_in ? t : (1.0f - t);
            for (UInt32 c = 0; c < channels; ++c) {
                data[i * channels + c] *= gain;
            }
        }
        if (!fade_in && ramp_count < total_frames) {
            std::memset(data + ramp_count * channels,
                        0,
                        (total_frames - ramp_count) * channels * sizeof(float));
        }
    }
}

void tap_init(MTAudioProcessingTapRef, void* client, void** storage) {
    *storage = client;
}

AudioTapContext* tap_context(MTAudioProcessingTapRef tap) {
    return static_cast<AudioTapContext*>(MTAudioProcessingTapGetStorage(tap));
}

void tap_finalize(MTAudioProcessingTapRef tap) {
    delete tap_context(tap);
}

void tap_prepare(MTAudioProcessingTapRef tap, CMItemCount max_frames,
                 const AudioStreamBasicDescription* format) {
    auto* ctx = tap_context(tap);
    ctx->format = *format;
    ctx->last_key = 0;
    ctx->was_active = ctx->track_index < 0 || ctx->shared->active_track.load() == ctx->track_index;
    ctx->capacity = 0;
    const auto channels = format->mChannelsPerFrame;
    if (!(format->mFormatFlags & kAudioFormatFlagIsFloat) || format->mBitsPerChannel != 32 ||
        !channels || max_frames <= 0 || format->mSampleRate <= 0) return;
    ctx->stretch.presetDefault(channels, static_cast<float>(format->mSampleRate), true);
    ctx->samples.resize(2 * channels * max_frames);
    ctx->input.resize(channels);
    ctx->output.resize(channels);
    for (UInt32 c = 0; c < channels; ++c) {
        ctx->input[c] = ctx->samples.data() + c * max_frames;
        ctx->output[c] = ctx->samples.data() + (channels + c) * max_frames;
    }
    ctx->capacity = max_frames;
}

void shift_pitch(AudioTapContext& ctx, AudioBufferList& buffers, CMItemCount frames,
                 int key, bool reset) {
    if (frames > ctx.capacity) return;
    const auto channels = ctx.format.mChannelsPerFrame;
    const bool planar = ctx.format.mFormatFlags & kAudioFormatFlagIsNonInterleaved;
    const auto stride = planar ? 1U : channels;
    if (buffers.mNumberBuffers != (planar ? channels : 1U)) return;
    for (UInt32 c = 0; c < channels; ++c) {
        const auto& buffer = buffers.mBuffers[planar ? c : 0];
        if (!buffer.mData || buffer.mDataByteSize < frames * stride * sizeof(float)) return;
        auto* data = static_cast<const float*>(buffer.mData) + (planar ? 0 : c);
        for (CMItemCount i = 0; i < frames; ++i) ctx.input[c][i] = data[i * stride];
    }
    if (reset || !ctx.last_key) ctx.stretch.reset();
    if (ctx.last_key != key) {
        ctx.stretch.setTransposeSemitones(static_cast<float>(key), 8000.0f / ctx.format.mSampleRate);
    }
    ctx.stretch.process(ctx.input.data(), frames, ctx.output.data(), frames);
    for (UInt32 c = 0; c < channels; ++c) {
        auto& buffer = buffers.mBuffers[planar ? c : 0];
        auto* data = static_cast<float*>(buffer.mData) + (planar ? 0 : c);
        for (CMItemCount i = 0; i < frames; ++i) data[i * stride] = ctx.output[c][i];
    }
}

void tap_process(MTAudioProcessingTapRef tap, CMItemCount requested,
                 MTAudioProcessingTapFlags flags, AudioBufferList* buffers,
                 CMItemCount* frames, MTAudioProcessingTapFlags* output_flags) {
    auto* ctx = tap_context(tap);
    CMTimeRange range = kCMTimeRangeInvalid;
    if (MTAudioProcessingTapGetSourceAudio(tap, requested, buffers, output_flags, &range, frames) != noErr) {
        *frames = 0;
        *output_flags = 0;
        return;
    }
    if (*frames <= 0) return;
    const auto generation = ctx->shared->reset_generation.load(std::memory_order_acquire);
    const bool reset = generation != ctx->last_reset_generation ||
        ((flags | *output_flags) & kMTAudioProcessingTapFlag_StartOfStream);
    ctx->last_reset_generation = generation;
    const int key = ctx->shared->key.load(std::memory_order_relaxed);
    if (key) shift_pitch(*ctx, *buffers, *frames, key, reset);
    ctx->last_key = key;
    const bool active = ctx->track_index < 0 || ctx->shared->active_track.load() == ctx->track_index;
    if (active != ctx->was_active) {
        apply_float_ramp(buffers, *frames, ctx->format, active);
    } else if (!active) {
        zero_buffer_list(buffers, *frames, ctx->format);
    }
    ctx->was_active = active;
    if (active && ctx->capacity >= *frames) {
        ctx->shared->cast.capture(*buffers, *frames, ctx->format, range.start);
    }
}

AVMutableAudioMixInputParameters* make_tap_input_params(
    AVAssetTrack* track,
    const std::shared_ptr<AudioTapSharedState>& shared,
    int track_index) {
    if (!track || !shared) return nil;
    auto* ctx = new AudioTapContext();
    ctx->shared = shared;
    ctx->track_index = track_index;

    MTAudioProcessingTapCallbacks callbacks{};
    callbacks.version = kMTAudioProcessingTapCallbacksVersion_0;
    callbacks.clientInfo = ctx;
    callbacks.init = tap_init;
    callbacks.finalize = tap_finalize;
    callbacks.prepare = tap_prepare;
    callbacks.unprepare = nullptr;
    callbacks.process = tap_process;

    MTAudioProcessingTapRef tap = nullptr;
    const OSStatus st = MTAudioProcessingTapCreate(
        kCFAllocatorDefault,
        &callbacks,
        kMTAudioProcessingTapCreationFlag_PreEffects,
        &tap);
    if (st != noErr || !tap) {
        delete ctx;
        return nil;
    }

    AVMutableAudioMixInputParameters* params =
        [AVMutableAudioMixInputParameters audioMixInputParametersWithTrack:track];
    params.audioTapProcessor = tap;
    CFRelease(tap);
    return params;
}

// The App's final file appears when its completed .part is renamed.
// Never accept filesystem hints from a remote server.
NSString* loopback_cache_path(NSURL* url) {
    if (![url.scheme isEqualToString:@"http"] || ![url.host isEqualToString:@"127.0.0.1"] ||
        !url.port || ![url.path hasPrefix:@"/cache/"]) return nil;
    NSURLComponents* parts = [NSURLComponents componentsWithURL:url resolvingAgainstBaseURL:NO];
    parts.percentEncodedQuery = [parts.percentEncodedQuery stringByReplacingOccurrencesOfString:@"+"
                                                                                   withString:@"%20"];
    for (NSURLQueryItem* item in parts.queryItems) {
        if ([item.name isEqualToString:@"kirakara-cache"] && [item.value hasPrefix:@"/"] &&
            ![item.value hasPrefix:@"//"] && ![item.value hasSuffix:@".part"]) return item.value;
    }
    return nil;
}

struct PreparedAsset {
    bool ok{false};
    bool is_remote{false};
    AVURLAsset* asset{nil};
    CMTime duration{kCMTimeInvalid};
    double duration_seconds{0.0};
    NSArray<AVAssetTrack*>* video_tracks{nil};
    NSArray<AVAssetTrack*>* audio_tracks{nil};
    AVMediaSelectionGroup* audible_group{nil};
    CGSize natural_size{CGSizeZero};
    CGAffineTransform preferred_transform{CGAffineTransformIdentity};
};

PreparedAsset prepare_asset(const std::string& path,
                            bool want_video_tracks,
                            bool want_audio_tracks,
                            bool want_audible_group) {
    PreparedAsset result;
    NSURL* url = make_asset_url(path, result.is_remote);
    if (!url) return result;

    NSDictionary* options = @{
        AVURLAssetPreferPreciseDurationAndTimingKey: @(!result.is_remote),
    };
    AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:options];
    if (!asset) return result;

    const int64_t timeout_sec = result.is_remote ? kRemoteLoadTimeoutSeconds : kLocalLoadTimeoutSeconds;
    const dispatch_time_t deadline = dispatch_time(DISPATCH_TIME_NOW, timeout_sec * NSEC_PER_SEC);

    dispatch_semaphore_t meta_sem = dispatch_semaphore_create(0);
    [asset loadValuesAsynchronouslyForKeys:@[@"playable", @"duration"]
                         completionHandler:^{
                             dispatch_semaphore_signal(meta_sem);
                         }];
    if (dispatch_semaphore_wait(meta_sem, deadline) != 0) {
        [asset cancelLoading];
        return result;
    }

    NSError* error = nil;
    const AVKeyValueStatus playable_status = [asset statusOfValueForKey:@"playable" error:&error];
    if (playable_status != AVKeyValueStatusLoaded || !asset.playable) {
        return result;
    }

    if ([asset statusOfValueForKey:@"duration" error:nil] == AVKeyValueStatusLoaded) {
        result.duration = asset.duration;
        result.duration_seconds = cmtime_to_seconds(asset.duration);
    }

    if (want_video_tracks) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block NSArray<AVAssetTrack*>* loaded_tracks = nil;
        [asset loadTracksWithMediaType:AVMediaTypeVideo
                     completionHandler:^(NSArray<AVAssetTrack*>* tracks, NSError* err) {
                         (void)err;
                         loaded_tracks = tracks;
                         dispatch_semaphore_signal(sem);
                     }];
        if (dispatch_semaphore_wait(sem, deadline) != 0) {
            [asset cancelLoading];
            return result;
        }
        result.video_tracks = loaded_tracks;
        if (loaded_tracks.count > 0) {
            AVAssetTrack* vt = loaded_tracks.firstObject;
            dispatch_semaphore_t track_sem = dispatch_semaphore_create(0);
            [vt loadValuesAsynchronouslyForKeys:@[@"naturalSize", @"preferredTransform"]
                              completionHandler:^{
                                  dispatch_semaphore_signal(track_sem);
                              }];
            if (dispatch_semaphore_wait(track_sem, deadline) == 0) {
                if ([vt statusOfValueForKey:@"naturalSize" error:nil] == AVKeyValueStatusLoaded) {
                    result.natural_size = vt.naturalSize;
                }
                if ([vt statusOfValueForKey:@"preferredTransform" error:nil] == AVKeyValueStatusLoaded) {
                    result.preferred_transform = vt.preferredTransform;
                }
            }
        }
    }

    if (want_audio_tracks) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block NSArray<AVAssetTrack*>* loaded_tracks = nil;
        [asset loadTracksWithMediaType:AVMediaTypeAudio
                     completionHandler:^(NSArray<AVAssetTrack*>* tracks, NSError* err) {
                         (void)err;
                         loaded_tracks = tracks;
                         dispatch_semaphore_signal(sem);
                     }];
        if (dispatch_semaphore_wait(sem, deadline) != 0) {
            [asset cancelLoading];
            return result;
        }
        result.audio_tracks = loaded_tracks;
    }

    if (want_audible_group) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block AVMediaSelectionGroup* loaded_group = nil;
        [asset loadMediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicAudible
                                           completionHandler:^(AVMediaSelectionGroup* group, NSError* err) {
                                               (void)err;
                                               loaded_group = group;
                                               dispatch_semaphore_signal(sem);
                                           }];
        if (dispatch_semaphore_wait(sem, deadline) == 0) {
            result.audible_group = loaded_group;
        }
    }

    if (!result.is_remote) {
        const bool has_video = result.video_tracks.count > 0;
        const bool has_audio = result.audio_tracks.count > 0;
        if (want_video_tracks && !want_audio_tracks && !has_video) {
            return result;
        }
        if (!want_video_tracks && want_audio_tracks && !has_audio) {
            return result;
        }
        if (want_video_tracks && want_audio_tracks && !has_video && !has_audio) {
            return result;
        }
    }

    result.asset = asset;
    result.ok = true;
    return result;
}

}
}

@interface KirakaraMediaItemObserver : NSObject {
    std::shared_ptr<kirakara::show::macos::CallbackState> _state;
    int _kind;
}
- (instancetype)initWithState:(std::shared_ptr<kirakara::show::macos::CallbackState>)state
                         kind:(int)kind;
- (void)handleDidPlayToEnd:(NSNotification*)notification;
- (void)handleFailure:(NSNotification*)notification;
@end

@implementation KirakaraMediaItemObserver

- (instancetype)initWithState:(std::shared_ptr<kirakara::show::macos::CallbackState>)state
                         kind:(int)kind {
    self = [super init];
    if (self) {
        _state = std::move(state);
        _kind = kind;
    }
    return self;
}

- (void)handleFailure:(NSNotification*)notification {
    if (_state && _state->active.load()) _state->failed[_kind].store(true);
}

- (void)handleDidPlayToEnd:(NSNotification*)notification {
    (void)notification;
    if (!_state || !_state->active.load(std::memory_order_acquire)) return;
    if (_kind == 0) {
        _state->video_ended.store(true, std::memory_order_release);
    } else if (_kind == 1) {
        _state->audio_ended.store(true, std::memory_order_release);
    } else if (_kind == 2) {
        _state->secondary_audio_ended.store(true, std::memory_order_release);
    }
}

@end

namespace kirakara::show::macos {

struct Media::Impl {
    bool loaded{false};
    bool wants_playing{false};
    int clock_mode{kClockAudioMaster};
    int volume_percent{100};
#ifdef KIRAKARA_BUILD_IOS_HOST
    bool airplay_active{};
#endif
    int key_semitones{0};
    int active_track{kTrackVocal};
    bool has_separate_audio{false};
    bool has_vocal{false};
    bool has_accompaniment{false};
    bool audio_composition_mode{false};
    bool video_is_remote{false};
    bool audio_is_remote{false};
    VideoRefill refill;
    NSString* cache_path{nil};
    double next_cache_check{};
    std::shared_ptr<JointStart> joint_start;
    bool video_paused_for_audio_buffering{false};

    double video_duration{0.0};
    double audio_duration{0.0};
    double secondary_audio_duration{0.0};
    double last_seek_target{0.0};
    std::chrono::steady_clock::time_point last_sync_time{};

    unsigned video_width{0};
    unsigned video_height{0};
    CGAffineTransform preferred_transform{CGAffineTransformIdentity};
    bool needs_transform{false};

    AVPlayer* video_player{nil};
    AVPlayerItem* video_item{nil};
    AVPlayerItemVideoOutput* video_output{nil};
    AVMediaSelectionGroup* audible_group{nil};

    AVPlayer* audio_player{nil};
    AVPlayerItem* audio_item{nil};
    AVPlayer* secondary_audio_player{nil};
    AVPlayerItem* secondary_audio_item{nil};

    KirakaraMediaItemObserver* video_observer{nil};
    KirakaraMediaItemObserver* audio_observer{nil};
    KirakaraMediaItemObserver* secondary_audio_observer{nil};

    CIContext* ci_context{nil};
    CVPixelBufferPoolRef pixel_buffer_pool{nullptr};
    unsigned pool_width{0};
    unsigned pool_height{0};
    CGColorSpaceRef fallback_color_space{nullptr};

    std::shared_ptr<CallbackState> callback_state;
    std::shared_ptr<AudioTapSharedState> tap_state;

    Impl()
        : callback_state(std::make_shared<CallbackState>()),
          tap_state(std::make_shared<AudioTapSharedState>()) {}

    ~Impl() {
        @autoreleasepool {
            reset();
            if (fallback_color_space) {
                CGColorSpaceRelease(fallback_color_space);
                fallback_color_space = nullptr;
            }
        }
    }

    void reset_pixel_pool() {
        if (pixel_buffer_pool) {
            CVPixelBufferPoolRelease(pixel_buffer_pool);
            pixel_buffer_pool = nullptr;
        }
        pool_width = 0;
        pool_height = 0;
    }

    void reset() {
        cancel_joint_start();
        if (callback_state) {
            callback_state->active.store(false, std::memory_order_release);
        }

        NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
        if (video_observer) {
            [center removeObserver:video_observer];
            video_observer = nil;
        }
        if (audio_observer) {
            [center removeObserver:audio_observer];
            audio_observer = nil;
        }
        if (secondary_audio_observer) {
            [center removeObserver:secondary_audio_observer];
            secondary_audio_observer = nil;
        }

        if (video_player) {
            [video_player pause];
        }
        if (audio_player) {
            [audio_player pause];
        }
        if (secondary_audio_player) {
            [secondary_audio_player pause];
        }

        if (video_item && video_output) {
            [video_item removeOutput:video_output];
        }
        if (video_item) {
            video_item.audioMix = nil;
        }
        if (audio_item) {
            audio_item.audioMix = nil;
        }
        if (secondary_audio_item) {
            secondary_audio_item.audioMix = nil;
        }

        if (video_player) {
            [video_player replaceCurrentItemWithPlayerItem:nil];
        }
        if (audio_player) {
            [audio_player replaceCurrentItemWithPlayerItem:nil];
        }
        if (secondary_audio_player) {
            [secondary_audio_player replaceCurrentItemWithPlayerItem:nil];
        }

        video_output = nil;
        video_item = nil;
        video_player = nil;
        audible_group = nil;
        audio_item = nil;
        audio_player = nil;
        secondary_audio_item = nil;
        secondary_audio_player = nil;
        reset_pixel_pool();

        loaded = false;
        wants_playing = false;
        clock_mode = kClockAudioMaster;
        active_track = kTrackVocal;
        has_separate_audio = false;
        has_vocal = false;
        has_accompaniment = false;
        audio_composition_mode = false;
        video_is_remote = false;
        audio_is_remote = false;
        refill = {};
        cache_path = nil;
        next_cache_check = 0;
        video_paused_for_audio_buffering = false;
        video_duration = 0.0;
        audio_duration = 0.0;
        secondary_audio_duration = 0.0;
        last_seek_target = 0.0;
        last_sync_time = {};
        video_width = 0;
        video_height = 0;
        preferred_transform = CGAffineTransformIdentity;
        needs_transform = false;

        callback_state = std::make_shared<CallbackState>();
        tap_state = std::make_shared<AudioTapSharedState>();
        tap_state->key.store(key_semitones, std::memory_order_relaxed);
    }

    AVPlayer* active_separate_audio_player() const {
        if (!has_separate_audio) return nil;
        if (audio_composition_mode) return audio_player;
        if (secondary_audio_player && active_track == kTrackAccompaniment) {
            return secondary_audio_player;
        }
        return audio_player;
    }

    AVPlayerItem* active_separate_audio_item() const {
        if (!has_separate_audio) return nil;
        if (audio_composition_mode) return audio_item;
        if (secondary_audio_item && active_track == kTrackAccompaniment) {
            return secondary_audio_item;
        }
        return audio_item;
    }

    bool using_video_master() const {
        if (video_player && !has_separate_audio) return true;
        if (!video_player && has_separate_audio) return false;
        return clock_mode == kClockVideoMaster;
    }

    bool is_master_seek_in_flight() const {
        if (!callback_state) return false;
        const std::uint64_t target = callback_state->seek_generation.load(std::memory_order_acquire);
        if (target == 0) return false;
        if (using_video_master()) {
            return callback_state->completed_video_seek_generation.load(std::memory_order_acquire) < target;
        }
        if (!audio_composition_mode && secondary_audio_player && active_track == kTrackAccompaniment) {
            return callback_state->completed_secondary_seek_generation.load(std::memory_order_acquire) < target;
        }
        return callback_state->completed_audio_seek_generation.load(std::memory_order_acquire) < target;
    }

    double current_video_duration() const {
        if (video_duration > 0.0) return video_duration;
        if (video_item) return cmtime_to_seconds(video_item.duration);
        return 0.0;
    }

    double current_audio_duration() const {
        if (!audio_composition_mode && secondary_audio_player && active_track == kTrackAccompaniment) {
            if (secondary_audio_duration > 0.0) return secondary_audio_duration;
            if (secondary_audio_item) return cmtime_to_seconds(secondary_audio_item.duration);
            return 0.0;
        }
        if (audio_duration > 0.0) return audio_duration;
        if (audio_item) return cmtime_to_seconds(audio_item.duration);
        return 0.0;
    }

    void apply_volume_and_mute() {
        float gain = volume_percent / 100.0f;
#ifdef KIRAKARA_BUILD_IOS_HOST
        if (airplay_active) gain = 0.0f;
#else
        if (tap_state->cast.enabled) gain = 0.0f;
#endif
        if (has_separate_audio) {
            if (video_player) {
                video_player.muted = YES;
                video_player.volume = 0.0f;
            }
            if (audio_composition_mode || !secondary_audio_player) {
                if (audio_player) {
                    audio_player.muted = NO;
                    audio_player.volume = gain;
                }
            } else {
                const bool vocal_active = (active_track == kTrackVocal);
                if (audio_player) {
                    audio_player.muted = vocal_active ? NO : YES;
                    audio_player.volume = vocal_active ? gain : 0.0f;
                }
                if (secondary_audio_player) {
                    secondary_audio_player.muted = vocal_active ? YES : NO;
                    secondary_audio_player.volume = vocal_active ? 0.0f : gain;
                }
            }
        } else if (video_player) {
            video_player.muted = NO;
            video_player.volume = gain;
        }
    }

    void attach_observer(AVPlayerItem* item, KirakaraMediaItemObserver* __strong& slot, int kind) {
        if (!item) return;
        slot = [[KirakaraMediaItemObserver alloc] initWithState:callback_state kind:kind];
        [[NSNotificationCenter defaultCenter] addObserver:slot
                                                 selector:@selector(handleDidPlayToEnd:)
                                                     name:AVPlayerItemDidPlayToEndTimeNotification
                                                   object:item];
        [[NSNotificationCenter defaultCenter] addObserver:slot
                                                 selector:@selector(handleFailure:)
                                                     name:AVPlayerItemFailedToPlayToEndTimeNotification
                                                   object:item];
    }

    void play_separate_audio() {
        if (audio_player && !callback_state->audio_ended.load(std::memory_order_acquire)) {
            [audio_player play];
        }
        if (secondary_audio_player && !callback_state->secondary_audio_ended.load(std::memory_order_acquire)) {
            [secondary_audio_player play];
        }
    }

    void pause_separate_audio() {
        if (audio_player) [audio_player pause];
        if (secondary_audio_player) [secondary_audio_player pause];
    }

    bool needs_joint_start() const {
        return video_player && has_separate_audio && clock_mode == kClockVideoMaster;
    }

    void cancel_joint_start() {
        if (!joint_start) return;
        if (joint_start->pending > 0) {
            [video_player cancelPendingPrerolls];
            [audio_player cancelPendingPrerolls];
            [secondary_audio_player cancelPendingPrerolls];
        }
        joint_start.reset();
    }

    void prepare_joint_start() {
        cancel_joint_start();
        [video_player pause];
        pause_separate_audio();
        joint_start = std::make_shared<JointStart>();
    }

    bool video_complete(double now) {
        if (callback_state->video_ended.load()) return true;
        if (refill.pending() && now < next_cache_check) return false;
        next_cache_check = now + 0.1;
        if (cache_path && [[NSFileManager defaultManager] fileExistsAtPath:cache_path]) {
            video_is_remote = false;
            return true;
        }
        const double duration = current_video_duration();
        if (duration > 0) {
            const CMTime position = video_player.currentTime;
            if (cmtime_to_seconds(position) >= duration - 0.05) return true;
            for (NSValue* value in video_item.loadedTimeRanges) {
                const CMTimeRange range = value.CMTimeRangeValue;
                if (CMTimeRangeContainsTime(range, position) &&
                    cmtime_to_seconds(CMTimeRangeGetEnd(range)) >= duration - 0.05) return true;
            }
        }
        return false;
    }

    void start_together(AVPlayer* audio) {
        const auto attempt = joint_start;
        if (CMTIME_IS_VALID(attempt->scheduled)) {
            if (CMTimeCompare(CMClockGetTime(CMClockGetHostTimeClock()), attempt->scheduled) >= 0) {
                joint_start.reset();
                last_sync_time = std::chrono::steady_clock::now();
            }
            return;
        }
        if (attempt->pending != 0) return;
        if (attempt->interrupted) {
            prepare_joint_start();
            return;
        }
        const auto& state = *callback_state;
        const auto& audio_seek = audio == secondary_audio_player
            ? state.completed_secondary_seek_generation : state.completed_audio_seek_generation;
        if (audio && audio_seek.load() < state.seek_generation.load()) return;
        const CMTime position = video_player.currentTime;
        if (!CMTIME_IS_NUMERIC(position)) return;
        const double seconds = CMTimeGetSeconds(position);
        const double duration = current_audio_duration();
        const bool together = needs_joint_start();
        const bool with_audio = together && (duration <= 0.0 || seconds < duration);
        if (!attempt->preroll_started) {
            auto ready = [](AVPlayer* player) {
                return player.status == AVPlayerStatusReadyToPlay &&
                       player.currentItem.status == AVPlayerItemStatusReadyToPlay && player.rate == 0;
            };
            if (!ready(video_player) || (with_audio && !ready(audio))) return;
            attempt->preroll_started = true;
            attempt->pending = with_audio ? 2 : 1;
            auto complete = ^(BOOL finished) {
                if (!finished) attempt->interrupted = true;
                --attempt->pending;
            };
            if (together) video_player.automaticallyWaitsToMinimizeStalling = NO;
            [video_player prerollAtRate:1.0f completionHandler:complete];
            if (with_audio) {
                audio.automaticallyWaitsToMinimizeStalling = NO;
                [audio prerollAtRate:1.0f completionHandler:complete];
            }
            return;
        }
        const double video_end = current_video_duration();
        const bool ready = !video_item.playbackBufferEmpty || (video_end > 0.0 && seconds >= video_end);
        if (refill.pending()) {
            const double now = CACurrentMediaTime();
            const double lead = together ? kJointStartLeadMs / 1000.0 : 0.0;
            if (refill.wait(now, lead, ready, ready && video_complete(now))) return;
        } else if (!ready) {
            return;
        }
        if (!together) {
            // Audio-master and muxed sources retain their normal clock.
            joint_start.reset();
            last_sync_time = std::chrono::steady_clock::now();
            [video_player playImmediatelyAtRate:1.0f];
            play_separate_audio();
            return;
        }
        const CMTime start = CMTimeAdd(CMClockGetTime(CMClockGetHostTimeClock()),
                                       CMTimeMake(kJointStartLeadMs, 1000));
        attempt->scheduled = start;
        if (with_audio) [audio setRate:1.0f time:position atHostTime:start];
        if (secondary_audio_player) {
            AVPlayer* other = audio == audio_player ? secondary_audio_player : audio_player;
            const double other_end = cmtime_to_seconds(other.currentItem.duration);
            if (other.currentItem.status == AVPlayerItemStatusReadyToPlay &&
                (other_end <= 0.0 || seconds < other_end)) {
                other.automaticallyWaitsToMinimizeStalling = NO;
                [other setRate:1.0f time:position atHostTime:start];
            }
        }
        [video_player setRate:1.0f time:position atHostTime:start];
    }

    void align_audio_to_video(AVPlayer* player, double duration, std::atomic<bool>& ended,
                              CMTime video_time, CMTime host_time) {
        if (!player || player.currentItem.status != AVPlayerItemStatusReadyToPlay) return;
        const double seconds = CMTimeGetSeconds(video_time);
        if (duration <= 0.0) duration = cmtime_to_seconds(player.currentItem.duration);
        if (duration > 0.0 && seconds >= duration - 0.05) return;
        if (player.rate != 0.0f &&
            std::fabs(seconds - cmtime_to_seconds(player.currentTime)) <= kVideoMasterDriftThresholdSeconds) {
            return;
        }
        tap_state->reset_generation.fetch_add(1, std::memory_order_acq_rel);
        ended.store(false, std::memory_order_release);
        player.automaticallyWaitsToMinimizeStalling = NO;
        [player setRate:1.0f time:video_time atHostTime:host_time];
    }

    void sync_players() {
        if (!loaded || !wants_playing || !video_player) return;
        if (is_master_seek_in_flight()) return;

        AVPlayer* active_audio = active_separate_audio_player();
        if (joint_start) {
            start_together(active_audio);
            return;
        }
        const bool video_playing = video_player.timeControlStatus == AVPlayerTimeControlStatusPlaying;
        if (video_is_remote && !video_paused_for_audio_buffering &&
            !callback_state->video_drift_seek_in_flight.load() &&
            callback_state->completed_video_seek_generation.load() >= callback_state->seek_generation.load()) {
            const bool drained = !video_playing && refill.running() &&
                video_item.status == AVPlayerItemStatusReadyToPlay && video_item.playbackBufferEmpty;
            const double time = drained ? CACurrentMediaTime() : 0.0;
            if (refill.observe(time, video_playing, drained, drained && video_complete(time))) {
                prepare_joint_start();
                return;
            }
        }
        if (!active_audio) return;

        const auto now = std::chrono::steady_clock::now();

        if (clock_mode == kClockVideoMaster) {
            if (callback_state->video_ended.load(std::memory_order_acquire)) {
                pause_separate_audio();
                return;
            }
            if (!video_playing) {
                prepare_joint_start();
                return;
            }
            if (now - last_sync_time < kVideoMasterSyncInterval) return;

            const CMTime video_time = video_player.currentTime;
            if (!CMTIME_IS_NUMERIC(video_time)) return;
            const CMTime host_time = CMClockGetTime(CMClockGetHostTimeClock());
            last_sync_time = now;
            align_audio_to_video(audio_player, audio_duration, callback_state->audio_ended,
                                 video_time, host_time);
            align_audio_to_video(secondary_audio_player, secondary_audio_duration,
                                 callback_state->secondary_audio_ended, video_time, host_time);
            return;
        }

        const bool audio_done = (!audio_composition_mode && secondary_audio_player && active_track == kTrackAccompaniment)
            ? callback_state->secondary_audio_ended.load(std::memory_order_acquire)
            : callback_state->audio_ended.load(std::memory_order_acquire);
        if (audio_done) {
            [video_player pause];
            return;
        }
        const AVPlayerTimeControlStatus audio_status = active_audio.timeControlStatus;
        if (audio_status == AVPlayerTimeControlStatusWaitingToPlayAtSpecifiedRate
            || (active_separate_audio_item() && active_separate_audio_item().status == AVPlayerItemStatusUnknown)) {
            if (!video_paused_for_audio_buffering) {
                [video_player pause];
                video_paused_for_audio_buffering = true;
            }
            return;
        }
        if (audio_status == AVPlayerTimeControlStatusPlaying) {
            const double audio_time = cmtime_to_seconds([active_audio currentTime]);
            const double v_dur = current_video_duration();
            const bool within_video = (v_dur <= 0.0) || (audio_time < v_dur - 0.05);
            if (video_paused_for_audio_buffering
                || (video_player.rate == 0.0f && within_video
                    && !callback_state->video_ended.load(std::memory_order_acquire))) {
                video_paused_for_audio_buffering = false;
                if (within_video && !callback_state->video_drift_seek_in_flight.load(std::memory_order_acquire)) {
                    auto state = callback_state;
                    state->video_drift_seek_in_flight.store(true, std::memory_order_release);
                    const CMTime cm = CMTimeMakeWithSeconds(audio_time, 1000);
                    [video_player seekToTime:cm
                             toleranceBefore:CMTimeMake(50, 1000)
                              toleranceAfter:CMTimeMake(50, 1000)
                           completionHandler:^(BOOL finished) {
                               (void)finished;
                               if (state) {
                                   state->video_drift_seek_in_flight.store(false, std::memory_order_release);
                               }
                           }];
                    [video_player play];
                }
                last_sync_time = now;
                return;
            }
            if (callback_state->video_drift_seek_in_flight.load(std::memory_order_acquire)) {
                return;
            }
            if (last_sync_time.time_since_epoch().count() != 0
                && now - last_sync_time < kAudioMasterSyncInterval) {
                return;
            }
            last_sync_time = now;
            if (within_video && video_playing) {
                const double video_time = cmtime_to_seconds([video_player currentTime]);
                if (std::fabs(audio_time - video_time) > kAudioMasterDriftThresholdSeconds) {
                    auto state = callback_state;
                    state->video_drift_seek_in_flight.store(true, std::memory_order_release);
                    const CMTime cm = CMTimeMakeWithSeconds(audio_time, 1000);
                    [video_player seekToTime:cm
                             toleranceBefore:CMTimeMake(50, 1000)
                              toleranceAfter:CMTimeMake(50, 1000)
                           completionHandler:^(BOOL finished) {
                               (void)finished;
                               if (state) {
                                   state->video_drift_seek_in_flight.store(false, std::memory_order_release);
                               }
                           }];
                }
            }
        }
    }

    bool ensure_ci_and_pool(unsigned out_w, unsigned out_h) {
        if (out_w == 0 || out_h == 0) return false;
        if (!ci_context) {
            id<MTLDevice> device = MTLCreateSystemDefaultDevice();
            if (device) {
                ci_context = [CIContext contextWithMTLDevice:device
                                                     options:@{kCIContextUseSoftwareRenderer: @NO}];
            }
            if (!ci_context) {
                ci_context = [CIContext contextWithOptions:nil];
            }
            if (!ci_context) return false;
        }
        if (!fallback_color_space) {
            fallback_color_space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            if (!fallback_color_space) {
                fallback_color_space = CGColorSpaceCreateDeviceRGB();
            }
        }
        if (pixel_buffer_pool && pool_width == out_w && pool_height == out_h) {
            return true;
        }
        reset_pixel_pool();
        NSDictionary* attrs = @{
            (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
            (id)kCVPixelBufferWidthKey: @(out_w),
            (id)kCVPixelBufferHeightKey: @(out_h),
            (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
            (id)kCVPixelBufferMetalCompatibilityKey: @YES,
        };
        const CVReturn ret = CVPixelBufferPoolCreate(
            kCFAllocatorDefault,
            nullptr,
            (__bridge CFDictionaryRef)attrs,
            &pixel_buffer_pool);
        if (ret != kCVReturnSuccess || !pixel_buffer_pool) {
            pixel_buffer_pool = nullptr;
            return false;
        }
        pool_width = out_w;
        pool_height = out_h;
        return true;
    }

    CVPixelBufferRef orient_pixel_buffer(CVPixelBufferRef raw_buffer) {
        const std::size_t src_w = CVPixelBufferGetWidth(raw_buffer);
        const std::size_t src_h = CVPixelBufferGetHeight(raw_buffer);
        if (src_w == 0 || src_h == 0) return nullptr;

        const CGRect src_rect = CGRectMake(0.0, 0.0, static_cast<CGFloat>(src_w), static_cast<CGFloat>(src_h));
        const CGRect dst_rect = CGRectApplyAffineTransform(src_rect, preferred_transform);
        const double out_wd = std::round(std::fabs(dst_rect.size.width));
        const double out_hd = std::round(std::fabs(dst_rect.size.height));
        if (out_wd <= 0.0 || out_hd <= 0.0) return nullptr;

        const unsigned out_w = static_cast<unsigned>(out_wd);
        const unsigned out_h = static_cast<unsigned>(out_hd);
        if (!ensure_ci_and_pool(out_w, out_h)) return nullptr;

        CVPixelBufferRef dst_buffer = nullptr;
        const CVReturn ret = CVPixelBufferPoolCreatePixelBuffer(
            kCFAllocatorDefault, pixel_buffer_pool, &dst_buffer);
        if (ret != kCVReturnSuccess || !dst_buffer) {
            return nullptr;
        }

        const CGAffineTransform flip_in =
            CGAffineTransformMake(1.0, 0.0, 0.0, -1.0, 0.0, static_cast<CGFloat>(src_h));
        const CGAffineTransform norm_t = CGAffineTransformConcat(
            preferred_transform,
            CGAffineTransformMakeTranslation(-dst_rect.origin.x, -dst_rect.origin.y));
        const CGAffineTransform flip_out =
            CGAffineTransformMake(1.0, 0.0, 0.0, -1.0, 0.0, static_cast<CGFloat>(out_h));
        const CGAffineTransform ci_transform =
            CGAffineTransformConcat(CGAffineTransformConcat(flip_in, norm_t), flip_out);

        CIImage* src_img = [CIImage imageWithCVPixelBuffer:raw_buffer];
        CIImage* dst_img = [src_img imageByApplyingTransform:ci_transform];
        CGColorSpaceRef cs = CVImageBufferGetColorSpace(raw_buffer);
        if (!cs) cs = fallback_color_space;

        [ci_context render:dst_img
           toCVPixelBuffer:dst_buffer
                    bounds:CGRectMake(0.0, 0.0, static_cast<CGFloat>(out_w), static_cast<CGFloat>(out_h))
                colorSpace:cs];

        video_width = out_w;
        video_height = out_h;
        return dst_buffer;
    }

    bool load(const std::string& video,
              const std::string& vocal,
              const std::string& accompaniment,
              int mode) {
        @autoreleasepool {
            reset();
            if (video.empty() && vocal.empty() && accompaniment.empty()) {
                return false;
            }

            clock_mode = (mode == kClockVideoMaster) ? kClockVideoMaster : kClockAudioMaster;
            const bool want_separate_audio = !vocal.empty() || !accompaniment.empty();

            PreparedAsset video_prep;
            if (!video.empty()) {
                video_prep = prepare_asset(video, true, !want_separate_audio, !want_separate_audio);
                if (!video_prep.ok) {
                    reset();
                    return false;
                }
            }

            PreparedAsset vocal_prep;
            if (!vocal.empty()) {
                vocal_prep = prepare_asset(vocal, false, true, false);
                if (!vocal_prep.ok) {
                    reset();
                    return false;
                }
            }

            PreparedAsset accomp_prep;
            if (!accompaniment.empty()) {
                accomp_prep = prepare_asset(accompaniment, false, true, false);
                if (!accomp_prep.ok && vocal.empty()) {
                    reset();
                    return false;
                }
            }

            if (want_separate_audio) {
                has_separate_audio = true;
                has_vocal = vocal_prep.ok;
                has_accompaniment = accomp_prep.ok;
                active_track = has_vocal ? kTrackVocal : kTrackAccompaniment;
                tap_state->active_track.store(active_track, std::memory_order_release);

                if (has_vocal && has_accompaniment) {
                    audio_is_remote = vocal_prep.is_remote || accomp_prep.is_remote;
                    AVAssetTrack* v_track = vocal_prep.audio_tracks.firstObject;
                    AVAssetTrack* a_track = accomp_prep.audio_tracks.firstObject;
                    bool comp_ok = false;

                    if (v_track && a_track
                        && CMTIME_IS_NUMERIC(vocal_prep.duration)
                        && CMTIME_IS_NUMERIC(accomp_prep.duration)
                        && vocal_prep.duration_seconds > 0.0
                        && accomp_prep.duration_seconds > 0.0) {
                        AVMutableComposition* comp = [AVMutableComposition composition];
                        AVMutableCompositionTrack* comp_vocal =
                            [comp addMutableTrackWithMediaType:AVMediaTypeAudio
                                              preferredTrackID:kCMPersistentTrackID_Invalid];
                        AVMutableCompositionTrack* comp_accomp =
                            [comp addMutableTrackWithMediaType:AVMediaTypeAudio
                                              preferredTrackID:kCMPersistentTrackID_Invalid];
                        NSError* err_v = nil;
                        NSError* err_a = nil;
                        const BOOL ins_v = [comp_vocal insertTimeRange:CMTimeRangeMake(kCMTimeZero, vocal_prep.duration)
                                                               ofTrack:v_track
                                                                atTime:kCMTimeZero
                                                                 error:&err_v];
                        const BOOL ins_a = [comp_accomp insertTimeRange:CMTimeRangeMake(kCMTimeZero, accomp_prep.duration)
                                                                ofTrack:a_track
                                                                 atTime:kCMTimeZero
                                                                  error:&err_a];
                        if (ins_v && ins_a) {
                            audio_item = [AVPlayerItem playerItemWithAsset:comp];
                            NSMutableArray<AVAudioMixInputParameters*>* params = [NSMutableArray array];
                            if (AVMutableAudioMixInputParameters* p0 =
                                    make_tap_input_params(comp_vocal, tap_state, kTrackVocal)) {
                                [params addObject:p0];
                            }
                            if (AVMutableAudioMixInputParameters* p1 =
                                    make_tap_input_params(comp_accomp, tap_state, kTrackAccompaniment)) {
                                [params addObject:p1];
                            }
                            if (params.count > 0) {
                                AVMutableAudioMix* mix = [AVMutableAudioMix audioMix];
                                mix.inputParameters = params;
                                audio_item.audioMix = mix;
                            }
                            audio_player = [AVPlayer playerWithPlayerItem:audio_item];
                            audio_player.automaticallyWaitsToMinimizeStalling = audio_is_remote ? YES : NO;
                            audio_player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
                            audio_duration = std::max(vocal_prep.duration_seconds, accomp_prep.duration_seconds);
                            audio_composition_mode = true;
                            attach_observer(audio_item, audio_observer, 1);
                            comp_ok = true;
                        }
                    }

                    if (!comp_ok) {
                        audio_item = [AVPlayerItem playerItemWithAsset:vocal_prep.asset];
                        if (v_track) {
                            if (AVMutableAudioMixInputParameters* p0 =
                                    make_tap_input_params(v_track, tap_state, kTrackVocal)) {
                                AVMutableAudioMix* mix = [AVMutableAudioMix audioMix];
                                mix.inputParameters = @[p0];
                                audio_item.audioMix = mix;
                            }
                        }
                        audio_player = [AVPlayer playerWithPlayerItem:audio_item];
                        audio_player.automaticallyWaitsToMinimizeStalling = vocal_prep.is_remote ? YES : NO;
                        audio_player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
                        audio_duration = vocal_prep.duration_seconds;
                        attach_observer(audio_item, audio_observer, 1);

                        secondary_audio_item = [AVPlayerItem playerItemWithAsset:accomp_prep.asset];
                        if (a_track) {
                            if (AVMutableAudioMixInputParameters* p1 =
                                    make_tap_input_params(a_track, tap_state, kTrackAccompaniment)) {
                                AVMutableAudioMix* mix = [AVMutableAudioMix audioMix];
                                mix.inputParameters = @[p1];
                                secondary_audio_item.audioMix = mix;
                            }
                        }
                        secondary_audio_player = [AVPlayer playerWithPlayerItem:secondary_audio_item];
                        secondary_audio_player.automaticallyWaitsToMinimizeStalling = accomp_prep.is_remote ? YES : NO;
                        secondary_audio_player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
                        secondary_audio_duration = accomp_prep.duration_seconds;
                        attach_observer(secondary_audio_item, secondary_audio_observer, 2);
                    }
                } else {
                    const PreparedAsset& single = has_vocal ? vocal_prep : accomp_prep;
                    audio_is_remote = single.is_remote;
                    audio_item = [AVPlayerItem playerItemWithAsset:single.asset];
                    if (AVAssetTrack* track = single.audio_tracks.firstObject) {
                        if (AVMutableAudioMixInputParameters* p =
                                make_tap_input_params(track, tap_state, active_track)) {
                            AVMutableAudioMix* mix = [AVMutableAudioMix audioMix];
                            mix.inputParameters = @[p];
                            audio_item.audioMix = mix;
                        }
                    }
                    audio_player = [AVPlayer playerWithPlayerItem:audio_item];
                    audio_player.automaticallyWaitsToMinimizeStalling = audio_is_remote ? YES : NO;
                    audio_player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
                    audio_duration = single.duration_seconds;
                    attach_observer(audio_item, audio_observer, 1);
                }
            }

            if (video_prep.ok) {
                video_is_remote = video_prep.is_remote;
                cache_path = loopback_cache_path(video_prep.asset.URL);
                video_duration = video_prep.duration_seconds;
                preferred_transform = video_prep.preferred_transform;
                needs_transform = transform_needs_correction(preferred_transform);
                compute_oriented_dimensions(
                    video_prep.natural_size, preferred_transform, video_width, video_height);
                audible_group = video_prep.audible_group;

                video_item = [AVPlayerItem playerItemWithAsset:video_prep.asset];
                if (!has_separate_audio && video_prep.audio_tracks.count > 0) {
                    NSMutableArray<AVAudioMixInputParameters*>* params = [NSMutableArray array];
                    for (AVAssetTrack* track in video_prep.audio_tracks) {
                        if (AVMutableAudioMixInputParameters* p =
                                make_tap_input_params(track, tap_state, -1)) {
                            [params addObject:p];
                        }
                    }
                    if (params.count > 0) {
                        AVMutableAudioMix* mix = [AVMutableAudioMix audioMix];
                        mix.inputParameters = params;
                        video_item.audioMix = mix;
                    }
                }

                NSDictionary* pixel_attrs = @{
                    (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA),
                    (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
                    (id)kCVPixelBufferMetalCompatibilityKey: @YES,
                };
                video_output = [[AVPlayerItemVideoOutput alloc] initWithPixelBufferAttributes:pixel_attrs];
                video_output.suppressesPlayerRendering = YES;
                [video_item addOutput:video_output];

                video_player = [AVPlayer playerWithPlayerItem:video_item];
                video_player.automaticallyWaitsToMinimizeStalling = video_is_remote ? YES : NO;
                video_player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
                attach_observer(video_item, video_observer, 0);
            }

#if TARGET_OS_IOS
            video_player.allowsExternalPlayback = NO;
            audio_player.allowsExternalPlayback = NO;
            secondary_audio_player.allowsExternalPlayback = NO;
#endif
            apply_volume_and_mute();
            loaded = (video_player != nil || audio_player != nil);
            return loaded;
        }
    }

    void play() {
        @autoreleasepool {
            if (!loaded) return;
            if (wants_playing && joint_start) return;
            wants_playing = true;
            video_paused_for_audio_buffering = false;
            last_sync_time = {};

            if (video_player && has_separate_audio) {
                if (clock_mode == kClockVideoMaster) {
                    if (!joint_start && video_player.rate == 0) prepare_joint_start();
                    sync_players();
                } else {
                    play_separate_audio();
                    if (!callback_state->video_ended.load(std::memory_order_acquire)) {
                        [video_player play];
                    }
                }
            } else if (video_player) {
                if (!callback_state->video_ended.load(std::memory_order_acquire)) {
                    [video_player play];
                }
            } else if (has_separate_audio) {
                play_separate_audio();
            }
        }
    }

    void pause() {
        @autoreleasepool {
            if (!loaded) return;
            wants_playing = false;
            refill.pause();
            cancel_joint_start();
            video_paused_for_audio_buffering = false;
            if (video_player) [video_player pause];
            pause_separate_audio();
        }
    }

    void seek(double seconds) {
        @autoreleasepool {
            if (!loaded) return;
            if (!std::isfinite(seconds) || seconds < 0.0) {
                seconds = 0.0;
            }
            const double total_dur = duration();
            if (total_dur > 0.0) {
                seconds = std::min(seconds, total_dur);
            }

            const std::uint64_t gen =
                callback_state->seek_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
            tap_state->reset_generation.fetch_add(1, std::memory_order_acq_rel);
            last_seek_target = seconds;
            refill = {};
            next_cache_check = 0;
            if (needs_joint_start()) prepare_joint_start();
            else cancel_joint_start();
            video_paused_for_audio_buffering = false;
            last_sync_time = {};

            auto state = callback_state;

            if (video_player) {
                const double v_dur = current_video_duration();
                const double v_target = v_dur > 0.0 ? std::min(seconds, v_dur) : seconds;
                callback_state->video_ended.store(false, std::memory_order_release);
                const CMTime cm = CMTimeMakeWithSeconds(v_target, 1000);
                [video_player seekToTime:cm
                         toleranceBefore:kCMTimeZero
                          toleranceAfter:kCMTimeZero
                       completionHandler:^(BOOL finished) {
                           (void)finished;
                           if (state && state->active.load(std::memory_order_acquire)) {
                               update_atomic_max(state->completed_video_seek_generation, gen);
                           }
                       }];
            }

            if (audio_player) {
                const double a_dur = audio_duration > 0.0
                    ? audio_duration
                    : (audio_item ? cmtime_to_seconds(audio_item.duration) : 0.0);
                const double a_target = a_dur > 0.0 ? std::min(seconds, a_dur) : seconds;
                callback_state->audio_ended.store(false, std::memory_order_release);
                const CMTime cm = CMTimeMakeWithSeconds(a_target, 1000);
                [audio_player seekToTime:cm
                         toleranceBefore:kCMTimeZero
                          toleranceAfter:kCMTimeZero
                       completionHandler:^(BOOL finished) {
                           (void)finished;
                           if (state && state->active.load(std::memory_order_acquire)) {
                               update_atomic_max(state->completed_audio_seek_generation, gen);
                           }
                       }];
            }

            if (secondary_audio_player) {
                const double s_dur = secondary_audio_duration > 0.0
                    ? secondary_audio_duration
                    : (secondary_audio_item ? cmtime_to_seconds(secondary_audio_item.duration) : 0.0);
                const double s_target = s_dur > 0.0 ? std::min(seconds, s_dur) : seconds;
                callback_state->secondary_audio_ended.store(false, std::memory_order_release);
                const CMTime cm = CMTimeMakeWithSeconds(s_target, 1000);
                [secondary_audio_player seekToTime:cm
                                   toleranceBefore:kCMTimeZero
                                    toleranceAfter:kCMTimeZero
                                 completionHandler:^(BOOL finished) {
                                     (void)finished;
                                     if (state && state->active.load(std::memory_order_acquire)) {
                                         update_atomic_max(state->completed_secondary_seek_generation, gen);
                                     }
                                 }];
            }

            if (wants_playing) {
                play();
            }
        }
    }

    void set_volume(int percent) {
        @autoreleasepool {
            volume_percent = std::clamp(percent, 0, 100);
            if (loaded) {
                apply_volume_and_mute();
            }
        }
    }

    void set_key(int semitones) {
        key_semitones = std::clamp(semitones, kMinKeySemitones, kMaxKeySemitones);
        if (tap_state) {
            tap_state->key.store(
                key_semitones, std::memory_order_relaxed);
        }
    }

    bool set_track(int index) {
        @autoreleasepool {
            if (!loaded) return false;
            if (has_separate_audio) {
                AVPlayer* prev_player = active_separate_audio_player();
                const int prev_track = active_track;
                if (index == kTrackVocal && has_vocal) {
                    active_track = kTrackVocal;
                    tap_state->active_track.store(kTrackVocal, std::memory_order_release);
                    apply_volume_and_mute();
                } else if (index == kTrackAccompaniment && has_accompaniment) {
                    active_track = kTrackAccompaniment;
                    tap_state->active_track.store(kTrackAccompaniment, std::memory_order_release);
                    apply_volume_and_mute();
                } else {
                    return false;
                }
                if (!audio_composition_mode && secondary_audio_player && prev_track != active_track) {
                    if (joint_start) {
                        prepare_joint_start();
                        return true;
                    }
                    AVPlayer* next_player = active_separate_audio_player();
                    if (prev_player && next_player && prev_player != next_player) {
                        const double prev_t = cmtime_to_seconds([prev_player currentTime]);
                        const double next_t = cmtime_to_seconds([next_player currentTime]);
                        if (std::fabs(prev_t - next_t) > 0.08) {
                            const CMTime cm = CMTimeMakeWithSeconds(prev_t, 1000);
                            [next_player seekToTime:cm
                                    toleranceBefore:kCMTimeZero
                                     toleranceAfter:kCMTimeZero];
                        }
                    }
                }
                return true;
            }
            if (video_item && audible_group && index >= 0
                && static_cast<NSUInteger>(index) < audible_group.options.count) {
                [video_item selectMediaOption:audible_group.options[static_cast<NSUInteger>(index)]
                        inMediaSelectionGroup:audible_group];
                active_track = index;
                return true;
            }
            if (video_item && index == 0) {
                active_track = 0;
                return true;
            }
            return false;
        }
    }

    double position() {
        @autoreleasepool {
            if (!loaded) return 0.0;
            sync_players();
            if (is_master_seek_in_flight()) {
                return last_seek_target;
            }
            if (using_video_master() && video_player) {
                return cmtime_to_seconds([video_player currentTime]);
            }
            if (AVPlayer* audio = active_separate_audio_player()) {
                return cmtime_to_seconds([audio currentTime]);
            }
            if (video_player) {
                return cmtime_to_seconds([video_player currentTime]);
            }
            return 0.0;
        }
    }

    double duration() const {
        @autoreleasepool {
            if (!loaded) return 0.0;
            const double v_dur = current_video_duration();
            const double a_dur = current_audio_duration();
            if (using_video_master()) {
                return v_dur > 0.0 ? v_dur : a_dur;
            }
            return a_dur > 0.0 ? a_dur : v_dur;
        }
    }

    bool failed() const {
        if (!loaded || !callback_state) return false;
        const auto audio = active_separate_audio_item();
        return video_player.status == AVPlayerStatusFailed || video_item.status == AVPlayerItemStatusFailed ||
            callback_state->failed[0].load() || (audio && (
                active_separate_audio_player().status == AVPlayerStatusFailed ||
                audio.status == AVPlayerItemStatusFailed ||
                callback_state->failed[audio == secondary_audio_item ? 2 : 1].load()));
    }

    bool ended() const {
        if (!loaded || !callback_state) return false;
        if (is_master_seek_in_flight()) return false;
        if (using_video_master()) {
            return callback_state->video_ended.load(std::memory_order_acquire);
        }
        if (!audio_composition_mode && secondary_audio_player && active_track == kTrackAccompaniment) {
            return callback_state->secondary_audio_ended.load(std::memory_order_acquire);
        }
        return callback_state->audio_ended.load(std::memory_order_acquire);
    }

    bool buffering() {
        @autoreleasepool {
            if (!loaded || !wants_playing || failed() || ended()) return false;
            sync_players();
            AVPlayer* master_player = using_video_master() ? video_player : active_separate_audio_player();
            AVPlayerItem* master_item = using_video_master() ? video_item : active_separate_audio_item();
            if (!master_player) return false;
            if (master_item && master_item.status == AVPlayerItemStatusFailed) {
                return false;
            }
            if (joint_start) return true;
            if (master_player.timeControlStatus == AVPlayerTimeControlStatusWaitingToPlayAtSpecifiedRate) {
                return true;
            }
            if (master_item && master_item.status == AVPlayerItemStatusUnknown) {
                return true;
            }
            return false;
        }
    }

    unsigned width() const {
        @autoreleasepool {
            if (video_width > 0) return video_width;
            if (video_item) {
                const CGSize size = video_item.presentationSize;
                if (size.width > 0.0) {
                    return static_cast<unsigned>(std::llround(size.width));
                }
            }
            return 0;
        }
    }

    unsigned height() const {
        @autoreleasepool {
            if (video_height > 0) return video_height;
            if (video_item) {
                const CGSize size = video_item.presentationSize;
                if (size.height > 0.0) {
                    return static_cast<unsigned>(std::llround(size.height));
                }
            }
            return 0;
        }
    }

    CVPixelBufferRef copy_frame() {
        @autoreleasepool {
            if (!loaded || !video_player || !video_output) return nullptr;
            sync_players();

            CMTime query_time = kCMTimeInvalid;
            bool has_new = false;
            bool checked_host_time = false;
            if (video_player.rate != 0.0f) {
                const CMTime host_time = [video_output itemTimeForHostTime:CACurrentMediaTime()];
                if (CMTIME_IS_NUMERIC(host_time)) {
                    checked_host_time = true;
                    if ([video_output hasNewPixelBufferForItemTime:host_time]) {
                        query_time = host_time;
                        has_new = true;
                    }
                }
            }
            if (!has_new && !checked_host_time) {
                const CMTime current_time = [video_player currentTime];
                if (CMTIME_IS_NUMERIC(current_time)
                    && [video_output hasNewPixelBufferForItemTime:current_time]) {
                    query_time = current_time;
                    has_new = true;
                }
            }
            if (!has_new) {
                return nullptr;
            }

            CMTime display_time = kCMTimeInvalid;
            CVPixelBufferRef raw_buffer =
                [video_output copyPixelBufferForItemTime:query_time itemTimeForDisplay:&display_time];
            if (!raw_buffer) {
                return nullptr;
            }

            const bool pixel_format_ok =
                CVPixelBufferGetPixelFormatType(raw_buffer) == kCVPixelFormatType_32BGRA;
            if (!needs_transform && pixel_format_ok) {
                if (video_width == 0 || video_height == 0) {
                    video_width = static_cast<unsigned>(CVPixelBufferGetWidth(raw_buffer));
                    video_height = static_cast<unsigned>(CVPixelBufferGetHeight(raw_buffer));
                }
                return raw_buffer;
            }

            CVPixelBufferRef oriented = orient_pixel_buffer(raw_buffer);
            CVPixelBufferRelease(raw_buffer);
            return oriented;
        }
    }
};

Media::Media() : impl_(std::make_unique<Impl>()) {}

Media::~Media() = default;

Media::Media(Media&&) noexcept = default;

Media& Media::operator=(Media&&) noexcept = default;

bool Media::load(const std::string& video,
                 const std::string& vocal,
                 const std::string& accompaniment,
                 int clockMode) {
    return impl_ ? impl_->load(video, vocal, accompaniment, clockMode) : false;
}

void Media::play() {
    if (impl_) impl_->play();
}

void Media::pause() {
    if (impl_) impl_->pause();
}

void Media::seek(double seconds) {
    if (!impl_) return;
    impl_->tap_state->cast.reset();
    impl_->seek(seconds);
}

void Media::set_casting(bool enabled) {
    if (!impl_) return;
    auto& samples = impl_->tap_state->cast;
    samples.enabled = enabled;
    samples.reset();
#ifdef KIRAKARA_BUILD_IOS_HOST
    if (!enabled) set_airplay_active(false);
#else
    impl_->apply_volume_and_mute();
#endif
}

#ifdef KIRAKARA_BUILD_IOS_HOST
void Media::set_airplay_active(bool active) {
    if (!impl_) return;
    impl_->airplay_active = active;
    impl_->apply_volume_and_mute();
}
#endif

void Media::read_cast_audio(float* stereo, unsigned frames) {
    if (!impl_ || !impl_->wants_playing || impl_->is_master_seek_in_flight() || buffering()) return;
#ifdef KIRAKARA_BUILD_IOS_HOST
    AVPlayer* audio = impl_->has_separate_audio ? impl_->active_separate_audio_player() : impl_->video_player;
    if (ended() || audio.timeControlStatus != AVPlayerTimeControlStatusPlaying) return;
#endif
    impl_->tap_state->cast.read(position(), impl_->volume_percent / 100.0f, stereo, frames);
}

void Media::set_volume(int percent) {
    if (impl_) impl_->set_volume(percent);
}

void Media::set_key(int semitones) {
    if (impl_) impl_->set_key(semitones);
}

bool Media::set_track(int index) {
    return impl_ ? impl_->set_track(index) : false;
}

double Media::position() const {
    return impl_ ? impl_->position() : 0.0;
}

double Media::duration() const {
    return impl_ ? impl_->duration() : 0.0;
}

bool Media::ended() const {
    return impl_ && (impl_->failed() || impl_->ended());
}

bool Media::failed() const {
    return impl_ && impl_->failed();
}

bool Media::buffering() const {
    return impl_ ? impl_->buffering() : false;
}

unsigned Media::width() const {
    return impl_ ? impl_->width() : 0U;
}

unsigned Media::height() const {
    return impl_ ? impl_->height() : 0U;
}

CVPixelBufferRef Media::copy_frame() {
    return impl_ ? impl_->copy_frame() : nullptr;
}

}
