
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

// 判断消息是否包含合法格式的 HTTP/1.0 或 HTTP/1.1 请求行。
// 这里只负责示例程序的简单请求识别，不是完整 HTTP Parser。
bool parse_http_request_line(const std::string& message, std::string& method) {
    const auto line_end = message.find("\r\n");

    if (line_end == std::string::npos) {
        return false;
    }

    const auto first_space = message.find(' ');

    if (first_space == std::string::npos || first_space == 0 || first_space >= line_end) {
        return false;
    }

    const auto second_space = message.find(' ', first_space + 1);

    if (second_space == std::string::npos || second_space <= first_space + 1 ||
        second_space >= line_end) {
        return false;
    }

    const std::string version = message.substr(second_space + 1, line_end - second_space - 1);

    if (version != "HTTP/1.0" && version != "HTTP/1.1") {
        return false;
    }

    method = message.substr(0, first_space);

    return true;
}

std::string make_http_response(int status_code, const std::string& status_text,
                               const std::string& body) {
    return "HTTP/1.1 " + std::to_string(status_code) + " " + status_text +
           "\r\n"
           "Content-Type: text/plain\r\n"
           "Content-Length: " +
           std::to_string(body.size()) +
           "\r\n"
           "Connection: keep-alive\r\n"
           "\r\n" +
           body;
}

// 应用层业务处理。
// 输入已经是一条由 FrameDecoder 提取出来的完整消息。
std::string make_response(const std::string& message) {
    std::string method;

    if (!parse_http_request_line(message, method)) {
        // 普通文本 Echo 示例。
        return message;
    }

    if (method != "GET") {
        return make_http_response(405, "Method Not Allowed", "method not supported\n");
    }

    return make_http_response(200, "OK", "hello,world\n");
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
            // 创建所有 EventLoop。
            //
            // 每个 EventLoop 都拥有自己的 Listener、
            // EpollPoller、ConnectionManager 和 TimerQueue。
            //
            // 每个 Loop 使用独立的 Decoder 配置。
            for (std::size_t i = 0; i < thread_count; ++i) {
                auto loop = std::make_unique<EventLoop>(config);

                // 当前示例采用 HTTP 请求头结束符进行分帧。
                //
                // 注意：这是简单的请求头分帧示例，
                // 不支持完整 HTTP 消息体和 chunked 编码。
                loop->setDecoder(
                    std::make_unique<DelimiterDecoder>("\r\n\r\n", 64U * 1024U * 1024U));

                // 回调接收到的是一条完整消息，而不是一次 recv() 的原始数据。
                loop->set_message_callback([](Connection& connection, const std::string& message) {
                    const std::string response = make_response(message);

                    connection.output_buffer().add_data(response.data(), response.size());
                });

                loops.push_back(std::move(loop));
            }

            // 每个 EventLoop 对应一个工作线程。
            for (std::size_t i = 0; i < thread_count; ++i) {
                EventLoop* loop = loops[i].get();

                threads.emplace_back([loop, i]() {
                    LOG_INFO("EventLoop worker %zu starting", i);

                    loop->run();

                    LOG_INFO("EventLoop worker %zu exited", i);
                });
            }

            LOG_INFO("Server started with %zu EventLoop workers", thread_count);

            // 主线程等待退出信号，同时检查工作 Loop 是否意外退出。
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

            // 向所有 EventLoop 发送停止请求。
            for (auto& loop : loops) {
                loop->stop();
            }

            // 等待所有工作线程退出。
            for (auto& thread : threads) {
                if (thread.joinable()) {
                    thread.join();
                }
            }

            LOG_INFO("TCP server stopped");

            return unexpected_exit ? 1 : 0;

        } catch (...) {
            // 初始化或线程创建过程中发生异常时回收资源。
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
