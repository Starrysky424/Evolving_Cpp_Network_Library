#include "ConnectionManager.h"

#include "logger.h"

#include <unistd.h>

#include <stdexcept>
#include <utility>

namespace {

class FdGuard {
public:
    explicit FdGuard(int fd) noexcept : fd_(fd) {}

    ~FdGuard() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;

    void release() noexcept { fd_ = -1; }

private:
    int fd_;
};

}  // namespace

ConnectionManager::ConnectionManager(EpollPoller* poller, int recv_buffer_size)
    : recv_buffer_size_(recv_buffer_size), poller_(poller) {
    if (recv_buffer_size_ <= 0) {
        throw std::invalid_argument("ConnectionManager recv_buffer_size must be greater than zero");
    }

    if (poller_ == nullptr) {
        throw std::invalid_argument("ConnectionManager requires a valid EpollPoller");
    }
}

void ConnectionManager::add_connection(int fd) {
    if (fd < 0) {
        throw std::invalid_argument("ConnectionManager received invalid fd");
    }

    if (connections_.find(fd) != connections_.end()) {
        throw std::logic_error("ConnectionManager: fd is already managed");
    }

    FdGuard fd_guard(fd);

    auto connection = std::make_unique<Connection>(fd, recv_buffer_size_);

    fd_guard.release();

    auto [it, inserted] = connections_.try_emplace(fd, std::move(connection));

    if (!inserted) {
        throw std::logic_error("ConnectionManager: duplicate connection fd");
    }

    try {
        poller_->add_fd(fd, it->second->events());
    } catch (...) {
        connections_.erase(it);
        throw;
    }
}

void ConnectionManager::delete_connection(int fd) {
    auto it = connections_.find(fd);

    if (it == connections_.end()) {
        return;
    }

    const auto registration_id = poller_->get_id_by_fd(fd);

    if (!registration_id.has_value()) {
        throw std::logic_error("ConnectionManager: missing RegistrationId");
    }

    // 先注销 epoll。
    poller_->remove_fd(fd);

    // 移出容器，但暂时不销毁 Connection。
    auto connection = std::move(it->second);

    connections_.erase(it);

    // 此时 Connection 不再能被 Manager 查到，
    // 但对象仍然存活。
    connection->notify_close(*registration_id);

    // 函数返回时，局部 unique_ptr 自动析构。
    // Connection 析构函数负责关闭 Socket。
}

void ConnectionManager::clear() noexcept {
    while (!connections_.empty()) {
        auto it = connections_.begin();

        const int fd = it->first;

        const auto registration_id = poller_->get_id_by_fd(fd);

        try {
            poller_->remove_fd(fd);
        } catch (const std::exception& error) {
            LOG_ERROR("ConnectionManager shutdown: failed to remove fd %d: %s", fd, error.what());
        } catch (...) {
            LOG_ERROR("ConnectionManager shutdown: failed to remove fd %d", fd);
        }

        auto connection = std::move(it->second);

        connections_.erase(it);

        if (registration_id.has_value()) {
            connection->notify_close(*registration_id);
        } else {
            LOG_ERROR("ConnectionManager shutdown: missing RegistrationId for fd %d", fd);
        }

        // 当前连接在本轮结束时销毁。
    }
}

Connection* ConnectionManager::get_connection(int fd) {
    const auto it = connections_.find(fd);

    return it == connections_.end() ? nullptr : it->second.get();
}

Connection* ConnectionManager::get_connection_by_id(ConnectionId id) {
    const auto fd = poller_->get_fd_by_id(id);

    if (!fd.has_value()) {
        return nullptr;
    }

    const auto it = connections_.find(*fd);

    if (it == connections_.end()) {
        return nullptr;
    }

    const auto current_id = poller_->get_id_by_fd(*fd);

    if (!current_id.has_value() || *current_id != id) {
        return nullptr;
    }

    return it->second.get();
}

std::optional<ConnectionManager::ConnectionId> ConnectionManager::get_connection_id(int fd) const {
    if (connections_.find(fd) == connections_.end()) {
        return std::nullopt;
    }

    return poller_->get_id_by_fd(fd);
}

bool ConnectionManager::has_connection(int fd) const {
    return connections_.find(fd) != connections_.end();
}

void ConnectionManager::forEachConn(const std::function<void(Connection*)>& callback) {
    for (auto& entry : connections_) {
        if (entry.second) {
            callback(entry.second.get());
        }
    }
}