#pragma once

#include <android/native_window.h>
#include <jni.h>
#include <memory>

#define HOST_API extern "C" __attribute__((visibility("default")))

namespace kirakara::show::android {

extern JavaVM* jvm;
extern jclass videoInputClass;

struct Output {
    virtual ~Output() = default;
    // Synchronous. A null window revokes the lease before SurfaceProducer cleanup.
    virtual bool surface(ANativeWindow* target, int64_t generation) = 0;
};

int64_t publish(std::shared_ptr<Output> host);
std::shared_ptr<Output> find(int64_t handle);
std::shared_ptr<Output> withdraw(int64_t handle);

} // namespace kirakara::show::android
