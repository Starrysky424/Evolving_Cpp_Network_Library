# Evolving C++ Network Library

一个面向 Linux 的 C++17 TCP Reactor 网络库项目。项目从 Socket I/O
与事件循环出发，逐步形成由 `epoll`、多
EventLoop、连接管理、动态缓冲区、消息分帧、定时器和跨线程任务投递组成的模块化网络处理框架。

> **项目定位**：这是一个用于展示 Linux 网络编程、C++
> 系统编程、并发模型和工程验证能力的个人项目，不以替代 Muduo、Nginx
> 等成熟框架为目标。项目中的性能数字均绑定具体测试环境和负载，不将单机压测结果泛化为生产环境承诺。

- **语言 / 平台**：C++17 / Linux
- **核心模型**：非阻塞 Socket + `epoll`（LT）+ Reactor
- **并发模型**：`SO_REUSEPORT` + one EventLoop per thread
- **工程工具**：CMake、CTest、GitHub Actions、ASan/UBSan 构建选项
- **仓库**：https://github.com/Starrysky424/Evolving_Cpp_Network_Library

---

## 1. 项目概览

### 解决什么问题

TCP 是字节流协议，网络库不能假设一次 `recv()`
就对应一条完整业务消息。连接数量增加后，也不能让每个连接通过阻塞式读写独占执行流程。因此，网络库需要解决几个相互关联的问题：

1.  **I/O 多路复用**：等待多个 Socket
    的就绪事件，并只处理当前就绪的连接。
2.  **连接状态管理**：为每个连接维护独立输入/输出缓冲区，管理连接建立、读写、半关闭和清理。
3.  **消息边界识别**：将 TCP 字节流转换为上层可消费的完整消息。
4.  **并发事件处理**：将连接分配给独立
    EventLoop，明确线程与连接的归属关系。
5.  **定时与唤醒**：让事件循环能够处理定时任务，并支持其他线程向 Loop
    投递任务。
6.  **工程可验证性**：通过单元测试、集成测试、CI
    和固定负载压测验证关键行为。

### 当前实现范围

---

能力 当前实现

---

TCP 服务端 Linux Socket，非阻塞监听与连接 Socket

I/O 多路复用 `epoll` LT 模式

事件组织 Reactor / `EventLoop`

多线程 每个 `EventLoop`
独立运行在线程中，监听端口通过
`SO_REUSEPORT` 复用

连接管理 `Connection` + `ConnectionManager`

连接身份 `RegistrationId`，事件处理时校验连接身份

数据缓冲 动态 `Buffer`，读写位置分离

消息分帧 `FrameDecoder`、长度字段
`Decoder`、`DelimiterDecoder`

定时器 `timerfd` + `TimerQueue`

Loop 唤醒 `eventfd` + 任务队列

连接管理增强 对端半关闭处理、空闲连接超时清理

示例业务 Echo / 简化 HTTP 请求响应示例

工程验证 CMake、CTest、GitHub Actions、TCP
benchmark

---

**边界说明：** 当前示例不是完整 HTTP Server，不实现完整 HTTP
语义、请求体解析或 chunked 编码；项目也没有宣称实现 ET
模式、io_uring、TLS、UDP、连接迁移或生产级背压系统。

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

上图描述的是逻辑关系。实际运行时，主线程根据 `--threads` 创建多个
`EventLoop`；每个 Loop 都拥有自己的监听
Socket、`EpollPoller`、`ConnectionManager`、`TimerQueue` 和
`eventfd`。监听 Socket 通过 `SO_REUSEPORT`
绑定同一地址和端口，由内核在监听 Socket 之间分配新连接。

### 2.2 模块职责

---

模块 主要职责 关键设计点

---

`SocketListener` 创建、配置监听 Socket，接受客户端连接 非阻塞 Socket；`SO_REUSEADDR` /
`SO_REUSEPORT`；`accept4`

`EpollPoller` 封装 epoll 创建、注册、修改、删除和等待 维护 fd 与注册 ID 的双向映射

`EventLoop` 驱动事件循环，分发连接、定时器和唤醒事件 每个 Loop 由一个工作线程独占执行

`Connection` 管理单条 TCP 连接的读写状态和缓冲区 非阻塞收发；输出缓冲；对端半关闭状态

`ConnectionManager` 管理 fd 到 `Connection` 使用 `unique_ptr` 管理连接对象
的映射及对象生命周期

