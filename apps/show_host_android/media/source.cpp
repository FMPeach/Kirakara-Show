#include "source.hpp"

#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <charconv>
#include <thread>
#include <sys/stat.h>

namespace kirakara::show::android {

GrowingFile::~GrowingFile() {
    if (data_) AMediaDataSource_delete(data_);
    if (fd_ >= 0) close(fd_);
}

// Only App-owned downloads with a known length. An open fd survives .part -> final.
bool GrowingFile::open(AMediaExtractor* reader, const std::string& spec) {
    const auto colon = spec.find(':', 8);
    if (colon == std::string::npos || spec[colon + 1] != '/') return false;
    const auto result = std::from_chars(spec.data() + 8, spec.data() + colon, length_);
    if (result.ec != std::errc{} || result.ptr != spec.data() + colon || length_ <= 0) return false;
    const auto path = spec.substr(colon + 1);
    fd_ = ::open((path + ".part").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0) fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0 || !(data_ = AMediaDataSource_new())) return false;
    AMediaDataSource_setUserdata(data_, this);
    AMediaDataSource_setGetSize(data_, [](void* opaque) -> ssize_t {
        return static_cast<GrowingFile*>(opaque)->length_;
    });
    AMediaDataSource_setReadAt(data_, [](void* opaque, off64_t offset, void* dst, size_t n) {
        return static_cast<GrowingFile*>(opaque)->read(offset, dst, n);
    });
    AMediaDataSource_setClose(data_, [](void* opaque) {
        static_cast<GrowingFile*>(opaque)->interrupted = true;
    });
    return AMediaExtractor_setDataSourceCustom(reader, data_) == AMEDIA_OK;
}

bool GrowingFile::complete() const {
    struct stat st{};
    return fstat(fd_, &st) == 0 && st.st_size >= length_;
}

ssize_t GrowingFile::read(off64_t offset, void* dst, size_t n) {
    using namespace std::chrono;
    if (offset < 0 || offset >= length_) return -1;
    if (!n) return 0;
    auto lastProgress = steady_clock::now();
    off64_t lastSize = -1;
    while (!interrupted) {
        auto count = pread(fd_, dst, std::min<size_t>(n, length_ - offset), offset);
        if (count < 0 && errno == EINTR) continue;
        if (count > 0) {
            waiting = false;
            return count;
        }
        // A tail-indexed MP4 can ask for its end during sniffing. Do not stall
        // load: App can retry once after promotion to a complete file.
        if (!streaming) return -1;
        struct stat st{};
        if (count < 0 || fstat(fd_, &st) || st.st_nlink == 0 || st.st_size < lastSize) break;
        if (lastSize != st.st_size) lastProgress = steady_clock::now();
        if (steady_clock::now() - lastProgress > seconds(15)) break;
        lastSize = st.st_size;
        waiting = true;
        std::this_thread::sleep_for(milliseconds(20));
    }
    if (!interrupted) failed = true;
    waiting = false;
    return -1;
}

Source::~Source() {
    if (reader) AMediaExtractor_delete(reader);
}

bool Source::open(const std::string& path, const char* kind) {
    reader = AMediaExtractor_new();
    if (!reader) return false;
    if (path.rfind("growing:", 0) == 0 && !strcmp(kind, "video/")) {
        growing = std::make_unique<GrowingFile>();
        if (!growing->open(reader, path)) return false;
    } else {
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        const auto size = lseek(fd, 0, SEEK_END);
        const bool ok = size > 0 &&
            AMediaExtractor_setDataSourceFd(reader, fd, 0, size) == AMEDIA_OK;
        close(fd);
        if (!ok) return false;
    }
    for (size_t i = 0; i < AMediaExtractor_getTrackCount(reader); ++i) {
        Format next(AMediaExtractor_getTrackFormat(reader, i), AMediaFormat_delete);
        const char* type{};
        if (!next || !AMediaFormat_getString(next.get(), AMEDIAFORMAT_KEY_MIME, &type) ||
            strncmp(type, kind, strlen(kind)) != 0) continue;
        if (AMediaExtractor_selectTrack(reader, i) != AMEDIA_OK) return false;
        AMediaFormat_getInt64(next.get(), AMEDIAFORMAT_KEY_DURATION, &durationUs);
        mime = type;
        format = std::move(next);
        return true;
    }
    return false;
}

} // namespace kirakara::show::android
