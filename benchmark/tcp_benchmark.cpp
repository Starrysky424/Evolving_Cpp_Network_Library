
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// 每个请求以该分隔符结束，必须与服务端 DelimiterDecoder 保持一致。
static constexpr char kDelimiter[] = "\r\n\r\n";
static constexpr size_t kDelimiterSize = sizeof(kDelimiter) - 1;

// 单次连接、发送或接收操作的超时时间。
static constexpr int kConnectTimeoutMs = 5000;
static constexpr int kIoTimeoutMs = 5000;

// 一个客户端线程的测试结果。
struct WorkerResult {
    uint64_t completed = 0;

    uint64_t send_errors = 0;
    uint64_t receive_timeouts = 0;
    uint64_t receive_errors = 0;
    uint64_t response_mismatches = 0;

    std::vector<int64_t> latency_us;
};

// 控制所有客户端同时开始。
struct StartGate {
    std::mutex mutex;
    std::condition_variable cv;

    int ready = 0;
    bool start = false;
};

enum class IoResult { SUCCESS, TIMEOUT, ERROR };

static bool set_nonblocking(int fd, bool enabled) {
    int flags = fcntl(fd, F_GETFL, 0);

    if (flags == -1) {
        return false;
    }

    if (enabled) {
        flags |= O_NONBLOCK;
    } else {
        flags &= ~O_NONBLOCK;
    }

    return fcntl(fd, F_SETFL, flags) != -1;
}

// 等待 fd 满足指定事件。
static IoResult wait_fd(int fd, short events, int timeout_ms) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = events;

    while (true) {
        int ret = poll(&pfd, 1, timeout_ms);

        if (ret > 0) {
            if (pfd.revents & POLLNVAL) {
                return IoResult::ERROR;
            }

            if (pfd.revents & (events | POLLERR | POLLHUP)) {
                return IoResult::SUCCESS;
            }

            continue;
        }

        if (ret == 0) {
            return IoResult::TIMEOUT;
        }

        if (errno == EINTR) {
            continue;
        }

        return IoResult::ERROR;
    }
}

// 建立带超时的 TCP 连接。
static int connect_server() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd == -1) {
        return -1;
    }

    if (!set_nonblocking(fd, true)) {
        close(fd);
        return -1;
    }

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(8080);

    if (inet_pton(AF_INET, "127.0.0.1", &server_addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    int ret = connect(fd, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr));

    if (ret == -1 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }

    if (ret == -1) {
        IoResult wait_result = wait_fd(fd, POLLOUT, kConnectTimeoutMs);

        if (wait_result != IoResult::SUCCESS) {
            close(fd);
            return -1;
        }

        int error = 0;
        socklen_t error_len = sizeof(error);

        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_len) == -1 || error != 0) {
            close(fd);
            return -1;
        }
    }

    if (!set_nonblocking(fd, false)) {
        close(fd);
        return -1;
    }

    return fd;
}

// 在指定时间内完整发送数据。
static IoResult send_all(int fd, const char* data, size_t length) {
    size_t sent = 0;

    while (sent < length) {
        IoResult wait_result = wait_fd(fd, POLLOUT, kIoTimeoutMs);

        if (wait_result != IoResult::SUCCESS) {
            return wait_result;
        }

        ssize_t n = send(fd, data + sent, length - sent, MSG_NOSIGNAL);

        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }

        if (n == -1 && errno == EINTR) {
            continue;
        }

        if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }

        return IoResult::ERROR;
    }

    return IoResult::SUCCESS;
}

// 接收一条以 \r\n\r\n 结束的完整消息。
// pending 用于保留当前读取中可能多出来的数据。
static IoResult receive_message(int fd, std::string& pending, std::string& message) {
    while (true) {
        size_t pos = pending.find(kDelimiter);

        if (pos != std::string::npos) {
            size_t message_length = pos + kDelimiterSize;

            message.assign(pending.data(), message_length);

            pending.erase(0, message_length);

            return IoResult::SUCCESS;
        }

        IoResult wait_result = wait_fd(fd, POLLIN, kIoTimeoutMs);

        if (wait_result != IoResult::SUCCESS) {
            return wait_result;
        }

        char buffer[4096];

        ssize_t n = recv(fd, buffer, sizeof(buffer), 0);

        if (n > 0) {
            pending.append(buffer, static_cast<size_t>(n));

            continue;
        }

        if (n == 0) {
            return IoResult::ERROR;
        }

        if (errno == EINTR) {
            continue;
        }

        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
        }

        return IoResult::ERROR;
    }
}

