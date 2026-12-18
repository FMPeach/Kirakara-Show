#include "graphics.hpp"

#include <android/surface_texture_jni.h>
#include <string_view>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <include/core/SkImage.h>
#include <include/core/SkSurface.h>
#include <include/core/SkColorSpace.h>
#include <include/gpu/ganesh/GrBackendSurface.h>
#include <include/gpu/ganesh/GrDirectContext.h>
#include <include/gpu/ganesh/SkSurfaceGanesh.h>
#include <include/gpu/ganesh/gl/GrGLBackendSurface.h>
#include <include/gpu/ganesh/gl/GrGLDirectContext.h>
#include <include/gpu/ganesh/gl/GrGLTypes.h>

namespace kirakara::show::android {
namespace {

constexpr char vertex[] = R"(#version 300 es
uniform mat4 transform;
out vec2 coord;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    // The consumer transform already maps the decoder's top-left image into GL coordinates.
    coord = (transform * vec4(p, 0.0, 1.0)).xy;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
})";

constexpr char fragment[] = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
uniform samplerExternalOES video;
in vec2 coord;
out vec4 color;
void main() { color = texture(video, coord); })";

void attach(GLuint program, GLenum type, const char* source) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

} // namespace

struct Graphics::Ganesh {
    sk_sp<GrDirectContext> context;
    sk_sp<SkSurface> surface;
};

Graphics::Graphics(JNIEnv* env) : env_(env) {}

bool Graphics::init(jclass inputClass) {
    display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(display_, nullptr, nullptr)) return false;
    EGLint attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT, EGL_STENCIL_SIZE, 8,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_RECORDABLE_ANDROID, EGL_TRUE, EGL_NONE };
    EGLint count{};
    if (!eglChooseConfig(display_, attrs, &config_, 1, &count) || !count) {
        attrs[std::size(attrs) - 3] = EGL_NONE;
        if (!eglChooseConfig(display_, attrs, &config_, 1, &count) || !count) return false;
    }
    const EGLint ctx[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, ctx);
    const EGLint pbuffer[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    parking_ = eglCreatePbufferSurface(display_, config_, pbuffer);
    if (!context_ || !parking_ || !eglMakeCurrent(display_, parking_, parking_, context_)) return false;
    skia_ = std::make_unique<Ganesh>();
    skia_->context = GrDirectContexts::MakeGL();
    if (!skia_->context) return false;
    skia_->context->setResourceCacheLimit(32 * 1024 * 1024);

    program_ = glCreateProgram();
    attach(program_, GL_VERTEX_SHADER, vertex);
    attach(program_, GL_FRAGMENT_SHADER, fragment);
    glLinkProgram(program_);
    GLint ok{};
    glGetProgramiv(program_, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    matrix_ = glGetUniformLocation(program_, "transform");
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, texture_);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    const auto ctor = env_->GetMethodID(inputClass, "<init>", "(I)V");
    const auto texture = env_->GetMethodID(inputClass, "texture", "()Landroid/graphics/SurfaceTexture;");
    take_ = env_->GetMethodID(inputClass, "take", "()Z");
    close_ = env_->GetMethodID(inputClass, "close", "()V");
    if (!ctor || !texture || !take_ || !close_) return false;
    input_ = env_->NewObject(inputClass, ctor, static_cast<jint>(texture_));
    if (env_->ExceptionCheck()) {
        env_->ExceptionClear();
        return false;
    }
    jobject local = env_->CallObjectMethod(input_, texture);
    st_ = ASurfaceTexture_fromSurfaceTexture(env_, local);
    env_->DeleteLocalRef(local);
    if (!st_) return false;
    decoder_ = ASurfaceTexture_acquireANativeWindow(st_);
    return decoder_ != nullptr;
}

