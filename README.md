# Evolving C++ Network Library

一个面向 Linux 的 C++17 TCP Reactor 网络库项目。项目从 Socket I/O 与事件循环出发，逐步形成由 `epoll`、多 EventLoop、连接管理、动态缓冲区、消息分帧、定时器和跨线程任务投递组成的模块化网络处理框架。

> **项目定位**：这是一个用于展示 Linux 网络编程、C++ 系统编程、并发模型和工程验证能力的个人项目，不以替代 Muduo、Nginx 等成熟框架为目标。项目中的性能数字均绑定具体测试环境和负载，不将单机压测结果泛化为生产环境承诺。

- **语言 / 平台**：C++17 / Linux
- **核心模型**：非阻塞 Socket + `epoll`（LT）+ Reactor
- **并发模型**：`SO_REUSEPORT` + one EventLoop per thread
- **工程工具**：CMake、CTest、GitHub Actions、ASan/UBSan 构建选项
- **仓库**：https://github.com/Starrysky424/Evolving_Cpp_Network_Library

---

## 1. 项目概览

### 解决什么问题

TCP 是字节流协议，网络库不能假设一次 `recv()` 就对应一条完整业务消息。连接数量增加后，也不能让每个连接通过阻塞式读写独占执行流程。因此，网络库需要解决几个相互关联的问题：

1. **I/O 多路复用**：等待多个 Socket 的就绪事件，并只处理当前就绪的连接。
2. **连接状态管理**：为每个连接维护独立输入/输出缓冲区，管理连接建立、读写、半关闭和清理。
3. **消息边界识别**：将 TCP 字节流转换为上层可消费的完整消息。
4. **并发事件处理**：将连接分配给独立 EventLoop，明确线程与连接的归属关系。
5. **定时与唤醒**：让事件循环能够处理定时任务，并支持其他线程向 Loop 投递任务。
6. **工程可验证性**：通过单元测试、集成测试、CI 和固定负载压测验证关键行为。

### 当前实现范围

| 能力         | 当前实现                                                            |
| ------------ | ------------------------------------------------------------------- |
| TCP 服务端   | Linux Socket，非阻塞监听与连接 Socket                               |
| I/O 多路复用 | `epoll` LT 模式                                                     |
| 事件组织     | Reactor / `EventLoop`                                               |
| 多线程       | 每个 `EventLoop` 独立运行在线程中，监听端口通过 `SO_REUSEPORT` 复用 |
| 连接管理     | `Connection` + `ConnectionManager`                                  |
| 连接身份     | `RegistrationId`，事件处理时校验连接身份                            |
| 数据缓冲     | 动态 `Buffer`，读写位置分离                                         |
| 消息分帧     | `FrameDecoder`、长度字段 `Decoder`、`DelimiterDecoder`              |
| 定时器       | `timerfd` + `TimerQueue`                                            |
| Loop 唤醒    | `eventfd` + 任务队列                                                |
| 连接管理增强 | 对端半关闭处理、空闲连接超时清理                                    |
| 示例业务     | Echo / 简化 HTTP 请求响应示例                                       |
| 工程验证     | CMake、CTest、GitHub Actions、TCP / HTTP benchmark                  |

**边界说明：** 当前示例不是完整 HTTP Server，不实现完整 HTTP 语义、请求体解析或 chunked 编码；项目也没有宣称实现 ET 模式、io_uring、TLS、UDP、连接迁移或生产级背压系统。

---

## 2. 架构设计

### 2.1 总体结构

```mermaid
flowchart TB
    Client[TCP Clients] --> Kernel[Linux TCP Socket]
    Kernel --> Listener[SO_REUSEPORT Listener]
    Listener --> Loop[EventLoop - one per worker thread]

    Loop <--> Poller[EpollPoller / epoll LT]
    Poller --> Dispatch[Ready Event Dispatch]
    Dispatch --> Manager[ConnectionManager]
    Manager --> Conn[Connection]

    Conn --> InBuf[Input Buffer]
    InBuf --> Decoder[FrameDecoder]
    Decoder --> Callback[Message Callback]
    Callback --> App[Application Handler]
    App --> OutBuf[Output Buffer]
    OutBuf --> Conn

    Loop <--> Wake[eventfd]
    Wake <--> Tasks[Pending Task Queue]

    Loop <--> TimerFd[timerfd]
    TimerFd <--> Timers[TimerQueue]
```

