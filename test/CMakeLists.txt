
# ============================================================
# Test Helper
# ============================================================

function(add_network_test target_name source_file)
    add_executable(${target_name}
        ${source_file}
    )

    target_link_libraries(${target_name}
        PRIVATE
            network_lib
            Threads::Threads
    )

    # Release 默认定义 NDEBUG。
    # 测试程序需要保留 assert，因此显式取消该定义。
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target_name}
            PRIVATE
                -UNDEBUG
        )
    endif()

    add_test(
        NAME ${target_name}
        COMMAND $<TARGET_FILE:${target_name}>
    )

    set_tests_properties(${target_name}
        PROPERTIES
            TIMEOUT 15
    )
endfunction()

# ============================================================
# Unit Tests
# ============================================================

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

add_network_test(test_timer_queue
    test_timer_queue.cpp
)

# ============================================================
# Integration Tests
# ============================================================

add_executable(test_idle_timeout
    test_idle_timeout.cpp
)

target_link_libraries(test_idle_timeout
    PRIVATE
        network_lib
        Threads::Threads
)

add_executable(test_connection_half_close
    test_connection_half_close.cpp
)

target_link_libraries(test_connection_half_close
    PRIVATE
        network_lib
        Threads::Threads
    )

# ============================================================
# Server Integration Test
# ============================================================

find_program(BASH_EXECUTABLE bash)

if(NOT BASH_EXECUTABLE)
    message(FATAL_ERROR
        "Bash is required to run server integration tests"
    )
endif()

add_test(
    NAME server_integration
    COMMAND
        ${BASH_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/run_server_tests.sh"
        $<TARGET_FILE:main>
        $<TARGET_FILE:test_connection_half_close>
        $<TARGET_FILE:test_idle_timeout>
)

set_tests_properties(server_integration
    PROPERTIES
        TIMEOUT 90
        RUN_SERIAL TRUE
)
