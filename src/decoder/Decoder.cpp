
#include "decoder/Decoder.h"

#include <arpa/inet.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {

constexpr std::size_t kHeaderSize = sizeof(std::uint32_t);

}  // namespace

Decoder::Decoder(std::size_t max_frame_size) : max_frame_size_(max_frame_size) {}

std::optional<std::string> Decoder::decode(Buffer& buffer) {
    const auto readable = buffer.read_able_bytes();

    // 长度字段还没有完整到达。
    if (readable < kHeaderSize) {
        return std::nullopt;
    }

    std::uint32_t network_length = 0;

    std::memcpy(&network_length, buffer.get(), kHeaderSize);

    const std::uint32_t frame_length = ntohl(network_length);

    const auto payload_length = static_cast<std::size_t>(frame_length);

    // 防止非法长度导致异常大的消息分配。
    if (payload_length > max_frame_size_) {
        throw std::length_error("Decoder frame exceeds configured maximum");
    }

    if (payload_length > std::numeric_limits<std::size_t>::max() - kHeaderSize) {
        throw std::length_error("Decoder frame length overflow");
    }

    const auto total_length = kHeaderSize + payload_length;

    // 消息体尚未完整到达，保留原始数据。
    if (readable < total_length) {
        return std::nullopt;
    }

    std::string message(buffer.get() + kHeaderSize, payload_length);

    // 只有完整消息才能消费。
    buffer.fetch(total_length);

    return message;
}

std::unique_ptr<FrameDecoder> Decoder::clone() const {
    return std::make_unique<Decoder>(max_frame_size_);
}
