
#pragma once
#include "Config.h"
#include "ConnectionManager.h"
#include "EpollPoller.h"
#include "Event.h"
#include "SocketListener.h"
#include "TimerQueue.h"
#include "decoder/FrameDecoder.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class EventLoop {
public:
    using ClientMessageCallback = std::function<void(Connection&, const std::string&)>;

    // 连接关闭回调。
    // 使用 RegistrationId 标识一次具体的连接注册，避免 fd 复用问题。
    using ConnectionCloseCallback = Connection::CloseCallback;

    using ClientDecodeErrorCallback = Connection::DecodeErrorCallback;

    enum class State : std::uint8_t { Created, Running, Stopping, Stopped };

    explicit EventLoop(Config& config);
    ~EventLoop();

    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    EventLoop(EventLoop&&) = delete;
    EventLoop& operator=(EventLoop&&) = delete;

    void run();

    // 只能在 run() 启动之前配置。
    void set_message_callback(ClientMessageCallback callback);

    // 设置连接关闭回调，只能在 run() 启动之前调用。
    void set_connection_close_callback(ConnectionCloseCallback callback);

    // 设置解码错误回调，只能在 run() 启动之前调用。
    void set_decode_error_callback(ClientDecodeErrorCallback callback);

    void setDecoder(std::unique_ptr<FrameDecoder> decoder);

    // 跨线程任务投递。
    bool queueInLoop(std::function<void()> cb);

    // 当前属于 Loop 线程时直接执行，否则投递任务。
    bool runInLoop(std::function<void()> cb);

    // 幂等停止请求，不负责等待线程退出。
    void stop();

    bool isInLoopThread() const;
    bool isRunning() const noexcept;
    bool isStopped() const noexcept;

    TimerQueue::TimerId runAt(std::chrono::steady_clock::time_point when,
                              TimerQueue::TimerCallback cb);

    TimerQueue::TimerId runAfter(std::chrono::milliseconds delay, TimerQueue::TimerCallback cb);

    TimerQueue::TimerId runEvery(std::chrono::milliseconds interval, TimerQueue::TimerCallback cb);

    void cancelTimer(TimerQueue::TimerId timerId);
    // 只能在所属 EventLoop 线程调用。
    // 根据当前 fd 查询本次连接注册身份。
    std::optional<std::uint64_t> getConnectionRegistrationId(int fd);

    // 只能在所属 EventLoop 线程调用。
    // 按 RegistrationId 发送，并限制网络输出 Buffer 的最大待发送字节数。
    // 返回 false 表示连接不存在、输出上限超出或发送失败。
    bool sendByRegistrationId(std::uint64_t registration_id, const std::string& data,
                              std::size_t max_output_bytes);

private:
    void accept_new_connection();

    void handle_client_event(int fd, std::uint32_t revents);

    std::vector<Event> get_events(int n);

    void startIdleTimeout();

    void wakeup();

    void handle_wakeup_event();

    void do_pending_tasks();

    void require_timer_thread() const;

private:
    // 每个 EventLoop 拥有自己的监听 socket。
    // 多个监听 socket 通过 SO_REUSEPORT 绑定相同端口。
    SocketListener socketListener_;

    int wakeup_fd_{-1};

    EpollPoller epollPoller_;

    ConnectionManager connectionManager_;

    ClientMessageCallback message_callback_;

    // 新增：连接关闭回调。
    ConnectionCloseCallback connection_close_callback_;

    // 解码错误回调。
    ClientDecodeErrorCallback decode_error_callback_;

    TimerQueue timer_queue_;

    std::uint64_t listener_id_{0};
    std::uint64_t wakeup_id_{0};
    std::uint64_t timer_id_{0};

    // mutex_ 同时保护任务队列和 loop_thread_id_。
    mutable std::mutex mutex_;

    std::thread::id loop_thread_id_;

    std::vector<std::function<void()>> tasks_;

    std::unique_ptr<FrameDecoder> decoder_;

    std::atomic<State> state_{State::Created};
    std::thread::id construction_thread_id_;
    std::atomic<bool> run_active_{false};
    int epoll_timeout_ms_;
};
