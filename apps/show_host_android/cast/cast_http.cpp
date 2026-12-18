#include "cast_http.hpp"

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <array>
#include <string>

namespace kirakara::show::android {
using namespace std::chrono_literals;

CastHttp::~CastHttp() {
    closing_ = true;
    if (server_ >= 0) shutdown(server_, SHUT_RDWR);
    ring_.reset();
    if (listener_.joinable()) listener_.join();
    if (server_ >= 0) close(server_);
}

bool CastHttp::listenOn(uint16_t port) {
    server_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (server_ < 0) return false;
    int enable = 1;
    setsockopt(server_, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
#ifdef KIRAKARA_SILENT_TEST
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#endif
    socklen_t length = sizeof(addr);
    if (bind(server_, reinterpret_cast<sockaddr*>(&addr), length) ||
        listen(server_, 6) || getsockname(server_, reinterpret_cast<sockaddr*>(&addr), &length)) return false;
    port_ = ntohs(addr.sin_port);
    listener_ = std::thread([this] { acceptLoop(); });
    return true;
}

void CastHttp::publish(std::vector<uint8_t> packets, bool key) {
    const auto cursor = ring_.append(std::move(packets));
    if (key) {
        std::lock_guard lock(keyMutex_);
        lastKey_ = cursor;
    }
}

void CastHttp::acceptLoop() {
    struct Client { std::thread thread; std::atomic<bool> busy{}; };
    std::array<Client, 6> clients;
    while (!closing_) {
        pollfd descriptor{server_, POLLIN, 0};
        if (poll(&descriptor, 1, -1) < 0 && errno != EINTR) break;
        if (closing_) break;
        const int fd = accept4(server_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED) continue;
            break;
        }
        const int enable = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enable, sizeof(enable));
        bool accepted = false;
        for (auto& client : clients) {
            if (client.busy) continue;
            if (client.thread.joinable()) client.thread.join();
            client.busy = true;
            client.thread = std::thread([this, fd, &client] {
                serve(fd);
                close(fd);
                client.busy = false;
            });
            accepted = true;
            break;
        }
        if (!accepted) close(fd);
    }
    for (auto& client : clients) if (client.thread.joinable()) client.thread.join();
}

bool CastHttp::sendAll(int fd, const void* bytes, size_t n) {
    auto* data = static_cast<const uint8_t*>(bytes);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (n && !closing_) {
        const auto sent = send(fd, data, n, MSG_NOSIGNAL);
        if (sent > 0) {
            n -= sent;
            data += sent;
        } else if (sent < 0 && (errno == EAGAIN || errno == EINTR)) {
            if (std::chrono::steady_clock::now() > deadline) return false;
            pollfd writable{fd, POLLOUT, 0};
            poll(&writable, 1, 50);
        } else return false;
    }
    return !n;
}

void CastHttp::serve(int fd) {
    constexpr char ok[] = "HTTP/1.1 200 OK\r\nContent-Type: video/MP2T\r\n"
        "transferMode.dlna.org: Streaming\r\ncontentFeatures.dlna.org: DLNA.ORG_OP=00;"
        "DLNA.ORG_CI=0;DLNA.ORG_FLAGS=01700000000000000000000000000000\r\n"
        "Accept-Ranges: none\r\nCache-Control: no-store\r\nEXT:\r\nConnection: close\r\n\r\n";
    constexpr char missing[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    std::array<uint8_t, 188 * 128> block;
    std::string request;
    auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!closing_ && request.size() < 8192 && request.find("\r\n\r\n") == std::string::npos) {
        if (std::chrono::steady_clock::now() > deadline) return;
        pollfd readable{fd, POLLIN, 0};
        if (poll(&readable, 1, 50) <= 0) continue;
        const auto bytes = recv(fd, block.data(), 8192 - request.size(), 0);
        if (bytes <= 0) return;
        request.append(reinterpret_cast<const char*>(block.data()), bytes);
    }
    const bool head = request.starts_with("HEAD /cast/stage.ts ");
    if (request.find("\r\n\r\n") == std::string::npos ||
            (!head && !request.starts_with("GET /cast/stage.ts "))) {
        sendAll(fd, missing, sizeof(missing) - 1);
        return;
    }
    if (!sendAll(fd, ok, sizeof(ok) - 1) || head) return;
    MpegTsStreamBuffer::Cursor cursor{};
    while (!closing_) {
        if (!cursor.generation) {
            std::lock_guard lock(keyMutex_);
            cursor = lastKey_;
        }
        if (!cursor.generation) {
            std::this_thread::sleep_for(20ms);
            continue;
        }
        const auto result = ring_.read(cursor, block.data(), block.size(), 100ms);
        if (result.reset || (result.bytes && !sendAll(fd, block.data(), result.bytes))) return;
    }
}

} // namespace kirakara::show::android
