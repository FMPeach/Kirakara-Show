#include "cast_video.hpp"

#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <TargetConditionals.h>
#import <VideoToolbox/VideoToolbox.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace kirakara::show::macos {

namespace {

constexpr double kKeyFrameIntervalSeconds = 0.5;
constexpr int32_t kPtsTimeScale = 90000;

template <typename T>
class ScopedCF {
public:
    ScopedCF() = default;
    explicit ScopedCF(T ref) : ref_(ref) {}
    ~ScopedCF() { reset(); }

    ScopedCF(const ScopedCF&) = delete;
    ScopedCF& operator=(const ScopedCF&) = delete;

    ScopedCF(ScopedCF&& other) noexcept : ref_(other.ref_) {
        other.ref_ = nullptr;
    }

    ScopedCF& operator=(ScopedCF&& other) noexcept {
        if (this != &other) {
            reset(other.ref_);
            other.ref_ = nullptr;
        }
        return *this;
    }

    void reset(T ref = nullptr) {
        if (ref_) {
            CFRelease(ref_);
        }
        ref_ = ref;
    }

    T get() const { return ref_; }
    explicit operator bool() const { return ref_ != nullptr; }

private:
    T ref_{nullptr};
};

ScopedCF<CFNumberRef> make_cf_int32(int32_t value) {
    return ScopedCF<CFNumberRef>(
        CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value));
}

ScopedCF<CFNumberRef> make_cf_double(double value) {
    return ScopedCF<CFNumberRef>(
        CFNumberCreate(kCFAllocatorDefault, kCFNumberFloat64Type, &value));
}

bool set_property_int32(VTCompressionSessionRef session,
                        CFStringRef key,
                        int32_t value,
                        bool required) {
    auto number = make_cf_int32(value);
    if (!number) {
        return false;
    }
    const OSStatus status = VTSessionSetProperty(session, key, number.get());
    if (status == noErr) {
        return true;
    }
    return !required || (!TARGET_OS_OSX && status == kVTPropertyNotSupportedErr);
}

bool set_property_double(VTCompressionSessionRef session,
                         CFStringRef key,
                         double value,
                         bool required) {
    auto number = make_cf_double(value);
    if (!number) {
        return false;
    }
    const OSStatus status = VTSessionSetProperty(session, key, number.get());
    if (status == noErr) {
        return true;
    }
    return !required || (!TARGET_OS_OSX && status == kVTPropertyNotSupportedErr);
}

bool set_property_bool(VTCompressionSessionRef session,
                       CFStringRef key,
                       bool value,
                       bool required) {
    const OSStatus status = VTSessionSetProperty(
        session, key, value ? kCFBooleanTrue : kCFBooleanFalse);
    if (status == noErr) {
        return true;
    }
    return !required || (!TARGET_OS_OSX && status == kVTPropertyNotSupportedErr);
}

void append_start_code(std::vector<uint8_t>& out) {
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x01);
}

bool sample_is_keyframe(CMSampleBufferRef sample_buffer) {
    CFArrayRef attachments =
        CMSampleBufferGetSampleAttachmentsArray(sample_buffer, false);
    if (!attachments || CFArrayGetCount(attachments) == 0) {
        return true;
    }
    const void* entry = CFArrayGetValueAtIndex(attachments, 0);
    if (!entry || CFGetTypeID(entry) != CFDictionaryGetTypeID()) {
        return true;
    }
    auto dict = static_cast<CFDictionaryRef>(entry);
    const void* not_sync_value = nullptr;
    if (CFDictionaryGetValueIfPresent(
            dict, kCMSampleAttachmentKey_NotSync, &not_sync_value)
            && not_sync_value
            && CFGetTypeID(not_sync_value) == CFBooleanGetTypeID()) {
        return !CFBooleanGetValue(static_cast<CFBooleanRef>(not_sync_value));
    }
    return true;
}

