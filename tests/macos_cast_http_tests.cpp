#include "../apps/show_host_macos/cast/cast_http.hpp"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void expect(bool value, const char* message) {
    if (value) return;
    std::cerr << message << '\n';
    std::exit(1);
}

class Client {
    int fd_ = socket(AF_INET, SOCK_STREAM, 0);

public:
    Client(std::uint16_t port, std::string_view request) {
        expect(fd_ >= 0, "socket failed");
        const timeval timeout{3, 0};
        expect(setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0,
            "failed to set response timeout");
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_port = htons(port);
        endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        expect(connect(fd_, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) == 0,
            "loopback connection failed");
        while (!request.empty()) {
            const auto sent = send(fd_, request.data(), request.size(), 0);
            if (sent < 0 && errno == EINTR) continue;
            expect(sent > 0, "request write failed");
            request.remove_prefix(static_cast<std::size_t>(sent));
        }
    }
    ~Client() { close(fd_); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    std::string headers() const {
        std::string result;
        while (!result.ends_with("\r\n\r\n")) {
            expect(result.size() < 8192, "missing response header terminator");
            result += read(1);
        }
        return result;
    }

    std::string read(std::size_t size) const {
        std::string result(size, '\0');
        for (std::size_t pos = 0; pos < size;) {
            const auto n = recv(fd_, result.data() + pos, size - pos, 0);
            if (n < 0 && errno == EINTR) continue;
            expect(n > 0, "stream timed out or closed before the expected data");
            pos += static_cast<std::size_t>(n);
        }
        return result;
    }

    void expect_eof() const {
        char byte{};
        expect(recv(fd_, &byte, 1, 0) == 0, "expected EOF, got bytes or a socket error");
    }
};

constexpr auto get = "GET /cast/stage.ts HTTP/1.1\r\nHost: localhost\r\n\r\n";

void check_ok(const Client& client) {
    const auto headers = client.headers();
    expect(headers.starts_with("HTTP/1.1 200 OK\r\n") &&
        headers.find("Content-Type: video/MP2T\r\n") != std::string::npos,
        "wrong status or stream type");
}

std::vector<std::uint8_t> packet(char id) {
    std::vector<std::uint8_t> bytes(188, static_cast<std::uint8_t>(id));
    bytes[0] = 0x47;
    return bytes;
}

void expect_packet(const Client& client, char id) {
    const auto bytes = packet(id);
    expect(client.read(bytes.size()) == std::string(bytes.begin(), bytes.end()),
        "unexpected packet or stream did not start at a keyframe");
}

}  // namespace

int main() {
    kirakara::show::macos::CastHttp server;
    expect(server.start() && server.port(), "failed to bind ephemeral port");
    const auto port = server.port();
    {
        Client head(port, "HEAD /cast/stage.ts HTTP/1.1\r\nHost: localhost\r\n\r\n");
        check_ok(head);
        head.expect_eof();
        Client missing(port, "GET /other HTTP/1.1\r\nHost: localhost\r\n\r\n");
        expect(missing.headers().starts_with("HTTP/1.1 404 "), "unknown path accepted");
        missing.expect_eof();
    }
    Client survivor(port, get);
    check_ok(survivor);
    server.publish(packet('a'), false);
    server.publish(packet('b'), true);
    expect_packet(survivor, 'b');
    {
        Client second(port, get);
        check_ok(second);
        server.publish(packet('c'), false);
        server.publish(packet('d'), true);
        expect_packet(second, 'd');
        expect_packet(survivor, 'c');
        expect_packet(survivor, 'd');
    }
    server.publish(packet('e'), false);
    expect_packet(survivor, 'e');
    server.stop();
    expect(server.port() == 0, "stop retained the bound port");
    survivor.expect_eof();
    server.stop();
    server.publish(packet('f'), true);
    expect(server.start(port) && server.port() == port, "same-port restart failed");
    Client restarted(port, get);
    check_ok(restarted);
    server.publish(packet('g'), true);
    expect_packet(restarted, 'g');
    server.stop();
    restarted.expect_eof();
}
