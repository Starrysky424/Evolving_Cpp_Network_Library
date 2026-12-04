
#pragma once

#include "Config.h"

class SocketListener {
public:
    explicit SocketListener(Config& config);
    ~SocketListener();

    SocketListener(const SocketListener&) = delete;
    SocketListener& operator=(const SocketListener&) = delete;

    SocketListener(SocketListener&&) = delete;
    SocketListener& operator=(SocketListener&&) = delete;

    int fd() const noexcept;

    // 成功返回客户端 fd，失败返回 -1，具体原因通过 errno 获取。
    int accept();

    void close() noexcept;

private:
    void initSocket(int port, int backlog);

private:
    int fd_{-1};
};
