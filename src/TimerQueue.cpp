#include "TimerQueue.h"

#include "logger.h"

#include <sys/timerfd.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

TimerQueue::TimerQueue(EventLoop* /*loop*/) : timerfd_(createTimerfd()) {}

TimerQueue::~TimerQueue() {
    if (timerfd_ >= 0) {
        ::close(timerfd_);
        timerfd_ = -1;
    }
}

TimerQueue::TimerId TimerQueue::addTimer(TimerCallback cb,
                                         std::chrono::steady_clock::time_point when,
                                         std::chrono::milliseconds interval) {
    if (!cb) {
        throw std::invalid_argument("TimerQueue requires a valid callback");
    }

    if (interval.count() < 0) {
        throw std::invalid_argument("TimerQueue interval cannot be negative");
    }

    if (next_sequence_ == std::numeric_limits<std::int64_t>::max()) {
        throw std::overflow_error("TimerQueue timer ID exhausted");
    }

    const TimerId id{next_sequence_};

    Timer timer{id, when, std::move(cb), interval};

    const bool earliest = heap_.empty() || when < heap_.top().when;

    active_timers_.insert(id.sequence);

    try {
        heap_.push(std::move(timer));
    } catch (...) {
        active_timers_.erase(id.sequence);
        throw;
    }

    ++next_sequence_;

    if (earliest) {
        resetTimerfd(when);
    }

    return id;
}

void TimerQueue::cancel(TimerId timer_id) {
    if (timer_id.sequence <= 0) {
        return;
    }

    if (active_timers_.find(timer_id.sequence) == active_timers_.end()) {
        return;
    }

    cancelled_timers_.insert(timer_id.sequence);

    // 如果取消的是堆顶定时器，
    // 需要立即清理并重新设置 timerfd。
    if (!heap_.empty() && heap_.top().id.sequence == timer_id.sequence) {
        discardCancelledTimers();

        if (heap_.empty()) {
            disarmTimerfd();
        } else {
            resetTimerfd(heap_.top().when);
        }
    }
}

void TimerQueue::clear() {
    heap_ = TimerHeap{};

    active_timers_.clear();
    cancelled_timers_.clear();

    disarmTimerfd();
}

int TimerQueue::getTimerFd() const noexcept {
    return timerfd_;
}

void TimerQueue::handleRead() {
    std::uint64_t expirations = 0;

    // 读取 timerfd。
    // EINTR 重试，EAGAIN 表示当前没有待处理的超时通知。
    while (true) {
        const ssize_t n = ::read(timerfd_, &expirations, sizeof(expirations));

        if (n == static_cast<ssize_t>(sizeof(expirations))) {
            break;
        }

        if (n == -1 && errno == EINTR) {
            continue;
        }

        if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        }

        if (n == -1) {
            throw std::system_error(errno, std::generic_category(), "read(timerfd)");
        }

        throw std::runtime_error("read(timerfd): unexpected read size");
    }

    discardCancelledTimers();

    while (!heap_.empty() && heap_.top().when <= std::chrono::steady_clock::now()) {
        Timer timer = heap_.top();
        heap_.pop();

        // 跳过已经取消的定时器。
        if (cancelled_timers_.erase(timer.id.sequence) != 0) {
            active_timers_.erase(timer.id.sequence);

            discardCancelledTimers();
            continue;
        }

        const bool repeating = timer.interval.count() > 0;

        if (!repeating) {
            // 一次性定时器在回调执行期间不再处于 active 状态。
            active_timers_.erase(timer.id.sequence);
        }

        try {
            timer.cb();
        } catch (const std::exception& error) {
            LOG_ERROR("Timer callback exception: %s", error.what());
        } catch (...) {
            LOG_ERROR("Timer callback threw an unknown exception");
        }

        if (repeating) {
            // 允许周期性定时器在自己的回调中取消自己。
            if (cancelled_timers_.erase(timer.id.sequence) != 0 ||
                active_timers_.find(timer.id.sequence) == active_timers_.end()) {
                active_timers_.erase(timer.id.sequence);

            } else {
                // 使用固定周期调度。
                // 如果 EventLoop 延迟执行，则跳过已经错过的周期，
                // 避免恢复运行时产生大量连续回调。
                timer.when += timer.interval;

                const auto now = std::chrono::steady_clock::now();

                if (timer.when <= now) {
                    const auto missed = (now - timer.when) / timer.interval + 1;

                    timer.when += timer.interval * missed;
                }

                heap_.push(std::move(timer));
            }
        }

        discardCancelledTimers();
    }

    if (heap_.empty()) {
        disarmTimerfd();
    } else {
        resetTimerfd(heap_.top().when);
    }
}

int TimerQueue::createTimerfd() {
    const int fd = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

    if (fd == -1) {
        throw std::system_error(errno, std::generic_category(), "timerfd_create");
    }

    return fd;
}

void TimerQueue::resetTimerfd(std::chrono::steady_clock::time_point when) {
    auto duration = when - std::chrono::steady_clock::now();

    if (duration <= std::chrono::steady_clock::duration::zero()) {
        duration = std::chrono::nanoseconds(1);
    }

    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(duration);

    const auto nanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(duration - seconds);

    itimerspec spec{};

    spec.it_value.tv_sec = static_cast<time_t>(seconds.count());

    spec.it_value.tv_nsec = static_cast<long>(nanoseconds.count());

    if (::timerfd_settime(timerfd_, 0, &spec, nullptr) == -1) {
        throw std::system_error(errno, std::generic_category(), "timerfd_settime");
    }
}

void TimerQueue::disarmTimerfd() {
    const itimerspec spec{};

    if (::timerfd_settime(timerfd_, 0, &spec, nullptr) == -1) {
        throw std::system_error(errno, std::generic_category(), "timerfd_settime(disarm)");
    }
}

void TimerQueue::discardCancelledTimers() {
    while (!heap_.empty()) {
        const auto id = heap_.top().id.sequence;

        if (cancelled_timers_.erase(id) == 0) {
            break;
        }

        active_timers_.erase(id);
        heap_.pop();
    }
}