#pragma once
#include <media/NdkMediaExtractor.h>
#include <atomic>
#include <memory>
#include <string>

namespace kirakara::show::android {

struct GrowingFile {
    ~GrowingFile();
    bool open(AMediaExtractor* reader, const std::string& spec);
    bool complete() const;
    std::atomic<bool> waiting{}, interrupted{}, failed{};
    std::atomic<bool> streaming{};

private:
    ssize_t read(off64_t offset, void* dst, size_t length);
    AMediaDataSource* data_{};
    int fd_{-1};
    int64_t length_{};
};

struct Source {
    using Format = std::unique_ptr<AMediaFormat, decltype(&AMediaFormat_delete)>;
    Source() = default;
    ~Source();
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;
    bool open(const std::string& path, const char* kind);
    AMediaExtractor* reader{};
    std::unique_ptr<GrowingFile> growing;
    Format format{nullptr, AMediaFormat_delete};
    std::string mime;
    int64_t durationUs{};
};

} // namespace kirakara::show::android
