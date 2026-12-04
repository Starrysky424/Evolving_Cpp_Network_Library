
#pragma once

#include "decoder/FrameDecoder.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

// 分隔符分帧解码器。
//
// 例如：
// delimiter = "\r\n"
//
// 消息：
// hello\r\n
// world\r\n
//
// decode() 返回的消息包含分隔符。
class DelimiterDecoder : public FrameDecoder {
public:
    // max_frame_size 表示完整消息的最大长度，包含分隔符。
    explicit DelimiterDecoder(std::string delimiter,
                              std::size_t max_frame_size = 64U * 1024U * 1024U);

    [[nodiscard]] std::optional<std::string> decode(Buffer& buffer) override;

    [[nodiscard]] std::unique_ptr<FrameDecoder> clone() const override;

private:
    std::string delimiter_;
    std::size_t max_frame_size_;
};
