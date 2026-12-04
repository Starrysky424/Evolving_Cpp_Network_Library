
#pragma once

#include "decoder/FrameDecoder.h"

#include <cstddef>
#include <memory>
#include <string>

class DelimiterDecoder : public FrameDecoder {
public:
    // 默认最大消息长度为 64 MiB，包含分隔符。
    explicit DelimiterDecoder(std::string delimiter,
                              std::size_t max_frame_size = 64U * 1024U * 1024U);

    std::optional<std::string> decode(Buffer& buffer) override;

    std::unique_ptr<FrameDecoder> clone() const override;

private:
    std::string delimiter_;
    std::size_t max_frame_size_;
};
