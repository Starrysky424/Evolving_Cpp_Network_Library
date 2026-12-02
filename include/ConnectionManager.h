
#pragma once

#include "Connection.h"
#include "EpollPoller.h"

#include <functional>
#include <memory>
#include <unordered_map>

class ConnectionManager {
public:
    explicit ConnectionManager(EpollPoller* poller, int recv_buffer_size);

    // 成功后 ConnectionManager 接管 fd 所有权。
    // 注册失败时销毁 Connection 并关闭 fd。
    void add_connection(int fd);

    // 删除连接并释放 fd。
    void delete_connection(int fd);

    Connection* get_connection(int fd);

    bool has_connection(int fd) const;

    void forEachConn(const std::function<void(Connection*)>& callback);

private:
    std::unordered_map<int, std::unique_ptr<Connection>> connections_;

    int recv_buffer_size_;
    EpollPoller* poller_;
};
