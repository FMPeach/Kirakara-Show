#include "video.hpp"
#include "cast_decode_health.hpp"
#include <cmath>
#include <memory>

namespace kirakara::show::android {

Video::~Video() {
    closeDecoder();
}

void Video::closeDecoder() {
    stopReader();
    if (started_) AMediaCodec_stop(codec_);
    if (codec_) AMediaCodec_delete(codec_);
    started_ = false;
    codec_ = nullptr;
}

bool Video::start(std::unique_ptr<Source> source, ANativeWindow* output, bool casting) {
    source_ = std::move(source);
    reader_ = source_->reader;
    auto* fmt = source_->format.get();
    durationUs = source_->durationUs;
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &width);
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &height);
    AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_ROTATION, &rotation);
    int32_t rate{};
    float fps{};
    if (AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_FRAME_RATE, &rate)) fps = static_cast<float>(rate);
    else AMediaFormat_getFloat(fmt, AMEDIAFORMAT_KEY_FRAME_RATE, &fps);
    if (fps >= 1 && fps <= 1000) frameUs_ = std::llround(1'000'000.0 / fps);
    if (fps >= 1 && fps <= 120) rate_ = fps;
    if (!openDecoder(output, casting)) return false;
    if (source_->growing) startReader(-1);
    return true;
}

bool Video::openDecoder(ANativeWindow* output, bool casting) {
    auto open = [&](AMediaFormat* format) {
        codec_ = AMediaCodec_createDecoderByType(source_->mime.c_str());
        if (!codec_) return false;
        started_ = AMediaCodec_configure(codec_, format, output, nullptr, 0) == AMEDIA_OK &&
            AMediaCodec_start(codec_) == AMEDIA_OK;
        if (!started_) closeDecoder();
        return started_;
    };
    auto* original = source_->format.get();
    if (casting) {
        // The decoder must consume source frames even on a 30 Hz Cast profile.
        Source::Format fmt(AMediaFormat_new(), AMediaFormat_delete);
        if (fmt && AMediaFormat_copy(fmt.get(), original) == AMEDIA_OK) {
            AMediaFormat_setInt32(fmt.get(), AMEDIAFORMAT_KEY_PRIORITY, 0);
            if (rate_) AMediaFormat_setFloat(fmt.get(), AMEDIAFORMAT_KEY_OPERATING_RATE, rate_);
            if (open(fmt.get())) return true;
        }
    }
    return open(original);
}

void Video::requestCastRate() {
    // A song already playing on the local Stage keeps its existing decoder.
    if (!started_ || !rate_) return;
    Source::Format params(AMediaFormat_new(), AMediaFormat_delete);
    if (!params) return;
    AMediaFormat_setFloat(params.get(), AMEDIAFORMAT_KEY_OPERATING_RATE, rate_);
    AMediaCodec_setParameters(codec_, params.get());
}

bool Video::restartAt(ANativeWindow* output, int64_t positionUs) {
    closeDecoder();
    hasReduced_ = false;
    count_ = 0;
    blockedSince_ = {};
    limited_ = false;
    inputEnd_ = outputEnd_ = ended = failed = false;
    prerollUs_ = std::max(displayedUs, positionUs - VideoBuffer::toleranceUs);
    displayedUs = -1;
    if (!openDecoder(output, true)) return false;
    if (source_->growing) {
        startReader(positionUs);
        return true;
    }
    return AMediaExtractor_seekTo(reader_, positionUs, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) == AMEDIA_OK;
}

// Progressive reads may sleep inside Extractor. Only this thread owns its
// cursor and codec input, with the codec's own bounded buffers as backpressure.
void Video::startReader(int64_t seekUs) {
    auto& file = *source_->growing;
    file.interrupted = file.waiting = readFailed_ = false;
    file.streaming = true;
    worker_ = std::thread([this, &file, seekUs] {
        if (seekUs >= 0 && AMediaExtractor_seekTo(reader_, seekUs,
                AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) != AMEDIA_OK) {
            readFailed_ = true;
            return;
        }
        while (!file.interrupted && !inputEnd_) {
            if (!feed(20000) || file.failed) { readFailed_ = true; break; }
        }
    });
}

void Video::stopReader() {
    if (!worker_.joinable()) return;
    source_->growing->interrupted = true;
    worker_.join();
}

bool Video::seek(int64_t time) {
    stopReader();
    if (!started_ || AMediaCodec_flush(codec_) != AMEDIA_OK ||
            (!source_->growing && AMediaExtractor_seekTo(reader_, time,
                AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) != AMEDIA_OK))
        return false;
    // Flush invalidates every outstanding index; never release it a second time.
    count_ = 0;
    blockedSince_ = {};
    limited_ = false;
    inputEnd_ = outputEnd_ = ended = failed = false;
    displayedUs = -1;
    prerollUs_ = -1;
    if (source_->growing) startReader(time);
    return true;
}

