cmake_minimum_required(VERSION 3.22)
project(KirakaraAndroid LANGUAGES CXX)

if(NOT ANDROID OR NOT ANDROID_ABI STREQUAL "arm64-v8a" OR ANDROID_PLATFORM_LEVEL LESS 29)
    message(FATAL_ERROR "Use Android NDK arm64-v8a, API 29 or newer")
endif()

get_filename_component(show_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(KIRAKARA_SKIA_INCLUDE_DIR "$ENV{KIRAKARA_SKIA_INCLUDE_DIR}" CACHE PATH "Skia m159.1")
set(KIRAKARA_SKIA_ANDROID_LIB_DIR "$ENV{KIRAKARA_SKIA_ANDROID_LIB_DIR}" CACHE PATH "Skia arm64 archive directory")
if(NOT KIRAKARA_SKIA_INCLUDE_DIR)
    set(KIRAKARA_SKIA_INCLUDE_DIR "${show_root}/build-deps/android/skia" CACHE PATH "" FORCE)
endif()
if(NOT KIRAKARA_SKIA_ANDROID_LIB_DIR)
    set(KIRAKARA_SKIA_ANDROID_LIB_DIR "${show_root}/build-deps/android/skia-binaries")
endif()

set(KIRAKARA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(KIRAKARA_BUILD_SKIA ON CACHE BOOL "" FORCE)
set(KIRAKARA_SKIA_LIBRARY "${KIRAKARA_SKIA_ANDROID_LIB_DIR}/libskia.a" CACHE FILEPATH "" FORCE)
set(KIRAKARA_SKIA_DEFINITIONS "SK_GANESH;SK_GL;SK_RELEASE" CACHE STRING "" FORCE)
if(NOT EXISTS "${KIRAKARA_SKIA_LIBRARY}" OR NOT EXISTS "${KIRAKARA_SKIA_INCLUDE_DIR}/include/core/SkCanvas.h")
    message(FATAL_ERROR "Missing arm64 Skia. See apps/show_host_android/README.md")
endif()
add_subdirectory("${show_root}" show)
add_subdirectory("${show_root}/apps/show_host_shared/overlay" overlay)

add_library(android_stage STATIC stage/stage.cpp)
target_compile_features(android_stage PUBLIC cxx_std_20)
target_link_libraries(android_stage PUBLIC Kirakara::ShowSkia)
foreach(lib skshaper skunicode_icu skunicode_core)
    target_link_libraries(android_stage PUBLIC "${KIRAKARA_SKIA_ANDROID_LIB_DIR}/lib${lib}.a")
endforeach()
target_link_libraries(android_stage PUBLIC kirakara_skia_sdk EGL GLESv3 android log z)

add_library(android_media STATIC
    media/source.cpp
    audio/mixer.cpp
    audio/audio.cpp)
target_compile_features(android_media PUBLIC cxx_std_20)
target_include_directories(android_media SYSTEM PRIVATE "${show_root}/third_party")
target_link_libraries(android_media PUBLIC mediandk aaudio)
option(KIRAKARA_SILENT_TEST "Force silence at the device callback for tests" OFF)
add_library(kirakara_host SHARED
    host/bridge.cpp
    stage/frame_loop.cpp
    stage/graphics.cpp
    media/video.cpp
    media/media.cpp
    host/session.cpp
    host/host.cpp)
target_sources(kirakara_host PRIVATE
    cast/cast_http.cpp
    cast/cast.cpp
    ../show_host/cast/aac_adts_packetizer.cpp
    ../show_host/cast/mpeg_ts_muxer.cpp
    ../show_host/cast/mpeg_ts_stream_buffer.cpp)
set_target_properties(kirakara_host PROPERTIES OUTPUT_NAME "show_host")
target_link_libraries(kirakara_host PRIVATE kirakara_show_host_hud android_stage android_media)
target_compile_options(kirakara_host PRIVATE -Wall -Wextra -fvisibility=hidden)
target_link_options(kirakara_host PRIVATE "-Wl,--exclude-libs,ALL" "-Wl,-z,max-page-size=16384")

if(KIRAKARA_SILENT_TEST)
    target_compile_definitions(android_media PUBLIC KIRAKARA_SILENT_TEST)
else()
    include("${show_root}/tools/collect_host_binary.cmake")
    kirakara_collect_host_binary(kirakara_host)
endif()

option(KIRAKARA_ANDROID_CHECKS "Build adb test binaries" OFF)
if(KIRAKARA_ANDROID_CHECKS)
    add_executable(show_android_frame "${show_root}/tests/android_frame_tests.cpp")
    target_include_directories(show_android_frame PRIVATE "${show_root}/src/skia")
    target_link_libraries(show_android_frame PRIVATE android_stage)
    if(KIRAKARA_SILENT_TEST)
        add_executable(show_android_audio "${show_root}/tests/android_audio_tests.cpp")
        target_link_libraries(show_android_audio PRIVATE android_media)
    endif()
endif()
