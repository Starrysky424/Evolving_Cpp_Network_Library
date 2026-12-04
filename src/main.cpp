
#include "Config.h"
#include "EventLoop.h"
#include "decoder/DelimiterDecoder.h"
#include "logger.h"

#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

// 信号处理函数只修改 sig_atomic_t。
volatile std::sig_atomic_t stopping = 0;

void signal_handler(int) {
    stopping = 1;
}

std::string make_response(const std::string& message) {
    if (message.find("HTTP/") != std::string::npos) {
        return "HTTP/1.1 200 OK\r\n"
               "Content-Type: text/plain\r\n"
               "Content-Length: 12\r\n"
               "Connection: keep-alive\r\n"
               "\r\n"
               "hello,world\n";
    }

    return message;
}

}  // namespace

int main(int argc, char** argv) {
    Config config;

    try {
        config.init(argc, argv);

        if (config.dump_config_) {
            config.print();
            return 0;
        }

        if (config.thread_count <= 0) {
            LOG_ERROR("thread_count must be positive, got %d", config.thread_count);

            return 1;
        }

        if (config.port < 0 || config.port > 65535) {
            LOG_ERROR("invalid port: %d", config.port);

            return 1;
        }

        ::signal(SIGPIPE, SIG_IGN);
        ::signal(SIGINT, signal_handler);
        ::signal(SIGTERM, signal_handler);

        const std::size_t thread_count = static_cast<std::size_t>(config.thread_count);

        std::vector<std::unique_ptr<EventLoop>> loops;
        std::vector<std::thread> threads;

        loops.reserve(thread_count);
        threads.reserve(thread_count);

        try {
            // 第一步：创建所有 EventLoop。
            //
            // 每个 EventLoop 都会创建自己的 Listener、
            // EpollPoller、ConnectionManager 和 TimerQueue。
            //
            // SO_REUSEPORT 允许这些 Listener 绑定同一个端口。
            for (std::size_t i = 0; i < thread_count; ++i) {
                auto loop = std::make_unique<EventLoop>(config);

                loop->setDecoder(std::make_unique<DelimiterDecoder>("\r\n\r\n"));

                loop->set_message_callback([](Connection& connection, const std::string& message) {
                    const std::string response = make_response(message);

                    connection.output_buffer().add_data(response.data(), response.size());
                });

                loops.push_back(std::move(loop));
            }

            // 第二步：每个 EventLoop 对应一个工作线程。
            for (std::size_t i = 0; i < thread_count; ++i) {
                EventLoop* loop = loops[i].get();

                threads.emplace_back([loop, i]() {
                    LOG_INFO("EventLoop worker %zu starting", i);

                    loop->run();

                    LOG_INFO("EventLoop worker %zu exited", i);
                });
            }

            LOG_INFO("Server started with %zu EventLoop workers", thread_count);

            // 第三步：主线程负责等待退出信号，
            // 同时检查工作 Loop 是否意外退出。
            bool unexpected_exit = false;

            while (stopping == 0) {
                for (const auto& loop : loops) {
                    if (loop->isStopped()) {
                        LOG_ERROR("An EventLoop worker exited unexpectedly");

                        unexpected_exit = true;
                        stopping = 1;
                        break;
                    }
                }

                if (stopping == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }

            // 第四步：向所有 EventLoop 发送停止请求。
            for (auto& loop : loops) {
                loop->stop();
            }

            // 第五步：等待所有工作线程真正退出。
            for (auto& thread : threads) {
                if (thread.joinable()) {
                    thread.join();
                }
            }

            LOG_INFO("TCP server stopped");

            return unexpected_exit ? 1 : 0;

        } catch (...) {
            // 创建线程或初始化过程中发生异常时，
            // 停止已经创建的 EventLoop，并回收已启动线程。
            for (auto& loop : loops) {
                loop->stop();
            }

            for (auto& thread : threads) {
                if (thread.joinable()) {
                    thread.join();
                }
            }

            throw;
        }

    } catch (const std::exception& error) {
        std::cerr << "Server exception: " << error.what() << std::endl;

        return 1;
    }
}