`Buffer` 保存输入数据和待发送数据 读写索引分离；按需扩容与 compact

`FrameDecoder` 定义从字节流中提取完整消息的接口 数据不完整时不消费 Buffer

`Decoder` 解析 4 字节网络字节序长度字段 长度字段描述 payload
长度，并有最大帧长限制

`DelimiterDecoder` 根据分隔符识别完整消息 分隔符和最大帧长可配置

`TimerQueue` 管理一次性和周期性定时任务 最小堆 + `timerfd`；支持取消

`eventfd` / 任务队列 唤醒 EventLoop 并执行排队任务 队列由 mutex
保护，任务执行时不持有队列锁

`Config` 管理端口、线程数、backlog 和事件循环参数 支持配置文件与命令行参数

---

### 2.3 一次连接的处理路径

1.  `EpollPoller` 检测到监听 Socket 可读。
2.  `EventLoop` 调用 `SocketListener` 接受连接。
3.  `ConnectionManager` 创建 `Connection`，并将新 fd 注册到 epoll。
4.  如果 Loop 配置了 Decoder，则通过 `clone()`
    为该连接创建独立解码器实例。
5.  后续读事件由 `Connection` 接收数据并写入输入 Buffer。
6.  Decoder 从 Buffer 中提取完整消息，再交给消息回调。
7.  业务回调生成响应并写入输出 Buffer。
8.  有待发送数据时启用
    `EPOLLOUT`；数据发送完成后关闭不再需要的写事件监听。
9.  连接关闭或发生不可恢复错误时，由 `ConnectionManager` 统一清理。

### 2.4 多线程模型：SO_REUSEPORT + one EventLoop per thread

当前服务端不是"一个 EventLoop 管理所有连接"的单线程模型。`main.cpp`
根据配置创建多个 `EventLoop`，每个 Loop 在独立线程中运行。

每个 EventLoop 拥有独立的：

- 监听 Socket；
- `EpollPoller`；
- `ConnectionManager`；
- `TimerQueue`；
- `eventfd` 和待处理任务队列。

各监听 Socket 使用 `SO_REUSEPORT` 绑定相同端口。连接被某个监听 Socket
接受后，由对应 Loop 管理，连接状态在该 Loop 线程中处理。

**选择这一方案的原因：**

- 每个 Loop
  独立管理自己的连接，避免多个工作线程共同修改同一个连接对象。
- 不需要在所有连接读写路径上增加一把全局锁。
- 线程归属明确，便于解释连接状态的并发访问边界。
- 保留了当前项目已有的架构，不为了追求 Main Reactor / Sub Reactor
  等术语而重写。

**当前限制：**
该模型没有实现连接在线程之间迁移，也没有实现显式的动态负载再均衡。`SO_REUSEPORT`
的连接分配行为不等于应用层的全局负载均衡保证。

---

## 3. 关键设计与工程思考

本项目更重要的部分不是堆叠组件名称，而是针对网络编程中的具体问题选择合适的抽象，并通过测试验证其行为。

### 3.1 使用 RegistrationId 处理 fd 复用问题

Linux 文件描述符是进程内的整数索引，连接关闭后 fd 可以被新连接复用。如果
epoll 返回的旧事件只携带
fd，那么在事件延迟处理或连接生命周期交错时，旧事件可能错误地关联到复用该
fd 的新连接。

当前实现为每次 epoll 注册分配 `RegistrationId`：

- 注册时维护 `fd -> RegistrationId` 和 `RegistrationId -> fd` 映射；
- 就绪事件携带注册 ID；
- 分发事件时通过注册 ID 查找连接；
- 同时校验连接对象中的 fd，避免只凭 fd 判断连接身份。

这比单纯依赖 fd 数值更明确地表达了"一次注册实例"的身份。它是针对当前
epoll 事件分发模型的轻量方案，不是通用连接句柄系统。

### 3.2 Buffer 与 Decoder 分离

TCP 只提供有序字节流，不提供应用层消息边界。把一次 `recv()`
当成一条完整消息，会在半包和粘包场景下产生错误。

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

Socket
通常在有发送缓冲空间时保持可写。如果连接在没有待发送数据时仍持续监听
`EPOLLOUT`，事件循环可能反复收到没有实际工作的可写事件。

当前连接通过 `enable_write()` / `disable_write()` 管理写事件：

