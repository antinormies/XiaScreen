cmake_minimum_required(VERSION 3.22)

project(
    XiaScreen
    VERSION 0.1.0
    DESCRIPTION "XiaScreen (works.dreamteam.xiascreen) cross-OS C++20 low-latency 1080p60 screen-copy listener"
    LANGUAGES CXX
)

option(XIASCREEN_BUILD_PC_BRIDGE "Build the cross-OS pc-bridge (xiascreen) executable" ON)
option(XIASCREEN_BUILD_TESTS "Build GoogleTest unit tests" ON)
option(XIASCREEN_ENABLE_SANITIZERS "Enable ASan + UBSan on GCC/Clang" OFF)
set(XIASCREEN_NATIVE_VIEWER "AUTO" CACHE STRING "Enable native C++20 SDL3 + FFmpeg PC viewer (AUTO, ON, OFF)")
set_property(CACHE XIASCREEN_NATIVE_VIEWER PROPERTY STRINGS AUTO ON OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(xiascreen_warnings INTERFACE)
if(MSVC)
    target_compile_options(xiascreen_warnings INTERFACE /W4 /WX /permissive- /utf-8)
    target_compile_definitions(xiascreen_warnings INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
else()
    target_compile_options(xiascreen_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)
    if(XIASCREEN_ENABLE_SANITIZERS)
        target_compile_options(xiascreen_warnings INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(xiascreen_warnings INTERFACE -fsanitize=address,undefined)
    endif()
endif()

include(FetchContent)

if(XIASCREEN_BUILD_TESTS)
    enable_testing()
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(googletest)
endif()

if(XIASCREEN_BUILD_PC_BRIDGE)
    FetchContent_Declare(
        asio
        GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
        GIT_TAG asio-1-32-0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(asio)

    add_library(asio_standalone INTERFACE)
    target_include_directories(asio_standalone SYSTEM INTERFACE "${asio_SOURCE_DIR}/asio/include")
    target_compile_definitions(asio_standalone INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED)
    if(WIN32)
        target_link_libraries(asio_standalone INTERFACE ws2_32 mswsock winmm avrt)
    else()
        find_package(Threads REQUIRED)
        target_link_libraries(asio_standalone INTERFACE Threads::Threads)
    endif()
endif()

add_subdirectory(core)

if(XIASCREEN_BUILD_PC_BRIDGE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/pc-bridge/CMakeLists.txt")
    add_subdirectory(pc-bridge)
endif()
