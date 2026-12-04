
#pragma once

#include <cstddef>
#include <vector>

class Buffer {
public:
    // 默认初始容量为 4 KiB。
    explicit Buffer(std::size_t initial_capacity = 4096);

    // 追加数据。
    // 支持 data 指向当前 Buffer 自身存储区中的有效数据。
    // data == nullptr 且 len > 0 时抛出 invalid_argument。
    void add_data(const char* data, std::size_t len);

    // 当前可读数据大小。
    std::size_t read_able_bytes() const noexcept;

    // 当前可写空间大小。
    std::size_t writable_bytes() const noexcept;

    // 当前 Buffer 的存储容量。
    std::size_t capacity() const noexcept;

    // 获取可读数据起始地址。
    const char* get() const noexcept;

    // 消费 len 字节。
    // 为保持原有接口语义，len 超过可读长度时按全部可读数据处理。
    void fetch(std::size_t len) noexcept;

    // 获取从当前读位置偏移 offset 的数据地址。
    // offset 为负数或越界时返回 nullptr。
    const char* peek(std::ptrdiff_t offset) const noexcept;

private:
    // 将未读数据移动到 Buffer 起始位置。
    void compact() noexcept;

    // 确保至少有 len 字节可写空间。
    void ensure_writable_bytes(std::size_t len);

private:
    std::vector<char> buffer_;

    // 已读数据结束位置。
    std::size_t read_index_{0};

    // 已写数据结束位置。
    std::size_t write_index_{0};

    static constexpr std::size_t kCompactThreshold = 4096;
};
