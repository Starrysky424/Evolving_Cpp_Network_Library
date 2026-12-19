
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
#include <cstdint>
#include <exception>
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

        // eventfd 已经存在待处理通知。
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
      epoll_timeout_ms_(config.epoll_timeout_ms) {
    const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    if (fd == -1) {
        throw std::system_error(errno, std::generic_category(), "eventfd");
    }

    FdGuard fd_guard(fd);

    wakeup_fd_ = fd;

    // Connection 使用 MSG_NOSIGNAL，
    // 此处保留进程级 SIGPIPE 忽略策略。
    ::signal(SIGPIPE, SIG_IGN);

    listener_id_ = epollPoller_.add_fd(socketListener_.fd());

    wakeup_id_ = epollPoller_.add_fd(wakeup_fd_);

    timer_id_ = epollPoller_.add_fd(timer_queue_.getTimerFd());

    construction_thread_id_ = std::this_thread::get_id();

    startIdleTimeout();

    fd_guard.release();

    LOG_INFO("EventLoop initialized");
}

EventLoop::~EventLoop() {
    // 必须先 stop()，再由外部 join 工作线程。
    if (run_active_.load(std::memory_order_acquire)) {
        LOG_ERROR("EventLoop destroyed before its run thread exited");

        std::terminate();
    }

    if (wakeup_fd_ >= 0) {
        ::close(wakeup_fd_);
        wakeup_fd_ = -1;
    }
}

bool EventLoop::isInLoopThread() const {
    std::lock_guard<std::mutex> lock(mutex_);

    return loop_thread_id_ == std::this_thread::get_id();
}

bool EventLoop::isRunning() const noexcept {
    return state_.load(std::memory_order_acquire) == State::Running;
}

bool EventLoop::isStopped() const noexcept {
    return state_.load(std::memory_order_acquire) == State::Stopped;
}

void EventLoop::set_message_callback(ClientMessageCallback callback) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_.load(std::memory_order_acquire) != State::Created) {
        throw std::logic_error("message callback must be configured before run()");
    }

    message_callback_ = std::move(callback);
}

// 新增：配置连接关闭回调。
void EventLoop::set_connection_close_callback(ConnectionCloseCallback callback) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_.load(std::memory_order_acquire) != State::Created) {
        throw std::logic_error("connection close callback must be configured before run()");
    }

    connection_close_callback_ = std::move(callback);
}

void EventLoop::set_decode_error_callback(ClientDecodeErrorCallback callback) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_.load(std::memory_order_acquire) != State::Created) {
        throw std::logic_error("decode error callback must be configured before run()");
    }

    decode_error_callback_ = std::move(callback);
}

void EventLoop::set_write_resume_callback(WriteResumeCallback callback) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_.load(std::memory_order_acquire) != State::Created) {
        throw std::logic_error("write resume callback must be configured before run()");
    }

    write_resume_callback_ = std::move(callback);
}

void EventLoop::setDecoder(std::unique_ptr<FrameDecoder> decoder) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_.load(std::memory_order_acquire) != State::Created) {
        throw std::logic_error("decoder must be configured before run()");
    }

    decoder_ = std::move(decoder);
}

void EventLoop::accept_new_connection() {
    while (state_.load(std::memory_order_acquire) == State::Running) {
        const int client_fd = socketListener_.accept();

        if (client_fd == -1) {
            const int error = errno;

            if (error == EINTR || error == ECONNABORTED || error == EPROTO) {
                continue;
            }

            if (error == EAGAIN || error == EWOULDBLOCK) {
                break;
            }

            LOG_ERROR("accept4 failed, errno:%d", error);

            break;
        }

        try {
            connectionManager_.add_connection(client_fd);

        } catch (const std::exception& error) {
            // ConnectionManager 负责注册失败时回滚 fd。
            LOG_ERROR("add connection failed: %s", error.what());

            continue;
        }

        Connection* client = connectionManager_.get_connection(client_fd);

        if (client == nullptr) {
            connectionManager_.delete_connection(client_fd);
            continue;
        }

        // 新增：为新连接安装关闭回调。
        //
        // ConnectionManager 删除连接时会调用 Connection::notify_close()，
        // 最终将该连接的 RegistrationId 通知给 Serving 层。
        //
        // 这里运行在所属 EventLoop 线程中。
        client->setCloseCallback(connection_close_callback_);

        client->setDecodeErrorCallback(decode_error_callback_);

        if (decoder_) {
            client->setDecoder(decoder_->clone());
        }

        client->setMessageCallback(message_callback_);

        // 不捕获裸 Connection*。
        // 回调执行时重新从 ConnectionManager 获取连接。
        client->setWriteCallbacks(
            [this, client_fd]() {
                Connection* conn = connectionManager_.get_connection(client_fd);

                if (conn == nullptr) {
                    return;
                }

                if (conn->enable_write()) {
                    epollPoller_.modify_fd(client_fd, conn->events());
                }
            },
            [this, client_fd]() {
                Connection* conn = connectionManager_.get_connection(client_fd);

                if (conn == nullptr) {
                    return;
                }

                if (conn->disable_write()) {
                    epollPoller_.modify_fd(client_fd, conn->events());
                }
            });
    }
}

