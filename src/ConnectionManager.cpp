
#include "ConnectionManager.h"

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

    // 先从 Poller 移除，再销毁 Connection。
    poller_->remove_fd(fd);

    connections_.erase(it);
}

Connection* ConnectionManager::get_connection(int fd) {
    const auto it = connections_.find(fd);

    if (it == connections_.end()) {
        return nullptr;
    }

    return it->second.get();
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
    for (auto& pair : connections_) {
        if (pair.second) {
            callback(pair.second.get());
        }
    }
}
