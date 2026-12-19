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

void Connection::notify_close(RegistrationId registration_id) noexcept {
    if (close_notified_) {
        return;
    }

    close_notified_ = true;

    // 移出回调，保证最多执行一次。
    auto callback = std::move(close_callback_);

    if (!callback) {
        return;
    }

    try {
        callback(registration_id);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Connection close callback failed: %s\n", error.what());
    } catch (...) {
        std::fprintf(stderr, "Connection close callback failed: unknown exception\n");
    }
}

IOEvent Connection::recv_data() {
    std::vector<char> buffer(static_cast<std::size_t>(recv_buffer_size_));

    bool received = false;

    const auto process_buffered_messages = [this]() -> bool {
        if (!message_callback_) {
            return true;
        }

        std::string message;

        while (true) {
            try {
                if (!decode_message(message)) {
                    break;
                }
            } catch (...) {
                // 分帧 / 协议解码错误交给上层生成错误响应，
                // 不再直接静默断开连接。
                decode_failed_ = true;

                if (decode_error_callback_) {
                    try {
                        decode_error_callback_(*this, std::current_exception());
                    } catch (const std::exception& error) {
                        std::fprintf(stderr, "Connection(%d) decode error callback failed: %s\n", fd_,
                                     error.what());
                    } catch (...) {
                        std::fprintf(stderr, "Connection(%d) decode error callback failed: unknown exception\n",
                                     fd_);
                    }
                }

                return true;
            }

            try {
                message_callback_(*this, message);
                message.clear();
            } catch (const std::exception& error) {
                std::fprintf(stderr, "Connection(%d) message processing failed: %s\n", fd_,
                             error.what());

                return false;
            } catch (...) {
                std::fprintf(stderr, "Connection(%d) message processing failed: unknown exception\n", fd_);

                return false;
            }
        }

        return true;
    };

    while (true) {
        const ssize_t len = ::recv(fd_, buffer.data(), buffer.size(), 0);

        if (len > 0) {
            try {
                input_buffer_.add_data(buffer.data(), static_cast<std::size_t>(len));
            } catch (const std::exception& error) {
                std::fprintf(stderr, "Connection(%d) input buffer append failed: %s\n", fd_,
                             error.what());

                return IOEvent::ERROR;
            } catch (...) {
                std::fprintf(stderr,
                             "Connection(%d) input buffer append failed: unknown exception\n", fd_);

                return IOEvent::ERROR;
            }

            last_active_time_ = std::chrono::steady_clock::now();

            received = true;

            if (!process_buffered_messages()) {
                return IOEvent::ERROR;
            }

            if (decode_failed_) {
                break;
            }

            continue;
        }

        if (len == 0) {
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

    if (decode_failed_) {
        return received ? IOEvent::DATA : IOEvent::NONE;
    }

    if (received) {
        return IOEvent::DATA;
    }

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

        errno = EPIPE;
        std::perror("send returned zero");

        return false;
    }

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

void Connection::setDecodeErrorCallback(DecodeErrorCallback callback) {
    decode_error_callback_ = std::move(callback);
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

bool Connection::decodeFailed() const {
    return decode_failed_;
}

void Connection::setOutputWatermarks(std::size_t high, std::size_t low) {
    output_high_watermark_ = high;
    output_low_watermark_  = low;
}

std::size_t Connection::outputHighWatermark() const {
    return output_high_watermark_;
}

std::size_t Connection::outputLowWatermark() const {
    return output_low_watermark_;
}

bool Connection::outputPaused() const {
    return output_paused_;
}

void Connection::setOutputPaused(bool paused) {
    output_paused_ = paused;
}