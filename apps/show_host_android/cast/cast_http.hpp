#pragma once
#include "../../show_host/cast/mpeg_ts_stream_buffer.h"
#include <atomic>
#include <thread>

namespace kirakara::show::android {

// Clients never hold the codec or GL loop. All connections share one bounded
// TS ring; a slow reader is dropped before it can skip into a partial PES.
class CastHttp {
public:
    ~CastHttp();
    bool listenOn(uint16_t port);
    uint16_t port() const { return port_; }
    void publish(std::vector<uint8_t> packets, bool key);

private:
    void acceptLoop();
    void serve(int fd);
    bool sendAll(int fd, const void* bytes, size_t n);

    MpegTsStreamBuffer ring_{188 * 16384};
    std::mutex keyMutex_;
    MpegTsStreamBuffer::Cursor lastKey_{};
    std::atomic<bool> closing_{};
    int server_{-1};
    uint16_t port_{};
    std::thread listener_;
};

} // namespace kirakara::show::android