- 输出缓冲区出现待发送数据时启用写事件；
- 发送过程遇到暂时不可写时，等待后续可写事件；
- 输出缓冲区清空后关闭写事件监听。

设计目标是让事件订阅状态与实际发送需求保持一致，减少无效可写事件带来的循环开销。

### 3.4 半关闭不等于立即销毁连接

TCP 允许对端关闭发送方向，但继续接收本端数据。服务端如果把对端 EOF
直接等同于整个连接必须立即销毁，可能丢失已经接收请求对应的响应。

当前处理思路是：

1.  识别对端半关闭状态；
2.  先处理已经接收的数据；
3.  如果业务产生响应，则继续发送输出缓冲区中的数据；
4.  在对端已半关闭且待发送数据清空后，再清理连接。

这使连接关闭流程不再只是一个简单的 `close(fd)`
分支，而是与输入处理和输出缓冲状态关联。

### 3.5 eventfd 与任务队列的职责边界

`eventfd` 负责通知，不负责保存任务。任务本身存放在 `EventLoop`
的队列中：

- 投递线程在 mutex 保护下将任务加入队列；
- 写入 `eventfd`，唤醒可能阻塞在 `epoll_wait()` 的 Loop；
- Loop 读取并清空 eventfd 通知；
- 将任务队列交换到局部容器后，在不持有队列锁的情况下执行任务。

这种设计避免在执行用户任务期间持有队列锁，也将"任务数据"和"唤醒信号"分开处理。

### 3.6 TimerQueue 不扩张为通用调度框架

当前 `TimerQueue` 使用最小堆管理到期时间，通过 `timerfd`
将最近一次到期事件接入 EventLoop。它支持一次性、周期性定时器和取消操作。

定时器队列由所属 EventLoop 独占，启动后定时器操作要求在该 Loop
线程中执行。当前空闲连接检查每 5 秒执行一次，清理超过 60
秒没有活动的连接。

这个实现满足当前网络库的定时需求，没有额外引入通用线程池或复杂调度系统。

---

## 4. 已处理的问题与优化取舍

---

问题 / 风险 处理方式 验证或收益

---

fd epoll 事件携带 将连接身份与 fd 数值区分开
被复用后，迟到事件可能关联错误连接 `RegistrationId`，分发时验证注册身份

无待发送数据时仍监听可写事件 根据输出缓冲状态启用 / 关闭 `EPOLLOUT` 避免无意义的可写事件循环

对端半关闭时响应可能被提前丢弃 先处理输入和待发送数据，发送完成后再清理 有半关闭集成测试覆盖

任务投递后 Loop 可能仍阻塞在 使用 `eventfd` 唤醒 任务队列与唤醒通知分离
epoll_wait

定时器管理与网络事件处理耦合 `TimerQueue` + `timerfd` 定时事件统一进入 EventLoop

Buffer 已消费数据长期占据空间 读写索引分离，按条件 compact 和扩容 针对 Buffer 行为提供测试

连接对象生命周期容易与事件处理交错 `ConnectionManager` 降低悬空访问风险
统一持有连接对象，清理后及时结束事件分支

---

**优化原则：**
不因为某项技术流行就直接引入。内存池、无锁队列、零拷贝、ET、io_uring
等都需要先有明确瓶颈、使用场景和可对照的测量结果，再决定是否值得增加复杂度。

---

## 5. 性能测试

### 5.1 固定负载 TCP Benchmark

当前可复现的固定负载测试来自项目的 `tcp_benchmark`。该程序建立指定数量的
TCP
连接，每个连接由一个客户端工作线程执行请求-响应循环，统计完成请求数、错误数、QPS
和请求延迟分位数。

**测试口径：**

项目 配置

---

测试类型 TCP 长连接请求-响应
服务端地址 `127.0.0.1:8080`
并发连接数 100
每连接请求数 1,000
每轮请求总数 100,000
Payload 1,024 bytes
样本数 5
客户端模型 每连接一个客户端线程
请求完成定义 完整发送请求并收到匹配响应
延迟统计 客户端单次请求-响应耗时

**测试环境：**

项目 环境

---

操作系统 Ubuntu 22.04 VM
Kernel Linux 6.8.0-149-generic
CPU Intel Core i5-1155G7，4 logical CPUs
内存 约 7.7 GiB
文件描述符限制 1,048,576
`net.core.somaxconn` 4,096
临时端口范围 32768--60999

**5 轮测试结果：**

        样本              QPS   Errors