上图描述的是逻辑关系。实际运行时，主线程根据 `--threads` 创建多个 `EventLoop`；每个 Loop 都拥有自己的监听 Socket、`EpollPoller`、`ConnectionManager`、`TimerQueue` 和 `eventfd`。监听 Socket 通过 `SO_REUSEPORT` 绑定同一地址和端口，由内核在监听 Socket 之间分配新连接。

### 2.2 模块职责

| 模块                 | 主要职责                                     | 关键设计点                                                |
| -------------------- | -------------------------------------------- | --------------------------------------------------------- |
| `SocketListener`     | 创建、配置监听 Socket，接受客户端连接        | 非阻塞 Socket；`SO_REUSEADDR` / `SO_REUSEPORT`；`accept4` |
| `EpollPoller`        | 封装 epoll 创建、注册、修改、删除和等待      | 维护 fd 与注册 ID 的双向映射                              |
| `EventLoop`          | 驱动事件循环，分发连接、定时器和唤醒事件     | 每个 Loop 由一个工作线程独占执行                          |
| `Connection`         | 管理单条 TCP 连接的读写状态和缓冲区          | 非阻塞收发；输出缓冲；对端半关闭状态                      |
| `ConnectionManager`  | 管理 fd 到 `Connection` 的映射及对象生命周期 | 使用 `unique_ptr` 管理连接对象                            |
| `Buffer`             | 保存输入数据和待发送数据                     | 读写索引分离；按需扩容与 compact                          |
| `FrameDecoder`       | 定义从字节流中提取完整消息的接口             | 数据不完整时不消费 Buffer                                 |
| `Decoder`            | 解析 4 字节网络字节序长度字段                | 长度字段描述 payload 长度，并有最大帧长限制               |
| `DelimiterDecoder`   | 根据分隔符识别完整消息                       | 分隔符和最大帧长可配置                                    |
| `TimerQueue`         | 管理一次性和周期性定时任务                   | 最小堆 + `timerfd`；支持取消                              |
| `eventfd` / 任务队列 | 唤醒 EventLoop 并执行排队任务                | 队列由 mutex 保护，任务执行时不持有队列锁                 |
| `Config`             | 管理端口、线程数、backlog 和事件循环参数     | 支持配置文件与命令行参数                                  |

### 2.3 一次连接的处理路径

1. `EpollPoller` 检测到监听 Socket 可读。
2. `EventLoop` 调用 `SocketListener` 接受连接。
3. `ConnectionManager` 创建 `Connection`，并将新 fd 注册到 epoll。
4. 如果 Loop 配置了 Decoder，则通过 `clone()` 为该连接创建独立解码器实例。
5. 后续读事件由 `Connection` 接收数据并写入输入 Buffer。
6. Decoder 从 Buffer 中提取完整消息，再交给消息回调。
7. 业务回调生成响应并写入输出 Buffer。
8. 有待发送数据时启用 `EPOLLOUT`；数据发送完成后关闭不再需要的写事件监听。
9. 连接关闭或发生不可恢复错误时，由 `ConnectionManager` 统一清理。

### 2.4 多线程模型：SO_REUSEPORT + one EventLoop per thread

当前服务端不是“一个 EventLoop 管理所有连接”的单线程模型。`main.cpp` 根据配置创建多个 `EventLoop`，每个 Loop 在独立线程中运行。

每个 EventLoop 拥有独立的：

- 监听 Socket；
- `EpollPoller`；
- `ConnectionManager`；
- `TimerQueue`；
- `eventfd` 和待处理任务队列。

各监听 Socket 使用 `SO_REUSEPORT` 绑定相同端口。连接被某个监听 Socket 接受后，由对应 Loop 管理，连接状态在该 Loop 线程中处理。

**选择这一方案的原因：**

- 每个 Loop 独立管理自己的连接，避免多个工作线程共同修改同一个连接对象。
- 不需要在所有连接读写路径上增加一把全局锁。
- 线程归属明确，便于解释连接状态的并发访问边界。
- 保留了当前项目已有的架构，不为了追求 Main Reactor / Sub Reactor 等术语而重写。

