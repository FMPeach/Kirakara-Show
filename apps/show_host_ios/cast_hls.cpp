#include "../show_host_macos/cast/cast_http.hpp"
#include "../show_host/cast/mpeg_ts_muxer.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace kirakara::show::macos {
namespace {

using Clock = std::chrono::steady_clock;
using Bytes = std::vector<uint8_t>;
constexpr int64_t kTimeScale = 90000;
constexpr size_t kWindow = 10;
constexpr size_t kMaxSegmentBytes = 2 * 1024 * 1024;
constexpr size_t kMaxClients = 12;

struct Segment {
    uint64_t sequence;
    uint64_t discontinuities;
    double seconds;
    std::shared_ptr<const Bytes> data;
};

struct AudioPacket {
    int64_t pts;
    Bytes data;
};

struct Client {
    int fd{-1};
    Clock::time_point deadline;
    std::string request;
    std::string headers;
    std::shared_ptr<const Bytes> body;
    size_t offset{};

    void reset() {
        if (fd >= 0) close(fd);
        *this = {};
    }

    void reply(std::string_view status, std::string_view type, std::shared_ptr<const Bytes> data) {
        headers = "HTTP/1.1 ";
        headers += status;
        headers += "\r\nContent-Type: ";
        headers += type;
        headers += "\r\nContent-Length: " + std::to_string(data ? data->size() : 0);
        headers += "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
        if (request.starts_with("GET ")) body = std::move(data);
    }

    void write_ready() {
        const auto remaining = headers.size() + (body ? body->size() : 0) - offset;
        ssize_t written;
        if (offset < headers.size()) {
            written = send(fd, headers.data() + offset, headers.size() - offset, 0);
        } else {
            written = send(fd, body->data() + (offset - headers.size()), remaining, 0);
        }
        if (written > 0) {
            offset += written;
            if (size_t(written) == remaining) reset();
        } else if (!written || (errno != EAGAIN && errno != EINTR)) {
            reset();
        }
    }
};

bool configure_socket(int fd) {
    int yes = 1;
    return fcntl(fd, F_SETFL, O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 &&
           setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) == 0;
}

}

struct CastHttp::Impl {
    int listener{-1};
    int wake[2]{-1, -1};
    std::atomic<uint16_t> port{};
    std::thread server;
    std::mutex mutex;
    std::deque<Segment> segments;
    std::deque<AudioPacket> audio;
    MpegTsContinuityRewriter continuity;
    Bytes current;
    int64_t start_pts{-1};
    int64_t previous_end_pts{-1};
    uint64_t discontinuities{};
    uint64_t next_sequence{};

    ~Impl() { stop(); }

    void stop() {
        port = 0;
        if (wake[1] >= 0) close(std::exchange(wake[1], -1));
        if (server.joinable()) server.join();
        if (wake[0] >= 0) close(std::exchange(wake[0], -1));
        if (listener >= 0) close(std::exchange(listener, -1));
    }

    void discard_partial_segment() {
        current.clear();
        start_pts = -1;
    }

    void finish(int64_t pts) {
        if (!continuity.rewrite_packets(current.data(), current.size())) {
            port = 0;
            return;
        }
        auto data = std::make_shared<Bytes>(std::move(current));
        current.clear();
        const double duration = double(pts - start_pts) / kTimeScale;
        if (previous_end_pts >= 0 && previous_end_pts != start_pts) ++discontinuities;
        previous_end_pts = pts;
        std::lock_guard lock(mutex);
        segments.push_back({next_sequence++, discontinuities, duration, std::move(data)});
        if (segments.size() > 2 * kWindow + 4) segments.pop_front();
    }

    void video(Bytes packets, int64_t pts, bool keyframe) {
        if (!port || packets.empty()) return;
        if (start_pts >= 0 && pts - start_pts >= kTimeScale * 3 / 2) {
            discard_partial_segment();
        }
        if (start_pts < 0 && (!keyframe || audio.empty())) return;
        while (!audio.empty() && audio.front().pts < pts) {
            const auto& packet = audio.front();
            if (start_pts >= 0 && packet.pts >= start_pts) {
                current.insert(current.end(), packet.data.begin(), packet.data.end());
            }
            audio.pop_front();
        }
        if (keyframe && (start_pts < 0 || pts - start_pts >= kTimeScale * 2 / 5)) {
            if (start_pts >= 0) finish(pts);
            start_pts = pts;
        }
        if (current.size() + packets.size() > kMaxSegmentBytes) {
            port = 0;
            return;
        }
        current.insert(current.end(), packets.begin(), packets.end());
    }

