
#include "Buffer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

Buffer::Buffer(std::size_t initial_capacity)
    : buffer_(std::max<std::size_t>(initial_capacity, 1)) {}

std::size_t Buffer::read_able_bytes() const noexcept {
    return write_index_ - read_index_;
}

std::size_t Buffer::writable_bytes() const noexcept {
    return buffer_.size() - write_index_;
}

std::size_t Buffer::capacity() const noexcept {
    return buffer_.size();
}

const char* Buffer::get() const noexcept {
    return buffer_.data() + read_index_;
}

const char* Buffer::peek(std::ptrdiff_t offset) const noexcept {
    if (offset < 0) {
        return nullptr;
    }

    const auto readable = read_able_bytes();
    const auto unsigned_offset = static_cast<std::size_t>(offset);

    if (unsigned_offset >= readable) {
        return nullptr;
    }

    return get() + unsigned_offset;
}

void Buffer::compact() noexcept {
    const auto readable = read_able_bytes();

    if (readable > 0) {
        std::memmove(buffer_.data(), buffer_.data() + read_index_, readable);
    }

    read_index_ = 0;
    write_index_ = readable;
}

void Buffer::ensure_writable_bytes(std::size_t len) {
    if (len <= writable_bytes()) {
        return;
    }

    const auto readable = read_able_bytes();
    const auto max_size = buffer_.max_size();

    if (readable > max_size || len > max_size - readable) {
        throw std::length_error("Buffer requested size exceeds max_size");
    }

    const auto required_size = readable + len;

    // 如果回收已读空间后足够容纳新数据，直接 compact。
    if (required_size <= buffer_.size()) {
        compact();
        return;
    }

    // 空间不足，按照几何增长策略扩容。
    std::size_t new_capacity = buffer_.size();

    while (new_capacity < required_size) {
        if (new_capacity > max_size / 2) {
            new_capacity = required_size;
            break;
        }

        new_capacity *= 2;
    }

    if (new_capacity < required_size || new_capacity > max_size) {
        throw std::length_error("Buffer capacity overflow");
    }

    std::vector<char> new_buffer(new_capacity);

    if (readable > 0) {
        std::memcpy(new_buffer.data(), get(), readable);
    }

    buffer_.swap(new_buffer);

    read_index_ = 0;
    write_index_ = readable;
}

void Buffer::add_data(const char* data, std::size_t len) {
    if (len == 0) {
        return;
    }

    if (data == nullptr) {
        throw std::invalid_argument("Buffer::add_data received null data");
    }

    // 如果数据源指向当前 Buffer 自身的存储区，
    // 必须在 compact 或扩容之前保存副本。
    //
    // 否则 ensure_writable_bytes() 可能移动或释放原存储区，
    // 导致后续 memcpy 使用失效指针。
    std::vector<char> aliased_data;

    const auto buffer_begin = reinterpret_cast<std::uintptr_t>(buffer_.data());
    const auto source_begin = reinterpret_cast<std::uintptr_t>(data);

    if (source_begin >= buffer_begin) {
        const auto offset = source_begin - buffer_begin;

        if (offset < buffer_.size()) {
            const auto source_offset = static_cast<std::size_t>(offset);

            // 源数据必须完全处于当前 Buffer 的存储范围内。
            if (len > buffer_.size() - source_offset) {
                throw std::invalid_argument(
                    "Buffer::add_data source range exceeds internal storage");
            }

            aliased_data.assign(data, data + len);
            data = aliased_data.data();
        }
    }

    ensure_writable_bytes(len);

    std::memcpy(buffer_.data() + write_index_, data, len);

    write_index_ += len;
}

void Buffer::fetch(std::size_t len) noexcept {
    const auto readable = read_able_bytes();

    if (len > readable) {
        len = readable;
    }

    read_index_ += len;

    // 所有数据都已消费，直接重置索引。
    if (read_index_ == write_index_) {
        read_index_ = 0;
        write_index_ = 0;
        return;
    }

    // 已读区域较大时主动回收空间。
    if (read_index_ >= kCompactThreshold && read_index_ >= buffer_.size() / 2) {
        compact();
    }
}
