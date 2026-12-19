#pragma once

#include "Buffer.h"
#include "IOEvent.h"
#include "decoder/FrameDecoder.h"

#include <sys/epoll.h>

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>

class Connection {
public:
    using RegistrationId = std::uint64_t;

    using MessageCallback = std::function<void(Connection&, const std::string&)>;

    using DecodeErrorCallback = std::function<void(Connection&, const std::exception_ptr&)>;

    using CloseCallback = std::function<void(RegistrationId)>;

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

    void setDecodeErrorCallback(DecodeErrorCallback callback);

    void setCloseCallback(CloseCallback callback);

    // 由 ConnectionManager 调用。
    // 每条连接只允许触发一次。
    void notify_close(RegistrationId registration_id) noexcept;

    void setWriteCallbacks(std::function<void()> enable, std::function<void()> disable);

    void setDecoder(std::unique_ptr<FrameDecoder> decoder);

    bool peer_close() const;

    // 解码失败后不再读取新数据，等待错误响应发送完成后关闭连接。
    bool decodeFailed() const;

    // 网络输出高/低水位与暂停状态。
    void setOutputWatermarks(std::size_t high, std::size_t low);

    std::size_t outputHighWatermark() const;

    std::size_t outputLowWatermark() const;

    bool outputPaused() const;

    void setOutputPaused(bool paused);

private:
    int fd_;

    Buffer input_buffer_;

    uint32_t events_{EPOLLIN | EPOLLRDHUP};

    Buffer output_buffer_;

    std::unique_ptr<FrameDecoder> decoder_;

    CloseCallback close_callback_;

    MessageCallback message_callback_;

    DecodeErrorCallback decode_error_callback_;

    std::chrono::steady_clock::time_point last_active_time_;

    int recv_buffer_size_;

    std::function<void()> enable_write_callback_;

    std::function<void()> disable_write_callback_;

    bool peer_close_{false};

    bool close_notified_{false};

    bool decode_failed_{false};

    std::size_t output_high_watermark_{0};

    std::size_t output_low_watermark_{0};

    bool output_paused_{false};
};