#include "cast.hpp"
#include "../host/bridge.hpp"
#include "../media/media.hpp"
#include "../../show_host/cast/aac_adts_packetizer.h"

#include <algorithm>
#include <cstring>

namespace kirakara::show::android {
namespace {

std::string hardwareAvc(int width, int height) {
    JNIEnv* env{};
    const bool attached = jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK;
    if (!attached && jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return {};
    const auto method = env->GetStaticMethodID(videoInputClass, "hardwareAvc", "(II)Ljava/lang/String;");
    auto value = method ? static_cast<jstring>(env->CallStaticObjectMethod(
        videoInputClass, method, width, height)) : nullptr;
    std::string result;
    if (env->ExceptionCheck()) env->ExceptionClear();
    else if (value) {
        const auto* chars = env->GetStringUTFChars(value, nullptr);
        if (chars) {
            result = chars;
            env->ReleaseStringUTFChars(value, chars);
        }
        env->DeleteLocalRef(value);
    }
    if (!attached) jvm->DetachCurrentThread();
    return result;
}

bool annexB(const uint8_t* bytes, size_t n) {
    return n >= 4 && !bytes[0] && !bytes[1] &&
        (bytes[2] == 1 || (!bytes[2] && bytes[3] == 1));
}

// AVC encoders may emit start codes or four-byte NAL lengths.
bool appendNals(std::vector<uint8_t>& out, const uint8_t* bytes, size_t n) {
    if (annexB(bytes, n)) {
        out.insert(out.end(), bytes, bytes + n);
        return true;
    }
    while (n >= 4) {
        const uint32_t len = (uint32_t(bytes[0]) << 24) | (bytes[1] << 16) |
                             (bytes[2] << 8) | bytes[3];
        if (!len || len > n - 4) return false;
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), bytes + 4, bytes + 4 + len);
        bytes += len + 4;
        n -= len + 4;
    }
    return !n;
}

} // namespace

Cast::~Cast() {
    closing_ = true;
    if (thread_.joinable()) thread_.join();
    if (videoStarted_) AMediaCodec_stop(avc_);
    if (audioStarted_) AMediaCodec_stop(aac_);
    if (window_) ANativeWindow_release(window_);
    if (avc_) AMediaCodec_delete(avc_);
    if (aac_) AMediaCodec_delete(aac_);
}

bool Cast::open(uint16_t port, int width, int height) {
    const auto name = hardwareAvc(width, height);
    if (name.empty()) return false;
    avc_ = AMediaCodec_createCodecByName(name.c_str());
    aac_ = AMediaCodec_createEncoderByType("audio/mp4a-latm");
    if (!avc_ || !aac_) return false;
    Source::Format video(AMediaFormat_new(), AMediaFormat_delete);
    Source::Format audio(AMediaFormat_new(), AMediaFormat_delete);
    if (!video || !audio) return false;
    AMediaFormat_setString(video.get(), "mime", "video/avc");
    AMediaFormat_setInt32(video.get(), "width", width);
    AMediaFormat_setInt32(video.get(), "height", height);
    AMediaFormat_setInt32(video.get(), "bitrate", width == 1920 ? 6500000 : 4000000);
    AMediaFormat_setInt32(video.get(), "color-format", 0x7f000789); // COLOR_FormatSurface
    AMediaFormat_setInt32(video.get(), "frame-rate", 30);
    AMediaFormat_setInt32(video.get(), "i-frame-interval", 1);
    AMediaFormat_setInt32(video.get(), "max-bframes", 0);
    AMediaFormat_setInt32(video.get(), "profile", 1); // AVC Baseline
    AMediaFormat_setString(audio.get(), "mime", "audio/mp4a-latm");
    AMediaFormat_setInt32(audio.get(), "aac-profile", 2);
    AMediaFormat_setInt32(audio.get(), "sample-rate", sampleRate);
    AMediaFormat_setInt32(audio.get(), "channel-count", 2);
    AMediaFormat_setInt32(audio.get(), "bitrate", 160000);
    if (AMediaCodec_configure(avc_, video.get(), nullptr, nullptr,
            AMEDIACODEC_CONFIGURE_FLAG_ENCODE) != AMEDIA_OK ||
        AMediaCodec_configure(aac_, audio.get(), nullptr, nullptr,
            AMEDIACODEC_CONFIGURE_FLAG_ENCODE) != AMEDIA_OK ||
        AMediaCodec_createInputSurface(avc_, &window_) != AMEDIA_OK || !window_) return false;
    videoStarted_ = AMediaCodec_start(avc_) == AMEDIA_OK;
    audioStarted_ = AMediaCodec_start(aac_) == AMEDIA_OK;
    if (!videoStarted_ || !audioStarted_ || !http_.listenOn(port)) return false;
    thread_ = std::thread([this] { worker(); });
    return true;
}

bool Cast::due(int64_t vsyncNs) {
    if (frame_ < 0) originNs_ = vsyncNs;
    const auto next = ((vsyncNs - originNs_ + 1000000) * 30) / 1000000000LL;
    if (next <= frame_) return false;
    // Drop late pictures, preserve their audio. Bound catch-up work after deep sleep.
    debt_ = static_cast<int>(std::min<int64_t>(next - frame_, 6));
    if (next - frame_ > 6) originNs_ = vsyncNs - (frame_ + debt_) * 1000000000LL / 30;
    frame_ += debt_;
    return true;
}