    void respond(Client& client) {
        std::string_view line(client.request);
        line = line.substr(0, line.find("\r\n"));
        if (line.starts_with("GET ") || line.starts_with("HEAD ")) {
            line.remove_prefix(line.find(' ') + 1);
            const auto path = line.substr(0, line.find_first_of(" ?"));
            std::lock_guard lock(mutex);
            if (path == "/cast/stage.m3u8") {
                if (segments.size() < 3) return;
                const auto first = segments.end() - std::min(segments.size(), kWindow);
                std::string list = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:1\n";
                list += "#EXT-X-MEDIA-SEQUENCE:" + std::to_string(first->sequence) + "\n";
                list += "#EXT-X-DISCONTINUITY-SEQUENCE:" + std::to_string(first->discontinuities) + "\n";
                for (auto it = first; it != segments.end(); ++it) {
                    if (it != first && it->discontinuities != (it - 1)->discontinuities) {
                        list += "#EXT-X-DISCONTINUITY\n";
                    }
                    list += "#EXTINF:" + std::to_string(it->seconds) + ",\n";
                    list += std::to_string(it->sequence) + ".ts\n";
                }
                client.reply("200 OK", "application/vnd.apple.mpegurl",
                             std::make_shared<Bytes>(list.begin(), list.end()));
                return;
            }
            for (const auto& segment : segments) {
                if (path == "/cast/" + std::to_string(segment.sequence) + ".ts") {
                    client.reply("200 OK", "video/mp2t", segment.data);
                    return;
                }
            }
        }
        client.reply("404 Not Found", "text/plain", nullptr);
    }

    void serve() {
        std::array<Client, kMaxClients> clients;
        std::array<pollfd, kMaxClients + 2> fds{};
        fds.back() = {wake[0], POLLIN, 0};
        while (port) {
            fds[0] = {listener, POLLIN, 0};
            bool waiting = false;
            for (size_t i = 0; i < clients.size(); ++i) {
                auto& client = clients[i];
                if (client.fd >= 0 && Clock::now() >= client.deadline) client.reset();
                short events = client.headers.empty() ? POLLIN : POLLOUT;
                if (client.headers.empty() && client.request.find("\r\n\r\n") != std::string::npos) {
                    respond(client);
                    events = client.headers.empty() ? 0 : POLLOUT;
                    if (!events) waiting = true;
                }
                fds[i + 1] = {client.fd, events, 0};
            }
            if (poll(fds.data(), fds.size(), waiting ? 25 : 100) < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (fds.back().revents || (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))) break;
            for (size_t i = 0; i < clients.size(); ++i) {
                auto& client = clients[i];
                const auto events = fds[i + 1].revents;
                if (events & (POLLERR | POLLHUP | POLLNVAL)) {
                    client.reset();
                } else if (events & POLLOUT) {
                    client.write_ready();
                } else if (events & POLLIN) {
                    char buffer[2048];
                    const auto count = recv(client.fd, buffer, sizeof(buffer), 0);
                    if (count > 0) {
                        client.request.append(buffer, count);
                        if (client.request.size() > 8192) client.reset();
                    } else if (!count || (errno != EAGAIN && errno != EINTR)) {
                        client.reset();
                    }
                }
            }
            if (fds[0].revents & POLLIN) {
                const int fd = accept(listener, nullptr, nullptr);
                if (fd < 0) {
                    if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED) continue;
                    break;
                }
                auto slot = std::find_if(clients.begin(), clients.end(), [](const Client& c) { return c.fd < 0; });
                if (slot == clients.end() || !configure_socket(fd)) {
                    close(fd);
                    continue;
                }
                slot->fd = fd;
                slot->deadline = Clock::now() + std::chrono::seconds(6);
            }
        }
        port = 0;
        for (auto& client : clients) client.reset();
    }
};

CastHttp::CastHttp() = default;
CastHttp::~CastHttp() = default;
CastHttp::CastHttp(CastHttp&&) noexcept = default;
CastHttp& CastHttp::operator=(CastHttp&&) noexcept = default;

bool CastHttp::start(uint16_t port) {
    if (impl_) return false;
    auto server = std::make_unique<Impl>();
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    server->listener = fd;
    sockaddr_in address{};
    address.sin_len = sizeof(address);
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    socklen_t size = sizeof(address);
    if (!configure_socket(fd) || bind(fd, reinterpret_cast<sockaddr*>(&address), size) ||
        listen(fd, kMaxClients) || getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size)) return false;
    if (pipe(server->wake) || fcntl(server->wake[0], F_SETFD, FD_CLOEXEC) ||
        fcntl(server->wake[1], F_SETFD, FD_CLOEXEC)) return false;
    server->port = ntohs(address.sin_port);
    try {
        server->server = std::thread(&Impl::serve, server.get());
    } catch (...) {
        return false;
    }
    impl_ = std::move(server);
    return true;
}

void CastHttp::stop() {
    if (impl_) impl_->stop();
}

uint16_t CastHttp::port() const { return impl_ ? impl_->port.load() : 0; }

void CastHttp::discard_partial_segment() {
    impl_->discard_partial_segment();
}

void CastHttp::publish_video(Bytes packets, int64_t pts, bool keyframe) {
    impl_->video(std::move(packets), pts, keyframe);
}

void CastHttp::publish_audio(Bytes packets, int64_t pts) {
    if (impl_->audio.size() >= 96) {
        impl_->port = 0;
        return;
    }
    impl_->audio.push_back({pts, std::move(packets)});
}

}
