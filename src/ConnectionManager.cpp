
#include "ConnectionManager.h"

#include <unistd.h>

#include <stdexcept>
#include <utility>

namespace {

//利用 RAII 管理 fd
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

    void release() noexcept 
    { 
        fd_ = -1; 
    }

private:
    int fd_;
};

}  // namespace

ConnectionManager::ConnectionManager(EpollPoller* poller, int recv_buffer_size)
    : recv_buffer_size_(recv_buffer_size), poller_(poller) {
    if (recv_buffer_size_ <= 0) {
        throw std::invalid_argument("ConnectionManager recv_buffer_size must be greater than zero");
    }
}

void ConnectionManager::add_connection(int fd) {
    if (fd < 0) {
        throw std::invalid_argument("ConnectionManager received invalid fd");
    }

    // 重复 fd 表示该描述符已经属于当前管理器。
    // 不得关闭它，否则会破坏现有连接。
    if (connections_.find(fd) != connections_.end()) {
        throw std::logic_error("ConnectionManager: fd is already managed");
    }

    // 从这里开始，ConnectionManager 接管 fd。
    // 如果 Connection 构造失败，guard 负责关闭 fd。
    FdGuard fd_guard(fd);

    auto connection = std::make_unique<Connection>(fd, recv_buffer_size_);

    // Connection 构造成功，fd 所有权转交给 Connection。
    fd_guard.release();

    // 如果 map 插入失败，局部 unique_ptr 自动销毁 Connection。
    auto [it, inserted] = connections_.try_emplace(fd, std::move(connection));

    if (!inserted) {
        throw std::logic_error("ConnectionManager: duplicate connection fd");
    }

    try {
        if (poller_ != nullptr) {
            Connection* conn = it->second.get();
            poller_->add_fd(fd, conn->events());
        }
    } catch (...) {
        // 注册失败，销毁 Connection 并关闭 fd。
        connections_.erase(it);
        throw;
    }
}

void ConnectionManager::delete_connection(int fd) {
    auto it = connections_.find(fd);

    if (it == connections_.end()) {
        return;
    }

    // 先从 epoll 删除，再销毁 Connection。
    if (poller_ != nullptr) {
        poller_->remove_fd(fd);
    }

    connections_.erase(it);
}

Connection* ConnectionManager::get_connection(int fd) {
    auto it = connections_.find(fd);

    if (it == connections_.end()) {
        return nullptr;
    }

    return it->second.get();
}

bool ConnectionManager::has_connection(int fd) const {
    return connections_.find(fd) != connections_.end();
}

void ConnectionManager::forEachConn(const std::function<void(Connection*)>& callback) {
    for (auto& pair : connections_) {
        callback(pair.second.get());
    }
}
