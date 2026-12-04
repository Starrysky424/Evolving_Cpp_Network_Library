
#include "decoder/DelimiterDecoder.h"

#include <stdexcept>
#include <string_view>
#include <utility>

DelimiterDecoder::DelimiterDecoder(std::string delimiter, std::size_t max_frame_size)
    : delimiter_(std::move(delimiter)), max_frame_size_(max_frame_size) {
    if (delimiter_.empty()) {
        throw std::invalid_argument("DelimiterDecoder delimiter cannot be empty");
    }

    if (delimiter_.size() > max_frame_size_) {
        throw std::invalid_argument("DelimiterDecoder delimiter exceeds maximum frame size");
    }
}

std::optional<std::string> DelimiterDecoder::decode(Buffer& buffer) {
    const char* data = buffer.get();
    const auto readable = buffer.read_able_bytes();

    if (readable == 0) {
        return std::nullopt;
    }

    const std::string_view view(data, readable);

    const auto pos = view.find(delimiter_);

    if (pos == std::string_view::npos) {
        if (readable > max_frame_size_) {
            throw std::length_error("DelimiterDecoder frame exceeds configured maximum");
        }

        return std::nullopt;
    }

    const auto message_length = pos + delimiter_.size();

    if (message_length > max_frame_size_) {
        throw std::length_error("DelimiterDecoder frame exceeds configured maximum");
    }

    std::string message(data, message_length);

    buffer.fetch(message_length);

    return message;
}

std::unique_ptr<FrameDecoder> DelimiterDecoder::clone() const {
    return std::make_unique<DelimiterDecoder>(delimiter_, max_frame_size_);
}
