add_library(xiascreen_core STATIC
    src/scrcpy_protocol.cpp
    src/control_codec.cpp
    src/direct_protocol.cpp
    src/ws_wire.cpp
    src/session_watchdog.cpp
)

target_include_directories(xiascreen_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(xiascreen_core
    PRIVATE
        xiascreen_warnings
)

if(XIASCREEN_BUILD_TESTS)
    add_executable(xiascreen_core_tests
        tests/scrcpy_protocol_test.cpp
        tests/control_codec_test.cpp
        tests/direct_protocol_test.cpp
        tests/ws_wire_test.cpp
        tests/spsc_ring_buffer_test.cpp
        tests/session_watchdog_test.cpp
    )

    target_link_libraries(xiascreen_core_tests
        PRIVATE
            xiascreen_core
            xiascreen_warnings
            GTest::gtest_main
    )

    include(GoogleTest)
    gtest_discover_tests(xiascreen_core_tests)
endif()