**当前限制：**

该模型没有实现连接在线程之间迁移，也没有实现显式的动态负载再均衡。`SO_REUSEPORT` 的连接分配行为不等于应用层的全局负载均衡保证。

---

## 3. 关键设计与工程思考

本项目更重要的部分不是堆叠组件名称，而是针对网络编程中的具体问题选择合适的抽象，并通过测试验证其行为。

### 3.1 使用 RegistrationId 处理 fd 复用问题

Linux 文件描述符是进程内的整数索引，连接关闭后 fd 可以被新连接复用。如果 epoll 返回的旧事件只携带 fd，那么在事件延迟处理或连接生命周期交错时，旧事件可能错误地关联到复用该 fd 的新连接。

当前实现为每次 epoll 注册分配 `RegistrationId`：

- 注册时维护 `fd -> RegistrationId` 和 `RegistrationId -> fd` 映射；
- 就绪事件携带注册 ID；
- 分发事件时通过注册 ID 查找连接；
- 同时校验连接对象中的 fd，避免只凭 fd 判断连接身份。

这比单纯依赖 fd 数值更明确地表达了“一次注册实例”的身份。它是针对当前 epoll 事件分发模型的轻量方案，不是通用连接句柄系统。

### 3.2 Buffer 与 Decoder 分离

TCP 只提供有序字节流，不提供应用层消息边界。把一次 `recv()` 当成一条完整消息，会在半包和粘包场景下产生错误。

因此将职责拆开：

- `Buffer` 负责数据存储、可读区间、可写区间和已消费数据整理；
- `FrameDecoder` 负责识别消息边界；
- 业务回调只处理已经解码出的完整消息。

`FrameDecoder::decode()` 的接口语义也明确区分三种结果：

- 返回消息：成功提取一条完整消息，并消费相应字节；
- 返回 `nullopt`：数据尚不完整，Buffer 保持不变；
- 抛出异常：消息格式非法或超过最大帧长。

这样可以避免把协议格式判断散落在 `EventLoop` 和 `Connection` 中。

### 3.3 按需启用 EPOLLOUT

Socket 通常在有发送缓冲空间时保持可写。如果连接在没有待发送数据时仍持续监听 `EPOLLOUT`，事件循环可能反复收到没有实际工作的可写事件。

当前连接通过 `enable_write()` / `disable_write()` 管理写事件：

- 输出缓冲区出现待发送数据时启用写事件；
- 发送过程遇到暂时不可写时，等待后续可写事件；
- 输出缓冲区清空后关闭写事件监听。

设计目标是让事件订阅状态与实际发送需求保持一致，减少无效可写事件带来的循环开销。

### 3.4 半关闭不等于立即销毁连接

TCP 允许对端关闭发送方向，但继续接收本端数据。服务端如果把对端 EOF 直接等同于整个连接必须立即销毁，可能丢失已经接收请求对应的响应。

当前处理思路是：

1. 识别对端半关闭状态；
2. 先处理已经接收的数据；
3. 如果业务产生响应，则继续发送输出缓冲区中的数据；
4. 在对端已半关闭且待发送数据清空后，再清理连接。

这使连接关闭流程不再只是一个简单的 `close(fd)` 分支，而是与输入处理和输出缓冲状态关联。

### 3.5 eventfd 与任务队列的职责边界

`eventfd` 负责通知，不负责保存任务。任务本身存放在 `EventLoop` 的队列中：

- 投递线程在 mutex 保护下将任务加入队列；
- 写入 `eventfd`，唤醒可能阻塞在 `epoll_wait()` 的 Loop；
- Loop 读取并清空 eventfd 通知；
- 将任务队列交换到局部容器后，在不持有队列锁的情况下执行任务。

这种设计避免在执行用户任务期间持有队列锁，也将“任务数据”和“唤醒信号”分开处理。

### 3.6 TimerQueue 不扩张为通用调度框架

当前 `TimerQueue` 使用最小堆管理到期时间，通过 `timerfd` 将最近一次到期事件接入 EventLoop。它支持一次性、周期性定时器和取消操作。

定时器队列由所属 EventLoop 独占，启动后定时器操作要求在该 Loop 线程中执行。当前空闲连接检查每 5 秒执行一次，清理超过 60 秒没有活动的连接。

