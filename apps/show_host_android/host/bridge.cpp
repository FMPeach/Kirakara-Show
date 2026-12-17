#include "bridge.hpp"

#include <android/native_window_jni.h>
#include <chrono>
#include <mutex>
#include <unordered_map>

namespace kirakara::show::android {

static_assert(sizeof(void*) == 8 && sizeof(char16_t) == 2);
JavaVM* jvm{};
jclass videoInputClass{};
namespace {
std::mutex registryMutex;
std::unordered_map<int64_t, std::shared_ptr<Output>> sessions;
int64_t nextHandle{1};
int64_t instance{};
}

int64_t publish(std::shared_ptr<Output> host) {
    std::lock_guard lock(registryMutex);
    const int64_t id = nextHandle++;
    sessions.emplace(id, std::move(host));
    return id;
}

std::shared_ptr<Output> find(int64_t id) {
    std::lock_guard lock(registryMutex);
    auto it = sessions.find(id);
    return it == sessions.end() ? nullptr : it->second;
}

std::shared_ptr<Output> withdraw(int64_t id) {
    std::lock_guard lock(registryMutex);
    auto node = sessions.extract(id);
    return node ? std::move(node.mapped()) : nullptr;
}

HOST_API jint JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env{};
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    auto local = env->FindClass("moe/kirakara/app/VideoInput");
    if (!local) return JNI_ERR;
    videoInputClass = static_cast<jclass>(env->NewGlobalRef(local));
    if (!videoInputClass) return JNI_ERR;
    jvm = vm;
    instance = std::chrono::steady_clock::now().time_since_epoch().count();
    return JNI_VERSION_1_6;
}

HOST_API int32_t kirakara_android_abi() { return 1; }
HOST_API int64_t kirakara_android_instance() { return instance; }

HOST_API jlong Java_moe_kirakara_app_NativeStage_instance(JNIEnv*, jobject) {
    return kirakara_android_instance();
}

HOST_API jint Java_moe_kirakara_app_NativeStage_abi(JNIEnv*, jobject) {
    return kirakara_android_abi();
}

HOST_API jboolean Java_moe_kirakara_app_NativeStage_surface(
        JNIEnv* env, jobject, jlong id, jobject surface, jlong generation) {
    auto host = find(id);
    if (!host) return false;
    auto* window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    if (surface && !window) return false;
    const bool ok = host->surface(window, generation);
    if (window) ANativeWindow_release(window);
    return ok;
}

} // namespace kirakara::show::android
