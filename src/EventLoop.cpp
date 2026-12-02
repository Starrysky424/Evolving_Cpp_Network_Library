
#include "EventLoop.h"

#include "Connection.h"
#include "Event.h"
#include "logger.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <utility>

EventLoop::EventLoop(Config& config)
    : socketListener_(config),
      wakeup_fd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)),
      timer_queue_(this),
      epollPoller_(config.max_events),
      connectionManager_(&epollPoller_, config.recv_buffer_size),
      running_(true),
      epoll_timeout_ms_(config.epoll_timeout_ms) {
    if (wakeup_fd_ == -1) {
        throw std::system_error(errno, std::generic_category(), "eventfd");
    }

    signal(SIGPIPE, SIG_IGN);

    epollPoller_.add_fd(socketListener_.fd());
    epollPoller_.add_fd(wakeup_fd_);
    epollPoller_.add_fd(timer_queue_.getTimerFd());

    startIdleTimeout();

    LOG_INFO("TCP server initialized");
}

EventLoop::~EventLoop() {
    if (wakeup_fd_ != -1) {
        ::close(wakeup_fd_);
        wakeup_fd_ = -1;
    }
}

void EventLoop::accept_new_connection() {
    while (true) {
        const int client_fd = socketListener_.accept();

        if (client_fd == -1) {
            if (errno == EINTR) {
                continue;
            }

            break;
        }

        connectionManager_.add_connection(client_fd);

        Connection* client = connectionManager_.get_connection(client_fd);

        if (client == nullptr) {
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

    // 1. EPOLLERR 优先处理。
    // SO_ERROR 用于获取 socket 上挂起的异步错误。
    if (revents & EPOLLERR) {
        int socket_error = 0;
        socklen_t length = sizeof(socket_error);

        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &length) == -1) {
            socket_error = errno;
        }

        if (socket_error != 0) {
            LOG_ERROR("Socket error, fd:%d, error:%d", fd, socket_error);
        } else {
            LOG_ERROR("EPOLLERR received, fd:%d", fd);
        }

        connectionManager_.delete_connection(fd);
        return;
    }

    // 2. 先处理读事件及对端半关闭。
    const uint32_t read_events = EPOLLIN | EPOLLRDHUP | EPOLLHUP;

    if (revents & read_events) {
        const IOEvent event = client->recv_data();

        if (event == IOEvent::ERROR || event == IOEvent::CLOSE) {
            connectionManager_.delete_connection(fd);
            return;
        }

        if (event == IOEvent::DATA || event == IOEvent::PEER_HALF_CLOSE) {
            // 先处理消息回调产生的输出。
            if (!client->send_data()) {
                connectionManager_.delete_connection(fd);
                return;
            }

            // 对端已经关闭发送方向，并且响应已发送完毕。
            if (client->peer_close() && client->output_buffer().read_able_bytes() == 0) {
                connectionManager_.delete_connection(fd);
                return;
            }
        }

        // HUP 表示连接已挂断。
        // 尽可能先读取内核中残留的数据，再结束连接。
        if (revents & EPOLLHUP) {
            connectionManager_.delete_connection(fd);
            return;
        }
    }

    // 3. 处理写事件。
    // 重新获取 Connection，避免读处理阶段删除后继续使用旧指针。
    if (revents & EPOLLOUT) {
        client = connectionManager_.get_connection(fd);

        if (client == nullptr) {
            return;
        }

        if (!client->send_data()) {
            connectionManager_.delete_connection(fd);
            return;
        }

        if (client->peer_close() && client->output_buffer().read_able_bytes() == 0) {
            connectionManager_.delete_connection(fd);
            return;
        }
    }
}

void EventLoop::run() {
    loop_thread_id_ = std::this_thread::get_id();

    while (running_) {
        const int n = epollPoller_.wait(epoll_timeout_ms_);

        if (n == 0) {
            continue;
        }

        const auto events = get_events(n);

        for (const auto& event : events) {
            if (!running_) {
                break;
            }

            switch (event.type) {
                case EventType::NEW_CONNECTION:
                    accept_new_connection();
                    break;

                case EventType::CLIENT_IO:
                    handle_client_event(event.fd, event.events);
                    break;

                case EventType::TIMER:
                    timer_queue_.handleRead();
                    break;

                case EventType::WAKEUP: {
                    uint64_t value = 0;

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
                            std::perror("read eventfd");
                        }

                        break;
                    }

                    break;
                }
            }
        }

        // 执行跨线程提交的任务。
        std::vector<std::function<void()>> local_tasks;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            local_tasks.swap(tasks_);
        }

        for (auto& task : local_tasks) {
            task();
        }
    }
}

std::vector<Event> EventLoop::get_events(int n) {
    std::vector<Event> events;

    const auto& ready_events = epollPoller_.get_ready_events();

    for (int i = 0; i < n; ++i) {
        const int fd = ready_events[i].data.fd;
        const uint32_t revents = ready_events[i].events;

        if (fd == socketListener_.fd()) {
            events.emplace_back(fd, EventType::NEW_CONNECTION);
        } else if (fd == timer_queue_.getTimerFd()) {
            events.emplace_back(fd, EventType::TIMER);
        } else if (fd == wakeup_fd_) {
            events.emplace_back(fd, EventType::WAKEUP);
        } else {
            // 一个客户端 fd 只生成一个事件对象，
            // 保留原始事件掩码，由 handle_client_event 决定处理顺序。
            events.emplace_back(fd, EventType::CLIENT_IO, revents);
        }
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

void EventLoop::queueInLoop(std::function<void()> cb) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tasks_.push_back(std::move(cb));
    }

    const uint64_t value = 1;

    const ssize_t n = ::write(wakeup_fd_, &value, sizeof(value));

    if (n == -1 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        std::perror("write eventfd");
    }
}

void EventLoop::runInLoop(std::function<void()> cb) {
    if (std::this_thread::get_id() == loop_thread_id_) {
        cb();
    } else {
        queueInLoop(std::move(cb));
    }
}

void EventLoop::stop() {
    running_ = false;

    const uint64_t value = 1;

    const ssize_t n = ::write(wakeup_fd_, &value, sizeof(value));

    if (n == -1 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        std::perror("write eventfd");
    }
}

void EventLoop::setDecoder(std::unique_ptr<FrameDecoder> decoder) {
    decoder_ = std::move(decoder);
}

void EventLoop::cancelTimer(TimerQueue::TimerId timerId) {
    timer_queue_.cancel(timerId);
}
