#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <iostream>
#include <system_error>

#include "me/session.hpp"

namespace {
volatile std::sig_atomic_t stopping = 0;
void stop(int) {
    stopping = 1;
}

int checked(int result, const char* what) {
    if (result < 0) throw std::system_error(errno, std::generic_category(), what);
    return result;
}

struct Socket {
    explicit Socket(int handle) : fd(handle) {}
    ~Socket() { ::close(fd); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    int fd;
};

struct Disconnected {};

bool readable(int fd) {
    pollfd p{fd, POLLIN, 0};
    const auto result = poll(&p, 1, 100);
    if (result < 0 && errno == EINTR) return false;
    return checked(result, "poll") > 0;
}

void send_all(int fd, std::string_view bytes) {
    while (!bytes.empty() && !stopping) {
        const auto n = send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw Disconnected{};
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
}

void serve(int fd, me::Journal& journal, me::State& state, me::OrderBook& book) {
    timeval limit{3, 0};
    checked(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit), "send timeout");
    me::Session session(journal, state, book, [fd](const std::string& bytes) { send_all(fd, bytes); });
    std::array<char, 4096> data{};
    std::string pending;
    while (!stopping && session.tick(me::Session::Clock::now())) {
        if (!readable(fd)) continue;
        const auto n = recv(fd, data.data(), data.size(), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        pending.append(data.data(), static_cast<std::size_t>(n));
        while (auto frame = me::wire::take_frame(pending)) {
            if (stopping || !session.receive(*frame)) return;
        }
    }
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 2) throw std::runtime_error("usage: fix_gateway PORT (0 selects a free port)");
    const auto port = me::wire::number(argv[1], true);
    if (port > 65535) throw std::runtime_error("invalid port");
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    std::signal(SIGPIPE, SIG_IGN);

    me::Journal journal;
    me::OrderBook book;
    auto state = journal.restore(book);
    Socket listener(checked(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), "socket"));
    int one = 1;
    checked(setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one), "reuseaddr");
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = htons(static_cast<std::uint16_t>(port));
    checked(bind(listener.fd, reinterpret_cast<sockaddr*>(&local), sizeof local), "bind");
    checked(listen(listener.fd, 4), "listen");
    socklen_t size = sizeof local;
    checked(getsockname(listener.fd, reinterpret_cast<sockaddr*>(&local), &size), "getsockname");
    std::cout << "READY 127.0.0.1 " << ntohs(local.sin_port) << " next_in " << state.incoming << " next_out "
              << state.outgoing << " open " << book.open_orders() << std::endl;
    while (!stopping) {
        if (!readable(listener.fd)) continue;
        int fd = accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0 && (errno == EINTR || errno == ECONNABORTED)) continue;
        Socket peer(checked(fd, "accept"));
        try {
            serve(peer.fd, journal, state, book);
        } catch (const Disconnected&) {
            // The peer can request committed reports on its next connection.
        } catch (const me::wire::ProtocolError& error) {
            std::cerr << "closing session: " << error.what() << '\n';
        }
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "gateway stopped: " << error.what() << '\n';
    return 1;
}
