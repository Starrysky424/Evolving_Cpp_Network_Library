
#pragma once

enum class IOEvent {
    DATA,             // 收到数据，可能同时观察到对端半关闭
    PEER_HALF_CLOSE,  // 收到 EOF，但本次没有新数据
    CLOSE,            // 连接应当正常关闭
    ERROR,            // 发生网络 I/O 错误
    NONE              // 当前没有可读取的数据
};
