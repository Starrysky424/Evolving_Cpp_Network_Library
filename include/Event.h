#pragma once

#include <cstdint>

enum class EventType { NEW_CONNECTION, READ, WRITE, TIMER, WAKEUP, CLOSE, CLIENT_IO };

struct Event {
    int fd;
    EventType type;
    uint32_t events;

    Event(int fd, EventType type, uint32_t events = 0) : fd(fd), type(type), events(events) {}
};