#include "mixer.hpp"

#include <media/NdkMediaCodec.h>
#include <signalsmith-stretch/signalsmith-stretch.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace kirakara::show::android {
namespace {

class Decoder {
public:
    ~Decoder() {
        if (started_) AMediaCodec_stop(codec_);
        if (codec_) AMediaCodec_delete(codec_);
    }

    bool start(Source* source, int64_t frame) {
        source_ = source;
        if (!source_) return true;
        const int64_t us = frame * 1000000 / sampleRate;
        if (AMediaExtractor_seekTo(source->reader, std::max<int64_t>(0, us - 60000),
                AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) != AMEDIA_OK) return false;
        codec_ = AMediaCodec_createDecoderByType(source->mime.c_str());
        started_ = codec_ && AMediaCodec_configure(codec_, source->format.get(),
            nullptr, nullptr, 0) == AMEDIA_OK && AMediaCodec_start(codec_) == AMEDIA_OK;
        return started_;
    }

    bool read(float* left, float* right, int64_t frame, int n) {
        if (!source_) {
            std::fill_n(left, n, 0.f);
            std::fill_n(right, n, 0.f);
            return true;
        }
        for (int i = 0; i < n; ++i) {
            const double seconds = double(frame + i) / sampleRate;
            while (seconds >= end_ && !eos_) {
                if (!decode()) return false;
            }
            const double index = (seconds - begin_) * rate_;
            if (index < 0 || index >= samples_.size()) {
                left[i] = right[i] = 0;
                continue;
            }
            const size_t a = static_cast<size_t>(index);
            const auto& p = samples_[a];
            const auto& q = samples_[std::min(a + 1, samples_.size() - 1)];
            const float f = static_cast<float>(index - a);
            left[i] = p.left + f * (q.left - p.left);
            right[i] = p.right + f * (q.right - p.right);
        }
        return true;
    }

    int64_t endFrame() const { return eos_ ? std::llround(end_ * sampleRate) : -1; }

private:
    bool decode() {
        for (int attempt = 0; attempt < 500; ++attempt) {
            for (int i = 0; !inputDone_ && i < 4; ++i) {
                const auto slot = AMediaCodec_dequeueInputBuffer(codec_, 0);
                if (slot == AMEDIACODEC_INFO_TRY_AGAIN_LATER) break;
                if (slot < 0) return false;
                size_t cap{};
                auto* buffer = AMediaCodec_getInputBuffer(codec_, slot, &cap);
                if (!buffer) return false;
                auto* reader = source_->reader;
                const auto time = AMediaExtractor_getSampleTime(reader);
                const auto bytes = AMediaExtractor_readSampleData(reader, buffer, cap);
                inputDone_ = bytes < 0;
                if (!inputDone_ && static_cast<size_t>(bytes) > cap) return false;
                if (AMediaCodec_queueInputBuffer(codec_, slot, 0, inputDone_ ? 0 : bytes,
                        inputDone_ ? 0 : time, inputDone_ ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0)
                        != AMEDIA_OK) return false;
                if (!inputDone_) AMediaExtractor_advance(reader);
            }
            AMediaCodecBufferInfo info{};
            const auto slot = AMediaCodec_dequeueOutputBuffer(codec_, &info, 4000);
            if (slot == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                Source::Format fmt(AMediaCodec_getOutputFormat(codec_), AMediaFormat_delete);
                if (!fmt || !AMediaFormat_getInt32(fmt.get(), AMEDIAFORMAT_KEY_CHANNEL_COUNT, &channels_) ||
                        !AMediaFormat_getInt32(fmt.get(), AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate_) ||
                        channels_ < 1 || channels_ > 8 || rate_ < 8000 || rate_ > 192000) return false;
                AMediaFormat_getInt32(fmt.get(), "pcm-encoding", &encoding_);
                if (encoding_ != 2 && encoding_ != 4) return false;
                continue;
            }
            if (slot == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED ||
                    slot == AMEDIACODEC_INFO_TRY_AGAIN_LATER) continue;
            if (slot < 0) return false;
            eos_ = info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
            bool valid = true;
            if (info.size) {
                size_t capacity{};
                auto* buffer = AMediaCodec_getOutputBuffer(codec_, slot, &capacity);
                valid = buffer && channels_ && info.size > 0 && info.offset >= 0 &&
                    static_cast<size_t>(info.offset) + info.size <= capacity;
                if (valid) {
                    const auto* pcm = buffer + info.offset;
                    const size_t count = info.size / (channels_ * (encoding_ == 4 ? 4 : 2));
                    samples_.resize(count);
                    const auto sample = [&](size_t index) {
                        return encoding_ == 4 ? reinterpret_cast<const float*>(pcm)[index] :
                            reinterpret_cast<const int16_t*>(pcm)[index] / 32768.f;
                    };
                    for (size_t i = 0; i < count; ++i) {
                        samples_[i] = {sample(i * channels_), sample(i * channels_ + (channels_ > 1))};
                    }
                    const double pts = info.presentationTimeUs * .000001;
                    begin_ = std::abs(pts - end_) * rate_ <= 1 ? end_ : pts;
                    end_ = begin_ + double(count) / rate_;
                }
            }
            AMediaCodec_releaseOutputBuffer(codec_, slot, false);
            if (!valid || info.size || eos_) return valid;
        }
        return false;
    }

