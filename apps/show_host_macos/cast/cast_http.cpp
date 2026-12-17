#include "cast_http.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace kirakara::show::macos {

namespace {

using Clock = std::chrono::steady_clock;
using ByteBuffer = std::shared_ptr<const std::vector<std::uint8_t>>;

constexpr std::size_t kMaxClients = 32U;
constexpr std::size_t kMaxRequestBytes = 8192U;
constexpr std::size_t kMaxClientQueueBytes = 2U * 1024U * 1024U;
constexpr std::size_t kMaxIncomingBytes = 8U * 1024U * 1024U;
constexpr int kClientSendBufferBytes = 512 * 1024;
constexpr int kPollTimeoutMs = 250;
constexpr auto kRequestTimeout = std::chrono::seconds(5);
constexpr auto kWriteStallTimeout = std::chrono::seconds(2);

constexpr std::string_view kOkHeadersText =
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: video/MP2T\r\n"
    "transferMode.dlna.org: Streaming\r\n"
    "contentFeatures.dlna.org: DLNA.ORG_OP=00;DLNA.ORG_CI=0;"
    "DLNA.ORG_FLAGS=01700000000000000000000000000000\r\n"
    "Accept-Ranges: none\r\n"
    "Cache-Control: no-store\r\n"
    "EXT:\r\n"
    "Server: macOS UPnP/1.1 Kirakara/0.1\r\n"
    "Connection: close\r\n\r\n";

constexpr std::string_view kNotFoundResponseText =
    "HTTP/1.1 404 Not Found\r\n"
    "Content-Length: 0\r\n"
    "Connection: close\r\n\r\n";

ByteBuffer make_text_buffer(std::string_view text) {
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(text.size());
    if (!text.empty()) {
        std::memcpy(bytes->data(), text.data(), text.size());
    }
    return bytes;
}

const ByteBuffer& ok_headers_buffer() {
    static const ByteBuffer buffer = make_text_buffer(kOkHeadersText);
    return buffer;
}

const ByteBuffer& not_found_response_buffer() {
    static const ByteBuffer buffer = make_text_buffer(kNotFoundResponseText);
    return buffer;
}

bool set_nonblocking_cloexec(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return false;
    }
    const int fd_flags = fcntl(fd, F_GETFD, 0);
    if (fd_flags < 0 || fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) < 0) {
        return false;
    }
    return true;
}

void close_fd(int& fd) {
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

enum class RequestMethod {
    invalid,
    get,
    head,
};

RequestMethod parse_stage_request(const std::string& request) {
    const auto line_end = request.find("\r\n");
    if (line_end == std::string::npos) {
        return RequestMethod::invalid;
    }
    const std::string_view line(request.data(), line_end);
    RequestMethod method = RequestMethod::invalid;
    std::size_t path_start = 0;
    if (line.starts_with("GET ")) {
        method = RequestMethod::get;
        path_start = 4;
    } else if (line.starts_with("HEAD ")) {
        method = RequestMethod::head;
        path_start = 5;
    } else {
        return RequestMethod::invalid;
    }
    const auto path_end = line.find(' ', path_start);
    if (path_end == std::string_view::npos) {
        return RequestMethod::invalid;
    }
    const auto path = line.substr(path_start, path_end - path_start);
    return path == "/cast/stage.ts" ? method : RequestMethod::invalid;
}

struct PublishedChunk {
    ByteBuffer data;
    bool keyframe{};
};

struct QueuedChunk {
    ByteBuffer data;
    std::size_t offset{};
    bool is_body{};
};

struct Client {
    enum class State {
        reading_request,
        waiting_keyframe,
        streaming,
        closing_after_write,
    };

    int fd{-1};
    State state{State::reading_request};
    std::string request;
    std::deque<QueuedChunk> send_queue;
    std::size_t queued_bytes{};
    std::size_t body_queued_bytes{};
    Clock::time_point created_at{};
    Clock::time_point last_progress{};
    bool graceful_close{};
    bool dead{};
};

}

struct CastHttp::Impl {
    std::mutex lifecycle_mutex;
    std::mutex publish_mutex;
    std::atomic<bool> running{false};
    std::atomic<std::uint16_t> bound_port{0};
    std::atomic<bool> wake_pending{false};
    int listen_fd{-1};
    int wake_fds[2]{-1, -1};
    std::deque<PublishedChunk> incoming;
    std::size_t incoming_bytes{};
    std::thread worker;

