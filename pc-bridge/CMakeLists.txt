set(PC_BRIDGE_PLATFORM_SOURCES "")
if(WIN32)
    list(APPEND PC_BRIDGE_PLATFORM_SOURCES src/platform/platform_windows.cpp)
else()
    list(APPEND PC_BRIDGE_PLATFORM_SOURCES src/platform/platform_linux.cpp)
endif()

# Optional Native C++20 PC Viewer (SDL3 + FFmpeg libavcodec/libavutil/libswresample).
# Auto-detected by default so minimal CI builds without desktop media libraries still succeed.
set(XIASCREEN_HAS_NATIVE_VIEWER OFF)
set(XIASCREEN_NATIVE_SOURCES "")
set(XIASCREEN_NATIVE_LIBS "")
set(XIASCREEN_NATIVE_INCLUDE_DIRS "")

if(NOT XIASCREEN_NATIVE_VIEWER STREQUAL "OFF")
    find_package(SDL3 QUIET CONFIG)
    find_package(PkgConfig QUIET)

    set(_have_sdl3 OFF)
    if(TARGET SDL3::SDL3)
        set(_have_sdl3 ON)
        list(APPEND XIASCREEN_NATIVE_LIBS SDL3::SDL3)
    elseif(PkgConfig_FOUND)
        pkg_check_modules(SDL3_PKG QUIET IMPORTED_TARGET sdl3)
        if(SDL3_PKG_FOUND)
            set(_have_sdl3 ON)
            list(APPEND XIASCREEN_NATIVE_LIBS PkgConfig::SDL3_PKG)
        endif()
    endif()

    set(_have_ffmpeg OFF)
    if(PkgConfig_FOUND)
        pkg_check_modules(FFMPEG_PKG QUIET IMPORTED_TARGET libavcodec libavutil libswresample)
        if(FFMPEG_PKG_FOUND)
            set(_have_ffmpeg ON)
            list(APPEND XIASCREEN_NATIVE_LIBS PkgConfig::FFMPEG_PKG)
        endif()
    endif()

    if(NOT _have_ffmpeg)
        find_path(FFMPEG_AVCODEC_INCLUDE_DIR libavcodec/avcodec.h)
        find_library(FFMPEG_AVCODEC_LIBRARY avcodec)
        find_library(FFMPEG_AVUTIL_LIBRARY avutil)
        find_library(FFMPEG_SWRESAMPLE_LIBRARY swresample)
        if(FFMPEG_AVCODEC_INCLUDE_DIR AND FFMPEG_AVCODEC_LIBRARY AND FFMPEG_AVUTIL_LIBRARY AND FFMPEG_SWRESAMPLE_LIBRARY)
            set(_have_ffmpeg ON)
            list(APPEND XIASCREEN_NATIVE_INCLUDE_DIRS "${FFMPEG_AVCODEC_INCLUDE_DIR}")
            list(APPEND XIASCREEN_NATIVE_LIBS
                "${FFMPEG_AVCODEC_LIBRARY}"
                "${FFMPEG_AVUTIL_LIBRARY}"
                "${FFMPEG_SWRESAMPLE_LIBRARY}"
            )
        endif()
    endif()

    if(_have_sdl3 AND _have_ffmpeg)
        set(XIASCREEN_HAS_NATIVE_VIEWER ON)
        list(APPEND XIASCREEN_NATIVE_SOURCES
            src/native/ffmpeg_decoders.cpp
            src/native/sdl_native_viewer.cpp
        )
        message(STATUS "XiaScreen Native PC Viewer: ENABLED (SDL3 + FFmpeg)")
    elseif(XIASCREEN_NATIVE_VIEWER STREQUAL "ON")
        message(FATAL_ERROR "XIASCREEN_NATIVE_VIEWER=ON requires SDL3 and FFmpeg (libavcodec, libavutil, libswresample)")
    else()
        message(STATUS "XiaScreen Native PC Viewer: DISABLED (SDL3 or FFmpeg not found; building browser/OBS bridge only)")
    endif()
endif()

