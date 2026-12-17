#include "video.hpp"
#include <memory>

namespace kirakara::show::android {

Video::~Video() {
    if (started_) AMediaCodec_stop(codec_);
    if (codec_) AMediaCodec_delete(codec_);
}

bool Video::start(std::unique_ptr<Source> source, ANativeWindow* output) {
    source_ = std::move(source);
    reader_ = source_->reader;
    auto* fmt = source_->format.get();
    durationUs = source_->durationUs;
    codec_ = AMediaCodec_createDecoderByType(source_->mime.c_str());
    if (!codec_) return false;
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &width);
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &height);
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_ROTATION, &rotation);
    started_ = AMediaCodec_configure(codec_, fmt, output, nullptr, 0) == AMEDIA_OK &&
        AMediaCodec_start(codec_) == AMEDIA_OK;
    return started_;
}

bool Video::seek(int64_t time) {
    if (!started_ || AMediaCodec_flush(codec_) != AMEDIA_OK ||
            AMediaExtractor_seekTo(reader_, time, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) != AMEDIA_OK)
        return false;
    held_ = -1;
    inputEnd_ = ended = failed = false;
    displayedUs = -1;
    return true;
}

bool Video::feed() {
    for (int n = 0; !inputEnd_ && n < 6; ++n) {
        const auto index = AMediaCodec_dequeueInputBuffer(codec_, 0);
        if (index < 0) return index == AMEDIACODEC_INFO_TRY_AGAIN_LATER;
        size_t capacity{};
        auto* bytes = AMediaCodec_getInputBuffer(codec_, index, &capacity);
        if (!bytes) return false;
        auto time = AMediaExtractor_getSampleTime(reader_);
        auto len = AMediaExtractor_readSampleData(reader_, bytes, capacity);
        inputEnd_ = len < 0;
        if (!inputEnd_ && static_cast<size_t>(len) > capacity) return false;
        if (AMediaCodec_queueInputBuffer(codec_, index, 0, inputEnd_ ? 0 : len,
                inputEnd_ ? 0 : time, inputEnd_ ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0)
                != AMEDIA_OK) return false;
        if (!inputEnd_) {
            AMediaExtractor_advance(reader_);
        }
    }
    return true;
}

bool Video::advance(int64_t position, bool first) {
    if (ended || failed) return false;
    if (!feed()) {
        failed = true;
        return false;
    }
    ssize_t due = -1;
    int64_t pts{};
    for (int n = 0; n < 6 && !ended; ++n) {
        if (held_ < 0) {
            held_ = AMediaCodec_dequeueOutputBuffer(codec_, &info_, 0);
            if (held_ == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
                    held_ == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (held_ < 0) {
                failed = held_ != AMEDIACODEC_INFO_TRY_AGAIN_LATER;
                break;
            }
        }
        const bool eos = info_.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
        if (!info_.size) {
            AMediaCodec_releaseOutputBuffer(codec_, held_, false);
            held_ = -1;
            ended = eos;
            continue;
        }
        if (info_.presentationTimeUs > position && (!first || due >= 0)) break;
        if (due >= 0) {
            AMediaCodec_releaseOutputBuffer(codec_, due, false);
        }
        due = held_;
        pts = info_.presentationTimeUs;
        held_ = -1;
        ended = eos;
    }
    if (due < 0) return false;
    if (AMediaCodec_releaseOutputBufferAtTime(codec_, due, pts * 1000) != AMEDIA_OK) {
        failed = true;
        return false;
    }
    displayedUs = pts;
    return true;
}

} // namespace kirakara::show::android
