
#include "Buffer.h"
#include "decoder/Decoder.h"
#include "decoder/DelimiterDecoder.h"

#include <arpa/inet.h>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::vector<char> make_packet(const std::string& message) {
    assert(message.size() <= UINT32_MAX);

    const auto length = htonl(static_cast<std::uint32_t>(message.size()));

    std::vector<char> packet(sizeof(length) + message.size());

    std::memcpy(packet.data(), &length, sizeof(length));

    if (!message.empty()) {
        std::memcpy(packet.data() + sizeof(length), message.data(), message.size());
    }

    return packet;
}

void test_length_decoder_complete_message() {
    Decoder decoder;
    Buffer buffer;

    const auto packet = make_packet("hello");

    buffer.add_data(packet.data(), packet.size());

    auto result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == "hello");
    assert(buffer.read_able_bytes() == 0);
}

void test_length_decoder_partial_header() {
    Decoder decoder;
    Buffer buffer;

    const auto packet = make_packet("hello");

    buffer.add_data(packet.data(), 2);

    auto result = decoder.decode(buffer);

    assert(!result.has_value());
    assert(buffer.read_able_bytes() == 2);

    buffer.add_data(packet.data() + 2, 2);

    result = decoder.decode(buffer);

    assert(!result.has_value());
    assert(buffer.read_able_bytes() == 4);
}

void test_length_decoder_partial_payload() {
    Decoder decoder;
    Buffer buffer;

    const auto packet = make_packet("hello");

    buffer.add_data(packet.data(), 6);

    auto result = decoder.decode(buffer);

    assert(!result.has_value());
    assert(buffer.read_able_bytes() == 6);

    buffer.add_data(packet.data() + 6, packet.size() - 6);

    result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == "hello");
    assert(buffer.read_able_bytes() == 0);
}

void test_length_decoder_sticky_packets() {
    Decoder decoder;
    Buffer buffer;

    const auto packet1 = make_packet("hello");
    const auto packet2 = make_packet("world");

    buffer.add_data(packet1.data(), packet1.size());
    buffer.add_data(packet2.data(), packet2.size());

    auto result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == "hello");

    result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == "world");

    assert(buffer.read_able_bytes() == 0);
}

void test_length_decoder_empty_payload() {
    Decoder decoder;
    Buffer buffer;

    const auto packet = make_packet("");

    buffer.add_data(packet.data(), packet.size());

    auto result = decoder.decode(buffer);

    assert(result.has_value());
    assert(result->empty());
    assert(buffer.read_able_bytes() == 0);
}

void test_length_decoder_large_message() {
    constexpr std::size_t message_size = 2U * 1024U * 1024U;

    const std::string message(message_size, 'L');

    Decoder decoder;
    Buffer buffer;

    const auto packet = make_packet(message);

    // 模拟数据分批到达。
    constexpr std::size_t first_chunk = 4096;

    buffer.add_data(packet.data(), first_chunk);

    auto result = decoder.decode(buffer);

    assert(!result.has_value());

    buffer.add_data(packet.data() + first_chunk, packet.size() - first_chunk);

    result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == message);
    assert(buffer.read_able_bytes() == 0);
}

void test_length_decoder_reject_oversized_frame() {
    Buffer buffer;

    // 声明 payload 长度为 100。
    const std::uint32_t length = htonl(100);

    buffer.add_data(reinterpret_cast<const char*>(&length), sizeof(length));

    Decoder decoder(64);

    bool thrown = false;

    try {
        (void)decoder.decode(buffer);
    } catch (const std::length_error&) {
        thrown = true;
    }

    assert(thrown);

    // 非法帧不能被当成正常消息消费。
    assert(buffer.read_able_bytes() == sizeof(length));
}

void test_length_decoder_clone() {
    Decoder decoder(1024);

    auto cloned = decoder.clone();

    assert(cloned != nullptr);

    Buffer buffer;

    const auto packet = make_packet("clone");

    buffer.add_data(packet.data(), packet.size());

    auto result = cloned->decode(buffer);

    assert(result.has_value());
    assert(*result == "clone");
}

