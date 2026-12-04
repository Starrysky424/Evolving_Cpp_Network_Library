
#pragma once

#include "Config.h"
#include "ConnectionManager.h"
#include "EpollPoller.h"
#include "Event.h"
#include "SocketListener.h"
#include "TimerQueue.h"
#include "decoder/FrameDecoder.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class EventLoop {
public:
    using ClientMessageCallback = std::function<void(Connection&, const std::string&)>;

    EventLoop(Config& config);
    ~EventLoop();

    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    EventLoop(EventLoop&&) = delete;
    EventLoop& operator=(EventLoop&&) = delete;

    void run();

    void set_message_callback(ClientMessageCallback callback);

    TimerQueue::TimerId runAt(std::chrono::steady_clock::time_point when,
                              TimerQueue::TimerCallback cb);

    TimerQueue::TimerId runAfter(std::chrono::milliseconds delay, TimerQueue::TimerCallback cb);

    TimerQueue::TimerId runEvery(std::chrono::milliseconds interval, TimerQueue::TimerCallback cb);

    // 返回 false 表示 EventLoop 已经停止接收任务。
    bool queueInLoop(std::function<void()> cb);

    bool runInLoop(std::function<void()> cb);

    void stop();

    void setDecoder(std::unique_ptr<FrameDecoder> decoder);

    void cancelTimer(TimerQueue::TimerId timerId);

private:
    void accept_new_connection();

    void handle_client_event(int fd, uint32_t revents);

    std::vector<Event> get_events(int n);

    void startIdleTimeout();

    void wakeup();

    void do_pending_tasks();

private:
    SocketListener socketListener_;

    int wakeup_fd_{-1};

    EpollPoller epollPoller_;
    ConnectionManager connectionManager_;

    ClientMessageCallback message_callback_;

    TimerQueue timer_queue_;

    std::uint64_t listener_id_{0};
    std::uint64_t wakeup_id_{0};
    std::uint64_t timer_id_{0};

    std::thread::id loop_thread_id_;

    std::vector<std::function<void()>> tasks_;
    std::mutex mutex_;

    bool accepting_tasks_{true};

    std::unique_ptr<FrameDecoder> decoder_;

    std::atomic<bool> running_{true};

    int epoll_timeout_ms_;
};