// 一个连接对应一个 worker。
static void worker(int fd, int requests, const std::string& message, StartGate& gate,
                   WorkerResult& result) {
    // 等待所有 worker 准备完成。
    {
        std::unique_lock<std::mutex> lock(gate.mutex);

        ++gate.ready;
        gate.cv.notify_all();

        gate.cv.wait(lock, [&gate] { return gate.start; });
    }

    result.latency_us.reserve(static_cast<size_t>(requests));

    // 每个连接独立维护接收缓冲。
    std::string pending;
    pending.reserve(message.size() * 2);

    for (int i = 0; i < requests; ++i) {
        auto begin = std::chrono::steady_clock::now();

        IoResult send_result = send_all(fd, message.data(), message.size());

        if (send_result != IoResult::SUCCESS) {
            ++result.send_errors;
            break;
        }

        std::string response;

        IoResult receive_result = receive_message(fd, pending, response);

        if (receive_result == IoResult::TIMEOUT) {
            ++result.receive_timeouts;
            break;
        }

        if (receive_result == IoResult::ERROR) {
            ++result.receive_errors;
            break;
        }

        auto end = std::chrono::steady_clock::now();

        if (response != message) {
            ++result.response_mismatches;
            break;
        }

        int64_t latency =
            std::chrono::duration_cast<std::chrono::microseconds>(end - begin).count();

        result.latency_us.push_back(latency);
        ++result.completed;
    }

    close(fd);
}

// 计算百分位延迟。
static int64_t percentile(std::vector<int64_t> values, double p) {
    if (values.empty()) {
        return 0;
    }

    std::sort(values.begin(), values.end());

    size_t index = static_cast<size_t>(p * static_cast<double>(values.size()));

    if (index == 0) {
        index = 1;
    }

    --index;

    if (index >= values.size()) {
        index = values.size() - 1;
    }

    return values[index];
}

static bool parse_positive_int(const char* text, int& value, bool allow_zero = false) {
    if (text == nullptr || *text == '\0') {
        return false;
    }

    errno = 0;

    char* end = nullptr;
    long parsed = std::strtol(text, &end, 10);

    if (errno != 0 || *end != '\0') {
        return false;
    }

    if (parsed > std::numeric_limits<int>::max() || parsed < 0 || (!allow_zero && parsed == 0)) {
        return false;
    }

    value = static_cast<int>(parsed);
    return true;
}