bool Graphics::bind(ANativeWindow* target) {
    if (!skia_ || !skia_->context) return false;
    skia_->surface.reset();
    if (window_) {
        eglMakeCurrent(display_, parking_, parking_, context_);
        eglDestroySurface(display_, window_);
        window_ = EGL_NO_SURFACE;
    }
    if (!target) return true;
    window_ = eglCreateWindowSurface(display_, config_, target, nullptr);
    if (!window_ || !eglMakeCurrent(display_, window_, window_, context_)) return false;
    eglQuerySurface(display_, window_, EGL_WIDTH, &width_);
    eglQuerySurface(display_, window_, EGL_HEIGHT, &height_);
    GrGLFramebufferInfo glInfo{};
    glInfo.fFormat = GL_RGBA8;
    const auto backend = GrBackendRenderTargets::MakeGL(width_, height_, 0, 8, glInfo);
    skia_->context->resetContext();
    skia_->surface = SkSurfaces::WrapBackendRenderTarget(skia_->context.get(), backend,
        kBottomLeft_GrSurfaceOrigin, kRGBA_8888_SkColorType, nullptr, nullptr);
    return !!skia_->surface;
}

bool Graphics::sample(bool pending) {
    if (!env_->CallBooleanMethod(input_, take_) && !pending) return false;
    if (ASurfaceTexture_updateTexImage(st_) != 0) return false;
    ASurfaceTexture_getTransformMatrix(st_, transform_);
    timestamp = ASurfaceTexture_getTimestamp(st_);
    return true;
}

SkCanvas* Graphics::begin(int w, int h, int rotation) {
    if (!skia_->surface) return nullptr;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (timestamp >= 0 && w > 0 && h > 0) {
        // SurfaceTexture's matrix includes the buffer transform supplied by MediaCodec.
        if (rotation % 180 != 0) std::swap(w, h);
        const float scale = std::min(float(width_) / w, float(height_) / h);
        const int dw = int(w * scale + .5f), dh = int(h * scale + .5f);
        glViewport((width_ - dw) / 2, (height_ - dh) / 2, dw, dh);
        glBindVertexArray(0);
        glActiveTexture(GL_TEXTURE0);
        glBindSampler(0, 0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, texture_);
        glUseProgram(program_);
        glUniformMatrix4fv(matrix_, 1, GL_FALSE, transform_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    skia_->context->resetContext();
    return skia_->surface->getCanvas();
}

sk_sp<SkImage> Graphics::snapshot() {
    auto image = skia_->surface->makeImageSnapshot();
    // Submit the GPU copy before begin() clears the EGL framebuffer with raw GL.
    skia_->context->flushAndSubmit();
    return image;
}

bool Graphics::canEncode() const {
    EGLint recordable{};
    const auto* extensions = eglQueryString(display_, EGL_EXTENSIONS);
    return extensions && std::string_view(extensions).find("EGL_ANDROID_presentation_time") !=
            std::string_view::npos && eglGetProcAddress("eglPresentationTimeANDROID") &&
        eglGetConfigAttrib(display_, config_, EGL_RECORDABLE_ANDROID, &recordable) && recordable;
}

bool Graphics::present(int64_t pts) {
    skia_->context->flushAndSubmit(skia_->surface.get());
    if (pts >= 0) {
        static auto setTime = reinterpret_cast<PFNEGLPRESENTATIONTIMEANDROIDPROC>(
            eglGetProcAddress("eglPresentationTimeANDROID"));
        if (!setTime || !setTime(display_, window_, pts)) return false;
    }
    return eglSwapBuffers(display_, window_) == EGL_TRUE;
}

Graphics::~Graphics() {
    skia_.reset();
    if (decoder_) ANativeWindow_release(decoder_);
    if (st_) ASurfaceTexture_release(st_);
    if (input_) {
        env_->CallVoidMethod(input_, close_);
        env_->DeleteLocalRef(input_);
    }
    if (program_) glDeleteProgram(program_);
    if (texture_) glDeleteTextures(1, &texture_);
    if (!display_) return;
    eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (window_) eglDestroySurface(display_, window_);
    if (parking_) eglDestroySurface(display_, parking_);
    if (context_) eglDestroyContext(display_, context_);
    eglTerminate(display_);
    eglReleaseThread();
}

} // namespace kirakara::show::android
