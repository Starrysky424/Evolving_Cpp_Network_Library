
#include "EventLoop.h"

#include "Connection.h"
#include "Event.h"
#include "logger.h"

#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <stdexcept>
#include <system_error>
#include <utility>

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

bool write_eventfd(int fd) {
    const std::uint64_t value = 1;

    while (true) {
        const ssize_t n = ::write(fd, &value, sizeof(value));

        if (n == static_cast<ssize_t>(sizeof(value))) {
            return true;
        }

        if (n == -1 && errno == EINTR) {
            continue;
        }

        // eventfd 计数器已经非零，说明唤醒已经处于 pending 状态。
        if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true;
        }

        return false;
    }
}

}  // namespace

EventLoop::EventLoop(Config& config)
    : socketListener_(config),
      epollPoller_(config.max_events),
      connectionManager_(&epollPoller_, config.recv_buffer_size),
      timer_queue_(this),
      running_(true),
      epoll_timeout_ms_(config.epoll_timeout_ms) {
    // 在其他成员构造完成后再创建 eventfd。
    // 使用局部 RAII，确保构造函数后续操作失败时不泄漏。
    const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    if (fd == -1) {
        throw std::system_error(errno, std::generic_category(), "eventfd");
    }

    FdGuard fd_guard(fd);
    wakeup_fd_ = fd;

    signal(SIGPIPE, SIG_IGN);

    listener_id_ = epollPoller_.add_fd(socketListener_.fd());
    wakeup_id_ = epollPoller_.add_fd(wakeup_fd_);
    timer_id_ = epollPoller_.add_fd(timer_queue_.getTimerFd());

   
    startIdleTimeout();
    fd_guard.release();

    LOG_INFO("TCP server initialized");
}

EventLoop::~EventLoop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        accepting_tasks_ = false;
    }

    running_.store(false, std::memory_order_release);

    if (wakeup_fd_ >= 0) {
        ::close(wakeup_fd_);
        wakeup_fd_ = -1;
    }
}

void EventLoop::accept_new_connection() {
    while (running_.load(std::memory_order_acquire)) {
        const int client_fd = socketListener_.accept();

        if (client_fd == -1) {
            if (errno == EINTR) {
                continue;
            }

            // 非阻塞 accept 队列已经取空。
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }

            LOG_ERROR("accept failed, errno:%d", errno);
            break;
        }

        try {
            connectionManager_.add_connection(client_fd);
        } catch (const std::exception& error) {
            // add_connection 接管 fd 后，注册失败会回滚并关闭 fd。
            LOG_ERROR("add connection failed: %s", error.what());
            continue;
        }

        Connection* client = connectionManager_.get_connection(client_fd);

        if (client == nullptr) {
            connectionManager_.delete_connection(client_fd);
            continue;
        }

        if (decoder_) {
            client->setDecoder(decoder_->clone());
        }

        client->setMessageCallback(message_callback_);

        client->setWriteCallbacks(
            [this, client_fd, client]() {
                if (client->enable_write()) {
                    epollPoller_.modify_fd(client_fd, client->events());
                }
            },
            [this, client_fd, client]() {
                if (client->disable_write()) {
                    epollPoller_.modify_fd(client_fd, client->events());
                }
            });
    }
}

void EventLoop::handle_client_event(int fd, uint32_t revents) {
    Connection* client = connectionManager_.get_connection(fd);

    if (client == nullptr) {
        return;
    }

    // 第一步：读取 socket 上的待处理错误。
    int socket_error = 0;

    if (revents & EPOLLERR) {
        socklen_t length = sizeof(socket_error);

        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &length) == -1) {
            socket_error = errno;
        }

        if (socket_error != 0) {
            LOG_ERROR("Socket error, fd:%d, error:%d", fd, socket_error);
        } else {
            LOG_WARN("EPOLLERR received with SO_ERROR=0, fd:%d", fd);
        }
    }

    // 第二步：优先处理可能已经到达的接收数据。
    const uint32_t read_events = EPOLLIN | EPOLLRDHUP | EPOLLHUP;

    const bool should_read = (revents & read_events) != 0;

    IOEvent io_event = IOEvent::NONE;

    if (should_read) {
        io_event = client->recv_data();

        if (io_event == IOEvent::ERROR || io_event == IOEvent::CLOSE) {
            connectionManager_.delete_connection(fd);
            return;
        }
    }

    // 第三步：错误连接和 HUP 连接不再尝试发送响应。
    // EPOLLRDHUP 不在这里直接关闭连接。
    const bool fatal_error = socket_error != 0;
    const bool hung_up = (revents & EPOLLHUP) != 0;

    if (fatal_error || hung_up) {
        connectionManager_.delete_connection(fd);
        return;
    }

    // 第四步：处理输出数据。
    const bool has_output = client->output_buffer().read_able_bytes() > 0;

    const bool should_write = (revents & EPOLLOUT) != 0 || io_event == IOEvent::DATA ||
                              io_event == IOEvent::PEER_HALF_CLOSE;

    if (should_write && has_output) {
        if (!client->send_data()) {
            connectionManager_.delete_connection(fd);
            return;
        }
    }

    // 第五步：对端发送方向已关闭，且本端响应全部发送完成。
    client = connectionManager_.get_connection(fd);

    if (client == nullptr) {
        return;
    }

    if (client->peer_close() && client->output_buffer().read_able_bytes() == 0) {
        connectionManager_.delete_connection(fd);
        return;
    }
}

