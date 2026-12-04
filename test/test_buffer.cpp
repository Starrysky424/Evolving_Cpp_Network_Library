
#include "Buffer.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void test_initial_state() {
    Buffer buffer;

    assert(buffer.read_able_bytes() == 0);
    assert(buffer.writable_bytes() == buffer.capacity());
    assert(buffer.get() != nullptr);
    assert(buffer.peek(0) == nullptr);
}

void test_append_and_read() {
    Buffer buffer;

    buffer.add_data("hello", 5);

    assert(buffer.read_able_bytes() == 5);
    assert(std::string(buffer.get(), 5) == "hello");

    assert(buffer.peek(0) != nullptr);
    assert(*buffer.peek(0) == 'h');
    assert(*buffer.peek(4) == 'o');
    assert(buffer.peek(5) == nullptr);
    assert(buffer.peek(-1) == nullptr);

    buffer.fetch(2);

    assert(buffer.read_able_bytes() == 3);
    assert(std::string(buffer.get(), 3) == "llo");

    buffer.add_data(" world", 6);

    assert(buffer.read_able_bytes() == 9);
    assert(std::string(buffer.get(), 9) == "llo world");
}

void test_fetch_boundary() {
    Buffer buffer;

    buffer.add_data("hello", 5);

    // 保持原有接口语义：消费长度超过可读长度时全部消费。
    buffer.fetch(100);

    assert(buffer.read_able_bytes() == 0);
    assert(buffer.writable_bytes() == buffer.capacity());

    // 空 Buffer 上 fetch 不应产生异常或索引错误。
    buffer.fetch(10);

    assert(buffer.read_able_bytes() == 0);
}

void test_null_input() {
    Buffer buffer;

    // 空数据允许 nullptr。
    buffer.add_data(nullptr, 0);

    assert(buffer.read_able_bytes() == 0);

    bool thrown = false;

    try {
        buffer.add_data(nullptr, 1);
    } catch (const std::invalid_argument&) {
        thrown = true;
    }

    assert(thrown);
    assert(buffer.read_able_bytes() == 0);
}

void test_compact() {
    Buffer buffer(16);

    buffer.add_data("abcdefghijklmnop", 16);

    assert(buffer.read_able_bytes() == 16);
    assert(buffer.writable_bytes() == 0);

    buffer.fetch(8);

    assert(buffer.read_able_bytes() == 8);
    assert(std::string(buffer.get(), 8) == "ijklmnop");

    // 剩余空间不足，但回收已读区域后可以容纳。
    // 此处应该触发 compact，而不是扩容。
    buffer.add_data("QRSTUVWX", 8);

    assert(buffer.capacity() == 16);
    assert(buffer.read_able_bytes() == 16);
    assert(std::string(buffer.get(), 16) == "ijklmnopQRSTUVWX");
}

void test_growth() {
    Buffer buffer(4);

    buffer.add_data("0123456789", 10);

    assert(buffer.capacity() >= 10);
    assert(buffer.read_able_bytes() == 10);
    assert(std::string(buffer.get(), 10) == "0123456789");

    const auto old_capacity = buffer.capacity();

    buffer.add_data("abcdefghij", 10);

    assert(buffer.capacity() >= 20);
    assert(buffer.capacity() >= old_capacity);
    assert(buffer.read_able_bytes() == 20);
    assert(std::string(buffer.get(), 20) == "0123456789abcdefghij");
}

void test_repeated_append_and_fetch() {
    Buffer buffer(8);

    for (int i = 0; i < 1000; ++i) {
        buffer.add_data("abcdefgh", 8);

        assert(buffer.read_able_bytes() >= 8);

        buffer.fetch(8);
    }

    assert(buffer.read_able_bytes() == 0);
}

void test_large_data() {
    constexpr std::size_t data_size = 2U * 1024U * 1024U;

    std::vector<char> source(data_size, 'A');

    Buffer buffer(4096);

    buffer.add_data(source.data(), source.size());

    assert(buffer.read_able_bytes() == data_size);
    assert(buffer.capacity() >= data_size);

    assert(std::memcmp(buffer.get(), source.data(), data_size) == 0);

    buffer.fetch(data_size);

    assert(buffer.read_able_bytes() == 0);
}

}  // namespace

int main() {
    test_initial_state();
    test_append_and_read();
    test_fetch_boundary();
    test_null_input();
    test_compact();
    test_growth();
    test_repeated_append_and_fetch();
    test_large_data();

    std::cout << "Buffer tests passed.\n";

    return 0;
}