int64_t sample_pts90k(CMSampleBufferRef sample_buffer) {
    const CMTime pts = CMSampleBufferGetPresentationTimeStamp(sample_buffer);
    if (!CMTIME_IS_NUMERIC(pts)) {
        return 0;
    }
    if (pts.timescale == kPtsTimeScale) {
        return pts.value;
    }
    const CMTime converted = CMTimeConvertScale(
        pts, kPtsTimeScale, kCMTimeRoundingMethod_RoundHalfAwayFromZero);
    return CMTIME_IS_NUMERIC(converted) ? converted.value : 0;
}

bool append_parameter_sets(CMFormatDescriptionRef format,
                           size_t param_set_count,
                           std::vector<uint8_t>& out) {
    bool emitted = false;
    for (size_t i = 0; i < param_set_count; ++i) {
        const uint8_t* ps_data = nullptr;
        size_t ps_size = 0;
        const OSStatus status = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            format, i, &ps_data, &ps_size, nullptr, nullptr);
        if (status == noErr && ps_data && ps_size > 0) {
            append_start_code(out);
            out.insert(out.end(), ps_data, ps_data + ps_size);
            emitted = true;
        }
    }
    return emitted;
}

}

struct CastVideo::Impl {
    std::mutex session_mutex_;
    std::mutex output_mutex_;
    VTCompressionSessionRef session_{nullptr};
    ScopedCF<CFDictionaryRef> force_keyframe_props_;
    std::function<void(std::vector<uint8_t>, int64_t, bool)> output_;
    unsigned fps_{0};

    Impl() {
        const void* keys[] = {kVTEncodeFrameOptionKey_ForceKeyFrame};
        const void* values[] = {kCFBooleanTrue};
        force_keyframe_props_.reset(CFDictionaryCreate(
            kCFAllocatorDefault,
            keys,
            values,
            1,
            &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks));
    }

    ~Impl() {
        stop();
    }

    void stop() {
        std::lock_guard<std::mutex> lock(session_mutex_);
        stop_locked();
    }

    void stop_locked() {
        if (session_) {
            VTCompressionSessionCompleteFrames(session_, kCMTimeInvalid);
            VTCompressionSessionInvalidate(session_);
            CFRelease(session_);
            session_ = nullptr;
        }
        output_ = {};
        fps_ = 0;
    }

    bool start(unsigned width,
               unsigned height,
               unsigned fps,
               bool& software,
               std::function<void(std::vector<uint8_t>, int64_t, bool)> output) {
        if (width == 0 || height == 0 || fps == 0 || !output) {
            return false;
        }
        constexpr unsigned kMaxInt32 =
            static_cast<unsigned>(std::numeric_limits<int32_t>::max());
        if (width > kMaxInt32 || height > kMaxInt32 || fps > kMaxInt32) {
            return false;
        }

        std::lock_guard<std::mutex> lock(session_mutex_);
        stop_locked();

        if (fps == 60 && !prepare(width, height, fps, 6000000, true)) {
            NSLog(@"Kirakara Cast: 1080p60 hardware unavailable, trying 1080p30");
            fps = 30;
        }
        if (fps != 60) {
#if TARGET_OS_OSX
            software = software || !prepare(width, height, fps, 4500000, true);
            if (software && !prepare(width, height, fps, 4000000, false)) return false;
#else
            software = false;
            if (!prepare(width, height, fps, 4500000, true)) return false;
#endif
        }
#if TARGET_OS_OSX
        NSLog(@"Kirakara Cast: H.264 %ux%u@%u %@", width, height, fps,
              software ? @"software" : @"hardware");
#endif
        fps_ = fps;
        output_ = std::move(output);
        return true;
    }