bool Cast::submitAudio(Media* media) {
    auto cursor = written_.load(std::memory_order_relaxed);
    const auto n = debt_ * (sampleRate / 30);
    if (cursor - read_ + n > capacity) return false;
    for (int left = n; left > 0;) {
        const int count = std::min<int>(left, capacity - cursor % capacity);
        auto* out = pcm_.data() + cursor % capacity;
        std::fill_n(out, count, Stereo{});
        if (media) media->pullCast(out, count);
        left -= count;
        cursor += count;
    }
    written_.store(cursor, std::memory_order_release);
    submitted_ = frame_;
    return true;
}

bool Cast::feedAudio() {
    // GET begins at the first IDR. Retain early PCM in the bounded ring
    // until that IDR is published, or the first AAC units become unreachable.
    if (lastVideo_ < 0) return true;
    constexpr int samples = 1024;
    const auto begin = read_.load(std::memory_order_relaxed);
    if (written_ - begin < samples) return true;
    const auto slot = AMediaCodec_dequeueInputBuffer(aac_, 0);
    if (slot == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return true;
    if (slot < 0) return false;
    size_t size{};
    auto* data = reinterpret_cast<int16_t*>(AMediaCodec_getInputBuffer(aac_, slot, &size));
    if (!data || size < 4 * samples) return false;
    for (int i = 0; i < samples; ++i) {
        const auto p = pcm_[(begin + i) % capacity];
        data[2*i] = static_cast<int16_t>(std::clamp(p.left, -1.f, 1.f) * 32767.f);
        data[2*i+1] = static_cast<int16_t>(std::clamp(p.right, -1.f, 1.f) * 32767.f);
    }
    read_.store(begin + samples, std::memory_order_release);
    const int64_t time = audioIn_ * 1000000 / sampleRate;
    audioIn_ += samples;
    return AMediaCodec_queueInputBuffer(aac_, slot, 0, samples * 4, time, 0) == AMEDIA_OK;
}

bool Cast::packet(bool video, const uint8_t* data, size_t size, AMediaCodecBufferInfo info) {
    if (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {
        if (!video) return true;
        config_.clear();
        return appendNals(config_, data, size);
    }
    std::vector<uint8_t> packets;
    if (video) {
        const bool key = (info.flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME) != 0;
        const int64_t pts = (info.presentationTimeUs * 30 + 500000) / 1000000 * 3000;
        if (pts <= lastVideo_) return false;
        lastVideo_ = pts;
        if (!key && annexB(data, size)) {
            mux_.append_video_access_unit(data, size, pts, false, packets);
        } else {
            std::vector<uint8_t> frame;
            frame.reserve(config_.size() + size + 4);
            if (key) frame = config_;
            if (!appendNals(frame, data, size)) return false;
            mux_.append_video_access_unit(frame.data(), frame.size(), pts, key, packets);
        }
        http_.publish(std::move(packets), key);
    } else {
        if (info.presentationTimeUs < 0) return true; // encoder priming
        std::vector<uint8_t> frame;
        if (!(size > 7 && data[0] == 0xff && (data[1] & 0xf6) == 0xf0 &&
                (((data[3] & 3u) << 11) | (data[4] << 3) | (data[5] >> 5)) == size)) {
            if (!AacAdtsPacketizer::append_frame({sampleRate, 2}, data, size, frame)) return false;
            data = frame.data();
            size = frame.size();
        }
        mux_.append_audio_frame(data, size, audioOut_++ * 1920, packets);
        http_.publish(std::move(packets), false);
    }
    return true;
}

bool Cast::drain(bool video) {
    auto* codec = video ? avc_ : aac_;
    AMediaCodecBufferInfo info{};
    const auto slot = AMediaCodec_dequeueOutputBuffer(codec, &info, video ? 8000 : 0);
    if (slot == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        Source::Format format(AMediaCodec_getOutputFormat(codec), AMediaFormat_delete);
        if (!format) return false;
        if (video) {
            config_.clear();
            for (auto key : {"csd-0", "csd-1"}) {
                size_t n{};
                void* csd{};
                if (AMediaFormat_getBuffer(format.get(), key, &csd, &n) &&
                        !appendNals(config_, static_cast<const uint8_t*>(csd), n)) return false;
            }
        }
        return true;
    }
    if (slot < 0) return slot == AMEDIACODEC_INFO_TRY_AGAIN_LATER ||
                         slot == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED;
    size_t capacity{};
    auto* data = AMediaCodec_getOutputBuffer(codec, slot, &capacity);
    const bool ok = !(info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) &&
        (!info.size || (data && info.offset >= 0 && info.size > 0 &&
            static_cast<size_t>(info.offset) + info.size <= capacity &&
            packet(video, data + info.offset, info.size, info)));
    AMediaCodec_releaseOutputBuffer(codec, slot, false);
    return ok;
}

void Cast::worker() {
    while (!closing_) {
        if (!feedAudio() || !drain(false) || !drain(true)) break;
        // Both encoders should advance even when playback is paused.
        const auto submitted = submitted_.load() * 3000;
        if (submitted - lastVideo_ > 270000 || submitted - audioOut_ * 1920 > 270000) break;
    }
    if (!closing_) failed = true;
}

} // namespace kirakara::show::android
