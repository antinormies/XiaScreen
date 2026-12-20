set(PC_BRIDGE_PLATFORM_SOURCES "")
if(WIN32)
    list(APPEND PC_BRIDGE_PLATFORM_SOURCES src/platform/platform_windows.cpp)
else()
    list(APPEND PC_BRIDGE_PLATFORM_SOURCES src/platform/platform_linux.cpp)
endif()

add_library(xiascreen_bridge_lib STATIC
    ${PC_BRIDGE_PLATFORM_SOURCES}
    src/adb/adb_client.cpp
    src/adb/companion_reverse_manager.cpp
    src/net/http_ws_server.cpp
    src/net/status_http_server.cpp
    src/session/scrcpy_session.cpp
    src/status/companion_status.cpp
)

target_include_directories(xiascreen_bridge_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/generated"
)

target_link_libraries(xiascreen_bridge_lib
    PUBLIC
        xiascreen_core
        asio_standalone
    PRIVATE
        xiascreen_warnings
)

if(WIN32)
    target_link_libraries(xiascreen_bridge_lib PRIVATE shell32)
endif()

add_executable(xiascreen
    src/main.cpp
)

target_link_libraries(xiascreen
    PRIVATE
        xiascreen_bridge_lib
        xiascreen_warnings
)

if(XIASCREEN_BUILD_TESTS)
    add_executable(xiascreen_bridge_tests
        tests/adb_parser_test.cpp
        tests/companion_reverse_manager_test.cpp
        tests/companion_status_test.cpp
        tests/http_ws_server_test.cpp
        tests/platform_timing_test.cpp
        tests/status_http_server_test.cpp
    )

    target_link_libraries(xiascreen_bridge_tests
        PRIVATE
            xiascreen_bridge_lib
            xiascreen_warnings
            GTest::gtest_main
    )

    include(GoogleTest)
    gtest_discover_tests(xiascreen_bridge_tests)
endif()