void EventLoop::handle_client_event(int fd, std::uint32_t revents) {
    Connection* client = connectionManager_.get_connection(fd);

    if (client == nullptr) {
        return;
    }

    // 1. 获取 socket 错误。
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

    // 2. 优先读取数据。
    const std::uint32_t read_events = EPOLLIN | EPOLLRDHUP | EPOLLHUP;

    const bool should_read = (revents & read_events) != 0;

    IOEvent io_event = IOEvent::NONE;

    if (should_read) {
        io_event = client->recv_data();

        if (io_event == IOEvent::ERROR || io_event == IOEvent::CLOSE) {
            connectionManager_.delete_connection(fd);
            return;
        }
    }

    // 3. 错误连接和 HUP 连接不再发送响应。
    const bool fatal_error = socket_error != 0;

    const bool hung_up = (revents & EPOLLHUP) != 0;

    if (fatal_error || hung_up) {
        connectionManager_.delete_connection(fd);
        return;
    }

    // 4. 处理输出缓冲区。
    const bool has_output = client->output_buffer().read_able_bytes() > 0;

    const bool should_write = (revents & EPOLLOUT) != 0 || io_event == IOEvent::DATA ||
                              io_event == IOEvent::PEER_HALF_CLOSE;

    if (should_write && has_output) {
        if (!client->send_data()) {
            connectionManager_.delete_connection(fd);
            return;
        }
    }

    // 5. 对端半关闭且响应发送完成后关闭连接。
    client = connectionManager_.get_connection(fd);

    if (client == nullptr) {
        return;
    }

    // 输出缓冲从高水位回落到低水位：恢复发送并通知上层。
    bool              resumed        = false;
    std::uint64_t     resume_reg_id  = 0;

    if (client->outputPaused() &&
        client->output_buffer().read_able_bytes() <= client->outputLowWatermark()) {
        client->setOutputPaused(false);
        resumed = true;

        const auto registration_id = connectionManager_.get_connection_id(fd);

        if (registration_id.has_value()) {
            resume_reg_id = *registration_id;
        }
    }

    // 解码错误或对端关闭时，在输出发送完成后关闭连接。
    // 对端关闭（FIN）即视为断开，触发上层取消在途请求。
    const bool drained = client->output_buffer().read_able_bytes() == 0;

    if (drained && (client->decodeFailed() || client->peer_close())) {
        connectionManager_.delete_connection(fd);
        return;
    }

    if (resumed && write_resume_callback_) {
        write_resume_callback_(resume_reg_id);
    }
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

        if (!fd.has_value()) {
            continue;
        }

        events.emplace_back(*fd, EventType::CLIENT_IO, revents, id);
    }

    return events;
}

void EventLoop::handle_wakeup_event() {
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

        } else {
            LOG_ERROR("unexpected eventfd read size:%zd", bytes);
        }

        break;
    }
}

