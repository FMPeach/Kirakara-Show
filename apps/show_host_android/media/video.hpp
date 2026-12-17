#pragma once
#include "source.hpp"

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <thread>

namespace kirakara::show::android {

// Holds at most one future output. Only the latest due frame is released for display.
class Video {
public:
    Video() = default;
    Video(const Video&) = delete;
    Video& operator=(const Video&) = delete;
    ~Video();
    bool start(std::unique_ptr<Source> source, ANativeWindow* output);
    bool advance(int64_t positionUs, bool first);
    bool seek(int64_t positionUs);
    bool waiting() const { return waiting_; }

    int width{}, height{}, rotation{};
    int64_t durationUs{}, displayedUs{-1};
    bool ended{}, failed{};

private:
    bool feed(int timeoutUs = 0);
    void startReader(int64_t seekUs);
    void stopReader();
    std::thread worker_;
    std::atomic<bool> readFailed_{};
    bool waiting_{};
    std::unique_ptr<Source> source_;
    AMediaExtractor* reader_{};
    AMediaCodec* codec_{};
    bool inputEnd_{}, started_{};
    ssize_t held_{-1};
    AMediaCodecBufferInfo info_{};
};

} // namespace kirakara::show::android