bool Video::feed(int timeoutUs) {
    for (int n = 0; !inputEnd_ && n < 6; ++n) {
        if (timeoutUs && source_->growing->interrupted) return true;
        const auto index = AMediaCodec_dequeueInputBuffer(codec_, timeoutUs);
        if (index < 0) return index == AMEDIACODEC_INFO_TRY_AGAIN_LATER;
        size_t capacity{};
        auto* bytes = AMediaCodec_getInputBuffer(codec_, index, &capacity);
        if (!bytes) return false;
        auto time = AMediaExtractor_getSampleTime(reader_);
        auto len = AMediaExtractor_readSampleData(reader_, bytes, capacity);
        // A B-pyramid can have two consecutive disposable samples in decode
        // order. Keep work bounded, reuse this slot and preserve source PTS.
        if (reduceInput_.load(std::memory_order_relaxed)) {
            for (int i = 0; i < 2 && len > 0 && static_cast<size_t>(len) <= capacity &&
                    disposableAvc(bytes, len); ++i) {
                hasReduced_.store(true, std::memory_order_relaxed);
                AMediaExtractor_advance(reader_);
                time = AMediaExtractor_getSampleTime(reader_);
                len = AMediaExtractor_readSampleData(reader_, bytes, capacity);
            }
        }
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

// Refill on the render tick without blocking. A queued output is an index
// owned by MediaCodec, never a second copy of the decoded image.
VideoBuffer Video::prepare(int64_t positionUs, LookAhead ahead) {
    if (source_->growing) {
        if (readFailed_ || source_->growing->failed) failed = true;
    } else if (!ended && !failed && !feed()) {
        failed = true;
    }

    VideoBuffer buffer;
    if (displayedUs >= 0) buffer.append(displayedUs, frameUs_);
    for (int i = 0; i < count_; ++i) buffer.append(queue_[i].pts, frameUs_);
    for (int n = 0; n < 6 && !failed && !outputEnd_ && count_ < capacity; ++n) {
        if (count_ && queue_[count_ - 1].pts > positionUs) {
            if (ahead == LookAhead::next) break;
            if (ahead == LookAhead::stage && buffer.stageRunway(positionUs)) break;
            if (ahead == LookAhead::cast &&
                    (buffer.continuousUs - positionUs >= VideoBuffer::castHighUs ||
                     (limited_ && std::chrono::steady_clock::now() < retryLookAhead_))) break;
        }
        AMediaCodecBufferInfo info{};
        const auto index = AMediaCodec_dequeueOutputBuffer(codec_, &info, 0);
        if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
                index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (index < 0) {
            failed = index != AMEDIACODEC_INFO_TRY_AGAIN_LATER;
            break;
        }
        outputEnd_ = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
        // Decode from the previous sync sample, never show that GOP rewinding.
        if (!info.size || (prerollUs_ >= 0 && info.presentationTimeUs < prerollUs_)) {
            AMediaCodec_releaseOutputBuffer(codec_, index, false);
            continue;
        }
        prerollUs_ = -1;
        queue_[count_++] = {index, info.presentationTimeUs};
        blockedSince_ = {};
        buffer.append(info.presentationTimeUs, frameUs_);
    }
    buffer.eos = outputEnd_;
    buffer.waitingForBytes = source_->growing && source_->growing->waiting;
    // A small decoder pool may stop delivering frames until an index is
    // returned. Do not repeatedly gate Cast at 33 ms if the device cannot
    // supply 120 ms even while frozen. Byte starvation isn't a pool limit.
    const bool future = count_ && queue_[count_ - 1].pts > positionUs;
    const bool cast = ahead == LookAhead::cast;
    if (cast && buffer.continuousUs - positionUs >= VideoBuffer::castHighUs) limited_ = false;
    if (future && ahead != LookAhead::next &&
            (cast ? buffer.continuousUs - positionUs < VideoBuffer::castHighUs
                  : !buffer.stageRunway(positionUs))) {
        // A decoded PTS gap cannot be filled by polling the same ordered
        // queue forever. Keep this exception local to the gap.
        const bool gap = cast && buffer.endUs > buffer.continuousUs;
        if (!buffer.waitingForBytes || gap) {
            const auto now = std::chrono::steady_clock::now();
            if (blockedSince_ == TimePoint{}) blockedSince_ = now;
            if (count_ == capacity || now - blockedSince_ >= std::chrono::milliseconds(250)) {
                buffer.outputLimited = true;
                if (cast && !gap && (!limited_ || now >= retryLookAhead_)) {
                    limited_ = true;
                    retryLookAhead_ = now + std::chrono::seconds(2);
                }
            }
        } else blockedSince_ = {};
    } else blockedSince_ = {};
    if (cast && limited_) buffer.outputLimited = true;
    // Keep the existing first-picture policy for a non-zero first PTS.
    if (buffer.frames && (displayedUs < 0 || displayedUs > positionUs))
        buffer.startUs = std::min(buffer.startUs, positionUs);
    return buffer;
}

void Video::present(int64_t positionUs, bool first, bool frozen) {
    int due = 0;
    while (due < count_ && queue_[due].pts <= positionUs) ++due;
    if (!due && first && count_) due = 1;
    // Keep the last due picture queued for resume. Discard older pictures
    // without submitting them to the texture currently visible on the TV.
    if (due) {
        if (frozen && due == 1) return;
        for (int i = 0; i < due - 1; ++i)
            AMediaCodec_releaseOutputBuffer(codec_, queue_[i].index, false);
        if (frozen) {
            --due;
        } else {
            const auto frame = queue_[due - 1];
            if (AMediaCodec_releaseOutputBufferAtTime(codec_, frame.index, frame.pts * 1000) != AMEDIA_OK)
                failed = true;
            else
                displayedUs = frame.pts;
        }
        std::move(queue_ + due, queue_ + count_, queue_);
        count_ -= due;
    }
    ended = outputEnd_ && !count_;
}

} // namespace kirakara::show::android