这个实现满足当前网络库的定时需求，没有额外引入通用线程池或复杂调度系统。

---

## 4. 已处理的问题与优化取舍

| 问题 / 风险                             | 处理方式                                  | 验证或收益                               |
| --------------------------------------- | ----------------------------------------- | ---------------------------------------- |
| fd 被复用后，迟到事件可能关联错误连接   | 使用 `RegistrationId`，分发时验证注册身份 | 将连接身份与 fd 数值区分开               |
| 无待发送数据时仍监听可写事件            | 根据输出缓冲状态启用 / 关闭 `EPOLLOUT`    | 避免无意义的可写事件循环                 |
| 对端半关闭时响应可能被提前丢弃          | 先处理输入和待发送数据，发送完成后再清理  | 有半关闭集成测试覆盖                     |
| 任务投递后 Loop 可能仍阻塞在 epoll_wait | 使用 `eventfd` 唤醒                       | 任务队列与唤醒通知分离                   |
| 定时器管理与网络事件处理耦合            | `TimerQueue` + `timerfd`                  | 定时事件统一进入 EventLoop               |
| Buffer 已消费数据长期占据空间           | 读写索引分离，按条件 compact 和扩容       | 针对 Buffer 行为提供测试                 |
| 连接对象生命周期容易与事件处理交错      | `ConnectionManager` 统一持有连接对象      | 降低悬空访问风险，清理后及时结束事件分支 |

**优化原则：**

不因为某项技术流行就直接引入。内存池、无锁队列、零拷贝、ET、io_uring 等都需要先有明确瓶颈、使用场景和可对照的测量结果，再决定是否值得增加复杂度。

---

## 5. 性能测试

使用统一 benchmark 脚本测试 TCP 请求-响应性能、HTTP 吞吐能力及持续运行稳定性。

### 5.1 测试环境

| 项目       | 配置                               |
| ---------- | ---------------------------------- |
| CPU        | Intel Core i5-1155G7               |
| CPU 核数   | 4 Logical CPUs                     |
| 内存       | 约 7.7 GiB                         |
| 服务端线程 | 4                                  |
| 压测工具   | 自编写 TCP Benchmark / wrk         |
| 网络环境   | Linux VM，本机回环地址 `127.0.0.1` |

### 5.2 核心测试结果

| 测试项目                  | 并发连接 |                   吞吐量 | P99 延迟 | 错误数 |
| ------------------------- | -------: | -----------------------: | -------: | -----: |
| TCP 固定负载（5 轮平均）  |      100 |              163,320 QPS |  1.99 ms |      0 |
| TCP 阶梯测试              |       50 |              151,024 QPS |  1.34 ms |      0 |
| HTTP 阶梯测试（最高吞吐） |      400 | **315,534 Requests/sec** |  3.97 ms |      0 |
| HTTP 稳定性测试（300 秒） |      400 | **311,979 Requests/sec** |  4.81 ms |      0 |

### 5.3 压力测试结果

- **TCP 固定负载**：100 个连接，每连接 1,000 次请求，1,024 bytes Payload，连续测试 5 轮，平均 QPS 为 **163,320**，所有请求成功。
- **HTTP 最高吞吐**：400 个并发连接下达到 **315,534 Requests/sec**，P99 延迟为 3.97 ms。
- **HTTP 持续稳定性**：400 个连接持续运行 300 秒，吞吐量保持在 **311,979 Requests/sec**，Socket errors 和 HTTP errors 均为 0。
- **高连接数压力边界**：30,000 个连接档位出现 1,771 个 Socket errors，测试脚本停止后续阶梯测试。

### 5.4 测试结论

本次测试中，HTTP 最高吞吐达到约 **31.55 万 Requests/sec**，并在 400 个并发连接下完成 300 秒持续稳定性测试，吞吐约 **31.20 万 Requests/sec**。

TCP 固定负载测试 5 轮全部通过，平均 QPS 约 **16.33 万**。

测试数据来自客户端与服务端运行在同一台 Linux 虚拟机的回环压测，受 CPU 和虚拟机资源影响，仅用于描述当前项目在指定环境下的测试表现，不代表生产环境性能或最大连接数。
