
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <iostream>
#include <thread>

namespace {

constexpr int SERVER_PORT = 8080;
constexpr int ALIVE_CHECK_SECONDS = 10;
constexpr int FINAL_WAIT_SECONDS = 60;

bool wait_for_server_close(int sockfd, int timeout_ms) {
    pollfd pfd{};
    pfd.fd = sockfd;
    pfd.events = POLLIN | POLLHUP;

    int result;

    do {
        result = poll(&pfd, 1, timeout_ms);
    } while (result == -1 && errno == EINTR);

    if (result == -1) {
        perror("poll");
        return false;
    }

    if (result == 0) {
        return false;
    }

    char buffer[1024];

    ssize_t n;

    do {
        n = recv(sockfd, buffer, sizeof(buffer), 0);
    } while (n == -1 && errno == EINTR);

    if (n == 0) {
        return true;
    }

    if (n > 0) {
        std::cerr << "[IdleTimeout] Unexpected data received: " << n << " bytes\n";
    } else {
        perror("recv");
    }

    return false;
}

}  // namespace

int main() {
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);

    if (sockfd == -1) {
        perror("socket");
        return 1;
    }

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(SERVER_PORT);

    if (inet_pton(AF_INET, "127.0.0.1", &server_addr.sin_addr) != 1) {
        std::cerr << "Invalid server address\n";
        close(sockfd);
        return 1;
    }

    if (connect(sockfd, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) == -1) {
        perror("connect");
        close(sockfd);
        return 1;
    }

    std::cout << "[IdleTimeout] Connected.\n";

    // 第一步：确认连接没有被服务端提前关闭。
    std::cout << "[IdleTimeout] Checking connection after 10 seconds...\n";

    pollfd pfd{};
    pfd.fd = sockfd;
    pfd.events = POLLIN | POLLHUP;

    int poll_result;

    do {
        poll_result = poll(&pfd, 1, ALIVE_CHECK_SECONDS * 1000);
    } while (poll_result == -1 && errno == EINTR);

    if (poll_result == -1) {
        perror("poll");
        close(sockfd);
        return 1;
    }

    if (poll_result > 0) {
        std::cerr << "[IdleTimeout] Connection closed or became readable too early\n";
        close(sockfd);
        return 1;
    }

    std::cout << "[IdleTimeout] Connection is still alive.\n";

    // 第二步：继续等待，确认超过服务端空闲超时阈值后连接关闭。
    std::cout << "[IdleTimeout] Waiting for idle timeout...\n";

    constexpr int FINAL_WAIT_MS = FINAL_WAIT_SECONDS * 1000;

    if (!wait_for_server_close(sockfd, FINAL_WAIT_MS)) {
        std::cerr << "[IdleTimeout] Server did not close idle connection\n";
        close(sockfd);
        return 1;
    }

    std::cout << "[IdleTimeout] Server closed idle connection. Passed.\n";

    close(sockfd);
    return 0;
}