find_package(OpenSSL REQUIRED)
find_package(PkgConfig QUIET)

set(XIASCREEN_DIRECT_LIBS OpenSSL::SSL OpenSSL::Crypto)
set(XIASCREEN_HAS_LIBUSB OFF)
set(XIASCREEN_HAS_QRENCODE OFF)

if(PkgConfig_FOUND)
    pkg_check_modules(LIBUSB_PKG QUIET IMPORTED_TARGET libusb-1.0)
    if(LIBUSB_PKG_FOUND)
        set(XIASCREEN_HAS_LIBUSB ON)
        list(APPEND XIASCREEN_DIRECT_LIBS PkgConfig::LIBUSB_PKG)
        message(STATUS "XiaScreen USB AOA Host: ENABLED (libusb-1.0)")
    endif()

    pkg_check_modules(QRENCODE_PKG QUIET IMPORTED_TARGET libqrencode)
    if(QRENCODE_PKG_FOUND)
        set(XIASCREEN_HAS_QRENCODE ON)
        list(APPEND XIASCREEN_DIRECT_LIBS PkgConfig::QRENCODE_PKG)
        message(STATUS "XiaScreen QR Pairing Renderer: ENABLED (libqrencode)")
    endif()
endif()

set(XIASCREEN_HAS_STUDIO OFF)
set(XIASCREEN_STUDIO_SOURCES "")
set(XIASCREEN_STUDIO_LIBS "")
set(XIASCREEN_STUDIO_INCLUDE_DIRS "")

