#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace kirakara::show::macos {

class CastHttp {
public:
    CastHttp();
    ~CastHttp();

    CastHttp(const CastHttp&) = delete;
    CastHttp& operator=(const CastHttp&) = delete;
    CastHttp(CastHttp&&) noexcept;
    CastHttp& operator=(CastHttp&&) noexcept;

    bool start(std::uint16_t port = 0);
    void stop();
    std::uint16_t port() const;
#ifdef KIRAKARA_BUILD_IOS_HOST
    void discard_partial_segment();
    void publish_video(std::vector<std::uint8_t> packets, std::int64_t pts, bool keyframe);
    void publish_audio(std::vector<std::uint8_t> packets, std::int64_t pts);
#else
    void publish(std::vector<std::uint8_t> packets, bool keyframe);
#endif

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