void test_delimiter_decoder_complete_message() {
    DelimiterDecoder decoder("\r\n\r\n");
    Buffer buffer;

    const std::string message = "hello\r\n\r\n";

    buffer.add_data(message.data(), message.size());

    auto result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == message);
    assert(buffer.read_able_bytes() == 0);
}

void test_delimiter_decoder_partial_message() {
    DelimiterDecoder decoder("\r\n\r\n");
    Buffer buffer;

    buffer.add_data("hello\r\n", 7);

    auto result = decoder.decode(buffer);

    assert(!result.has_value());
    assert(buffer.read_able_bytes() == 7);

    buffer.add_data("\r\n", 2);

    result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == "hello\r\n\r\n");
    assert(buffer.read_able_bytes() == 0);
}

void test_delimiter_decoder_sticky_messages() {
    DelimiterDecoder decoder("\r\n\r\n");
    Buffer buffer;

    const std::string messages =
        "msg1\r\n\r\n"
        "msg2\r\n\r\n";

    buffer.add_data(messages.data(), messages.size());

    auto result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == "msg1\r\n\r\n");

    result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == "msg2\r\n\r\n");

    assert(buffer.read_able_bytes() == 0);
}

void test_delimiter_decoder_large_message() {
    constexpr std::size_t payload_size = 2U * 1024U * 1024U;

    const std::string payload(payload_size, 'D');
    const std::string message = payload + "\r\n\r\n";

    DelimiterDecoder decoder("\r\n\r\n");
    Buffer buffer;

    constexpr std::size_t first_chunk = 4096;

    buffer.add_data(message.data(), first_chunk);

    auto result = decoder.decode(buffer);

    assert(!result.has_value());

    buffer.add_data(message.data() + first_chunk, message.size() - first_chunk);

    result = decoder.decode(buffer);

    assert(result.has_value());
    assert(*result == message);
    assert(buffer.read_able_bytes() == 0);
}

void test_delimiter_decoder_reject_oversized_frame() {
    DelimiterDecoder decoder("\r\n\r\n", 8);
    Buffer buffer;

    buffer.add_data("123456789", 9);

    bool thrown = false;

    try {
        (void)decoder.decode(buffer);
    } catch (const std::length_error&) {
        thrown = true;
    }

    assert(thrown);
    assert(buffer.read_able_bytes() == 9);
}

void test_delimiter_decoder_reject_empty_delimiter() {
    bool thrown = false;

    try {
        DelimiterDecoder decoder("");
        (void)decoder;
    } catch (const std::invalid_argument&) {
        thrown = true;
    }

    assert(thrown);
}

void test_delimiter_decoder_clone() {
    DelimiterDecoder decoder("\r\n\r\n", 1024);

    auto cloned = decoder.clone();

    assert(cloned != nullptr);

    Buffer buffer;

    const std::string message = "clone\r\n\r\n";

    buffer.add_data(message.data(), message.size());

    auto result = cloned->decode(buffer);

    assert(result.has_value());
    assert(*result == message);
}

}  // namespace

int main() {
    test_length_decoder_complete_message();
    test_length_decoder_partial_header();
    test_length_decoder_partial_payload();
    test_length_decoder_sticky_packets();
    test_length_decoder_empty_payload();
    test_length_decoder_large_message();
    test_length_decoder_reject_oversized_frame();
    test_length_decoder_clone();

    test_delimiter_decoder_complete_message();
    test_delimiter_decoder_partial_message();
    test_delimiter_decoder_sticky_messages();
    test_delimiter_decoder_large_message();
    test_delimiter_decoder_reject_oversized_frame();
    test_delimiter_decoder_reject_empty_delimiter();
    test_delimiter_decoder_clone();

    std::cout << "Decoder tests passed.\n";

    return 0;
}