    AMediaCodec* codec_{};
    Source* source_{};
    bool started_{}, inputDone_{}, eos_{};
    int channels_{}, rate_{}, encoding_{2};
    double begin_{}, end_{};
    std::vector<Stereo> samples_;
};

} // namespace

class Mixer::Impl {
public:
    explicit Impl(AudioSources sources) : sources_(std::move(sources)) {}

    bool read(Stereo* out, int n, int64_t frame, int track, int key) {
        if (track < 0 || track > 1 || n < 1 || n > blockFrames) return false;
        const bool restart = track != track_ || frame != next_ || (key_ && !key);
        if (restart) {
            decoder_.reset();
            decoder_ = std::make_unique<Decoder>();
            if (!decoder_->start(sources_[track].get(), frame)) return false;
            track_ = track;
            next_ = frame;
            read_ = frame;
        }
        if (key && (restart || key != key_)) {
            if (!stretch_) {
                stretch_ = std::make_unique<Stretch>();
                stretch_->presetDefault(2, sampleRate, true);
            }
            stretch_->setTransposeSemitones(static_cast<float>(key));
            if (restart || !key_) {
                const int count = stretch_->outputSeekLength(1.f);
                for (auto& channel : preRoll_) channel.resize(count);
                float* input[]{preRoll_[0].data(), preRoll_[1].data()};
                if (!decoder_->read(input[0], input[1], frame, count)) return false;
                stretch_->outputSeek(input, count);
                read_ += count;
            }
        }
        key_ = key;
        if (!decoder_->read(input_[0], input_[1], read_, n)) return false;
        if (key) stretch_->process(input_, n, output_, n);
        auto& pcm = key ? output_ : input_;
        for (int i = 0; i < n; ++i) out[i] = {pcm[0][i], pcm[1][i]};
        next_ += n;
        read_ += n;
        return true;
    }

    using Stretch = signalsmith::stretch::SignalsmithStretch<float>;
    AudioSources sources_;
    std::unique_ptr<Decoder> decoder_;
    std::unique_ptr<Stretch> stretch_;
    std::array<std::vector<float>, 2> preRoll_;
    float input_[2][blockFrames], output_[2][blockFrames];
    int64_t read_{}, next_{};
    int track_{-1}, key_{};
};

Mixer::Mixer(AudioSources sources) : impl_(std::make_unique<Impl>(std::move(sources))) {}
Mixer::~Mixer() = default;

bool Mixer::read(Stereo* out, int n, int64_t frame, int track, int key) {
    return impl_->read(out, n, frame, track, key);
}
int64_t Mixer::audioEnd() const { return impl_->decoder_ ? impl_->decoder_->endFrame() : -1; }

} // namespace kirakara::show::android