void EventLoop::run() {
    {
        std::lock_guard<std::mutex> lock(mutex_);

        const State current = state_.load(std::memory_order_acquire);

        if (current == State::Created) {
            state_.store(State::Running, std::memory_order_release);

        } else if (current != State::Stopping) {
            throw std::logic_error("EventLoop::run() can only be called once");
        }

        // 在线程 ID 发布前持有同一把锁，
        // 避免其他线程读取到未初始化的 owner ID。
        loop_thread_id_ = std::this_thread::get_id();

        run_active_.store(true, std::memory_order_release);
    }

    try {
        while (state_.load(std::memory_order_acquire) == State::Running) {
            const int n = epollPoller_.wait(epoll_timeout_ms_);

            // stop() 可能在 epoll_wait 期间被其他线程调用。
            if (state_.load(std::memory_order_acquire) != State::Running) {
                break;
            }

            if (n > 0) {
                const auto events = get_events(n);

                for (const auto& event : events) {
                    if (state_.load(std::memory_order_acquire) != State::Running) {
                        break;
                    }

                    switch (event.type) {
                        case EventType::NEW_CONNECTION:
                            accept_new_connection();
                            break;

                        case EventType::CLIENT_IO: {
                            // 通过 registration_id 验证连接身份。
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

                        case EventType::WAKEUP:
                            handle_wakeup_event();
                            break;

                        default:
                            break;
                    }
                }
            }

            // 执行已经接受的任务。
            do_pending_tasks();
        }

    } catch (const std::exception& error) {
        LOG_ERROR("EventLoop terminated by exception: %s", error.what());

        state_.store(State::Stopping, std::memory_order_release);

    } catch (...) {
        LOG_ERROR("EventLoop terminated by unknown exception");

        state_.store(State::Stopping, std::memory_order_release);
    }

    // 停止前已经接受的任务仍然执行。
    do_pending_tasks();

    // 先清理定时器，避免退出阶段再执行定时器回调。
    try {
        timer_queue_.clear();

    } catch (const std::exception& error) {
        LOG_ERROR("EventLoop timer cleanup failed: %s", error.what());

    } catch (...) {
        LOG_ERROR("EventLoop timer cleanup failed with unknown exception");
    }

    // 清理所有客户端连接。
    // ConnectionManager::clear() 会触发每个连接的关闭通知。
    connectionManager_.clear();

    // 最后关闭监听 socket。
    socketListener_.close();

    {
        std::lock_guard<std::mutex> lock(mutex_);

        loop_thread_id_ = std::thread::id{};
    }

    run_active_.store(false, std::memory_order_release);

    state_.store(State::Stopped, std::memory_order_release);

    LOG_INFO("EventLoop stopped");
}

void EventLoop::startIdleTimeout() {
    runEvery(std::chrono::seconds(5), [this]() {
        const auto now = std::chrono::steady_clock::now();

        const auto timeout = std::chrono::seconds(60);

        std::vector<int> expired_fds;

        connectionManager_.forEachConn([&](Connection* conn) {
            if (now - conn->getLastActiveTime() > timeout) {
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

        const State current = state_.load(std::memory_order_acquire);

        if (current != State::Created && current != State::Running) {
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

    if (isInLoopThread()) {
        if (!isRunning()) {
            return false;
        }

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

    // 执行任务时不持有任务队列锁。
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
    bool need_wakeup = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);

        const State current = state_.load(std::memory_order_acquire);

        if (current == State::Created || current == State::Running) {
            state_.store(State::Stopping, std::memory_order_release);

            need_wakeup = true;
        }
    }

    if (need_wakeup) {
        // 唤醒可能阻塞在 epoll_wait 的线程。
        wakeup();
    }
}

void EventLoop::require_timer_thread() const {
    const State current = state_.load(std::memory_order_acquire);

    // 构造阶段允许初始化定时器。
    if (current == State::Created && std::this_thread::get_id() == construction_thread_id_) {
        return;
    }

    // 启动后，TimerQueue 只允许所属 Loop 线程访问。
    if (current == State::Running && isInLoopThread()) {
        return;
    }

    throw std::logic_error("TimerQueue must be accessed from its owning EventLoop thread");
}

TimerQueue::TimerId EventLoop::runAt(std::chrono::steady_clock::time_point when,
                                     TimerQueue::TimerCallback cb) {
    require_timer_thread();

    return timer_queue_.addTimer(std::move(cb), when, std::chrono::milliseconds(0));
}

TimerQueue::TimerId EventLoop::runAfter(std::chrono::milliseconds delay,
                                        TimerQueue::TimerCallback cb) {
    require_timer_thread();

    return runAt(std::chrono::steady_clock::now() + delay, std::move(cb));
}

TimerQueue::TimerId EventLoop::runEvery(std::chrono::milliseconds interval,
                                        TimerQueue::TimerCallback cb) {
    require_timer_thread();

    if (interval.count() <= 0) {
        throw std::invalid_argument("runEvery interval must be positive");
    }

    return timer_queue_.addTimer(std::move(cb), std::chrono::steady_clock::now() + interval,
                                 interval);
}

void EventLoop::cancelTimer(TimerQueue::TimerId timer_id) {
    require_timer_thread();

    timer_queue_.cancel(timer_id);
}

std::optional<std::uint64_t> EventLoop::getConnectionRegistrationId(int fd) {
    if (!isInLoopThread()) {
        throw std::logic_error("getConnectionRegistrationId must run in EventLoop thread");
    }

    return connectionManager_.get_connection_id(fd);
}

EventLoop::SendResult EventLoop::sendByRegistrationId(std::uint64_t registration_id, const std::string& data,
                                                      std::size_t high_watermark, std::size_t low_watermark) {
    if (!isInLoopThread()) {
        throw std::logic_error("sendByRegistrationId must run in EventLoop thread");
    }

    if (high_watermark == 0 || low_watermark == 0 || low_watermark >= high_watermark) {
        return SendResult::Failed;
    }

    Connection* connection = connectionManager_.get_connection_by_id(registration_id);

    if (connection == nullptr) {
        return SendResult::NotFound;
    }

    connection->setOutputWatermarks(high_watermark, low_watermark);

    Buffer& output = connection->output_buffer();

    const std::size_t current_bytes = output.read_able_bytes();

    // 高水位：暂停发送，不关闭连接、不追加数据，等待低水位恢复。
    // 使用减法检查，避免 current_bytes + data.size() 溢出。
    if (connection->outputPaused() || data.size() > high_watermark ||
        current_bytes > high_watermark - data.size()) {
        connection->setOutputPaused(true);
        return SendResult::Backpressure;
    }

    output.add_data(data.data(), data.size());

    // send_data 在数据未发送完时会启用 EPOLLOUT。
    if (!connection->send_data()) {
        const int fd = connection->fd();

        connectionManager_.delete_connection(fd);

        return SendResult::Failed;
    }

    return SendResult::Ok;
}

void EventLoop::closeConnection(std::uint64_t registration_id) {
    if (!isInLoopThread()) {
        throw std::logic_error("closeConnection must run in EventLoop thread");
    }

    Connection* connection = connectionManager_.get_connection_by_id(registration_id);

    if (connection == nullptr) {
        return;
    }

    connectionManager_.delete_connection(connection->fd());
}
