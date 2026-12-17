#pragma once
#include <media/NdkMediaExtractor.h>
#include <memory>
#include <string>

namespace kirakara::show::android {

struct Source {
    using Format = std::unique_ptr<AMediaFormat, decltype(&AMediaFormat_delete)>;
    Source() = default;
    ~Source();
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;
    bool open(const std::string& path, const char* kind);
    AMediaExtractor* reader{};
    Format format{nullptr, AMediaFormat_delete};
    std::string mime;
    int64_t durationUs{};
};

} // namespace kirakara::show::android
