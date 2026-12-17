#include "frame_loop.hpp"

namespace kirakara::show::android {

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

void FrameLoop::animate(std::function<void(int64_t)> fn) {
    frame_ = std::move(fn);
    due_ = 0;
}

void FrameLoop::tick(int64_t now, void* data) {
    auto& loop = *static_cast<FrameLoop*>(data);
    loop.pending_ = false;
    if (!loop.frame_ || now + 1000000 < loop.due_) return;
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
    std::deque<std::function<void(JNIEnv*)>> work;
    while (!stop_) {
        {
            std::lock_guard guard(lock_);
            work.swap(commands_);
        }
        for (auto& fn : work) fn(env);
        work.clear();
        if (stop_) break;
        if (frame_ && !pending_) {
            pending_ = true;
            AChoreographer_postFrameCallback64(choreographer, tick, this);
        }
        ALooper_pollOnce(-1, nullptr, nullptr, nullptr);
    }
    // This thread owns the looper and its Choreographer. No callback runs on another thread.
    vm->DetachCurrentThread();
}

} // namespace kirakara::show::android