---

           1          161,327        0
           2          162,378        0
           3          150,991        0
           4          146,258        0
           5          149,768        0
    **平均**   **154,144.40**    **0**

指标 5 轮统计

---

QPS mean 154,144.40
QPS stddev 6,491.13
QPS min / max 146,258 / 162,378
P50 平均值 0.44 ms
P95 平均值 1.17 ms
P99 平均值 2.14 ms

**如何解读：**

- 5 轮测试均完成 100,000 次请求，错误数为 0；
- QPS 在不同样本间存在波动，因此同时记录均值、标准差、最小值和最大值；
- 该结果是指定 VM、本机回环、指定客户端线程模型下的端到端测量；
- 客户端与服务端共享同一台 VM 的 CPU
  和系统资源，不能将该数字等同于独立压测机条件下的服务端极限；
- 该测试不能单独证明最大并发连接数、长期稳定性或生产环境吞吐能力。

### 5.2 高并发测试的边界

历史阶梯压测中，高连接数档位出现过连接建立错误。此类结果可能同时受到服务端、客户端线程与
fd 资源、临时端口、内核参数和虚拟机资源的影响。

因此项目不把某次压测中成功运行的最高档位宣传为"最大连接数"，也不把连接建立失败直接归因于网络库中的某个模块。需要区分：

- 已建立连接上的请求处理能力；
- 新连接建立速率；
- 客户端自身创建线程和 Socket 的能力；
- 服务端资源与内核限制。

### 5.3 性能结论

目前可确认的结论是：在上述固定负载和测试环境下，项目完成了 5 轮、每轮
100,000 次请求的 TCP 请求-响应测试，样本错误数均为 0，平均 QPS 约为 15.4
万。

README
不据此宣称"百万并发""生产级性能"或"最大连接数达到某个值"。如果未来进行性能优化，应保持相同负载和环境，比较多轮样本，并同时观察延迟分位数与错误数，而不是只比较单轮
QPS 峰值。

---

## 6. 构建、测试与运行

### 6.1 环境要求

- Linux（项目使用 Linux 专有 Socket、epoll、eventfd、timerfd API）
- GCC 或 Clang，支持 C++17
- CMake 3.16+
- GNU Make 或 Ninja
- Bash（服务端集成测试脚本使用 Bash）

### 6.2 Debug 构建

```bash
cmake -S . -B build-debug \
  -DCMAKE_BUILD_TYPE=Debug

cmake --build build-debug -j"$(nproc)"
```

### 6.3 Release 构建

```bash
cmake -S . -B build-release \
  -DCMAKE_BUILD_TYPE=Release

cmake --build build-release -j"$(nproc)"
```

### 6.4 运行测试

```bash
ctest --test-dir build-debug --output-on-failure
```

测试覆盖包括：

- Buffer；
- Decoder；
- ConnectionManager；
- EventLoop；
- EpollPoller；
- TimerQueue；
- 服务端集成测试（半关闭与空闲超时场景）。

也可以在 Release 构建目录执行：

```bash
ctest --test-dir build-release --output-on-failure
```

### 6.5 Sanitizer 构建

**AddressSanitizer：**

```bash
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DNETWORK_ENABLE_ASAN=ON

cmake --build build-asan -j"$(nproc)"
ctest --test-dir build-asan --output-on-failure
```

**UndefinedBehaviorSanitizer：**

```bash
cmake -S . -B build-ubsan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DNETWORK_ENABLE_UBSAN=ON

cmake --build build-ubsan -j"$(nproc)"
ctest --test-dir build-ubsan --output-on-failure
```

也可以同时启用：

```bash
-DNETWORK_ENABLE_ASAN=ON -DNETWORK_ENABLE_UBSAN=ON
```

### 6.6 启动服务

```bash
./build-release/main --port 8080 --threads 4
```

主要配置项：

参数 默认值 含义

---

`--port` 8080 监听端口
`--threads` 4 EventLoop 工作线程数
`--backlog` 128 监听队列长度参数
`--max-events` 4096 单次 epoll 等待的事件容量
`--epoll-timeout` 5000 ms epoll 等待超时
`--recv-buffer` 65536 Connection 接收缓冲区初始配置参数

配置也支持通过配置文件加载；命令行参数用于覆盖启动配置。具体解析行为以
`Config` 实现为准。

### 6.7 验证示例服务

另开终端：

```bash
curl -i http://127.0.0.1:8080/
```

