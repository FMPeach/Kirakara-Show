#include "frame_loop.hpp"
#include <optional>
#include <sys/timerfd.h>
#include <unistd.h>

namespace kirakara::show::android {
namespace {

int64_t nowNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1'000'000'000LL + ts.tv_nsec;
}

// An absolute one-shot wakeup for the encoder surface. It shares the GL
// looper with control messages and never queues ticks while rendering is late.
class FrameAlarm {
public:
    explicit FrameAlarm(ALooper* loop) : loop_(loop) {
        fd_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (fd_ >= 0 && ALooper_addFd(loop_, fd_, ALOOPER_POLL_CALLBACK,
                ALOOPER_EVENT_INPUT, drain, nullptr) != 1) {
            close(fd_);
            fd_ = -1;
        }
    }
    ~FrameAlarm() {
        if (fd_ < 0) return;
        ALooper_removeFd(loop_, fd_);
        close(fd_);
    }
    FrameAlarm(const FrameAlarm&) = delete;
    FrameAlarm& operator=(const FrameAlarm&) = delete;

    int timeoutMs(int64_t deadline) const {
        const auto left = deadline - nowNs();
        if (left <= 0) return 0;
        itimerspec spec{};
        spec.it_value = {deadline / 1'000'000'000, deadline % 1'000'000'000};
        if (fd_ >= 0 && timerfd_settime(fd_, TFD_TIMER_ABSTIME, &spec, nullptr) == 0)
            return -1;
        // The looper's own timeout also works if a timer fd isn't available.
        return static_cast<int>((left + 999'999) / 1'000'000);
    }

private:
    static int drain(int fd, int, void*) {
        uint64_t expirations{};
        (void)read(fd, &expirations, sizeof expirations);
        return 1;
    }
    ALooper* loop_;
    int fd_;
};

} // namespace

FrameLoop::FrameLoop(JavaVM* vm) : thread_([this, vm] { run(vm); }) {
    std::unique_lock guard(lock_);
    ready_.wait(guard, [this] { return looper_ != nullptr; });
}

FrameLoop::~FrameLoop() {
    post([this](JNIEnv*) { stop_ = true; frame_ = {}; });
    thread_.join();
}

void FrameLoop::post(std::function<void(JNIEnv*)> fn) {
    std::lock_guard guard(lock_);
    commands_.push_back(std::move(fn));
    ALooper_wake(looper_);
}

void FrameLoop::sync(std::function<void(JNIEnv*)> fn) {
    std::promise<void> done;
    post([&](JNIEnv* env) { fn(env); done.set_value(); });
    done.get_future().wait();
}

void FrameLoop::animate(std::function<void(int64_t)> fn, std::function<int64_t()> deadline) {
    frame_ = std::move(fn);
    deadline_ = std::move(deadline);
    due_ = 0;
}

void FrameLoop::tick(int64_t now, void* data) {
    auto& loop = *static_cast<FrameLoop*>(data);
    loop.pending_ = false;
    // A local callback can still be pending when the output changes.
    if (!loop.frame_ || loop.deadline_ || now + 1000000 < loop.due_) return;
    constexpr int64_t step = 16666667;
    if (!loop.due_ || now - loop.due_ > step * 3) loop.due_ = now;
    do { loop.due_ += step; } while (loop.due_ <= now + 1000000);
    // A completed or paused program may disarm itself from inside this call.
    const auto invoke = loop.frame_;
    invoke(now);
}

void FrameLoop::run(JavaVM* vm) {
    JNIEnv* env{};
    vm->AttachCurrentThread(&env, nullptr);
    {
        std::lock_guard guard(lock_);
        looper_ = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
        ready_.notify_one();
    }
    auto* choreographer = AChoreographer_getInstance();
    std::optional<FrameAlarm> alarm;
    std::deque<std::function<void(JNIEnv*)>> work;
    while (!stop_) {
        {
            std::lock_guard guard(lock_);
            work.swap(commands_);
        }
        for (auto& fn : work) fn(env);
        work.clear();
        if (stop_) break;
        if (deadline_) {
            const auto now = nowNs();
            if (now >= deadline_()) {
                const auto invoke = frame_;
                invoke(now); // May return to the local surface or disarm.
            }
        }
        if (deadline_) {
            if (!alarm) alarm.emplace(looper_);
            ALooper_pollOnce(alarm->timeoutMs(deadline_()), nullptr, nullptr, nullptr);
            continue;
        }
        alarm.reset();
        if (frame_ && !pending_) {
            pending_ = true;
            AChoreographer_postFrameCallback64(choreographer, tick, this);
        }
        ALooper_pollOnce(-1, nullptr, nullptr, nullptr);
    }
    alarm.reset();
    // This thread owns the looper and its Choreographer. No callback runs on another thread.
    vm->DetachCurrentThread();
}

} // namespace kirakara::show::android
