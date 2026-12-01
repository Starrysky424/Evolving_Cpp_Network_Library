
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

int main() {
    constexpr int SERVER_PORT = 8080;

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

    std::cout << "[IdleTimeout] Connected. Waiting for 70 seconds..." << std::endl;

    // 服务端超时阈值为 60 秒，每 5 秒检查一次。
    // 等待 70 秒，确保服务端有机会执行超时清理。
    std::this_thread::sleep_for(std::chrono::seconds(70));

    pollfd pfd{};
    pfd.fd = sockfd;
    pfd.events = POLLIN | POLLHUP;

    int poll_result;

    do {
        poll_result = poll(&pfd, 1, 5000);
    } while (poll_result == -1 && errno == EINTR);

    if (poll_result == -1) {
        perror("poll");
        close(sockfd);
        return 1;
    }

    if (poll_result == 0) {
        std::cerr << "[IdleTimeout] Timeout: server did not close connection" << std::endl;
        close(sockfd);
        return 1;
    }

    char buffer[1024];

    ssize_t n;

    do {
        n = recv(sockfd, buffer, sizeof(buffer), 0);
    } while (n == -1 && errno == EINTR);

    if (n == 0) {
        std::cout << "[IdleTimeout] Server closed idle connection. Passed." << std::endl;
        close(sockfd);
        return 0;
    }

    if (n > 0) {
        std::cerr << "[IdleTimeout] Unexpected data received: " << n << " bytes" << std::endl;
    } else {
        perror("recv");
    }

    close(sockfd);
    return 1;
}