    bool prepare(unsigned width, unsigned height, unsigned fps,
                 int32_t bitrate, [[maybe_unused]] bool hardware) {
        ScopedCF<CFMutableDictionaryRef> encoder_spec(CFDictionaryCreateMutable(
            kCFAllocatorDefault,
            0,
            &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks));
        if (!encoder_spec) {
            return false;
        }
#if TARGET_OS_OSX
        CFDictionarySetValue(
            encoder_spec.get(),
            hardware ? kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder
                     : kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder,
            hardware ? kCFBooleanTrue : kCFBooleanFalse);
#elif !TARGET_OS_SIMULATOR
        if (@available(iOS 17.4, *)) {
            CFDictionarySetValue(
                encoder_spec.get(),
                kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder,
                kCFBooleanTrue);
        }
#endif

        ScopedCF<CFMutableDictionaryRef> source_attrs(CFDictionaryCreateMutable(
            kCFAllocatorDefault,
            0,
            &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks));
        if (!source_attrs) {
            return false;
        }
        auto pixel_format = make_cf_int32(
            static_cast<int32_t>(kCVPixelFormatType_32BGRA));
        auto cf_width = make_cf_int32(static_cast<int32_t>(width));
        auto cf_height = make_cf_int32(static_cast<int32_t>(height));
        ScopedCF<CFDictionaryRef> io_surface_props(CFDictionaryCreate(
            kCFAllocatorDefault,
            nullptr,
            nullptr,
            0,
            &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks));
        if (!pixel_format || !cf_width || !cf_height || !io_surface_props) {
            return false;
        }
        CFDictionarySetValue(
            source_attrs.get(),
            kCVPixelBufferPixelFormatTypeKey,
            pixel_format.get());
        CFDictionarySetValue(
            source_attrs.get(), kCVPixelBufferWidthKey, cf_width.get());
        CFDictionarySetValue(
            source_attrs.get(), kCVPixelBufferHeightKey, cf_height.get());
        CFDictionarySetValue(
            source_attrs.get(),
            kCVPixelBufferIOSurfacePropertiesKey,
            io_surface_props.get());

        VTCompressionSessionRef new_session = nullptr;
        const OSStatus create_status = VTCompressionSessionCreate(
            kCFAllocatorDefault,
            static_cast<int32_t>(width),
            static_cast<int32_t>(height),
            kCMVideoCodecType_H264,
            encoder_spec.get(),
            source_attrs.get(),
            kCFAllocatorDefault,
            &Impl::output_callback,
            this,
            &new_session);
        if (create_status != noErr || !new_session) {
            return false;
        }

        const auto fail_setup = [&]() {
            VTCompressionSessionInvalidate(new_session);
            CFRelease(new_session);
            return false;
        };

        if (!set_property_bool(
                new_session, kVTCompressionPropertyKey_RealTime, true, true)) {
            return fail_setup();
        }
        if (!set_property_bool(
                new_session,
                kVTCompressionPropertyKey_AllowFrameReordering,
                false,
                true)) {
            return fail_setup();
        }
        if (!set_property_bool(
                new_session,
                kVTCompressionPropertyKey_AllowTemporalCompression,
                true,
                true)) {
            return fail_setup();
        }
        if (!set_property_int32(
                new_session,
                kVTCompressionPropertyKey_MaxKeyFrameInterval,
                static_cast<int32_t>(fps * kKeyFrameIntervalSeconds),
                true)) {
            return fail_setup();
        }
        if (!set_property_double(
                new_session,
                kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration,
                kKeyFrameIntervalSeconds,
                true)) {
            return fail_setup();
        }
        if (!set_property_int32(
                new_session,
                kVTCompressionPropertyKey_AverageBitRate,
                bitrate,
                true)) {
            return fail_setup();
        }

        auto rate_limit_bytes = make_cf_int32(bitrate * 6 / 5 / 8);
        auto rate_limit_seconds = make_cf_double(1.0);
        if (rate_limit_bytes && rate_limit_seconds) {
            const void* limits[] = {
                rate_limit_bytes.get(),
                rate_limit_seconds.get(),
            };
            ScopedCF<CFArrayRef> limits_array(CFArrayCreate(
                kCFAllocatorDefault, limits, 2, &kCFTypeArrayCallBacks));
            if (limits_array) {
                VTSessionSetProperty(
                    new_session,
                    kVTCompressionPropertyKey_DataRateLimits,
                    limits_array.get());
            }
        }

        if (!set_property_int32(
                new_session,
                kVTCompressionPropertyKey_ExpectedFrameRate,
                static_cast<int32_t>(fps),
                TARGET_OS_OSX)) {
            return fail_setup();
        }
        set_property_int32(
            new_session,
            kVTCompressionPropertyKey_MaxFrameDelayCount,
            0,
            false);

        if (VTSessionSetProperty(
                new_session,
                kVTCompressionPropertyKey_ProfileLevel,
                kVTProfileLevel_H264_High_AutoLevel) != noErr) {
            VTSessionSetProperty(
                new_session,
                kVTCompressionPropertyKey_ProfileLevel,
                kVTProfileLevel_H264_Main_AutoLevel);
        }

        VTSessionSetProperty(
            new_session,
            kVTCompressionPropertyKey_H264EntropyMode,
            kVTH264EntropyMode_CABAC);

        if (@available(macOS 10.14, *)) {
            set_property_bool(
                new_session,
                kVTCompressionPropertyKey_AllowOpenGOP,
                false,
                false);
        }
        if (@available(macOS 11.0, *)) {
            set_property_bool(
                new_session,
                kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality,
                true,
                false);
        }

        VTSessionSetProperty(
            new_session,
            kVTCompressionPropertyKey_ColorPrimaries,
            kCVImageBufferColorPrimaries_ITU_R_709_2);
        VTSessionSetProperty(
            new_session,
            kVTCompressionPropertyKey_TransferFunction,
            kCVImageBufferTransferFunction_ITU_R_709_2);
        VTSessionSetProperty(
            new_session,
            kVTCompressionPropertyKey_YCbCrMatrix,
            kCVImageBufferYCbCrMatrix_ITU_R_709_2);

        const OSStatus prep_status =
            VTCompressionSessionPrepareToEncodeFrames(new_session);
        if (prep_status != noErr) {
            return fail_setup();
        }

        session_ = new_session;
        return true;
    }

