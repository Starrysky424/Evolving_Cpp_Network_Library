
#include "EpollPoller.h"

#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <stdexcept>
#include <system_error>

namespace {

[[noreturn]] void throw_system_error(const char* operation, int error) {
    throw std::system_error(error, std::generic_category(), operation);
}

// 判断 Poller 自己持有的 epoll fd 是否仍然有效。
// 不能仅凭 epoll_ctl 返回 EBADF 就认定目标 fd 已关闭，
// 因为 epoll fd 本身无效也会产生 EBADF。
bool is_valid_epoll_fd(int epoll_fd) {
    if (::fcntl(epoll_fd, F_GETFD) != -1) {
        return true;
    }

    const int error = errno;

    if (error == EBADF) {
        return false;
    }

    throw_system_error("fcntl(F_GETFD) on epoll fd", error);
}

}  // namespace

EpollPoller::EpollPoller(int max_events) {
    if (max_events <= 0) {
        throw std::invalid_argument("EpollPoller max_events must be greater than zero");
    }

    // 先分配用户态缓冲区，避免分配失败时泄漏 epoll fd。
    ready_events_.resize(static_cast<std::size_t>(max_events));

    epoll_fd_ = ::epoll_create1(EPOLL_CLOEXEC);

    if (epoll_fd_ == -1) {
        throw_system_error("epoll_create1", errno);
    }
}

EpollPoller::~EpollPoller() {
    if (epoll_fd_ != -1) {
        ::close(epoll_fd_);
        epoll_fd_ = -1;
    }
}

void EpollPoller::add_fd(int fd, uint32_t events) {
    if (fd < 0) {
        throw std::invalid_argument("EpollPoller::add_fd received invalid fd");
    }

    // 状态检查：只允许 UNREGISTERED -> REGISTERED。
    if (fd_events_.find(fd) != fd_events_.end()) {
        throw std::logic_error("EpollPoller::add_fd: fd is already registered");
    }

    // 先建立用户态记录。
    // 如果内存分配失败，内核尚未发生任何变化。
    auto [it, inserted] = fd_events_.try_emplace(fd, events);

    if (!inserted) {
        throw std::logic_error("EpollPoller::add_fd: duplicate fd registration");
    }

    epoll_event event{};
    event.events = events;
    event.data.fd = fd;

    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &event) == -1) {
        const int error = errno;

        // ADD 失败，回滚用户态记录。
        fd_events_.erase(it);

        throw_system_error("epoll_ctl(ADD)", error);
    }

    // 成功：内核和用户态均进入 REGISTERED 状态。
}

void EpollPoller::modify_fd(int fd, uint32_t events) {
    if (fd < 0) {
        throw std::invalid_argument("EpollPoller::modify_fd received invalid fd");
    }

    auto it = fd_events_.find(fd);

    // 只允许修改已经注册的 fd。
    if (it == fd_events_.end()) {
        throw std::logic_error("EpollPoller::modify_fd: fd is not registered");
    }

    // 事件掩码没有变化，不需要调用 epoll_ctl。
    if (it->second == events) {
        return;
    }

    epoll_event event{};
    event.events = events;
    event.data.fd = fd;

    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &event) == -1) {
        const int error = errno;

        // MOD 失败时，内核没有完成修改。
        // 用户态保留原来的事件掩码。
        throw_system_error("epoll_ctl(MOD)", error);
    }

    // 只有内核修改成功后，才更新用户态记录。
    it->second = events;
}

void EpollPoller::remove_fd(int fd) {
    if (fd < 0) {
        throw std::invalid_argument("EpollPoller::remove_fd received invalid fd");
    }

    auto it = fd_events_.find(fd);

    // 未注册时 DEL 是幂等操作。
    if (it == fd_events_.end()) {
        return;
    }

    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr) == -1) {
        const int error = errno;

        if (error == ENOENT) {
            // 内核中已经不存在该注册项。
            // 清理用户态记录，使两边重新回到未注册状态。
            fd_events_.erase(it);
            return;
        }

        if (error == EBADF) {
            // EBADF 可能来自 epoll fd，也可能来自目标 fd。
            // 先确认 Poller 自己的 epoll fd 是否有效。
            if (!is_valid_epoll_fd(epoll_fd_)) {
                // Poller 自身已经失效，不能假装 DEL 成功。
                // 保留用户态记录并向上层报告错误。
                throw_system_error("epoll_ctl(DEL): epoll fd is invalid", error);
            }

            // epoll fd 有效，EBADF 来自目标 fd 无效。
            // 目标 fd 已经不可能保留有效的注册关系。
            fd_events_.erase(it);
            return;
        }

        // 其他错误不能假定删除已经完成。
        // 保留用户态记录，交由上层处理。
        throw_system_error("epoll_ctl(DEL)", error);
    }

    // 内核删除成功，清理用户态记录。
    fd_events_.erase(it);
}

int EpollPoller::wait(int timeout_ms) {
    if (timeout_ms < -1) {
        throw std::invalid_argument("EpollPoller::wait timeout must be >= -1");
    }

    int result;

    do {
        result = ::epoll_wait(epoll_fd_, ready_events_.data(),
                              static_cast<int>(ready_events_.size()), timeout_ms);
    } while (result == -1 && errno == EINTR);

    if (result == -1) {
        throw_system_error("epoll_wait", errno);
    }

    return result;
}

const std::vector<epoll_event>& EpollPoller::get_ready_events() const {
    return ready_events_;
}

bool EpollPoller::has_fd(int fd) const {
    return fd_events_.find(fd) != fd_events_.end();
}

int EpollPoller::epoll_fd() const noexcept {
    return epoll_fd_;
}
