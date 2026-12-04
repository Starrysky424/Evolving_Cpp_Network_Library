
#include "EpollPoller.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <limits>
#include <stdexcept>
#include <system_error>

namespace {

[[noreturn]] void throw_system_error(const char* operation, int error) {
    throw std::system_error(error, std::generic_category(), operation);
}

bool is_valid_epoll_fd(int fd) {
    if (::fcntl(fd, F_GETFD) != -1) {
        return true;
    }

    const int error = errno;

    if (error == EBADF) {
        return false;
    }

    throw_system_error("fcntl(F_GETFD)", error);
}

}  // namespace

EpollPoller::EpollPoller(int max_events) {
    if (max_events <= 0) {
        throw std::invalid_argument("EpollPoller max_events must be greater than zero");
    }

    ready_events_.resize(static_cast<std::size_t>(max_events));

    epoll_fd_ = ::epoll_create1(EPOLL_CLOEXEC);

    if (epoll_fd_ == -1) {
        throw_system_error("epoll_create1", errno);
    }
}

EpollPoller::~EpollPoller() {
    if (epoll_fd_ >= 0) {
        ::close(epoll_fd_);
        epoll_fd_ = -1;
    }
}

EpollPoller::RegistrationId EpollPoller::next_id(RegistrationId current) {
    if (current == std::numeric_limits<RegistrationId>::max()) {
        throw std::overflow_error("EpollPoller registration ID exhausted");
    }

    return current + 1;
}

EpollPoller::RegistrationId EpollPoller::add_fd(int fd, uint32_t events) {
    if (fd < 0) {
        throw std::invalid_argument("EpollPoller::add_fd: invalid fd");
    }

    if (fd_registrations_.find(fd) != fd_registrations_.end()) {
        throw std::logic_error("EpollPoller::add_fd: fd is already registered");
    }

    const RegistrationId id = next_registration_id_;
    const RegistrationId following_id = next_id(id);

    // 先建立用户态记录。
    auto [fd_it, fd_inserted] = fd_registrations_.try_emplace(fd, Registration{events, id});

    if (!fd_inserted) {
        throw std::logic_error("EpollPoller::add_fd: duplicate fd registration");
    }

    try {
        const auto result = id_to_fd_.try_emplace(id, fd);

        if (!result.second) {
            throw std::logic_error("EpollPoller::add_fd: duplicate registration ID");
        }
    } catch (...) {
        fd_registrations_.erase(fd_it);
        throw;
    }

    epoll_event event{};
    event.events = events;
    event.data.u64 = id;

    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &event) == -1) {
        const int error = errno;

        id_to_fd_.erase(id);
        fd_registrations_.erase(fd_it);

        throw_system_error("epoll_ctl(ADD)", error);
    }

    next_registration_id_ = following_id;

    return id;
}

void EpollPoller::modify_fd(int fd, uint32_t events) {
    if (fd < 0) {
        throw std::invalid_argument("EpollPoller::modify_fd: invalid fd");
    }

    auto it = fd_registrations_.find(fd);

    if (it == fd_registrations_.end()) {
        throw std::logic_error("EpollPoller::modify_fd: fd is not registered");
    }

    if (it->second.events == events) {
        return;
    }

    epoll_event event{};
    event.events = events;
    event.data.u64 = it->second.id;

    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &event) == -1) {
        throw_system_error("epoll_ctl(MOD)", errno);
    }

    // 只有内核修改成功后，才更新用户态状态。
    it->second.events = events;
}

void EpollPoller::remove_fd(int fd) {
    if (fd < 0) {
        return;
    }

    auto it = fd_registrations_.find(fd);

    if (it == fd_registrations_.end()) {
        return;
    }

    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr) == -1) {
        const int error = errno;

        if (error == ENOENT) {
            // 内核中已不存在该注册项。
            id_to_fd_.erase(it->second.id);
            fd_registrations_.erase(it);
            return;
        }

        if (error == EBADF) {
            if (!is_valid_epoll_fd(epoll_fd_)) {
                throw_system_error("epoll_ctl(DEL): epoll fd is invalid", error);
            }

            // epoll fd 有效，目标 fd 已经失效。
            id_to_fd_.erase(it->second.id);
            fd_registrations_.erase(it);
            return;
        }

        // 其他错误保留用户态记录，交给调用方处理。
        throw_system_error("epoll_ctl(DEL)", error);
    }

    id_to_fd_.erase(it->second.id);
    fd_registrations_.erase(it);
}

int EpollPoller::wait(int timeout_ms) {
    if (timeout_ms < -1) {
        throw std::invalid_argument("EpollPoller::wait: timeout must be >= -1");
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
    return fd_registrations_.find(fd) != fd_registrations_.end();
}

std::optional<int> EpollPoller::get_fd_by_id(RegistrationId id) const {
    const auto it = id_to_fd_.find(id);

    if (it == id_to_fd_.end()) {
        return std::nullopt;
    }

    return it->second;
}

std::optional<EpollPoller::RegistrationId> EpollPoller::get_id_by_fd(int fd) const {
    const auto it = fd_registrations_.find(fd);

    if (it == fd_registrations_.end()) {
        return std::nullopt;
    }

    return it->second.id;
}

int EpollPoller::epoll_fd() const noexcept {
    return epoll_fd_;
}