    bool encode(CVPixelBufferRef frame, int64_t pts90k, bool force_keyframe) {
        if (!frame) {
            return false;
        }
        std::lock_guard<std::mutex> lock(session_mutex_);
        if (!session_ || fps_ == 0) {
            return false;
        }

        const CMTime pts = CMTimeMake(pts90k, kPtsTimeScale);
        const CMTime duration = CMTimeMake(1, static_cast<int32_t>(fps_));
        CFDictionaryRef frame_props =
            force_keyframe ? force_keyframe_props_.get() : nullptr;

        VTEncodeInfoFlags info_flags = 0;
        const OSStatus status = VTCompressionSessionEncodeFrame(
            session_, frame, pts, duration, frame_props, nullptr, &info_flags);
        return status == noErr && (info_flags & kVTEncodeInfo_FrameDropped) == 0;
    }

    static void output_callback(void* output_callback_refcon,
                                void* source_frame_refcon,
                                OSStatus status,
                                VTEncodeInfoFlags info_flags,
                                CMSampleBufferRef sample_buffer) {
        (void)source_frame_refcon;
        if (!output_callback_refcon) {
            return;
        }
        static_cast<Impl*>(output_callback_refcon)
            ->handle_encoded_sample(status, info_flags, sample_buffer);
    }

    void handle_encoded_sample(OSStatus status,
                               VTEncodeInfoFlags info_flags,
                               CMSampleBufferRef sample_buffer) {
        if (status != noErr || !sample_buffer
                || (info_flags & kVTEncodeInfo_FrameDropped) != 0
                || !CMSampleBufferDataIsReady(sample_buffer)) {
            return;
        }

        CMBlockBufferRef block_buffer =
            CMSampleBufferGetDataBuffer(sample_buffer);
        if (!block_buffer) {
            return;
        }

        const size_t total_length = CMBlockBufferGetDataLength(block_buffer);
        if (total_length == 0) {
            return;
        }

        const bool keyframe = sample_is_keyframe(sample_buffer);
        const int64_t pts90k = sample_pts90k(sample_buffer);

        CMFormatDescriptionRef format =
            CMSampleBufferGetFormatDescription(sample_buffer);
        size_t param_set_count = 0;
        int nal_header_length = 4;
        bool has_format_param_sets = false;
        if (format) {
            const OSStatus ps_status =
                CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    format,
                    0,
                    nullptr,
                    nullptr,
                    &param_set_count,
                    &nal_header_length);
            if (ps_status == noErr) {
                has_format_param_sets = param_set_count > 0;
            } else {
                nal_header_length = 4;
            }
        }

