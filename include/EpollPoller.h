
#pragma once

#include <sys/epoll.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

class EpollPoller {
public:
    explicit EpollPoller(int max_events);
    ~EpollPoller();

    EpollPoller(const EpollPoller&) = delete;
    EpollPoller& operator=(const EpollPoller&) = delete;

    EpollPoller(EpollPoller&&) = delete;
    EpollPoller& operator=(EpollPoller&&) = delete;

    // 注册 fd，默认监听可读事件。
    // 重复注册会抛出 std::logic_error。
    void add_fd(int fd, uint32_t events = EPOLLIN);

    // 修改已经注册的 fd 的监听事件。
    // 未注册的 fd 会抛出 std::logic_error。
    void modify_fd(int fd, uint32_t events);

    // 删除 fd。
    // 对未注册 fd 重复删除是安全的。
    void remove_fd(int fd);

    // 等待就绪事件。
    // timeout_ms = -1 表示无限等待。
    int wait(int timeout_ms);

    const std::vector<epoll_event>& get_ready_events() const;

    bool has_fd(int fd) const;

    int epoll_fd() const noexcept;

private:
    int epoll_fd_{-1};

    std::vector<epoll_event> ready_events_;

    // map 中存在 fd，表示该 fd 已经成功注册到 epoll。
    // value 保存当前成功注册的事件掩码。
    std::unordered_map<int, uint32_t> fd_events_;
};
