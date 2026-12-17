#pragma once

#include <android/choreographer.h>
#include <android/looper.h>
#include <jni.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>

namespace kirakara::show::android {

class FrameLoop {
public:
    explicit FrameLoop(JavaVM* vm);
    ~FrameLoop();
    void post(std::function<void(JNIEnv*)> command);
    void sync(std::function<void(JNIEnv*)> command);

    // Called on this loop only. An empty callback sleeps until a control command.
    void animate(std::function<void(int64_t)> frame);

private:
    void run(JavaVM*);
    static void tick(int64_t time, void* data);
    std::mutex lock_;
    std::condition_variable ready_;
    std::deque<std::function<void(JNIEnv*)>> commands_;
    ALooper* looper_{};
    std::function<void(int64_t)> frame_;
    int64_t due_{};
    bool pending_{}, stop_{};
    std::thread thread_;
};

} // namespace kirakara::show::android
