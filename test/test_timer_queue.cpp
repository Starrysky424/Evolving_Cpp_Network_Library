
#include "TimerQueue.h"

#include <poll.h>

#include <cassert>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <vector>

namespace {

using namespace std::chrono_literals;

int wait_and_dispatch(TimerQueue& queue, int timeout_ms) {
    pollfd descriptor{};
    descriptor.fd = queue.getTimerFd();
    descriptor.events = POLLIN;

    int result;

    do {
        result = ::poll(&descriptor, 1, timeout_ms);
    } while (result == -1 && errno == EINTR);

    if (result <= 0) {
        return result;
    }

    assert(descriptor.revents & POLLIN);

    queue.handleRead();

    return result;
}

void test_one_shot_timer() {
    TimerQueue queue(nullptr);

    int callback_count = 0;

    queue.addTimer([&callback_count]() { ++callback_count; },
                   std::chrono::steady_clock::now() + 20ms, 0ms);

    assert(wait_and_dispatch(queue, 1000) == 1);
    assert(callback_count == 1);

    std::cout << "[TimerQueue] One-shot timer passed\n";
}

void test_cancel_timer() {
    TimerQueue queue(nullptr);

    int callback_count = 0;

    const auto timer_id = queue.addTimer([&callback_count]() { ++callback_count; },
                                         std::chrono::steady_clock::now() + 30ms, 0ms);

    queue.cancel(timer_id);

    // 取消堆顶定时器后，timerfd 应当解除定时。
    assert(wait_and_dispatch(queue, 100) == 0);

    assert(callback_count == 0);

    std::cout << "[TimerQueue] Cancel timer passed\n";
}

void test_repeating_timer() {
    TimerQueue queue(nullptr);

    int callback_count = 0;

    TimerQueue::TimerId timer_id{};

    timer_id = queue.addTimer(
        [&]() {
            ++callback_count;

            // 第三次触发时取消自己。
            if (callback_count == 3) {
                queue.cancel(timer_id);
            }
        },
        std::chrono::steady_clock::now() + 10ms, 10ms);

    for (int i = 0; i < 3; ++i) {
        assert(wait_and_dispatch(queue, 1000) == 1);
    }

    assert(callback_count == 3);

    // 自取消后不应继续触发。
    assert(wait_and_dispatch(queue, 50) == 0);

    assert(callback_count == 3);

    std::cout << "[TimerQueue] Repeating timer passed\n";
}

void test_timer_order() {
    TimerQueue queue(nullptr);

    std::vector<int> order;

    queue.addTimer([&order]() { order.push_back(2); }, std::chrono::steady_clock::now() + 40ms,
                   0ms);

    queue.addTimer([&order]() { order.push_back(1); }, std::chrono::steady_clock::now() + 10ms,
                   0ms);

    assert(wait_and_dispatch(queue, 1000) == 1);

    assert(order.size() == 1);
    assert(order[0] == 1);

    assert(wait_and_dispatch(queue, 1000) == 1);

    assert(order.size() == 2);
    assert(order[1] == 2);

    std::cout << "[TimerQueue] Timer order passed\n";
}

void test_clear_timers() {
    TimerQueue queue(nullptr);

    int callback_count = 0;

    queue.addTimer([&callback_count]() { ++callback_count; },
                   std::chrono::steady_clock::now() + 30ms, 0ms);

    queue.clear();

    // clear() 后不应该再触发原定时器。
    assert(wait_and_dispatch(queue, 100) == 0);

    assert(callback_count == 0);

    std::cout << "[TimerQueue] Clear timers passed\n";
}

}  // namespace

int main() {
    test_one_shot_timer();
    test_cancel_timer();
    test_repeating_timer();
    test_timer_order();
    test_clear_timers();

    std::cout << "All TimerQueue tests passed.\n";

    return 0;
}
