#pragma once

#include <android/native_window.h>
#include <android/surface_texture.h>
#include <EGL/egl.h>
#include <jni.h>
#include <memory>
#include <include/core/SkRefCnt.h>

class SkCanvas;
class SkImage;

namespace kirakara::show::android {

class Graphics {
public:
    // All methods and destruction must run on the same GL thread.
    explicit Graphics(JNIEnv* env);
    ~Graphics();
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;
    bool init(jclass inputClass);
    bool bind(ANativeWindow* window);
    bool sample(bool pending = false);
    bool canEncode() const;
    SkCanvas* begin(int videoWidth, int videoHeight, int rotation);
    sk_sp<SkImage> snapshot();
    bool present(int64_t encoderPtsNs = -1);
    ANativeWindow* decoderTarget() const { return decoder_; }
    int width() const { return width_; }
    int height() const { return height_; }
    int64_t timestamp{-1};

private:
    struct Ganesh;
    std::unique_ptr<Ganesh> skia_;
    JNIEnv* env_;
    jobject input_{};
    jmethodID take_{}, close_{};
    ANativeWindow* decoder_{};
    ASurfaceTexture* st_{};
    EGLDisplay display_{EGL_NO_DISPLAY};
    EGLConfig config_{};
    EGLContext context_{EGL_NO_CONTEXT};
    EGLSurface window_{EGL_NO_SURFACE}, parking_{EGL_NO_SURFACE};
    int width_{}, height_{};
    unsigned program_{}, texture_{};
    int matrix_{};
    float transform_[16]{};
};

} // namespace kirakara::show::android
