
#include "Connection.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <utility>
#include <vector>

Connection::Connection(int fd, int recv_buffer_size)
    : fd_(fd),
      last_active_time_(std::chrono::steady_clock::now()),
      recv_buffer_size_(recv_buffer_size) {
    if (fd_ < 0) {
        throw std::invalid_argument("Connection received invalid fd");
    }

    if (recv_buffer_size_ <= 0) {
        throw std::invalid_argument("Connection recv_buffer_size must be greater than zero");
    }
}

Connection::~Connection() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

IOEvent Connection::recv_data() {
    std::vector<char> buffer(static_cast<std::size_t>(recv_buffer_size_));

    bool received = false;

    while (true) {
        const ssize_t len = ::recv(fd_, buffer.data(), buffer.size(), 0);

        if (len > 0) {
            input_buffer_.add_data(buffer.data(), static_cast<std::size_t>(len));

            last_active_time_ = std::chrono::steady_clock::now();
            received = true;
            continue;
        }

        if (len == 0) {
            // 对端关闭发送方向。
            // 不能立即销毁 Connection，因为服务端可能还有响应待发送。
            peer_close_ = true;
            break;
        }

        const int error = errno;

        if (error == EINTR) {
            continue;
        }

        if (error == EAGAIN || error == EWOULDBLOCK) {
            break;
        }

        errno = error;
        std::perror("recv");

        return IOEvent::ERROR;
    }

    // 优先处理已经收到的数据。
    // 即使本轮随后观察到 EOF，也不能丢弃这些数据。
    if (received) {
        if (message_callback_) {
            std::string message;

            try {
                while (decode_message(message)) {
                    message_callback_(*this, message);
                    message.clear();
                }
            } catch (const std::exception& error) {
                std::fprintf(stderr, "Connection(%d) message processing failed: %s\n", fd_,
                             error.what());

                return IOEvent::ERROR;
            } catch (...) {
                std::fprintf(stderr,
                             "Connection(%d) message processing failed: unknown exception\n", fd_);

                return IOEvent::ERROR;
            }
        }

        return IOEvent::DATA;
    }

    // 本次没有新数据，但确认对端已经半关闭。
    // EventLoop 仍然需要尝试发送已经排队的响应。
    if (peer_close_) {
        return IOEvent::PEER_HALF_CLOSE;
    }

    return IOEvent::NONE;
}

bool Connection::send_data() {
    while (output_buffer_.read_able_bytes() > 0) {
        const ssize_t send_n =
            ::send(fd_, output_buffer_.get(), output_buffer_.read_able_bytes(), MSG_NOSIGNAL);

        if (send_n > 0) {
            output_buffer_.fetch(static_cast<std::size_t>(send_n));

            last_active_time_ = std::chrono::steady_clock::now();
            continue;
        }

        if (send_n == -1) {
            const int error = errno;

            if (error == EINTR) {
                continue;
            }

            if (error == EAGAIN || error == EWOULDBLOCK) {
                if (enable_write_callback_) {
                    enable_write_callback_();
                }

                return true;
            }

            errno = error;
            std::perror("send");

            return false;
        }

        // 对非零长度发送请求，返回 0 不应继续空转。
        errno = EPIPE;
        std::perror("send returned zero");

        return false;
    }

    // 只有输出缓冲区真正清空后才关闭 EPOLLOUT。
    if (disable_write_callback_) {
        disable_write_callback_();
    }

    return true;
}

int Connection::fd() const {
    return fd_;
}

Buffer& Connection::input_buffer() {
    return input_buffer_;
}

Buffer& Connection::output_buffer() {
    return output_buffer_;
}

bool Connection::decode_message(std::string& message) {
    if (!decoder_) {
        return false;
    }

    auto result = decoder_->decode(input_buffer_);

    if (!result) {
        return false;
    }

    message = std::move(*result);
    return true;
}

bool Connection::enable_write() {
    if (!(events_ & EPOLLOUT)) {
        events_ |= EPOLLOUT;
        return true;
    }

    return false;
}

bool Connection::disable_write() {
    if (events_ & EPOLLOUT) {
        events_ &= ~EPOLLOUT;
        return true;
    }

    return false;
}

uint32_t Connection::events() const {
    return events_;
}

std::chrono::steady_clock::time_point Connection::getLastActiveTime() const {
    return last_active_time_;
}

void Connection::setMessageCallback(MessageCallback callback) {
    message_callback_ = std::move(callback);
}

void Connection::setCloseCallback(CloseCallback callback) {
    close_callback_ = std::move(callback);
}

void Connection::setWriteCallbacks(std::function<void()> enable, std::function<void()> disable) {
    enable_write_callback_ = std::move(enable);
    disable_write_callback_ = std::move(disable);
}

void Connection::setDecoder(std::unique_ptr<FrameDecoder> decoder) {
    decoder_ = std::move(decoder);
}

bool Connection::peer_close() const {
    return peer_close_;
}
