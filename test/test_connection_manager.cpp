
#include "ConnectionManager.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <iostream>
#include <system_error>

int main() {
    EpollPoller poller(4096);
    ConnectionManager manager(&poller, 4096);

    int sockets1[2];
    int sockets2[2];

    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets1) == 0);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets2) == 0);

    int fd1 = sockets1[0];
    int fd2 = sockets2[0];

    // 1. 初始状态
    assert(!manager.has_connection(fd1));
    assert(manager.get_connection(fd1) == nullptr);

    // 2. 添加连接
    manager.add_connection(fd1);

    assert(manager.has_connection(fd1));
    assert(manager.get_connection(fd1) != nullptr);
    assert(poller.has_fd(fd1));

    // 3. 添加另一个连接
    manager.add_connection(fd2);

    assert(manager.has_connection(fd1));
    assert(manager.has_connection(fd2));

    assert(manager.get_connection(fd1) != nullptr);
    assert(manager.get_connection(fd2) != nullptr);

    // 4. 删除一个连接
    manager.delete_connection(fd1);

    assert(!manager.has_connection(fd1));
    assert(manager.get_connection(fd1) == nullptr);
    assert(!poller.has_fd(fd1));

    // 另一个连接不受影响
    assert(manager.has_connection(fd2));
    assert(manager.get_connection(fd2) != nullptr);
    assert(poller.has_fd(fd2));

    // 5. 删除不存在的连接
    manager.delete_connection(999);

    assert(manager.has_connection(fd2));

    // 6. epoll 注册失败时，必须回滚 Connection。
    int invalid_sockets[2];

    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, invalid_sockets) == 0);

    int invalid_fd = invalid_sockets[0];

    close(invalid_fd);

    bool registration_failed = false;

    try {
        manager.add_connection(invalid_fd);
    } catch (const std::system_error& error) {
        registration_failed = true;
        assert(error.code().value() == EBADF);
    }

    assert(registration_failed);
    assert(!manager.has_connection(invalid_fd));
    assert(manager.get_connection(invalid_fd) == nullptr);
    assert(!poller.has_fd(invalid_fd));

    close(invalid_sockets[1]);

    // 7. 清理另一条连接的对端。
    close(sockets1[1]);
    close(sockets2[1]);

    std::cout << "ConnectionManager tests passed.\n";

    return 0;
}
