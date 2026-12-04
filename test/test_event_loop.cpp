
#include "EventLoop.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
    Config config;
    config.max_events = 128;
    config.epoll_timeout_ms = 100;
    config.recv_buffer_size = 4096;

    EventLoop loop(config);

    std::atomic<bool> first_task_executed{false};
    std::atomic<bool> direct_task_executed{false};
    std::atomic<bool> cross_thread_task_executed{false};
    std::atomic<bool> final_task_executed{false};

    assert(loop.queueInLoop([&]() {
        first_task_executed.store(true);

        assert(loop.runInLoop([&]() { direct_task_executed.store(true); }));
    }));

    std::thread loop_thread([&]() { loop.run(); });

    for (int i = 0; i < 100 && !first_task_executed.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    assert(first_task_executed.load());
    assert(direct_task_executed.load());

    assert(loop.runInLoop([&]() { cross_thread_task_executed.store(true); }));

    for (int i = 0; i < 100 && !cross_thread_task_executed.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    assert(cross_thread_task_executed.load());

    // 停止前接受的任务应在退出前执行。
    assert(loop.queueInLoop([&]() { final_task_executed.store(true); }));

    loop.stop();

    // stop 后拒绝新任务。
    assert(!loop.queueInLoop([]() {}));

    loop_thread.join();

    assert(final_task_executed.load());

    std::cout << "EventLoop tests passed.\n";
    return 0;
}
