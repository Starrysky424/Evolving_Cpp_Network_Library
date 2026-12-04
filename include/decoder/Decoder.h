
#pragma once

#include "decoder/FrameDecoder.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

class Decoder : public FrameDecoder {
public:
    // 默认最大 payload 为 64 MiB。
    explicit Decoder(std::size_t max_frame_size = 64U * 1024U * 1024U);

    std::optional<std::string> decode(Buffer& buffer) override;

    std::unique_ptr<FrameDecoder> clone() const override;

private:
    std::size_t max_frame_size_;
};