void EventLoop::run() {
    loop_thread_id_ = std::this_thread::get_id();

    while (running_.load(std::memory_order_acquire)) {
        const int n = epollPoller_.wait(epoll_timeout_ms_);

        if (n > 0) {
            const auto events = get_events(n);

            for (const auto& event : events) {
                if (!running_.load(std::memory_order_acquire)) {
                    break;
                }

                switch (event.type) {
                    case EventType::NEW_CONNECTION:
                        accept_new_connection();
                        break;

                    case EventType::CLIENT_IO: {
                        // 处理前再次按 ID 验证。
                        // 旧事件即使携带相同 fd，也不能命中新连接。
                        Connection* client =
                            connectionManager_.get_connection_by_id(event.registration_id);

                        if (client == nullptr || client->fd() != event.fd) {
                            break;
                        }

                        handle_client_event(event.fd, event.events);
                        break;
                    }

                    case EventType::TIMER:
                        timer_queue_.handleRead();
                        break;

                    case EventType::WAKEUP: {
                        std::uint64_t value = 0;

                        while (true) {
                            const ssize_t bytes = ::read(wakeup_fd_, &value, sizeof(value));

                            if (bytes == static_cast<ssize_t>(sizeof(value))) {
                                continue;
                            }

                            if (bytes == -1 && errno == EINTR) {
                                continue;
                            }

                            if (bytes == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                                break;
                            }

                            if (bytes == -1) {
                                LOG_ERROR("read eventfd failed, errno:%d", errno);
                            }

                            break;
                        }

                        break;
                    }

                    default:
                        break;
                }
            }
        }

        // 即使 stop 已经被调用，也要执行停止前已接受的任务。
        do_pending_tasks();
    }

    // 退出前再检查一次任务队列。
    do_pending_tasks();
}

std::vector<Event> EventLoop::get_events(int n) {
    std::vector<Event> events;
    events.reserve(static_cast<std::size_t>(n));

    const auto& ready_events = epollPoller_.get_ready_events();

    for (int i = 0; i < n; ++i) {
        const std::uint64_t id = ready_events[i].data.u64;

        const std::uint32_t revents = ready_events[i].events;

        if (id == listener_id_) {
            events.emplace_back(socketListener_.fd(), EventType::NEW_CONNECTION, revents, id);
            continue;
        }

        if (id == timer_id_) {
            events.emplace_back(timer_queue_.getTimerFd(), EventType::TIMER, revents, id);
            continue;
        }

        if (id == wakeup_id_) {
            events.emplace_back(wakeup_fd_, EventType::WAKEUP, revents, id);
            continue;
        }

        const auto fd = epollPoller_.get_fd_by_id(id);

        // 注册项已经被移除，属于迟到事件。
        if (!fd.has_value()) {
            continue;
        }

        events.emplace_back(*fd, EventType::CLIENT_IO, revents, id);
    }

    return events;
}

void EventLoop::set_message_callback(ClientMessageCallback callback) {
    message_callback_ = std::move(callback);
}

TimerQueue::TimerId EventLoop::runAt(std::chrono::steady_clock::time_point when,
                                     TimerQueue::TimerCallback cb) {
    return timer_queue_.addTimer(std::move(cb), when, std::chrono::milliseconds(0));
}

TimerQueue::TimerId EventLoop::runAfter(std::chrono::milliseconds delay,
                                        TimerQueue::TimerCallback cb) {
    return runAt(std::chrono::steady_clock::now() + delay, std::move(cb));
}

TimerQueue::TimerId EventLoop::runEvery(std::chrono::milliseconds interval,
                                        TimerQueue::TimerCallback cb) {
    return timer_queue_.addTimer(std::move(cb), std::chrono::steady_clock::now() + interval,
                                 interval);
}

void EventLoop::startIdleTimeout() {
    runEvery(std::chrono::seconds(5), [this]() {
        const auto now = std::chrono::steady_clock::now();

        const auto timeout = std::chrono::seconds(60);

        std::vector<int> expired_fds;

        connectionManager_.forEachConn([&](Connection* conn) {
            if (now - conn->getLastActiveTime() > timeout) {
                LOG_INFO("[IdleTimeout] fd:%d idle timeout, close", conn->fd());

                expired_fds.push_back(conn->fd());
            }
        });

        for (const int fd : expired_fds) {
            connectionManager_.delete_connection(fd);
        }
    });
}

void EventLoop::wakeup() {
    if (wakeup_fd_ < 0) {
        return;
    }

    if (!write_eventfd(wakeup_fd_)) {
        LOG_ERROR("write eventfd failed, errno:%d", errno);
    }
}

bool EventLoop::queueInLoop(std::function<void()> cb) {
    if (!cb) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!accepting_tasks_) {
            return false;
        }

        tasks_.push_back(std::move(cb));
    }

    wakeup();
    return true;
}

bool EventLoop::runInLoop(std::function<void()> cb) {
    if (!cb) {
        return false;
    }

    if (std::this_thread::get_id() == loop_thread_id_ && running_.load(std::memory_order_acquire)) {
        cb();
        return true;
    }

    return queueInLoop(std::move(cb));
}

void EventLoop::do_pending_tasks() {
    std::vector<std::function<void()>> local_tasks;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        local_tasks.swap(tasks_);
    }

    for (auto& task : local_tasks) {
        try {
            task();
        } catch (const std::exception& error) {
            LOG_ERROR("EventLoop task exception: %s", error.what());
        } catch (...) {
            LOG_ERROR("EventLoop task unknown exception");
        }
    }
}

void EventLoop::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);

        // 先关闭任务接收入口。
        accepting_tasks_ = false;

        running_.store(false, std::memory_order_release);
    }

    // 唤醒可能阻塞在 epoll_wait 的 Loop 线程。
    wakeup();
}

void EventLoop::setDecoder(std::unique_ptr<FrameDecoder> decoder) {
    decoder_ = std::move(decoder);
}

void EventLoop::cancelTimer(TimerQueue::TimerId timerId) {
    timer_queue_.cancel(timerId);
}