if(PkgConfig_FOUND)
    pkg_check_modules(FFMPEG_STUDIO_PKG QUIET IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
    if(FFMPEG_STUDIO_PKG_FOUND)
        set(XIASCREEN_HAS_STUDIO ON)
        list(APPEND XIASCREEN_STUDIO_LIBS PkgConfig::FFMPEG_STUDIO_PKG)
    endif()
endif()

if(NOT XIASCREEN_HAS_STUDIO)
    find_path(FFMPEG_STUDIO_INCLUDE_DIR libavformat/avformat.h)
    find_library(FFMPEG_AVFORMAT_LIB avformat)
    find_library(FFMPEG_AVCODEC_LIB avcodec)
    find_library(FFMPEG_AVUTIL_LIB avutil)
    find_library(FFMPEG_SWSCALE_LIB swscale)
    find_library(FFMPEG_SWRESAMPLE_LIB swresample)
    if(FFMPEG_STUDIO_INCLUDE_DIR AND FFMPEG_AVFORMAT_LIB AND FFMPEG_AVCODEC_LIB AND FFMPEG_AVUTIL_LIB AND FFMPEG_SWSCALE_LIB AND FFMPEG_SWRESAMPLE_LIB)
        set(XIASCREEN_HAS_STUDIO ON)
        list(APPEND XIASCREEN_STUDIO_INCLUDE_DIRS "${FFMPEG_STUDIO_INCLUDE_DIR}")
        list(APPEND XIASCREEN_STUDIO_LIBS
            "${FFMPEG_AVFORMAT_LIB}"
            "${FFMPEG_AVCODEC_LIB}"
            "${FFMPEG_AVUTIL_LIB}"
            "${FFMPEG_SWSCALE_LIB}"
            "${FFMPEG_SWRESAMPLE_LIB}"
        )
    endif()
endif()

if(XIASCREEN_HAS_STUDIO)
    list(APPEND XIASCREEN_STUDIO_SOURCES
        src/studio/studio_protocol.cpp
        src/studio/studio_audio_mixer.cpp
        src/studio/studio_compositor.cpp
        src/studio/studio_broadcast.cpp
        src/studio/studio_engine.cpp
    )
    if(NOT XIASCREEN_HAS_NATIVE_VIEWER)
        list(APPEND XIASCREEN_STUDIO_SOURCES src/native/ffmpeg_decoders.cpp)
    endif()
    message(STATUS "XiaScreen Native Studio Media Pipeline: ENABLED (libavformat + libavcodec + libswscale)")
else()
    message(STATUS "XiaScreen Native Studio Media Pipeline: DISABLED (FFmpeg libavformat/libswscale not found)")
endif()

add_library(xiascreen_bridge_lib STATIC
    ${PC_BRIDGE_PLATFORM_SOURCES}
    ${XIASCREEN_NATIVE_SOURCES}
    ${XIASCREEN_STUDIO_SOURCES}
    src/adb/adb_client.cpp
    src/adb/companion_reverse_manager.cpp
    src/direct/direct_receiver.cpp
    src/direct/pairing_store.cpp
    src/direct/tls_identity.cpp
    src/direct/usb_aoa_host.cpp
    src/net/http_ws_server.cpp
    src/net/status_http_server.cpp
    src/session/scrcpy_session.cpp
    src/session/stream_controls.cpp
    src/status/companion_status.cpp
)

target_include_directories(xiascreen_bridge_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/generated"
)

if(XIASCREEN_NATIVE_INCLUDE_DIRS)
    target_include_directories(xiascreen_bridge_lib SYSTEM PUBLIC ${XIASCREEN_NATIVE_INCLUDE_DIRS})
endif()

if(XIASCREEN_STUDIO_INCLUDE_DIRS)
    target_include_directories(xiascreen_bridge_lib SYSTEM PUBLIC ${XIASCREEN_STUDIO_INCLUDE_DIRS})
endif()

target_link_libraries(xiascreen_bridge_lib
    PUBLIC
        xiascreen_core
        asio_standalone
        ${XIASCREEN_DIRECT_LIBS}
        ${XIASCREEN_NATIVE_LIBS}
        ${XIASCREEN_STUDIO_LIBS}
    PRIVATE
        xiascreen_warnings
)

if(XIASCREEN_HAS_STUDIO)
    target_compile_definitions(xiascreen_bridge_lib PUBLIC XIASCREEN_HAS_STUDIO=1)
    if(_have_sdl3)
        target_compile_definitions(xiascreen_bridge_lib PUBLIC XIASCREEN_HAS_STUDIO_SDL3=1)
    endif()
endif()

if(XIASCREEN_HAS_LIBUSB)
    target_compile_definitions(xiascreen_bridge_lib PUBLIC XIASCREEN_HAS_LIBUSB=1)
endif()

if(XIASCREEN_HAS_QRENCODE)
    target_compile_definitions(xiascreen_bridge_lib PUBLIC XIASCREEN_HAS_QRENCODE=1)
endif()

if(XIASCREEN_HAS_NATIVE_VIEWER)
    target_compile_definitions(xiascreen_bridge_lib PUBLIC XIASCREEN_HAS_NATIVE_VIEWER=1)
endif()

if(WIN32)
    target_link_libraries(xiascreen_bridge_lib PRIVATE shell32 iphlpapi)
endif()

add_executable(xiascreen
    src/main.cpp
)

target_link_libraries(xiascreen
    PRIVATE
        xiascreen_bridge_lib
        xiascreen_warnings
)

if(XIASCREEN_HAS_STUDIO)
    add_executable(xiascreen-studio
        src/studio/studio_main.cpp
    )

    target_link_libraries(xiascreen-studio
        PRIVATE
            xiascreen_bridge_lib
            xiascreen_warnings
    )
endif()

if(XIASCREEN_BUILD_TESTS)
    set(XIASCREEN_STUDIO_TEST_SOURCES "")
    if(XIASCREEN_HAS_STUDIO)
        list(APPEND XIASCREEN_STUDIO_TEST_SOURCES tests/studio_pipeline_test.cpp)
    endif()

    add_executable(xiascreen_bridge_tests
        tests/adb_parser_test.cpp
        tests/companion_reverse_manager_test.cpp
        tests/companion_status_test.cpp
        tests/device_suppression_test.cpp
        tests/direct_receiver_test.cpp
        tests/http_ws_server_test.cpp
        tests/native_pipeline_test.cpp
        tests/platform_timing_test.cpp
        tests/status_http_server_test.cpp
        tests/stream_controls_test.cpp
        ${XIASCREEN_STUDIO_TEST_SOURCES}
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
