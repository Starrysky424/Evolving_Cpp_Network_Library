#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <queue>
#include <unordered_set>
#include <vector>

class EventLoop;

// TimerQueue 由一个 EventLoop 独占。
// 所有定时器操作必须在所属 EventLoop 线程中执行。
class TimerQueue {
public:
    using TimerCallback = std::function<void()>;

    struct TimerId {
        std::int64_t sequence{0};

        friend bool operator==(TimerId lhs, TimerId rhs) noexcept {
            return lhs.sequence == rhs.sequence;
        }
    };

    explicit TimerQueue(EventLoop* loop);
    ~TimerQueue();

    TimerQueue(const TimerQueue&) = delete;
    TimerQueue& operator=(const TimerQueue&) = delete;

    TimerId addTimer(TimerCallback cb, std::chrono::steady_clock::time_point when,
                     std::chrono::milliseconds interval);

    void cancel(TimerId timer_id);

    // 取消所有定时器，并解除 timerfd 定时。
    // 仅用于 EventLoop 退出清理。
    void clear();

    int getTimerFd() const noexcept;

    void handleRead();

private:
    struct Timer {
        TimerId id;
        std::chrono::steady_clock::time_point when;
        TimerCallback cb;
        std::chrono::milliseconds interval;

        bool operator>(const Timer& rhs) const noexcept {
            if (when != rhs.when) {
                return when > rhs.when;
            }

            return id.sequence > rhs.id.sequence;
        }
    };

    using TimerHeap = std::priority_queue<Timer, std::vector<Timer>, std::greater<Timer>>;

    int createTimerfd();

    void resetTimerfd(std::chrono::steady_clock::time_point when);

    void disarmTimerfd();

    void discardCancelledTimers();

private:
    int timerfd_{-1};

    TimerHeap heap_;

    std::int64_t next_sequence_{1};

    // 当前仍然有效的定时器 ID。
    std::unordered_set<std::int64_t> active_timers_;

    // 已取消但尚未从堆中清理的定时器 ID。
    std::unordered_set<std::int64_t> cancelled_timers_;
};