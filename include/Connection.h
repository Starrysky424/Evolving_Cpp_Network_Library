
#pragma once

#include "Buffer.h"
#include "IOEvent.h"
#include "decoder/FrameDecoder.h"

#include <sys/epoll.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class Connection {
public:
    using MessageCallback = std::function<void(Connection&, const std::string&)>;

    using CloseCallback = std::function<void(int fd)>;

    Connection(int fd, int recv_buffer_size);
    ~Connection();

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    IOEvent recv_data();

    bool send_data();

    int fd() const;

    Buffer& input_buffer();
    Buffer& output_buffer();

    bool decode_message(std::string& message);

    bool enable_write();
    bool disable_write();

    uint32_t events() const;

    std::chrono::steady_clock::time_point getLastActiveTime() const;

    void setMessageCallback(MessageCallback callback);
    void setCloseCallback(CloseCallback callback);

    void setWriteCallbacks(std::function<void()> enable, std::function<void()> disable);

    void setDecoder(std::unique_ptr<FrameDecoder> decoder);

    bool peer_close() const;

private:
    int fd_;

    Buffer input_buffer_;

    // 连接建立后监听可读和对端半关闭事件。
    uint32_t events_{EPOLLIN | EPOLLRDHUP};

    Buffer output_buffer_;

    std::unique_ptr<FrameDecoder> decoder_;

    CloseCallback close_callback_;
    MessageCallback message_callback_;

    std::chrono::steady_clock::time_point last_active_time_;

    int recv_buffer_size_;

    std::function<void()> enable_write_callback_;
    std::function<void()> disable_write_callback_;

    // 表示对端已经关闭发送方向。
    bool peer_close_{false};
};