示例服务对简单 GET 请求返回 `hello,world`。它用于验证 TCP
连接、分帧和回调链路，不应被视为完整 HTTP 实现。

### 6.8 运行 TCP Benchmark

先构建 Release：

```bash
cmake -S . -B build-release \
  -DCMAKE_BUILD_TYPE=Release

cmake --build build-release -j"$(nproc)"
```

终端一启动服务：

```bash
./build-release/main --port 8080 --threads 4
```

终端二运行固定负载测试脚本：

```bash
chmod +x scripts/benchmark.sh
./scripts/benchmark.sh
```

脚本默认参数：

---

环境变量 默认值 含义

---

`CONNECTIONS` 100 客户端连接数

`REQUESTS_PER_CONNECTION` 1000 每连接请求数

`PAYLOAD_SIZE` 1024 每条消息的 payload
字节数

`REPEATS` 5 重复样本数

`BUILD_DIR` `build-release` 构建目录

`BENCHMARK_BIN` `build-release/benchmark/tcp_benchmark` benchmark 可执行文件

---

例如：

```bash
CONNECTIONS=100 \
REQUESTS_PER_CONNECTION=1000 \
PAYLOAD_SIZE=1024 \
REPEATS=5 \
./scripts/benchmark.sh
```

测试报告写入
`results/benchmark_时间戳.txt`。建议保留原始报告，不要只摘录最高 QPS。

---

## 7. CI 与工程质量

项目通过 GitHub Actions 执行基础工程检查，当前工作流包括：

1.  在 Ubuntu Runner 上安装构建和格式化工具；
2.  配置 Debug 构建；
3.  编译项目；
4.  使用 `clang-format --dry-run --Werror` 检查代码格式；
5.  运行 Buffer、Decoder、ConnectionManager 等测试；
6.  启动服务端并运行半关闭、空闲超时和 EventLoop 相关测试；
7.  采集覆盖率数据并生成报告。

CMake 同时提供 ASan / UBSan
选项，便于在本地构建中检查内存访问和未定义行为问题。

**说明：** CI
通过表示工作流所覆盖的构建、格式和测试步骤通过，不代表所有并发时序、所有异常网络环境或长时间运行场景都已被穷尽验证。

---

## 8. 当前限制与未实现能力

清楚说明边界也是工程设计的一部分。当前版本不包含以下能力：

- **epoll ET 模式**：当前使用 LT 事件模式；
- **连接迁移与动态再均衡**：连接归属于接受它的 EventLoop；
- **通用业务线程池 / Executor**：当前任务队列用于投递到所属
  EventLoop，不是通用 CPU 任务执行器；
- **完整 HTTP 协议栈**：示例只做有限的请求行识别和简单响应；
- **UDP / TLS**：当前项目聚焦 TCP；
- **io_uring**：当前 I/O 后端为 epoll；
- **零拷贝与内存池深度集成**：没有在缺少测量依据时提前引入；
- **生产级背压与资源配额体系**：尚未形成完整的慢客户端治理和全局资源控制方案；
- **跨平台 I/O 后端**：当前面向 Linux，不提供 kqueue / IOCP 抽象。

这些是当前版本的边界，不应在简历或面试中描述为已经实现。

---

## 9. 项目结构

```text
Evolving_Cpp_Network_Library/
├── .github/
│   └── workflows/
│       └── pr-checks.yml
├── benchmark/
│   ├── CMakeLists.txt
│   └── tcp_benchmark.cpp
├── include/
│   ├── Buffer.h
│   ├── Config.h
│   ├── Connection.h
│   ├── ConnectionManager.h
│   ├── EpollPoller.h
│   ├── Event.h
│   ├── EventLoop.h
│   ├── IOEvent.h
│   ├── SocketListener.h
│   ├── TimerQueue.h
│   ├── logger.h
│   └── decoder/
│       ├── Decoder.h
│       ├── DelimiterDecoder.h
│       └── FrameDecoder.h
├── src/
│   ├── Buffer.cpp
│   ├── Connection.cpp
│   ├── ConnectionManager.cpp
│   ├── EpollPoller.cpp
│   ├── EventLoop.cpp
│   ├── SocketListener.cpp
│   ├── TimerQueue.cpp
│   ├── logger.cpp
│   ├── main.cpp
│   └── decoder/
├── test/
│   ├── CMakeLists.txt
│   ├── run_server_tests.sh
│   ├── test_buffer.cpp
│   ├── test_decoder.cpp
│   ├── test_connection_manager.cpp
│   ├── test_event_loop.cpp
│   ├── test_epoll_poller.cpp
│   ├── test_timer_queue.cpp
│   ├── test_connection_half_close.cpp
│   └── test_idle_timeout.cpp
├── scripts/
│   └── benchmark.sh
├── results/
├── CMakeLists.txt
└── README.md
```

