
cmake_minimum_required(VERSION 3.10)

# 所有测试统一链接网络库
function(add_network_test target_name source_file)
    add_executable(${target_name}
        ${source_file}
    )

    target_link_libraries(${target_name}
        PRIVATE
            network_lib
            pthread
    )

    # Release 下也保留 assert 检查
    target_compile_options(${target_name}
        PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-UNDEBUG>
    )
endfunction()

# 单元测试
add_network_test(test_buffer
    test_buffer.cpp
)

add_network_test(test_decoder
    test_decoder.cpp
)

add_network_test(test_connection_manager
    test_connection_manager.cpp
)

add_network_test(test_event_loop
    test_event_loop.cpp
)

add_network_test(test_epoll_poller
    test_epoll_poller.cpp
)

# 集成测试程序
add_network_test(test_idle_timeout
    test_idle_timeout.cpp
)

add_network_test(test_connection_half_close
    test_connection_half_close.cpp
)

# 注册单元测试
add_test(
    NAME buffer
    COMMAND test_buffer
)

add_test(
    NAME decoder
    COMMAND test_decoder
)

add_test(
    NAME connection_manager
    COMMAND test_connection_manager
)

add_test(
    NAME event_loop
    COMMAND test_event_loop
)

add_test(
    NAME epoll_poller
    COMMAND test_epoll_poller
)

set_tests_properties(
    buffer
    decoder
    connection_manager
    event_loop
    epoll_poller
    PROPERTIES
        TIMEOUT 10
)

# 集成测试依赖 Bash
find_program(BASH_EXECUTABLE bash)

if(NOT BASH_EXECUTABLE)
    message(FATAL_ERROR "Bash is required to run server integration tests")
endif()

add_test(
    NAME server_integration
    COMMAND
        ${BASH_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/run_server_tests.sh
        $<TARGET_FILE:main>
        $<TARGET_FILE:test_connection_half_close>
        $<TARGET_FILE:test_idle_timeout>
)

set_tests_properties(
    server_integration
    PROPERTIES
        TIMEOUT 90
        RUN_SERIAL TRUE
)