        if (nal_header_length < 1 || nal_header_length > 4) {
            return;
        }
        const size_t header_len = static_cast<size_t>(nal_header_length);

        const uint8_t* raw_bytes = nullptr;
        std::vector<uint8_t> contiguous_copy;
        size_t length_at_offset = 0;
        size_t reported_total = 0;
        char* data_ptr = nullptr;
        const OSStatus ptr_status = CMBlockBufferGetDataPointer(
            block_buffer, 0, &length_at_offset, &reported_total, &data_ptr);
        if (ptr_status == kCMBlockBufferNoErr && data_ptr
                && length_at_offset == total_length) {
            raw_bytes = reinterpret_cast<const uint8_t*>(data_ptr);
        } else {
            contiguous_copy.resize(total_length);
            if (CMBlockBufferCopyDataBytes(
                    block_buffer, 0, total_length, contiguous_copy.data())
                    != kCMBlockBufferNoErr) {
                return;
            }
            raw_bytes = contiguous_copy.data();
        }

        std::vector<uint8_t> annex_b;
        annex_b.reserve(total_length + 128U);

        bool emitted_param_sets = false;
        size_t offset = 0;
        while (offset + header_len <= total_length) {
            uint32_t nal_size = 0;
            for (size_t i = 0; i < header_len; ++i) {
                nal_size = (nal_size << 8U)
                    | static_cast<uint32_t>(raw_bytes[offset + i]);
            }
            offset += header_len;
            if (nal_size == 0 || nal_size > total_length - offset) {
                return;
            }

            const uint8_t nal_type = raw_bytes[offset] & 0x1FU;
#ifdef KIRAKARA_BUILD_IOS_HOST
            if (annex_b.empty() && nal_type != 9) {
                append_start_code(annex_b);
                annex_b.push_back(0x09);
                annex_b.push_back(0xf0);
            }
#endif
            if (keyframe && has_format_param_sets && !emitted_param_sets
                    && nal_type != 9) {
                emitted_param_sets =
                    append_parameter_sets(format, param_set_count, annex_b);
            }
            if (emitted_param_sets && (nal_type == 7 || nal_type == 8)) {
                offset += nal_size;
                continue;
            }

            append_start_code(annex_b);
            annex_b.insert(
                annex_b.end(),
                raw_bytes + offset,
                raw_bytes + offset + nal_size);
            offset += nal_size;
        }

        if (annex_b.empty()) {
            return;
        }

        std::lock_guard<std::mutex> lock(output_mutex_);
        if (output_) {
            output_(std::move(annex_b), pts90k, keyframe);
        }
    }
};

CastVideo::CastVideo() : impl_(std::make_unique<Impl>()) {}
CastVideo::~CastVideo() = default;
CastVideo::CastVideo(CastVideo&&) noexcept = default;
CastVideo& CastVideo::operator=(CastVideo&&) noexcept = default;

bool CastVideo::start(
    unsigned width,
    unsigned height,
    unsigned fps,
    std::function<void(std::vector<uint8_t>, int64_t, bool)> output) {
    bool software = fps == 30 && frame_rate_ == 30 && !software_;
    if (!impl_ || !impl_->start(width, height, fps, software, std::move(output))) {
        return false;
    }
    frame_rate_ = impl_->fps_;
    software_ = software;
    return true;
}

bool CastVideo::encode(CVPixelBufferRef frame,
                       int64_t pts90k,
                       bool force_keyframe) {
    return impl_ && impl_->encode(frame, pts90k, force_keyframe);
}

}