以上列出主要目录和模块，省略了部分实现文件及构建产物。

---

## 10. 面试时值得展开的设计问题

相比背诵技术名词，更建议围绕项目中真实存在的实现回答：

1.  **为什么从 select 演进到 epoll？**
    对比就绪事件获取方式、连接规模和用户态遍历成本；同时说明 epoll
    并不意味着所有操作都变成 O(1)。
2.  **为什么使用非阻塞 I/O？** 解释 `EAGAIN`
    的含义，以及读写未完成时如何交还事件循环。
3.  **为什么不能一直监听 EPOLLOUT？** 结合 Socket
    可写状态和空输出缓冲区导致的无效事件说明。
4.  **TCP 粘包、半包如何处理？** 解释 Buffer 与 FrameDecoder
    的边界，以及"不完整时不消费数据"的接口契约。
5.  **fd 复用为什么会造成风险？** 解释 RegistrationId
    如何标识一次注册实例，以及事件分发时为什么还要验证连接。
6.  **为什么选择 SO_REUSEPORT + 多 EventLoop？** 解释每个 Loop
    独立拥有监听 Socket
    和连接集合的好处，以及它没有解决连接迁移和动态负载均衡。
7.  **对端半关闭后为什么不能立即 close？** 从 TCP
    半关闭语义、输入处理和待发送响应三个方面解释。
8.  **eventfd 和 timerfd 分别解决什么问题？** 前者用于 Loop
    唤醒，后者将定时器到期事件接入 epoll。
9.  **如何证明一次优化有效？**
    说明固定负载、多样本、错误数、延迟分位数和测试环境的重要性，并避免只比较单次峰值。

---

## 11. 简历项目描述（可直接改写）

**Evolving C++ Network Library｜Linux C++ 网络库**

- 基于 Linux 非阻塞 Socket、`epoll` 和 Reactor 模型实现模块化 TCP
  网络库，拆分
  `EventLoop`、`EpollPoller`、`Connection`、`ConnectionManager`、`Buffer`
  与 Decoder 等组件。
- 设计 `SO_REUSEPORT` + one EventLoop per thread 的多线程模型，每个
  Loop 独立管理监听 Socket、连接集合和事件轮询；通过 `eventfd`
  实现跨线程任务投递与事件循环唤醒。
- 实现动态 Buffer 与可扩展
  FrameDecoder，支持长度字段和分隔符分帧；通过 RegistrationId 校验
  epoll 事件对应的连接身份，并处理对端半关闭和空闲连接超时。
- 使用 CMake、CTest 和 GitHub Actions
  建立构建、格式检查与集成测试流程；在 Ubuntu 22.04 VM 的固定 TCP
  负载测试中，以 100 连接、每连接 1,000 次请求、1 KiB payload、5
  轮样本完成验证，平均约 **154k QPS**，样本错误数为 0。

> 简历中的性能数字建议保留测试条件，面试时主动说明这是本机 VM
> 回环测试，不将其包装为生产环境性能指标。

---

## 12. 项目总结

这个项目的核心成果是形成了一条可解释的网络处理链路：非阻塞 Socket
接入、epoll 就绪事件分发、EventLoop 线程归属、Connection
生命周期管理、Buffer 数据暂存、Decoder
消息分帧，以及定时器和任务唤醒机制。

在架构上，项目选择了与当前实现规模匹配的方案：使用 `SO_REUSEPORT`
组织多个独立 EventLoop，以 RegistrationId 处理连接注册身份，以 Buffer /
Decoder 分离字节存储与消息边界，以 eventfd / timerfd
分别处理唤醒和定时事件。

在工程验证上，项目提供构建配置、测试入口、CI 工作流和固定负载
benchmark。性能结果保留测试环境、样本数量和错误数，明确区分已实现能力与尚未覆盖的扩展方向。

**项目完成的标准不是功能列表无限增长，而是核心设计能够讲清楚、关键行为有测试、性能结论有测量依据、已知限制不被隐藏。**
