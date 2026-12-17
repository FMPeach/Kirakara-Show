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
    void publish(std::vector<std::uint8_t> packets, bool keyframe);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
