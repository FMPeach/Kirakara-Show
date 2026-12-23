#pragma once
#include "source.hpp"
#include "video_buffer.hpp"

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <chrono>
#include <thread>

namespace kirakara::show::android {

// Queue membership changes only on the render thread.
class Video {
public:
    Video() = default;
    Video(const Video&) = delete;
    Video& operator=(const Video&) = delete;
    ~Video();
    bool start(std::unique_ptr<Source> source, ANativeWindow* output);
    VideoBuffer prepare(int64_t positionUs, bool refill);
    void present(int64_t positionUs, bool first);
    bool seek(int64_t positionUs);
    bool hasQueuedOutput() const { return count_ != 0; }

    int width{}, height{}, rotation{};
    int64_t durationUs{}, displayedUs{-1};
    bool ended{}, failed{};

private:
    bool feed(int timeoutUs = 0);
    void startReader(int64_t seekUs);
    void stopReader();
    std::thread worker_;
    std::atomic<bool> readFailed_{};
    bool outputEnd_{};
    std::unique_ptr<Source> source_;
    AMediaExtractor* reader_{};
    AMediaCodec* codec_{};
    bool inputEnd_{}, started_{};
    struct Output { ssize_t index; int64_t pts; };
    static constexpr int capacity = 5;
    Output queue_[capacity]{};
    int count_{};
    int64_t frameUs_{};
    std::chrono::steady_clock::time_point lastOutput_{};
};

} // namespace kirakara::show::android
