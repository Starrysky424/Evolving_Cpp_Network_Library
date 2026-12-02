
#include "EpollPoller.h"

#include <sys/epoll.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace {

[[noreturn]] void throw_system_error(const char* operation, int error) {
    throw std::system_error(error, std::generic_category(), operation);
}

}  // namespace

EpollPoller::EpollPoller(int max_events) {
    if (max_events <= 0) {
        throw std::invalid_argument("EpollPoller max_events must be greater than zero");
    }

    epoll_fd_ = epoll_create1(EPOLL_CLOEXEC);

    if (epoll_fd_ == -1) {
        throw_system_error("epoll_create1", errno);
    }

    try {
        ready_events_.resize(static_cast<std::size_t>(max_events));
    } catch (...) {
        ::close(epoll_fd_);
        epoll_fd_ = -1;
        throw;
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

    // 先检查用户态注册状态。
    if (fd_events_.find(fd) != fd_events_.end()) {
        throw std::logic_error("EpollPoller::add_fd: fd is already registered");
    }

    // 先分配用户态记录，保证内存分配失败时不会出现
    // 内核已经注册、用户态却无法记录的情况。
    auto [it, inserted] = fd_events_.try_emplace(fd, events);

    if (!inserted) {
        throw std::logic_error("EpollPoller::add_fd: duplicate fd registration");
    }

    epoll_event event{};
    event.events = events;
    event.data.fd = fd;

    if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &event) == -1) {
        const int error = errno;

        // ADD 失败，回滚用户态状态。
        fd_events_.erase(it);

        throw_system_error("epoll_ctl(ADD)", error);
    }

    // 到这里，内核和用户态均处于 REGISTERED 状态。
}

void EpollPoller::modify_fd(int fd, uint32_t events) {
    if (fd < 0) {
        throw std::invalid_argument("EpollPoller::modify_fd received invalid fd");
    }

    auto it = fd_events_.find(fd);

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

    if (epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &event) == -1) {
        // MOD 失败时保留原有用户态事件掩码。
        const int error = errno;

        throw_system_error("epoll_ctl(MOD)", error);
    }

    // 只有内核修改成功后，才更新用户态状态。
    it->second = events;
}

void EpollPoller::remove_fd(int fd) {
    if (fd < 0) {
        throw std::invalid_argument("EpollPoller::remove_fd received invalid fd");
    }

    auto it = fd_events_.find(fd);

    // DEL 是幂等操作。
    if (it == fd_events_.end()) {
        return;
    }

    if (epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr) == -1) {
        const int error = errno;

        // ENOENT：内核中已经没有该注册项。
        // EBADF：目标 fd 已经无效。
        //
        // 在这两种情况下，用户态注册记录也应该清除。
        if (error == ENOENT || error == EBADF) {
            fd_events_.erase(it);
            return;
        }

        // 其他错误不能假定删除已经完成。
        // 保留用户态状态，交给上层处理。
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
        result = epoll_wait(epoll_fd_, ready_events_.data(), static_cast<int>(ready_events_.size()),
                            timeout_ms);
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
