
#include "SocketListener.h"

#include "logger.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <stdexcept>
#include <system_error>
namespace {

class FdGuard {
public:
    explicit FdGuard(int fd) noexcept : fd_(fd) {}

    ~FdGuard() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;

    void release() noexcept { fd_ = -1; }

private:
    int fd_;
};

void throw_system_error(const char* operation, int error) {
    throw std::system_error(error, std::generic_category(), operation);
}

}  // namespace

SocketListener::SocketListener(Config& config) {
    initSocket(config.port, config.backlog);
}

SocketListener::~SocketListener() {
    close();
}

int SocketListener::fd() const noexcept {
    return fd_;
}

void SocketListener::initSocket(int port, int backlog) {
    if (port < 0 || port > 65535) {
        throw std::invalid_argument("SocketListener port must be between 0 and 65535");
    }

    if (backlog <= 0) {
        throw std::invalid_argument("SocketListener backlog must be positive");
    }

    // 创建时直接设置非阻塞和 CLOEXEC。
    const int listen_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);

    if (listen_fd == -1) {
        throw_system_error("socket", errno);
    }

    FdGuard fd_guard(listen_fd);

    int opt = 1;

    if (::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
        throw_system_error("setsockopt(SO_REUSEADDR)", errno);
    }

    // 每个 EventLoop 都创建独立监听 socket，
    // 通过 SO_REUSEPORT 绑定相同 IP 和端口。
    if (::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt)) == -1) {
        throw_system_error("setsockopt(SO_REUSEPORT)", errno);
    }

    sockaddr_in server_addr{};

    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    server_addr.sin_port = htons(static_cast<std::uint16_t>(port));

    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) == -1) {
        throw_system_error("bind", errno);
    }

    if (::listen(listen_fd, backlog) == -1) {
        throw_system_error("listen", errno);
    }

    fd_ = listen_fd;
    fd_guard.release();

    LOG_INFO("Server listening on 0.0.0.0:%d, listen_fd:%d", port, fd_);
}

int SocketListener::accept() {
    sockaddr_in client_addr{};
    socklen_t client_len = sizeof(client_addr);

    // accept4 原子地为客户端 fd 设置非阻塞和 CLOEXEC。
    const int client_fd = ::accept4(fd_, reinterpret_cast<sockaddr*>(&client_addr), &client_len,
                                    SOCK_NONBLOCK | SOCK_CLOEXEC);

    if (client_fd == -1) {
        return -1;
    }

    return client_fd;
}

void SocketListener::close() noexcept {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}
