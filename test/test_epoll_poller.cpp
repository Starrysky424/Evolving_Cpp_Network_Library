
#include "EpollPoller.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <system_error>

int main() {
    bool invalid_capacity_thrown = false;

    try {
        EpollPoller invalid(0);
    } catch (const std::invalid_argument&) {
        invalid_capacity_thrown = true;
    }

    assert(invalid_capacity_thrown);

    EpollPoller poller(16);

    int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(fd >= 0);

    const auto id = poller.add_fd(fd);

    assert(poller.has_fd(fd));
    assert(poller.get_fd_by_id(id).value() == fd);
    assert(poller.get_id_by_fd(fd).value() == id);

    bool duplicate_add_thrown = false;

    try {
        poller.add_fd(fd);
    } catch (const std::logic_error&) {
        duplicate_add_thrown = true;
    }

    assert(duplicate_add_thrown);
    assert(poller.has_fd(fd));

    poller.modify_fd(fd, EPOLLIN | EPOLLET);

    // 重复设置相同事件不应该产生问题。
    poller.modify_fd(fd, EPOLLIN | EPOLLET);

    const std::uint64_t value = 1;

    assert(::write(fd, &value, sizeof(value)) == static_cast<ssize_t>(sizeof(value)));

    // 第一次等待应该收到可读事件。
    assert(poller.wait(1000) == 1);

    const auto& events = poller.get_ready_events();

    assert(events[0].data.u64 == id);
    assert(events[0].events & EPOLLIN);

    // EPOLLET 是注册模式，不会出现在 epoll_wait 返回的 events 中。
    // 这里通过实际行为验证边缘触发：
    // fd 仍然可读，但没有新的状态边沿，因此不应该重复通知。
    assert(poller.wait(0) == 0);

    std::uint64_t received = 0;

    assert(::read(fd, &received, sizeof(received)) == static_cast<ssize_t>(sizeof(received)));

    assert(received == value);

    poller.remove_fd(fd);

    assert(!poller.has_fd(fd));
    assert(!poller.get_fd_by_id(id).has_value());

    bool modify_unregistered_thrown = false;

    try {
        poller.modify_fd(fd, EPOLLIN);
    } catch (const std::logic_error&) {
        modify_unregistered_thrown = true;
    }

    assert(modify_unregistered_thrown);

    poller.remove_fd(fd);
    poller.remove_fd(fd);

    ::close(fd);

    // 重新使用相同 fd，必须生成不同的注册 ID。
    int new_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(new_fd >= 0);

    if (new_fd != fd) {
        assert(::dup2(new_fd, fd) == fd);
        ::close(new_fd);
        new_fd = fd;
    }

    const auto new_id = poller.add_fd(new_fd);

    assert(new_id != id);
    assert(poller.get_fd_by_id(id) == std::nullopt);
    assert(poller.get_fd_by_id(new_id).value() == new_fd);

    poller.remove_fd(new_fd);
    ::close(new_fd);

    // ADD 失败时必须回滚用户态记录。
    int invalid_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(invalid_fd >= 0);
    ::close(invalid_fd);

    bool add_failed = false;

    try {
        poller.add_fd(invalid_fd);
    } catch (const std::system_error& error) {
        add_failed = true;
        assert(error.code().value() == EBADF);
    }

    assert(add_failed);
    assert(!poller.has_fd(invalid_fd));

    std::cout << "EpollPoller tests passed.\n";
    return 0;
}
