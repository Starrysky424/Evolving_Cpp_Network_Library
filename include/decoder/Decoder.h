
#pragma once

#include "decoder/FrameDecoder.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

// 长度字段分帧解码器。
//
// 消息格式：
//
// +----------------------+-------------------+
// | 4-byte payload size  | payload           |
// +----------------------+-------------------+
//
// 长度字段使用网络字节序（Big Endian）。
// 长度字段只描述 payload 长度，不包含自身的 4 字节。
class Decoder : public FrameDecoder {
public:
    // max_frame_size 表示允许的最大 payload 长度。
    // 默认限制为 64 MiB。
    explicit Decoder(std::size_t max_frame_size = 64U * 1024U * 1024U);

    [[nodiscard]] std::optional<std::string> decode(Buffer& buffer) override;

    [[nodiscard]] std::unique_ptr<FrameDecoder> clone() const override;

private:
    std::size_t max_frame_size_;
};