    ~Impl() {
        stop();
    }

    bool start(std::uint16_t port) {
        std::lock_guard<std::mutex> lock(lifecycle_mutex);
        if (running.load(std::memory_order_acquire)) {
            return true;
        }

        if (pipe(wake_fds) != 0) {
            wake_fds[0] = -1;
            wake_fds[1] = -1;
            return false;
        }
        if (!set_nonblocking_cloexec(wake_fds[0])
                || !set_nonblocking_cloexec(wake_fds[1])) {
            cleanup_start_failure();
            return false;
        }
        static_cast<void>(fcntl(wake_fds[1], F_SETNOSIGPIPE, 1));

        listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_fd < 0) {
            cleanup_start_failure();
            return false;
        }
        if (!set_nonblocking_cloexec(listen_fd)) {
            cleanup_start_failure();
            return false;
        }

        const int one = 1;
        static_cast<void>(setsockopt(
            listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)));
        static_cast<void>(setsockopt(
            listen_fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr),
                sizeof(addr)) != 0) {
            cleanup_start_failure();
            return false;
        }

        if (listen(listen_fd, SOMAXCONN) != 0) {
            cleanup_start_failure();
            return false;
        }

        sockaddr_in bound{};
        socklen_t bound_len = sizeof(bound);
        if (getsockname(listen_fd, reinterpret_cast<sockaddr*>(&bound),
                &bound_len) != 0) {
            cleanup_start_failure();
            return false;
        }

        {
            std::lock_guard<std::mutex> pub_lock(publish_mutex);
            incoming.clear();
            incoming_bytes = 0;
            wake_pending.store(false, std::memory_order_release);
            bound_port.store(ntohs(bound.sin_port), std::memory_order_release);
            running.store(true, std::memory_order_release);
        }

        try {
            worker = std::thread([this] { run(); });
        } catch (...) {
            {
                std::lock_guard<std::mutex> pub_lock(publish_mutex);
                running.store(false, std::memory_order_release);
                close_fd(wake_fds[0]);
                close_fd(wake_fds[1]);
                incoming.clear();
                incoming_bytes = 0;
                wake_pending.store(false, std::memory_order_release);
            }
            bound_port.store(0, std::memory_order_release);
            close_fd(listen_fd);
            return false;
        }
        return true;
    }

    void stop() {
        std::lock_guard<std::mutex> lock(lifecycle_mutex);
        {
            std::lock_guard<std::mutex> pub_lock(publish_mutex);
            running.store(false, std::memory_order_release);
            signal_wake_locked();
        }
        if (worker.joinable()) {
            worker.join();
        }
        close_fd(listen_fd);
        {
            std::lock_guard<std::mutex> pub_lock(publish_mutex);
            close_fd(wake_fds[0]);
            close_fd(wake_fds[1]);
            incoming.clear();
            incoming_bytes = 0;
            wake_pending.store(false, std::memory_order_release);
        }
        bound_port.store(0, std::memory_order_release);
    }

    std::uint16_t port() const {
        return bound_port.load(std::memory_order_acquire);
    }

    void publish(std::vector<std::uint8_t> packets, bool keyframe) {
        if (packets.empty() || !running.load(std::memory_order_acquire)) {
            return;
        }
        const std::size_t packet_bytes = packets.size();
        auto buffer = std::make_shared<const std::vector<std::uint8_t>>(
            std::move(packets));
        std::lock_guard<std::mutex> lock(publish_mutex);
        if (!running.load(std::memory_order_acquire) || wake_fds[1] < 0) {
            return;
        }
        if (incoming_bytes + packet_bytes > kMaxIncomingBytes) {
            if (keyframe) {
                incoming.clear();
                incoming_bytes = 0;
            } else {
                while (!incoming.empty()
                        && incoming_bytes + packet_bytes > kMaxIncomingBytes) {
                    incoming_bytes -= incoming.front().data->size();
                    incoming.pop_front();
                }
            }
        }
        incoming.push_back(PublishedChunk{std::move(buffer), keyframe});
        incoming_bytes += packet_bytes;
        signal_wake_locked();
    }

