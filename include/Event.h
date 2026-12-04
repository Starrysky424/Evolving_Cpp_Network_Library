
#pragma once

#include <cstdint>

enum class EventType { NEW_CONNECTION, READ, WRITE, TIMER, WAKEUP, CLOSE, CLIENT_IO };

struct Event {
    int fd;
    EventType type;
    uint32_t events;
    std::uint64_t registration_id;

    Event(int fd, EventType type, uint32_t events = 0, std::uint64_t registration_id = 0)
        : fd(fd), type(type), events(events), registration_id(registration_id) {}
};