int main(int argc, char* argv[]) {
    if (argc != 4) {
        std::cerr << "Usage: " << argv[0] << " <connections>"
                  << " <requests_per_connection>"
                  << " <payload_size>\n";

        std::cerr << "Example: " << argv[0] << " 100 1000 1024\n";

        return 1;
    }

    int connections = 0;
    int requests_per_connection = 0;
    int payload_size = 0;

    if (!parse_positive_int(argv[1], connections) ||
        !parse_positive_int(argv[2], requests_per_connection) ||
        !parse_positive_int(argv[3], payload_size, true)) {
        std::cerr << "invalid benchmark arguments\n";
        return 1;
    }

    // 防止消息长度计算溢出。
    if (static_cast<size_t>(payload_size) > std::numeric_limits<size_t>::max() - kDelimiterSize) {
        std::cerr << "payload size is too large\n";
        return 1;
    }

    // 服务端使用 DelimiterDecoder("\r\n\r\n")。
    // payload_size 只计算业务 payload，不包含分隔符。
    std::string message(static_cast<size_t>(payload_size), 'A');

    message.append(kDelimiter, kDelimiterSize);

    // 建立全部连接。
    std::vector<int> fds;
    fds.reserve(static_cast<size_t>(connections));

    for (int i = 0; i < connections; ++i) {
        int fd = connect_server();

        if (fd == -1) {
            for (int opened_fd : fds) {
                close(opened_fd);
            }

            std::cerr << "connection failed: " << i << "/" << connections << "\n";

            return 2;
        }

        fds.push_back(fd);
    }

    StartGate gate;

    std::vector<WorkerResult> results(static_cast<size_t>(connections));

    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(connections));

    try {
        for (int i = 0; i < connections; ++i) {
            workers.emplace_back(worker, fds[static_cast<size_t>(i)], requests_per_connection,
                                 std::cref(message), std::ref(gate),
                                 std::ref(results[static_cast<size_t>(i)]));
        }
    } catch (const std::exception& e) {
        {
            std::lock_guard<std::mutex> lock(gate.mutex);
            gate.start = true;
        }

        gate.cv.notify_all();

        for (auto& thread : workers) {
            if (thread.joinable()) {
                thread.join();
            }
        }

        // 尚未交给 worker 的连接由主线程关闭。
        for (size_t i = workers.size(); i < fds.size(); ++i) {
            close(fds[i]);
        }

        std::cerr << "failed to create worker threads: " << e.what() << "\n";

        return 3;
    }

    // 等待全部 worker 就绪。
    {
        std::unique_lock<std::mutex> lock(gate.mutex);

        gate.cv.wait(lock, [&gate, connections] { return gate.ready == connections; });
    }

    auto benchmark_begin = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.start = true;
    }

    gate.cv.notify_all();

    for (auto& thread : workers) {
        thread.join();
    }

    auto benchmark_end = std::chrono::steady_clock::now();

    uint64_t total_completed = 0;
    uint64_t total_send_errors = 0;
    uint64_t total_receive_timeouts = 0;
    uint64_t total_receive_errors = 0;
    uint64_t total_response_mismatches = 0;

    std::vector<int64_t> all_latencies;

    size_t total_requests =
        static_cast<size_t>(connections) * static_cast<size_t>(requests_per_connection);

    all_latencies.reserve(total_requests);

    for (const auto& result : results) {
        total_completed += result.completed;

        total_send_errors += result.send_errors;
        total_receive_timeouts += result.receive_timeouts;
        total_receive_errors += result.receive_errors;
        total_response_mismatches += result.response_mismatches;

        all_latencies.insert(all_latencies.end(), result.latency_us.begin(),
                             result.latency_us.end());
    }

    uint64_t total_errors = total_send_errors + total_receive_timeouts + total_receive_errors +
                            total_response_mismatches;

    double elapsed = std::chrono::duration<double>(benchmark_end - benchmark_begin).count();

    double qps = elapsed > 0.0 ? static_cast<double>(total_completed) / elapsed : 0.0;

    // 这里计算的是业务 payload 吞吐，不包含协议分隔符。
    double throughput_mb = elapsed > 0.0
                               ? static_cast<double>(total_completed) *
                                     static_cast<double>(payload_size) / elapsed / 1024.0 / 1024.0
                               : 0.0;

    int64_t p50 = percentile(all_latencies, 0.50);
    int64_t p95 = percentile(all_latencies, 0.95);
    int64_t p99 = percentile(all_latencies, 0.99);

    std::cout << "\n========== TCP Benchmark ==========\n";

    std::cout << "Protocol            : delimiter (CRLFCRLF)\n";
    std::cout << "Connections         : " << connections << "\n";
    std::cout << "Requests/connection : " << requests_per_connection << "\n";
    std::cout << "Total requests      : " << total_requests << "\n";
    std::cout << "Payload size        : " << payload_size << " bytes\n";
    std::cout << "Wire message size   : " << message.size() << " bytes\n";

    std::cout << "Completed           : " << total_completed << "\n";
    std::cout << "Errors              : " << total_errors << "\n";

    std::cout << "  Send errors       : " << total_send_errors << "\n";
    std::cout << "  Receive timeouts  : " << total_receive_timeouts << "\n";
    std::cout << "  Receive errors    : " << total_receive_errors << "\n";
    std::cout << "  Response mismatch : " << total_response_mismatches << "\n";

    std::cout << "Time                : " << elapsed << " s\n";
    std::cout << "QPS                 : " << qps << "\n";
    std::cout << "Payload throughput  : " << throughput_mb << " MB/s\n";

    std::cout << "P50                 : " << p50 / 1000.0 << " ms\n";
    std::cout << "P95                 : " << p95 / 1000.0 << " ms\n";
    std::cout << "P99                 : " << p99 / 1000.0 << " ms\n";

    bool valid = total_completed == total_requests && total_errors == 0;

    std::cout << "Benchmark status    : " << (valid ? "VALID" : "INVALID") << "\n";

    std::cout << "===================================\n";

    return valid ? 0 : 4;
}
