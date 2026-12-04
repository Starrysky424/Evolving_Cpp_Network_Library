
#pragma once

#include <sys/epoll.h>

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

class EpollPoller {
public:
    using RegistrationId = std::uint64_t;

    explicit EpollPoller(int max_events);
    ~EpollPoller();

    EpollPoller(const EpollPoller&) = delete;
    EpollPoller& operator=(const EpollPoller&) = delete;
    EpollPoller(EpollPoller&&) = delete;
    EpollPoller& operator=(EpollPoller&&) = delete;

    RegistrationId add_fd(int fd, uint32_t events = EPOLLIN);
    void modify_fd(int fd, uint32_t events);
    void remove_fd(int fd);

    int wait(int timeout_ms);

    const std::vector<epoll_event>& get_ready_events() const;

    bool has_fd(int fd) const;

    std::optional<int> get_fd_by_id(RegistrationId id) const;
    std::optional<RegistrationId> get_id_by_fd(int fd) const;

    int epoll_fd() const noexcept;

private:
    struct Registration {
        uint32_t events;
        RegistrationId id;
    };

    static RegistrationId next_id(RegistrationId current);

private:
    int epoll_fd_{-1};

    std::vector<epoll_event> ready_events_;

    std::unordered_map<int, Registration> fd_registrations_;
    std::unordered_map<RegistrationId, int> id_to_fd_;

    RegistrationId next_registration_id_{1};
};
