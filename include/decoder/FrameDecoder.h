
#pragma once

#include "Buffer.h"

#include <memory>
#include <optional>
#include <string>

// TCP 消息分帧接口。
//
// TCP 提供的是字节流，FrameDecoder 负责从 Buffer 中识别完整消息边界。
// 具体的消息内容解析属于应用层，不属于 FrameDecoder 的职责。
class FrameDecoder {
public:
    virtual ~FrameDecoder() = default;

    // 尝试从 Buffer 中解码一条完整消息。
    //
    // 返回值约定：
    // 1. 返回 string：成功解码一条消息，并消费对应的 Buffer 数据。
    // 2. 返回 nullopt：数据尚不完整，Buffer 必须保持不变。
    // 3. 抛出异常：数据格式非法或超过解码器允许的最大长度。
    //
    // 每次调用最多消费一条消息。
    [[nodiscard]] virtual std::optional<std::string> decode(Buffer& buffer) = 0;

    // 创建一个具有相同配置的解码器实例。
    //
    // EventLoop 可以通过 clone() 为每个 Connection 创建独立的 Decoder。
    [[nodiscard]] virtual std::unique_ptr<FrameDecoder> clone() const = 0;
};