private:
    void cleanup_start_failure() {
        close_fd(listen_fd);
        close_fd(wake_fds[0]);
        close_fd(wake_fds[1]);
    }

    void signal_wake_locked() {
        if (wake_fds[1] < 0) {
            return;
        }
        if (!wake_pending.exchange(true, std::memory_order_acq_rel)) {
            const std::uint8_t byte = 1;
            const auto written = write(wake_fds[1], &byte, sizeof(byte));
            static_cast<void>(written);
        }
    }

    void drain_wake_pipe() {
        std::uint8_t scratch[64];
        while (true) {
            const auto n = read(wake_fds[0], scratch, sizeof(scratch));
            if (n > 0) {
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        wake_pending.store(false, std::memory_order_release);
    }

    static void enqueue_chunk(
            Client& client, ByteBuffer data, bool is_body, Clock::time_point now) {
        if (!data || data->empty()) {
            return;
        }
        const std::size_t size = data->size();
        if (is_body && client.body_queued_bytes > 0
                && client.queued_bytes + size > kMaxClientQueueBytes) {
            client.dead = true;
            return;
        }
        if (client.send_queue.empty()) {
            client.last_progress = now;
        }
        client.queued_bytes += size;
        if (is_body) {
            client.body_queued_bytes += size;
        }
        client.send_queue.push_back(QueuedChunk{std::move(data), 0, is_body});
    }

    static void flush_client(Client& client, Clock::time_point now) {
        while (!client.dead && !client.send_queue.empty()) {
            auto& front = client.send_queue.front();
            const std::size_t remaining = front.data->size() - front.offset;
            const auto sent = send(
                client.fd,
                front.data->data() + front.offset,
                remaining,
                0);
            if (sent > 0) {
                const auto count = static_cast<std::size_t>(sent);
                front.offset += count;
                client.queued_bytes -= count;
                if (front.is_body) {
                    client.body_queued_bytes -= count;
                }
                client.last_progress = now;
                if (front.offset >= front.data->size()) {
                    client.send_queue.pop_front();
                }
                continue;
            }
            if (sent < 0 && errno == EINTR) {
                continue;
            }
            if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            }
            client.dead = true;
            break;
        }
        if (!client.dead && client.send_queue.empty()
                && client.state == Client::State::closing_after_write) {
            client.graceful_close = true;
            client.dead = true;
        }
    }

    static void read_client_request(Client& client, Clock::time_point now) {
        char buffer[1024];
        while (!client.dead && client.state == Client::State::reading_request) {
            const auto received = recv(client.fd, buffer, sizeof(buffer), 0);
            if (received > 0) {
                const auto count = static_cast<std::size_t>(received);
                const std::size_t room =
                    kMaxRequestBytes > client.request.size()
                        ? kMaxRequestBytes - client.request.size()
                        : 0U;
                const std::size_t to_append = std::min(count, room);
                client.request.append(buffer, to_append);
                const bool headers_complete =
                    client.request.find("\r\n\r\n") != std::string::npos;
                if (headers_complete || client.request.size() >= kMaxRequestBytes) {
                    const RequestMethod method = headers_complete
                        ? parse_stage_request(client.request)
                        : RequestMethod::invalid;
                    client.request.clear();
                    client.request.shrink_to_fit();
                    if (method == RequestMethod::invalid) {
                        enqueue_chunk(
                            client, not_found_response_buffer(), false, now);
                        client.state = Client::State::closing_after_write;
                    } else if (method == RequestMethod::head) {
                        enqueue_chunk(
                            client, ok_headers_buffer(), false, now);
                        client.state = Client::State::closing_after_write;
                    } else {
                        enqueue_chunk(
                            client, ok_headers_buffer(), false, now);
                        client.state = Client::State::waiting_keyframe;
                    }
                    flush_client(client, now);
                    break;
                }
                continue;
            }
            if (received == 0) {
                client.dead = true;
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            client.dead = true;
            break;
        }
    }

    void accept_clients(
            std::vector<Client>& clients, Clock::time_point now) {
        while (true) {
            sockaddr_in peer{};
            socklen_t peer_len = sizeof(peer);
            int fd = accept(
                listen_fd, reinterpret_cast<sockaddr*>(&peer), &peer_len);
            if (fd < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (clients.size() >= kMaxClients
                    || !set_nonblocking_cloexec(fd)) {
                close(fd);
                continue;
            }
            const int one = 1;
            static_cast<void>(setsockopt(
                fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)));
            static_cast<void>(setsockopt(
                fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)));
            const int sndbuf = kClientSendBufferBytes;
            static_cast<void>(setsockopt(
                fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf)));

            Client client;
            client.fd = fd;
            client.created_at = now;
            client.last_progress = now;
            clients.push_back(std::move(client));
        }
    }

    void dispatch_published(
            std::vector<Client>& clients, Clock::time_point now) {
        std::deque<PublishedChunk> batch;
        {
            std::lock_guard<std::mutex> lock(publish_mutex);
            if (incoming.empty()) {
                return;
            }
            batch.swap(incoming);
            incoming_bytes = 0;
        }
        if (clients.empty()) {
            return;
        }
        for (const auto& chunk : batch) {
            for (auto& client : clients) {
                if (client.dead) {
                    continue;
                }
                if (client.state == Client::State::waiting_keyframe) {
                    if (!chunk.keyframe) {
                        continue;
                    }
                    client.state = Client::State::streaming;
                }
                if (client.state == Client::State::streaming) {
                    enqueue_chunk(client, chunk.data, true, now);
                }
            }
        }
        for (auto& client : clients) {
            if (!client.dead && !client.send_queue.empty()) {
                flush_client(client, now);
            }
        }
    }

    static void sweep_clients(
            std::vector<Client>& clients, Clock::time_point now) {
        std::size_t write_index = 0;
        for (std::size_t i = 0; i < clients.size(); ++i) {
            auto& client = clients[i];
            if (!client.dead) {
                if (client.state == Client::State::reading_request
                        && now - client.created_at >= kRequestTimeout) {
                    client.dead = true;
                } else if (!client.send_queue.empty()
                        && now - client.last_progress >= kWriteStallTimeout) {
                    client.dead = true;
                }
            }
            if (client.dead) {
                if (client.fd >= 0) {
                    if (client.graceful_close) {
                        static_cast<void>(shutdown(client.fd, SHUT_WR));
                    }
                    close(client.fd);
                    client.fd = -1;
                }
                continue;
            }
            if (write_index != i) {
                clients[write_index] = std::move(client);
            }
            ++write_index;
        }
        clients.resize(write_index);
    }

    void run() {
        std::vector<Client> clients;
        std::vector<pollfd> fds;

        while (running.load(std::memory_order_acquire)) {
            fds.clear();
            fds.reserve(2U + clients.size());
            fds.push_back(pollfd{wake_fds[0], POLLIN, 0});
            fds.push_back(pollfd{listen_fd, POLLIN, 0});
            for (const auto& client : clients) {
                short events = 0;
                if (client.state == Client::State::reading_request) {
                    events |= POLLIN;
                }
                if (!client.send_queue.empty()) {
                    events |= POLLOUT;
                }
                fds.push_back(pollfd{client.fd, events, 0});
            }

            const int timeout = clients.empty() ? -1 : kPollTimeoutMs;
            const int ready = poll(
                fds.data(), static_cast<nfds_t>(fds.size()), timeout);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }

            if (fds[0].revents & POLLIN) {
                drain_wake_pipe();
            }
            if (!running.load(std::memory_order_acquire)) {
                break;
            }

            const auto now = Clock::now();
            for (std::size_t i = 0; i < clients.size(); ++i) {
                const short revents = fds[2U + i].revents;
                if (revents == 0) {
                    continue;
                }
                auto& client = clients[i];
                if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    client.dead = true;
                    continue;
                }
                if (client.state == Client::State::reading_request
                        && (revents & POLLIN)) {
                    read_client_request(client, now);
                }
                if (!client.dead && !client.send_queue.empty()
                        && (revents & POLLOUT)) {
                    flush_client(client, now);
                }
            }

            if (fds[1].revents & POLLIN) {
                accept_clients(clients, now);
            }

            dispatch_published(clients, now);
            sweep_clients(clients, now);
        }

        for (auto& client : clients) {
            if (client.fd >= 0) {
                close(client.fd);
                client.fd = -1;
            }
        }
    }
};

CastHttp::CastHttp() : impl_(std::make_unique<Impl>()) {}

CastHttp::~CastHttp() = default;

CastHttp::CastHttp(CastHttp&&) noexcept = default;

CastHttp& CastHttp::operator=(CastHttp&&) noexcept = default;

bool CastHttp::start(std::uint16_t port) {
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
    }
    return impl_->start(port);
}

void CastHttp::stop() {
    if (impl_) {
        impl_->stop();
    }
}

std::uint16_t CastHttp::port() const {
    return impl_ ? impl_->port() : 0;
}

void CastHttp::publish(std::vector<std::uint8_t> packets, bool keyframe) {
    if (impl_) {
        impl_->publish(std::move(packets), keyframe);
    }
}

}
