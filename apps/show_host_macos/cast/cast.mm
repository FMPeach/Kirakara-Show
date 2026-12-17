#include "cast.hpp"
#include "cast_http.hpp"
#include "cast_video.hpp"
#include "../../show_host/cast/aac_adts_packetizer.h"
#include "../../show_host/cast/mpeg_ts_muxer.h"

#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>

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
constexpr int64_t kPacketTicks = kPacketFrames * 90000 / kSampleRate;
constexpr int64_t kVideoTicks = 90000 / 30;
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
    CastVideo video;
    AudioConverterRef audio{};
    std::atomic<bool> running{};
    std::thread worker;

    ~Impl() {
        running = false;
        if (worker.joinable()) worker.join();
        if (audio) AudioConverterDispose(audio);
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
        http.publish(std::move(packets), false);
        return true;
    }

    void run(const Render& render, const ReadAudio& read, const std::function<void()>& on_failure) {
        const auto start = Clock::now();
        using Ticks = std::chrono::duration<int64_t, std::ratio<1, 90000>>;
        int64_t next_video = 0;
        int64_t next_audio = 0;
        bool request_key = true;
        while (running) {
            @autoreleasepool {
                const auto now = std::chrono::duration_cast<Ticks>(Clock::now() - start).count();
                if (now - next_audio > 9000) next_audio = now;
                if (now >= next_audio) {
                    if (!encode_audio(read, next_audio)) break;
                    next_audio += kPacketTicks;
                }
                if (now >= next_video) {
                    next_video = now - now % kVideoTicks;
                    if (auto pixels = render()) {
                        request_key = !video.encode(pixels, next_video, request_key);
                        CVPixelBufferRelease(pixels);
                    }
                    next_video += kVideoTicks;
                }
                std::this_thread::sleep_until(start + std::chrono::duration_cast<Clock::duration>(
                    Ticks(std::min(next_audio, next_video))));
            }
        }
        http.stop();
        if (running.exchange(false)) on_failure();
    }
};

Cast::Cast() : impl_(std::make_unique<Impl>()) {}
Cast::~Cast() = default;

bool Cast::start(uint16_t port, Render render, ReadAudio read, std::function<void()> on_failure) {
    auto* state = impl_.get();
    auto output = [state](std::vector<uint8_t> data, int64_t pts, bool keyframe) {
        std::lock_guard lock(state->mutex);
        std::vector<uint8_t> packets;
        state->mux.append_video_access_unit(data.data(), data.size(), pts, keyframe, packets);
        state->http.publish(std::move(packets), keyframe);
    };
    if (!state->prepare_audio() || !state->video.start(1920, 1080, 30, output) ||
        !state->http.start(port)) return false;
    state->running = true;
    state->worker = std::thread(&Impl::run, state, std::move(render), std::move(read),
                                std::move(on_failure));
    return true;
}

uint16_t Cast::port() const { return impl_->http.port(); }

}
