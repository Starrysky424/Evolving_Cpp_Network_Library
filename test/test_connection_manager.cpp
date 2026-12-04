
#include "ConnectionManager.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <iostream>
#include <system_error>

int main() {
    EpollPoller poller(128);
    ConnectionManager manager(&poller, 4096);

    int sockets1[2];
    int sockets2[2];

    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets1) == 0);
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets2) == 0);

    const int fd1 = sockets1[0];
    const int fd2 = sockets2[0];

    manager.add_connection(fd1);
    manager.add_connection(fd2);

    assert(manager.has_connection(fd1));
    assert(manager.has_connection(fd2));

    const auto old_id = manager.get_connection_id(fd1);
    assert(old_id.has_value());

    assert(manager.get_connection_by_id(*old_id) == manager.get_connection(fd1));

    manager.delete_connection(fd1);

    assert(!manager.has_connection(fd1));
    assert(!poller.has_fd(fd1));
    assert(manager.get_connection_by_id(*old_id) == nullptr);

    // 将一个新 socket 强制放到旧 fd 上，模拟 fd 数值复用。
    int replacement[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, replacement) == 0);

    if (replacement[0] != fd1) {
        assert(::dup2(replacement[0], fd1) == fd1);
        ::close(replacement[0]);
    }

    manager.add_connection(fd1);

    const auto new_id = manager.get_connection_id(fd1);
    assert(new_id.has_value());

    assert(*new_id != *old_id);
    assert(manager.get_connection_by_id(*old_id) == nullptr);
    assert(manager.get_connection_by_id(*new_id) == manager.get_connection(fd1));

    // fd2 仍然正常存在。
    assert(manager.has_connection(fd2));
    assert(manager.get_connection(fd2) != nullptr);

    manager.delete_connection(fd1);
    manager.delete_connection(fd2);

    ::close(replacement[1]);
    ::close(sockets1[1]);
    ::close(sockets2[1]);

    // 注册失败必须回滚 Connection。
    int invalid_sockets[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, invalid_sockets) == 0);

    const int invalid_fd = invalid_sockets[0];
    ::close(invalid_fd);

    bool registration_failed = false;

    try {
        manager.add_connection(invalid_fd);
    } catch (const std::system_error& error) {
        registration_failed = true;
        assert(error.code().value() == EBADF);
    }

    assert(registration_failed);
    assert(!manager.has_connection(invalid_fd));
    assert(!poller.has_fd(invalid_fd));

    ::close(invalid_sockets[1]);

    std::cout << "ConnectionManager tests passed.\n";
    return 0;
}
