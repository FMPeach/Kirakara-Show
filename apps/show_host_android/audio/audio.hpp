#pragma once

#include "mixer.hpp"

#include <aaudio/AAudio.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace kirakara::show::android {

struct AudioClock {
    int64_t frames{};
    bool ready{}, ended{}, failed{}, measured{};
};

class Audio {
public:
    Audio(AudioSources sources, int initialTrack, int64_t durationFrames, bool videoMaster);
    ~Audio();
    AudioClock clock() const;
    void running(bool run);
    void seek(int64_t frame);
    bool track(int index);
    void setCasting(bool active);
    void pullCast(Stereo* output, int count);
    void volume(int value) { volume_.store(value, std::memory_order_relaxed); }
    void key(int value) { key_.store(value, std::memory_order_relaxed); }
    int64_t durationFrames() const { return limit_.load(); }
    unsigned underruns() const { return underruns_.load(); }

private:
    static aaudio_data_callback_result_t callback(AAudioStream*, void*, void*, int32_t);
    static void error(AAudioStream*, void*, aaudio_result_t);
    bool openDevice();
    void closeDevice();
    void measure();
    void reset(int64_t origin);
    bool fill();
    void worker();

    // One producer, one device consumer. The callback never calls the decoder or waits.
    static constexpr int capacity = 12 * blockFrames;
    std::array<Stereo, capacity> ring_;
    std::atomic<int64_t> read_{}, written_{}, lastDeviceFrame_{};
    int64_t deviceFrame_{};
    std::atomic<unsigned> underruns_{};
    std::atomic<bool> drained_{}, disconnected_{}, running_{}, closing_{};
    std::atomic<int> volume_{72}, key_{}, selected_;
    std::atomic<int64_t> originRequest_{}, limit_, position_{};
    std::atomic<uint64_t> requested_{1}, applied_{};
    std::atomic<bool> primed_{}, ended_{}, failed_{}, measured_{};
    std::atomic<bool> wantCast_{}, cast_{};
    const bool videoMaster_, available_[2];
    AAudioStream* stream_{};
    Mixer mixer_;
    int64_t origin_{};
    std::chrono::steady_clock::time_point startedAt_{};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
};

} // namespace kirakara::show::android
