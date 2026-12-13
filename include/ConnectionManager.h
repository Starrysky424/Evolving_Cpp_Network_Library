#pragma once

#include "Connection.h"
#include "EpollPoller.h"

#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>

class ConnectionManager {
public:
    using ConnectionId = EpollPoller::RegistrationId;

    explicit ConnectionManager(EpollPoller* poller, int recv_buffer_size);

    void add_connection(int fd);

    void delete_connection(int fd);

    // 关闭并释放所有连接，同时触发关闭通知。
    void clear() noexcept;

    Connection* get_connection(int fd);

    Connection* get_connection_by_id(ConnectionId id);

    std::optional<ConnectionId> get_connection_id(int fd) const;

    bool has_connection(int fd) const;

    void forEachConn(const std::function<void(Connection*)>& callback);

private:
    std::unordered_map<int, std::unique_ptr<Connection>> connections_;

    int recv_buffer_size_;

    EpollPoller* poller_;
};