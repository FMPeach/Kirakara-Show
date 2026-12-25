#pragma once
#include "source.hpp"
#include "video_buffer.hpp"

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <chrono>
#include <thread>

namespace kirakara::show::android {

enum class LookAhead { next, stage, cast };

// The render thread owns the decoder, except during an exclusive restart.
class Video {
public:
    Video() = default;
    Video(const Video&) = delete;
    Video& operator=(const Video&) = delete;
    ~Video();
    bool start(std::unique_ptr<Source> source, ANativeWindow* output, bool casting);
    void requestCastRate();
    bool canRestart() const { return !source_->growing || cacheComplete(); }
    bool hasReduced() const { return hasReduced_.load(std::memory_order_relaxed); }
    void reduceInput(bool enable) {
        const bool active = enable && rate_ >= 48 && source_->mime == "video/avc";
        if (active != reduceInput_.load(std::memory_order_relaxed))
            reduceInput_.store(active, std::memory_order_relaxed);
    }
    bool restartAt(ANativeWindow* output, int64_t positionUs);
    VideoBuffer prepare(int64_t positionUs, LookAhead ahead);
    bool cacheComplete() const { return source_->growing && source_->growing->complete(); }
    void present(int64_t positionUs, bool first, bool frozen);
    bool seek(int64_t positionUs);

    int width{}, height{}, rotation{};
    int64_t durationUs{}, displayedUs{-1};
    bool ended{}, failed{};

private:
    void closeDecoder();
    bool openDecoder(ANativeWindow* output, bool casting);
    bool feed(int timeoutUs = 0);
    void startReader(int64_t seekUs);
    void stopReader();
    std::thread worker_;
    std::atomic<bool> readFailed_{};
    std::atomic<bool> reduceInput_{}, hasReduced_{};
    bool outputEnd_{};
    std::unique_ptr<Source> source_;
    AMediaExtractor* reader_{};
    AMediaCodec* codec_{};
    bool inputEnd_{}, started_{};
    struct Output { ssize_t index; int64_t pts; };
    // 120 ms at up to 120 fps plus a boundary sample. Hold indices, not images.
    static constexpr int capacity = 16;
    Output queue_[capacity]{};
    int count_{};
    int64_t frameUs_{};
    int64_t prerollUs_{-1};
    float rate_{};
    using TimePoint = std::chrono::steady_clock::time_point;
    TimePoint blockedSince_{};
    TimePoint retryLookAhead_{};
    bool limited_{};
};

} // namespace kirakara::show::android
