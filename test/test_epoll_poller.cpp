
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
    // 1. 构造参数检查。
    bool invalid_capacity_thrown = false;

    try {
        EpollPoller invalid_poller(0);
    } catch (const std::invalid_argument&) {
        invalid_capacity_thrown = true;
    }

    assert(invalid_capacity_thrown);

    EpollPoller poller(16);

    // 2. 创建 eventfd。
    int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(fd >= 0);

    // 3. ADD：UNREGISTERED -> REGISTERED。
    poller.add_fd(fd);

    assert(poller.has_fd(fd));

    // 4. 重复 ADD 必须失败，且不能破坏原状态。
    bool duplicate_add_thrown = false;

    try {
        poller.add_fd(fd);
    } catch (const std::logic_error&) {
        duplicate_add_thrown = true;
    }

    assert(duplicate_add_thrown);
    assert(poller.has_fd(fd));

    // 5. MOD：更新事件掩码。
    poller.modify_fd(fd, EPOLLIN | EPOLLET);

    // 重复设置相同事件应该安全返回。
    poller.modify_fd(fd, EPOLLIN | EPOLLET);

    // 6. 验证修改后的事件确实生效。
    const uint64_t value = 1;

    const ssize_t written = ::write(fd, &value, sizeof(value));
    assert(written == static_cast<ssize_t>(sizeof(value)));

    const int ready = poller.wait(1000);
    assert(ready == 1);

    const auto& events = poller.get_ready_events();

    assert(events[0].data.fd == fd);
    assert(events[0].events & EPOLLIN);
    assert(events[0].events & EPOLLET);

    // 清空 eventfd。
    uint64_t received = 0;

    const ssize_t read_bytes = ::read(fd, &received, sizeof(received));

    assert(read_bytes == static_cast<ssize_t>(sizeof(received)));
    assert(received == 1);

    // 7. DEL：REGISTERED -> UNREGISTERED。
    poller.remove_fd(fd);

    assert(!poller.has_fd(fd));

    // 8. MOD 未注册 fd 必须失败。
    bool modify_unregistered_thrown = false;

    try {
        poller.modify_fd(fd, EPOLLIN);
    } catch (const std::logic_error&) {
        modify_unregistered_thrown = true;
    }

    assert(modify_unregistered_thrown);

    // 9. DEL 必须幂等。
    poller.remove_fd(fd);
    poller.remove_fd(fd);

    assert(!poller.has_fd(fd));

    ::close(fd);

    // 10. ADD 失败时，用户态记录必须回滚。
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

    // 11. MOD 失败时，用户态必须保留原注册状态。
    int closed_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    assert(closed_fd >= 0);

    poller.add_fd(closed_fd);
    assert(poller.has_fd(closed_fd));

    // 故意关闭一个仍登记在 Poller 中的 fd，
    // 模拟外部破坏 fd 所有权约定的错误场景。
    ::close(closed_fd);

    bool modify_failed = false;

    try {
        poller.modify_fd(closed_fd, EPOLLOUT);
    } catch (const std::system_error& error) {
        modify_failed = true;
        assert(error.code().value() == EBADF);
    }

    assert(modify_failed);

    // MOD 失败不能擅自删除原来的用户态记录。
    assert(poller.has_fd(closed_fd));

    // 12. DEL 遇到目标 fd 已关闭时，应清理过期记录。
    poller.remove_fd(closed_fd);

    assert(!poller.has_fd(closed_fd));

    // 13. 未注册 fd 的重复 DEL 仍然安全。
    poller.remove_fd(closed_fd);

    std::cout << "EpollPoller tests passed.\n";

    return 0;
}
