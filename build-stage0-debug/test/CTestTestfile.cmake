# CMake generated Testfile for 
# Source directory: /home/starrysky/evolvingcnetworklibrary/test
# Build directory: /home/starrysky/evolvingcnetworklibrary/build-stage0-debug/test
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test(buffer "/home/starrysky/evolvingcnetworklibrary/build-stage0-debug/test/test_buffer")
set_tests_properties(buffer PROPERTIES  TIMEOUT "10" _BACKTRACE_TRIPLES "/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;50;add_test;/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;0;")
add_test(decoder "/home/starrysky/evolvingcnetworklibrary/build-stage0-debug/test/test_decoder")
set_tests_properties(decoder PROPERTIES  TIMEOUT "10" _BACKTRACE_TRIPLES "/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;55;add_test;/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;0;")
add_test(connection_manager "/home/starrysky/evolvingcnetworklibrary/build-stage0-debug/test/test_connection_manager")
set_tests_properties(connection_manager PROPERTIES  TIMEOUT "10" _BACKTRACE_TRIPLES "/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;60;add_test;/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;0;")
add_test(event_loop "/home/starrysky/evolvingcnetworklibrary/build-stage0-debug/test/test_event_loop")
set_tests_properties(event_loop PROPERTIES  TIMEOUT "10" _BACKTRACE_TRIPLES "/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;65;add_test;/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;0;")
add_test(server_integration "/usr/bin/bash" "/home/starrysky/evolvingcnetworklibrary/test/run_server_tests.sh" "/home/starrysky/evolvingcnetworklibrary/build-stage0-debug/main" "/home/starrysky/evolvingcnetworklibrary/build-stage0-debug/test/test_connection_half_close" "/home/starrysky/evolvingcnetworklibrary/build-stage0-debug/test/test_idle_timeout")
set_tests_properties(server_integration PROPERTIES  RUN_SERIAL "TRUE" TIMEOUT "90" _BACKTRACE_TRIPLES "/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;89;add_test;/home/starrysky/evolvingcnetworklibrary/test/CMakeLists.txt;0;")
