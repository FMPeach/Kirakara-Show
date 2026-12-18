#pragma once
#include "media.hpp"

#include <condition_variable>
#include <optional>
#include <thread>

namespace kirakara::show::android {

// A single cold slot, not a second decoder. A burst of queue edits only
// opens the final choice. Loads never wait for a pending preparation.
class Standby {
public:
    explicit Standby(const skia::FontCollection& fonts) : fonts_(fonts) {}

    ~Standby() {
        {
            std::lock_guard lock(mutex_);
            closing_ = true;
            wake_.notify_one();
        }
        if (thread_.joinable()) thread_.join();
    }

    bool request(host::Program program) {
        if (program.video.empty() || program.video.front() != '/') return false;
        std::lock_guard lock(mutex_);
        if (closing_) return false;
        if (wanted_ == program) return true;
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        wanted_ = std::move(program);
        ++version_;
        wake_.notify_one();
        return true;
    }

    std::unique_ptr<Prepared> take(const host::Program& program) {
        std::lock_guard lock(mutex_);
        if (wanted_ != program) return {};
        wanted_.reset();
        ++version_;
        wake_.notify_one();
        return ready_ && ready_->program == program ? std::move(ready_) : nullptr;
    }

    void clear() {
        std::lock_guard lock(mutex_);
        wanted_.reset();
        ++version_;
        wake_.notify_one();
    }

private:
    void run() {
        using namespace std::chrono_literals;
        uint64_t seen = 0;
        std::unique_lock lock(mutex_);
        while (!closing_) {
            wake_.wait(lock, [&] { return closing_ || seen != version_; });
            if (closing_) return;
            seen = version_;
            auto old = std::move(ready_);
            lock.unlock();
            old.reset(); // extractor teardown is never done by the Dart caller
            lock.lock();
            if (!wanted_ || wake_.wait_for(lock, 240ms,
                    [&] { return closing_ || seen != version_; })) continue;
            auto request = *wanted_;
            lock.unlock();
            auto candidate = std::make_unique<Prepared>();
            const bool ok = candidate->open(std::move(request), fonts_);
            if (ok) candidate->primeAudio();
            lock.lock();
            if (!closing_ && seen == version_) {
                if (ok) ready_ = std::move(candidate);
                else wanted_.reset();
            }
            lock.unlock();
            candidate.reset();
            lock.lock();
        }
    }
    const skia::FontCollection fonts_;
    std::optional<host::Program> wanted_;
    std::unique_ptr<Prepared> ready_;
    uint64_t version_{};
    bool closing_{};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread thread_;
};

} // namespace kirakara::show::android
