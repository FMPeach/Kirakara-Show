#include "source.hpp"

#include <fcntl.h>
#include <unistd.h>
#include <cstring>

namespace kirakara::show::android {

Source::~Source() {
    if (reader) AMediaExtractor_delete(reader);
}

bool Source::open(const std::string& path, const char* kind) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    reader = AMediaExtractor_new();
    const auto size = lseek(fd, 0, SEEK_END);
    const bool ok = reader && size > 0 &&
        AMediaExtractor_setDataSourceFd(reader, fd, 0, size) == AMEDIA_OK;
    close(fd);
    if (!ok) return false;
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
