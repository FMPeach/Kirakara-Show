cmake_minimum_required(VERSION 3.20)

project(KirakaraShow VERSION 0.1.0 LANGUAGES CXX)

option(KIRAKARA_BUILD_TESTS "Build Kirakara Show tests" ON)
option(KIRAKARA_BUILD_SKIA "Build Kirakara Show Skia renderer" OFF)
option(KIRAKARA_BUILD_IOS_HOST "Build Kirakara Show iPadOS playback framework" OFF)
option(KIRAKARA_BUILD_MACOS_DEMO "Build Kirakara Show macOS Skia + Metal demo" ON)
option(KIRAKARA_BUILD_MACOS_HOST "Build Kirakara Show macOS playback library" OFF)

add_library(kirakara_show
    src/font_request.cpp
    src/json_value.cpp
    src/lrc_parser.cpp
    src/project_parser.cpp
    src/song_title.cpp
    src/stage_frame.cpp
    src/stage_overlay.cpp
    src/timeline.cpp
    src/config.cpp
)
add_library(Kirakara::Show ALIAS kirakara_show)

target_compile_features(kirakara_show PUBLIC cxx_std_20)
target_include_directories(kirakara_show
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(kirakara_show PRIVATE /W4 /permissive-)
else()
    target_compile_options(kirakara_show PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(KIRAKARA_BUILD_TESTS)
    enable_testing()
    add_executable(kirakara_show_shared_playback_tests tests/shared_playback_tests.cpp)
    target_compile_features(kirakara_show_shared_playback_tests PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_shared_playback_tests COMMAND kirakara_show_shared_playback_tests)

    add_executable(kirakara_show_macos_video_refill_tests tests/macos_video_refill_tests.cpp)
    target_compile_features(kirakara_show_macos_video_refill_tests PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_macos_video_refill_tests COMMAND kirakara_show_macos_video_refill_tests)

    add_executable(kirakara_show_android_cast_timing_tests tests/android_cast_timing_tests.cpp)
    target_compile_features(kirakara_show_android_cast_timing_tests PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_android_cast_timing_tests COMMAND kirakara_show_android_cast_timing_tests)

    add_executable(kirakara_show_android_video_buffer_tests
        tests/android_video_buffer_tests.cpp
        apps/show_host/stage/native_stage_program_clock.cpp
        apps/show_host/cast/cast_program_clock.cpp
        apps/show_host/cast/cast_video_buffer_state.cpp)
    target_compile_features(kirakara_show_android_video_buffer_tests PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_android_video_buffer_tests COMMAND kirakara_show_android_video_buffer_tests)

    if(APPLE)
        enable_language(OBJCXX)
        add_executable(kirakara_show_macos_cast_http_tests
            tests/macos_cast_http_tests.cpp
            apps/show_host_macos/cast/cast_http.cpp)
        target_compile_features(kirakara_show_macos_cast_http_tests PRIVATE cxx_std_20)
        add_test(NAME kirakara_show_macos_cast_http_tests COMMAND kirakara_show_macos_cast_http_tests)

        # Exercise the real Host, AAC worker and HTTP shutdown without a display,
        # H.264 encoder, Skia build or audio output device.
        add_executable(kirakara_show_macos_cast_lifecycle_tests
            tests/macos_cast_lifecycle_tests.mm
            apps/show_host_macos/host/host.mm
            apps/show_host_macos/cast/cast.mm
            apps/show_host_macos/cast/cast_http.cpp
            apps/show_host/cast/mpeg_ts_muxer.cpp)
        target_compile_features(kirakara_show_macos_cast_lifecycle_tests PRIVATE cxx_std_20)
        set_target_properties(kirakara_show_macos_cast_lifecycle_tests PROPERTIES
            OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
        target_compile_options(kirakara_show_macos_cast_lifecycle_tests PRIVATE
            "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
        target_include_directories(kirakara_show_macos_cast_lifecycle_tests PRIVATE include)
        target_link_libraries(kirakara_show_macos_cast_lifecycle_tests PRIVATE
            "-framework Foundation" "-framework AudioToolbox" "-framework CoreImage"
            "-framework CoreVideo" "-framework CoreGraphics" "-framework Network"
            "-framework QuartzCore")
        add_test(NAME kirakara_show_macos_cast_lifecycle_tests COMMAND kirakara_show_macos_cast_lifecycle_tests)
        set_tests_properties(kirakara_show_macos_cast_http_tests
            kirakara_show_macos_cast_lifecycle_tests PROPERTIES TIMEOUT 30)
    endif()

    add_executable(kirakara_show_font_request_tests tests/font_request_tests.cpp)
    target_link_libraries(kirakara_show_font_request_tests PRIVATE Kirakara::Show)
    add_test(NAME kirakara_show_font_request_tests COMMAND kirakara_show_font_request_tests)
    add_executable(kirakara_show_tests tests/timeline_tests.cpp)
    target_link_libraries(kirakara_show_tests PRIVATE Kirakara::Show)
    add_test(NAME kirakara_show_tests COMMAND kirakara_show_tests)

    add_executable(kirakara_show_song_title_tests
        tests/song_title_tests.cpp)
    target_link_libraries(kirakara_show_song_title_tests
        PRIVATE Kirakara::Show)
    add_test(NAME kirakara_show_song_title_tests
        COMMAND kirakara_show_song_title_tests)

    add_executable(kirakara_show_processed_pcm_ring_tests
        tests/processed_pcm_ring_tests.cpp)
    target_compile_features(kirakara_show_processed_pcm_ring_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_processed_pcm_ring_tests
        COMMAND kirakara_show_processed_pcm_ring_tests)

    add_executable(kirakara_show_stage_output_lease_tests
        tests/stage_output_lease_tests.cpp)
    target_compile_features(kirakara_show_stage_output_lease_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_stage_output_lease_tests
        COMMAND kirakara_show_stage_output_lease_tests)

    add_executable(kirakara_show_stage_frame_tests
        tests/stage_frame_tests.cpp)
    target_link_libraries(kirakara_show_stage_frame_tests
        PRIVATE Kirakara::Show)
    add_test(NAME kirakara_show_stage_frame_tests
        COMMAND kirakara_show_stage_frame_tests)

    add_executable(kirakara_show_stage_overlay_tests
        tests/stage_overlay_tests.cpp)
    target_link_libraries(kirakara_show_stage_overlay_tests
        PRIVATE Kirakara::Show)
    add_test(NAME kirakara_show_stage_overlay_tests
        COMMAND kirakara_show_stage_overlay_tests)

    add_executable(kirakara_show_mpeg_ts_muxer_tests
        tests/mpeg_ts_muxer_tests.cpp
        apps/show_host/cast/mpeg_ts_muxer.cpp)
    target_compile_features(kirakara_show_mpeg_ts_muxer_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_mpeg_ts_muxer_tests
        COMMAND kirakara_show_mpeg_ts_muxer_tests)

    add_executable(kirakara_show_aac_adts_packetizer_tests
        tests/aac_adts_packetizer_tests.cpp
        apps/show_host/cast/aac_adts_packetizer.cpp)
    target_compile_features(kirakara_show_aac_adts_packetizer_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_aac_adts_packetizer_tests
        COMMAND kirakara_show_aac_adts_packetizer_tests)

    add_executable(kirakara_show_cast_pcm_resampler_tests
        tests/cast_pcm_resampler_tests.cpp
        apps/show_host/cast/cast_pcm_resampler.cpp)
    target_compile_features(kirakara_show_cast_pcm_resampler_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_cast_pcm_resampler_tests
        COMMAND kirakara_show_cast_pcm_resampler_tests)

    add_executable(kirakara_show_mpeg_ts_stream_buffer_tests
        tests/mpeg_ts_stream_buffer_tests.cpp
        apps/show_host/cast/mpeg_ts_stream_buffer.cpp)
    target_compile_features(kirakara_show_mpeg_ts_stream_buffer_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_mpeg_ts_stream_buffer_tests
        COMMAND kirakara_show_mpeg_ts_stream_buffer_tests)

    add_executable(kirakara_show_native_cast_stream_tests
        tests/native_cast_stream_tests.cpp
        apps/show_host/cast/cast_pipeline_diagnostics.cpp
        apps/show_host/cast/mpeg_ts_muxer.cpp
        apps/show_host/cast/mpeg_ts_stream_buffer.cpp
        apps/show_host/cast/native_cast_stream.cpp)
    target_compile_features(kirakara_show_native_cast_stream_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_native_cast_stream_tests
        COMMAND kirakara_show_native_cast_stream_tests)

    add_executable(kirakara_show_cast_pipeline_diagnostics_tests
        tests/cast_pipeline_diagnostics_tests.cpp
        apps/show_host/cast/cast_pipeline_diagnostics.cpp)
    target_compile_features(kirakara_show_cast_pipeline_diagnostics_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_cast_pipeline_diagnostics_tests
        COMMAND kirakara_show_cast_pipeline_diagnostics_tests)

    add_executable(kirakara_show_cast_program_clock_tests
        tests/cast_program_clock_tests.cpp
        apps/show_host/cast/cast_program_clock.cpp
        apps/show_host/cast/cast_video_buffer_state.cpp)
    target_compile_features(kirakara_show_cast_program_clock_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_cast_program_clock_tests
        COMMAND kirakara_show_cast_program_clock_tests)

    add_executable(kirakara_show_native_stage_program_clock_tests
        tests/native_stage_program_clock_tests.cpp
        apps/show_host/stage/native_stage_program_clock.cpp)
    target_compile_features(kirakara_show_native_stage_program_clock_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_native_stage_program_clock_tests
        COMMAND kirakara_show_native_stage_program_clock_tests)

    add_executable(kirakara_show_audio_cursor_projection_tests
        tests/audio_cursor_projection_tests.cpp
        apps/show_host/cast/cast_program_clock.cpp
        apps/show_host/cast/cast_video_buffer_state.cpp
        apps/show_host/stage/native_stage_program_clock.cpp)
    target_compile_features(kirakara_show_audio_cursor_projection_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_audio_cursor_projection_tests
        COMMAND kirakara_show_audio_cursor_projection_tests)

    add_executable(kirakara_show_cast_session_lifecycle_tests
        tests/cast_session_lifecycle_tests.cpp
        apps/show_host/cast/cast_session_lifecycle.cpp)
    target_compile_features(kirakara_show_cast_session_lifecycle_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_cast_session_lifecycle_tests
        COMMAND kirakara_show_cast_session_lifecycle_tests)

    add_executable(kirakara_show_d3d11_cast_capability_policy_tests
        tests/d3d11_cast_capability_policy_tests.cpp)
    target_compile_features(kirakara_show_d3d11_cast_capability_policy_tests
        PRIVATE cxx_std_20)
    add_test(NAME kirakara_show_d3d11_cast_capability_policy_tests
        COMMAND kirakara_show_d3d11_cast_capability_policy_tests)
endif()

if(WIN32)
    if(KIRAKARA_BUILD_TESTS)
        add_executable(kirakara_show_announcement_scroll_tests tests/announcement_scroll_tests.cpp)
        target_compile_features(kirakara_show_announcement_scroll_tests PRIVATE cxx_std_20)
        add_test(NAME kirakara_show_announcement_scroll_tests COMMAND kirakara_show_announcement_scroll_tests)
        add_executable(kirakara_show_hud_controller_tests tests/host_hud_controller_tests.cpp
            apps/show_host/overlay/host_hud_controller.cpp)
        target_compile_features(kirakara_show_hud_controller_tests PRIVATE cxx_std_20)
        add_test(NAME kirakara_show_hud_controller_tests COMMAND kirakara_show_hud_controller_tests)
    endif()
    if(KIRAKARA_BUILD_TESTS)
        add_executable(kirakara_show_directsound_audio_backend_tests
            tests/directsound_audio_backend_tests.cpp
            apps/show_host/audio/directsound_backend.cpp
            apps/show_host/audio/audio_decode.cpp
            apps/show_host/host/host_utils.cpp)
        target_compile_features(kirakara_show_directsound_audio_backend_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_directsound_audio_backend_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_include_directories(kirakara_show_directsound_audio_backend_tests
            PRIVATE third_party third_party/signalsmith-stretch)
        target_link_libraries(kirakara_show_directsound_audio_backend_tests
            PRIVATE mfplat mfreadwrite mfuuid ole32 dsound winmm shlwapi uuid)
        if(MINGW)
            target_link_options(kirakara_show_directsound_audio_backend_tests
                PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_directsound_audio_backend_tests
            COMMAND kirakara_show_directsound_audio_backend_tests)
        set_tests_properties(kirakara_show_directsound_audio_backend_tests
            PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

        add_executable(kirakara_show_mf_source_byte_stream_tests
            tests/mf_source_byte_stream_tests.cpp
            apps/show_host/media/mf_source_byte_stream.cpp)
        target_compile_features(kirakara_show_mf_source_byte_stream_tests PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_mf_source_byte_stream_tests PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_mf_source_byte_stream_tests PRIVATE
            mfplat mfreadwrite mfuuid ole32 uuid)
        add_test(NAME kirakara_show_mf_source_byte_stream_tests
            COMMAND kirakara_show_mf_source_byte_stream_tests)
    endif()
    add_library(kirakara_show_win32
        src/win32/program_region.cpp
        src/win32/recorded_drawing.cpp
        src/win32/font_resolver.cpp
        src/win32/d3d11_texture_surface.cpp
        src/win32/offscreen_surface.cpp
        src/win32/song_title_renderer.cpp
        src/win32/stage_compositor.cpp
        src/win32/stage_frame_resource.cpp
        src/win32/stage_window_presenter.cpp
        src/win32/swap_chain_surface.cpp
        src/win32/unified_stage_renderer.cpp
        src/win32/lyric_renderer.cpp
    )
    add_library(Kirakara::ShowWin32 ALIAS kirakara_show_win32)
    if(KIRAKARA_BUILD_TESTS)
        add_executable(kirakara_show_recorded_drawing_tests tests/recorded_drawing_tests.cpp)
        target_link_libraries(kirakara_show_recorded_drawing_tests PRIVATE Kirakara::ShowWin32 d2d1 ole32)
        if(MINGW)
            target_link_options(kirakara_show_recorded_drawing_tests PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_recorded_drawing_tests COMMAND kirakara_show_recorded_drawing_tests)
    endif()
    target_compile_features(kirakara_show_win32 PUBLIC cxx_std_20)
    target_include_directories(kirakara_show_win32
        PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
    target_link_libraries(kirakara_show_win32
        PUBLIC Kirakara::Show
        PRIVATE d2d1 d3d11 dxgi dwrite windowscodecs ole32 uuid)

    add_library(kirakara_show_host_idle_background STATIC
        apps/show_host/media/idle_background.cpp)
    target_compile_features(kirakara_show_host_idle_background PRIVATE cxx_std_20)
    target_compile_definitions(kirakara_show_host_idle_background PRIVATE NOMINMAX)
    target_link_libraries(kirakara_show_host_idle_background
        PUBLIC Kirakara::ShowWin32 PRIVATE d3d11 windowscodecs ole32 uuid)

    add_library(kirakara_show_host_hud STATIC
        apps/show_host/overlay/host_announcement_renderer.cpp
        apps/show_host/overlay/physical_hud_output.cpp
        apps/show_host/overlay/host_hud_action_renderer.cpp
        apps/show_host/overlay/host_hud_renderer.cpp
        apps/show_host/overlay/host_hud_controller.cpp
        apps/show_host/overlay/host_hud_blitter.cpp
        apps/show_host/overlay/host_hud_svg_icons.cpp
        apps/show_host/overlay/lan_state_monitor.cpp)
    target_compile_features(kirakara_show_host_hud PRIVATE cxx_std_20)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lucide/wifi.svg"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lucide/smartphone.svg"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lucide/ethernet-port.svg")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lucide/wifi.svg" KIRAKARA_HUD_WIFI_SVG)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lucide/smartphone.svg" KIRAKARA_HUD_PHONE_SVG)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lucide/ethernet-port.svg" KIRAKARA_HUD_ETHERNET_SVG)
    foreach(_svg KIRAKARA_HUD_WIFI_SVG KIRAKARA_HUD_PHONE_SVG KIRAKARA_HUD_ETHERNET_SVG)
        string(REPLACE "currentColor" "#f8fafc" ${_svg} "${${_svg}}")
    endforeach()
    foreach(_icon play pause rotate-ccw skip-forward audio-lines mic volume-1 volume-2)
        set(_file "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lucide/${_icon}.svg")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_file}")
        file(READ "${_file}" _svg)
        string(TOUPPER "${_icon}" _name)
        string(REPLACE "-" "_" _name "${_name}")
        if(_icon STREQUAL "pause" OR _icon STREQUAL "skip-forward")
            set(_color "#f59e0b")
        else()
            set(_color "#06b6d4")
        endif()
        string(REPLACE "currentColor" "${_color}" _svg "${_svg}")
        string(REPLACE "stroke-width=\"2\"" "stroke-width=\"2.4\"" _svg "${_svg}")
        set(KIRAKARA_HUD_${_name}_SVG "${_svg}")
    endforeach()
    configure_file(apps/show_host/overlay/hud_svg_data.h.in generated/hud_svg_data.h @ONLY)
    target_include_directories(kirakara_show_host_hud PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_definitions(kirakara_show_host_hud PRIVATE NOMINMAX)
    target_link_libraries(kirakara_show_host_hud
        PUBLIC Kirakara::ShowWin32 PRIVATE dcomp d3d11 dxgi dwrite windowscodecs iphlpapi ws2_32 ole32 uuid)

    add_executable(kirakara_show_demo WIN32 apps/win32_demo/main.cpp)
    target_compile_features(kirakara_show_demo PRIVATE cxx_std_20)
    target_link_libraries(kirakara_show_demo PRIVATE
        Kirakara::ShowWin32 d2d1 dwrite windowscodecs comdlg32 comctl32
        winmm mf mfplat mfuuid ole32 oleaut32 uuid)
    target_compile_definitions(kirakara_show_demo PRIVATE UNICODE _UNICODE NOMINMAX)
    if(MINGW)
        target_link_options(kirakara_show_demo PRIVATE
            -municode -static -static-libgcc -static-libstdc++)
    endif()
    set_target_properties(kirakara_show_demo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

    add_executable(kirakara_video_demo WIN32 apps/video_demo/main.cpp)
    target_compile_features(kirakara_video_demo PRIVATE cxx_std_20)
    target_link_libraries(kirakara_video_demo PRIVATE
        Kirakara::ShowWin32 d2d1 d3d11 dxgi dwmapi mf mfplat mfuuid ole32
        oleaut32 uuid shell32 shlwapi)
    target_compile_definitions(kirakara_video_demo PRIVATE UNICODE _UNICODE NOMINMAX)
    if(MINGW)
        target_link_options(kirakara_video_demo PRIVATE
            -municode -static -static-libgcc -static-libstdc++)
    endif()
    set_target_properties(kirakara_video_demo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

    if(KIRAKARA_BUILD_TESTS)
        add_executable(kirakara_show_physical_hud_output_tests
            tests/physical_hud_output_tests.cpp)
        target_compile_features(kirakara_show_physical_hud_output_tests PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_physical_hud_output_tests PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_physical_hud_output_tests
            PRIVATE kirakara_show_host_hud dcomp d3d11 dxgi ole32)
        if(MINGW)
            target_link_options(kirakara_show_physical_hud_output_tests
                PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_physical_hud_output_tests
            COMMAND kirakara_show_physical_hud_output_tests)

        add_executable(kirakara_show_native_layer_submission_tests
            tests/native_layer_submission_tests.cpp
            apps/show_host/stage/native_stage_preview_compositor.cpp)
        target_compile_definitions(kirakara_show_native_layer_submission_tests PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_native_layer_submission_tests PRIVATE
            kirakara_show_host_hud dcomp d3d11 dxgi ole32)
        if(MINGW)
            target_link_options(kirakara_show_native_layer_submission_tests PRIVATE
                -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_native_layer_submission_tests
            COMMAND kirakara_show_native_layer_submission_tests)

        add_executable(kirakara_show_native_scene_window_tests EXCLUDE_FROM_ALL
            tests/native_scene_window_tests.cpp)
        target_compile_definitions(kirakara_show_native_scene_window_tests PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_native_scene_window_tests PRIVATE
            kirakara_show_host_hud dcomp d3d11 dxgi ole32 gdi32 dwmapi)
        if(MINGW)
            target_link_options(kirakara_show_native_scene_window_tests PRIVATE
                -static -static-libgcc -static-libstdc++)
        endif()

        add_executable(kirakara_show_hud_program_layers_tests tests/host_hud_program_layers_tests.cpp
            tests/support/legacy_native_hud_program_layers.cpp)
        target_compile_definitions(kirakara_show_hud_program_layers_tests PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_hud_program_layers_tests PRIVATE kirakara_show_host_hud d3d11 dxgi ole32 windowscodecs uuid)
        if(MINGW)
            target_link_options(kirakara_show_hud_program_layers_tests PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_hud_program_layers_tests COMMAND kirakara_show_hud_program_layers_tests)

        # Opt-in GPU timestamp/60Hz performance diagnostic, excluded from CTest.
        add_executable(kirakara_show_overlay_layer_benchmark EXCLUDE_FROM_ALL tests/overlay_layer_benchmark.cpp
            tests/support/legacy_native_hud_program_layers.cpp
            apps/show_host/stage/native_stage_preview_compositor.cpp)
        target_compile_definitions(kirakara_show_overlay_layer_benchmark PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_overlay_layer_benchmark PRIVATE kirakara_show_host_hud d3d11 dxgi ole32 windowscodecs uuid psapi)
        if(MINGW)
            target_link_options(kirakara_show_overlay_layer_benchmark PRIVATE -static -static-libgcc -static-libstdc++)
        endif()

        add_executable(kirakara_show_announcement_renderer_tests tests/announcement_renderer_tests.cpp)
        target_compile_features(kirakara_show_announcement_renderer_tests PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_announcement_renderer_tests PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_announcement_renderer_tests PRIVATE kirakara_show_host_hud d3d11 ole32 windowscodecs uuid psapi)
        if(MINGW)
            target_link_options(kirakara_show_announcement_renderer_tests PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_announcement_renderer_tests COMMAND kirakara_show_announcement_renderer_tests)

        add_executable(kirakara_show_d3d11_cast_capabilities_probe
            tests/d3d11_cast_capabilities_probe.cpp
            apps/show_host/cast/d3d11_cast_capabilities.cpp)
        target_compile_features(kirakara_show_d3d11_cast_capabilities_probe
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_d3d11_cast_capabilities_probe
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_d3d11_cast_capabilities_probe
            PRIVATE d3d11 dxgi mf mfplat mfreadwrite mfuuid ole32 shlwapi uuid)
        if(MINGW)
            target_link_options(kirakara_show_d3d11_cast_capabilities_probe
                PRIVATE -municode -static -static-libgcc -static-libstdc++)
        endif()

        add_executable(kirakara_show_cast_nv12_surface_pool_tests
            tests/cast_nv12_surface_pool_tests.cpp
            apps/show_host/cast/cast_nv12_surface_pool.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/d3d11_cast_capabilities.cpp)
        target_compile_features(kirakara_show_cast_nv12_surface_pool_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_cast_nv12_surface_pool_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_cast_nv12_surface_pool_tests
            PRIVATE d3d11 dxgi mf mfplat mfreadwrite mfuuid ole32 shlwapi uuid)
        add_test(NAME kirakara_show_cast_nv12_surface_pool_tests
            COMMAND kirakara_show_cast_nv12_surface_pool_tests)

        add_executable(kirakara_show_cast_video_frame_normalizer_tests
            tests/cast_video_frame_normalizer_tests.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/cast_nv12_surface_pool.cpp
            apps/show_host/cast/cast_video_frame_normalizer.cpp)
        target_compile_features(kirakara_show_cast_video_frame_normalizer_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(
            kirakara_show_cast_video_frame_normalizer_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_cast_video_frame_normalizer_tests
            PRIVATE d3d11)
        if(MINGW)
            target_link_options(
                kirakara_show_cast_video_frame_normalizer_tests
                PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_cast_video_frame_normalizer_tests
            COMMAND kirakara_show_cast_video_frame_normalizer_tests)

        add_executable(kirakara_show_cast_overlay_renderer_tests
            tests/cast_overlay_renderer_tests.cpp
            apps/show_host/cast/cast_overlay_renderer.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp)
        target_compile_features(kirakara_show_cast_overlay_renderer_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_cast_overlay_renderer_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_cast_overlay_renderer_tests
            PRIVATE Kirakara::ShowWin32 kirakara_show_host_hud d2d1 d3d11 ole32)
        if(MINGW)
            target_link_options(kirakara_show_cast_overlay_renderer_tests
                PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_cast_overlay_renderer_tests
            COMMAND kirakara_show_cast_overlay_renderer_tests)

        add_executable(kirakara_show_d3d11_nv12_overlay_compositor_tests
            tests/d3d11_nv12_overlay_compositor_tests.cpp
            apps/show_host/cast/cast_nv12_surface_pool.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/d3d11_cast_capabilities.cpp
            apps/show_host/cast/d3d11_nv12_overlay_compositor.cpp)
        target_compile_features(
            kirakara_show_d3d11_nv12_overlay_compositor_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(
            kirakara_show_d3d11_nv12_overlay_compositor_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(
            kirakara_show_d3d11_nv12_overlay_compositor_tests
            PRIVATE Kirakara::ShowWin32 d2d1 d3d11 dxgi mf mfplat
                mfreadwrite mfuuid ole32 shlwapi uuid)
        if(MINGW)
            target_link_options(
                kirakara_show_d3d11_nv12_overlay_compositor_tests
                PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_d3d11_nv12_overlay_compositor_tests
            COMMAND kirakara_show_d3d11_nv12_overlay_compositor_tests)

        add_executable(kirakara_show_offscreen_tests
            tests/offscreen_surface_tests.cpp)
        target_link_libraries(kirakara_show_offscreen_tests
            PRIVATE Kirakara::ShowWin32 d2d1)
        add_test(NAME kirakara_show_offscreen_tests
            COMMAND kirakara_show_offscreen_tests)

        add_executable(kirakara_show_lyric_renderer_tests
            tests/lyric_renderer_tests.cpp)
        target_link_libraries(kirakara_show_lyric_renderer_tests
            PRIVATE Kirakara::ShowWin32 d2d1 ole32)
        add_test(NAME kirakara_show_lyric_renderer_tests
            COMMAND kirakara_show_lyric_renderer_tests)

        add_executable(kirakara_show_font_resolver_tests tests/font_resolver_tests.cpp)
        target_link_libraries(kirakara_show_font_resolver_tests
            PRIVATE Kirakara::ShowWin32 dwrite ole32 uuid)
        add_test(NAME kirakara_show_font_resolver_tests COMMAND kirakara_show_font_resolver_tests)

        add_executable(kirakara_show_font_draw_tests tests/font_draw_tests.cpp)
        target_link_libraries(kirakara_show_font_draw_tests
            PRIVATE Kirakara::ShowWin32 d2d1 dwrite ole32 uuid)
        add_test(NAME kirakara_show_font_draw_tests COMMAND kirakara_show_font_draw_tests)

        add_executable(kirakara_show_small_text_bitmap_tests tests/small_text_bitmap_tests.cpp)
        target_link_libraries(kirakara_show_small_text_bitmap_tests
            PRIVATE Kirakara::ShowWin32 d2d1 dwrite ole32)
        add_test(NAME kirakara_show_small_text_bitmap_tests COMMAND kirakara_show_small_text_bitmap_tests)

        add_executable(kirakara_show_song_title_renderer_tests
            tests/song_title_renderer_tests.cpp)
        target_link_libraries(kirakara_show_song_title_renderer_tests
            PRIVATE Kirakara::ShowWin32 d2d1 ole32)
        add_test(NAME kirakara_show_song_title_renderer_tests
            COMMAND kirakara_show_song_title_renderer_tests)

        add_executable(kirakara_show_stage_compositor_tests
            tests/stage_compositor_tests.cpp)
        target_link_libraries(kirakara_show_stage_compositor_tests
            PRIVATE Kirakara::ShowWin32 d2d1 d3d11 dxgi)
        add_test(NAME kirakara_show_stage_compositor_tests
            COMMAND kirakara_show_stage_compositor_tests)

        add_executable(kirakara_show_unified_stage_renderer_tests
            tests/unified_stage_renderer_tests.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/host/host_utils.cpp
            apps/show_host/media/mf_d3d11_video_decoder.cpp
            apps/show_host/media/mf_source_byte_stream.cpp)
        target_compile_definitions(kirakara_show_unified_stage_renderer_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_unified_stage_renderer_tests
            PRIVATE Kirakara::ShowWin32 d2d1 d3d11 dxgi mf mfplat mfreadwrite
                mfuuid ole32 shlwapi uuid)
        if(MINGW)
            target_link_options(kirakara_show_unified_stage_renderer_tests
                PRIVATE -municode -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_unified_stage_renderer_tests
            COMMAND kirakara_show_unified_stage_renderer_tests)

        add_executable(kirakara_show_native_stage_pipeline_diagnostics_tests
            tests/native_stage_pipeline_diagnostics_tests.cpp
            apps/show_host/stage/native_stage_pipeline_diagnostics.cpp)
        target_compile_features(
            kirakara_show_native_stage_pipeline_diagnostics_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(
            kirakara_show_native_stage_pipeline_diagnostics_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        add_test(NAME kirakara_show_native_stage_pipeline_diagnostics_tests
            COMMAND kirakara_show_native_stage_pipeline_diagnostics_tests)

        add_executable(kirakara_show_stage_texture_publication_cadence_tests
            tests/stage_texture_publication_cadence_tests.cpp)
        target_compile_features(
            kirakara_show_stage_texture_publication_cadence_tests
            PRIVATE cxx_std_20)
        add_test(NAME kirakara_show_stage_texture_publication_cadence_tests
            COMMAND kirakara_show_stage_texture_publication_cadence_tests)

        add_executable(kirakara_show_native_stage_frame_scheduler_tests
            tests/native_stage_frame_scheduler_tests.cpp)
        target_compile_features(
            kirakara_show_native_stage_frame_scheduler_tests
            PRIVATE cxx_std_20)
        add_test(NAME kirakara_show_native_stage_frame_scheduler_tests
            COMMAND kirakara_show_native_stage_frame_scheduler_tests)

        add_executable(kirakara_show_stage_window_presenter_tests
            tests/stage_window_presenter_tests.cpp)
        target_compile_definitions(kirakara_show_stage_window_presenter_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_stage_window_presenter_tests
            PRIVATE Kirakara::ShowWin32 d2d1 d3d11 dxgi ole32 uuid)
        if(MINGW)
            target_link_options(kirakara_show_stage_window_presenter_tests
                PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_stage_window_presenter_tests
            COMMAND kirakara_show_stage_window_presenter_tests)

        add_executable(kirakara_show_cast_http_server_tests
            tests/cast_http_server_tests.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/cast_http_server.cpp
            apps/show_host/cast/mpeg_ts_muxer.cpp
            apps/show_host/cast/mpeg_ts_stream_buffer.cpp
            apps/show_host/cast/native_cast_stream.cpp)
        target_compile_features(kirakara_show_cast_http_server_tests
            PRIVATE cxx_std_20)
        target_link_libraries(kirakara_show_cast_http_server_tests
            PRIVATE ws2_32)
        add_test(NAME kirakara_show_cast_http_server_tests
            COMMAND kirakara_show_cast_http_server_tests)

        add_executable(kirakara_show_native_cast_backend_tests
            tests/native_cast_backend_tests.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/cast_http_server.cpp
            apps/show_host/cast/mpeg_ts_muxer.cpp
            apps/show_host/cast/mpeg_ts_stream_buffer.cpp
            apps/show_host/cast/native_cast_backend.cpp
            apps/show_host/cast/native_cast_stream.cpp)
        target_compile_features(kirakara_show_native_cast_backend_tests
            PRIVATE cxx_std_20)
        target_link_libraries(kirakara_show_native_cast_backend_tests
            PRIVATE ws2_32)
        add_test(NAME kirakara_show_native_cast_backend_tests
            COMMAND kirakara_show_native_cast_backend_tests)

        add_executable(kirakara_show_mf_d3d11_video_decoder_tests
            tests/mf_d3d11_video_decoder_tests.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/cast_nv12_surface_pool.cpp
            apps/show_host/cast/cast_stage_renderer.cpp
            apps/show_host/cast/cast_video_frame_normalizer.cpp
            apps/show_host/cast/d3d11_cast_capabilities.cpp
            apps/show_host/host/host_utils.cpp
            apps/show_host/media/mf_d3d11_video_decoder.cpp
            apps/show_host/media/mf_source_byte_stream.cpp)
        target_compile_features(kirakara_show_mf_d3d11_video_decoder_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_mf_d3d11_video_decoder_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_mf_d3d11_video_decoder_tests
            PRIVATE kirakara_show_host_idle_background d3d11 mf mfplat mfreadwrite mfuuid
                ole32 shlwapi uuid)
        if(MINGW)
            target_link_options(kirakara_show_mf_d3d11_video_decoder_tests
                PRIVATE -municode -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_mf_d3d11_video_decoder_tests
            COMMAND kirakara_show_mf_d3d11_video_decoder_tests)

        add_executable(kirakara_show_mf_h264_encoder_probe
            tests/mf_h264_encoder_probe.cpp
            apps/show_host/cast/cast_nv12_surface_pool.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/cast_stage_renderer.cpp
            apps/show_host/cast/d3d11_bgra_to_nv12.cpp
            apps/show_host/cast/mf_d3d11_h264_encoder.cpp)
        target_compile_features(kirakara_show_mf_h264_encoder_probe
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_mf_h264_encoder_probe
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_mf_h264_encoder_probe
            PRIVATE kirakara_show_host_idle_background d3d11 mf mfplat mfreadwrite mfuuid
                ole32 uuid)
        if(MINGW)
            target_link_options(kirakara_show_mf_h264_encoder_probe
                PRIVATE -municode -static -static-libgcc -static-libstdc++)
        endif()

        add_executable(kirakara_show_mf_software_h264_encoder_tests
            tests/mf_software_h264_encoder_tests.cpp
            apps/show_host/cast/cast_nv12_surface_pool.cpp
            apps/show_host/cast/cast_pipeline_diagnostics.cpp
            apps/show_host/cast/cast_stage_renderer.cpp
            apps/show_host/cast/d3d11_bgra_to_nv12.cpp
            apps/show_host/cast/mpeg_ts_muxer.cpp
            apps/show_host/cast/mf_d3d11_h264_encoder.cpp)
        target_compile_features(kirakara_show_mf_software_h264_encoder_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_mf_software_h264_encoder_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_mf_software_h264_encoder_tests
            PRIVATE kirakara_show_host_idle_background d3d11 mf mfplat mfreadwrite mfuuid
                ole32 uuid)
        if(MINGW)
            target_link_options(kirakara_show_mf_software_h264_encoder_tests
                PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_mf_software_h264_encoder_tests
            COMMAND kirakara_show_mf_software_h264_encoder_tests)

        add_executable(kirakara_show_mf_aac_encoder_tests
            tests/mf_aac_encoder_tests.cpp
            apps/show_host/cast/aac_adts_packetizer.cpp
            apps/show_host/cast/mf_aac_encoder.cpp
            apps/show_host/host/host_utils.cpp)
        target_compile_features(kirakara_show_mf_aac_encoder_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_mf_aac_encoder_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_mf_aac_encoder_tests
            PRIVATE mf mfplat mfuuid ole32 shlwapi)
        add_test(NAME kirakara_show_mf_aac_encoder_tests
            COMMAND kirakara_show_mf_aac_encoder_tests)

        add_test(NAME kirakara_show_render_smoke
            COMMAND kirakara_show_demo
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dom-parity.lrc"
                --time=2.5
                --font-bold=0
                --ruby-bold=1
                --ruby2-bold=1
                "--export-frame=${CMAKE_BINARY_DIR}/offscreen-render-smoke.png"
                --exit-after-export)
        set_tests_properties(kirakara_show_render_smoke PROPERTIES
            FIXTURES_SETUP kirakara_rendered_frame)

        add_executable(kirakara_show_rendered_frame_tests
            tests/rendered_frame_tests.cpp)
        target_link_libraries(kirakara_show_rendered_frame_tests
            PRIVATE windowscodecs ole32 uuid)
        target_compile_definitions(kirakara_show_rendered_frame_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        if(MINGW)
            target_link_options(kirakara_show_rendered_frame_tests PRIVATE
                -municode -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME kirakara_show_rendered_frame_tests
            COMMAND kirakara_show_rendered_frame_tests
                "${CMAKE_BINARY_DIR}/offscreen-render-smoke.png")
        set_tests_properties(kirakara_show_rendered_frame_tests PROPERTIES
            FIXTURES_REQUIRED kirakara_rendered_frame)
    endif()

    # ── show_host DLL for Flutter embedding ──
    add_library(show_host SHARED
        apps/show_host/stage/native_stage_preview_compositor.cpp
        apps/show_host/overlay/host_hud.cpp
        apps/show_host/show_host_api.cpp
        apps/show_host/host/host_utils.cpp
        apps/show_host/host/host_layout.cpp
        apps/show_host/host/host_program.cpp
        apps/show_host/host/host_output.cpp
        apps/show_host/host/host_render.cpp
        apps/show_host/host/host_windows.cpp
        apps/show_host/host/host_commands.cpp
        apps/show_host/stage/native_stage_session.cpp
        apps/show_host/stage/native_stage_program_clock.cpp
        apps/show_host/stage/native_stage_pipeline_diagnostics.cpp
        apps/show_host/stage/native_stage_trace.cpp
        apps/show_host/cast/cast_session.cpp
        apps/show_host/cast/cast_session_lifecycle.cpp
        apps/show_host/audio/audio_decode.cpp
        apps/show_host/audio/directshow_backend.cpp
        apps/show_host/audio/directsound_backend.cpp
        apps/show_host/cast/aac_adts_packetizer.cpp
        apps/show_host/cast/cast_pipeline_diagnostics.cpp
        apps/show_host/cast/cast_program_clock.cpp
        apps/show_host/cast/cast_pcm_resampler.cpp
        apps/show_host/cast/cast_nv12_surface_pool.cpp
        apps/show_host/cast/cast_overlay_renderer.cpp
        apps/show_host/cast/cast_video_frame_normalizer.cpp
        apps/show_host/cast/cast_video_buffer_state.cpp
        apps/show_host/cast/d3d11_cast_capabilities.cpp
        apps/show_host/cast/cast_stage_renderer.cpp
        apps/show_host/cast/d3d11_bgra_to_nv12.cpp
        apps/show_host/cast/d3d11_nv12_overlay_compositor.cpp
        apps/show_host/cast/mf_d3d11_h264_encoder.cpp
        apps/show_host/cast/mf_aac_encoder.cpp
        apps/show_host/cast/cast_http_server.cpp
        apps/show_host/cast/mpeg_ts_muxer.cpp
        apps/show_host/cast/mpeg_ts_stream_buffer.cpp
        apps/show_host/cast/native_cast_backend.cpp
        apps/show_host/cast/native_cast_stream.cpp
        apps/show_host/media/mf_d3d11_video_decoder.cpp
        apps/show_host/media/mf_source_byte_stream.cpp
    )
    target_compile_features(show_host PRIVATE cxx_std_20)
    target_compile_definitions(show_host PRIVATE
        SHOW_HOST_EXPORTS UNICODE _UNICODE NOMINMAX)
    target_include_directories(show_host
        PRIVATE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party>
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/signalsmith-stretch>)
    target_link_libraries(show_host PRIVATE
        kirakara_show_host_idle_background kirakara_show_host_hud d2d1 d3d11 dxgi dwrite mf mfplat mfreadwrite mfuuid
        advapi32 ole32 oleaut32 quartz shlwapi strmiids uuid winmm dsound
        ws2_32)
    if(MINGW)
        target_link_options(show_host PRIVATE
            -static -static-libgcc -static-libstdc++ -Wl,--exclude-libs,ALL)
    endif()
    set_target_properties(show_host PROPERTIES
        PREFIX "lib"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

    if(KIRAKARA_BUILD_TESTS)
        add_executable(kirakara_show_cast_encoder_thread_tests tests/cast_encoder_thread_tests.cpp)
        target_compile_features(kirakara_show_cast_encoder_thread_tests PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_cast_encoder_thread_tests PRIVATE NOMINMAX)
        target_link_libraries(kirakara_show_cast_encoder_thread_tests PRIVATE user32)
        add_test(NAME kirakara_show_cast_encoder_thread_tests COMMAND kirakara_show_cast_encoder_thread_tests)
        set_tests_properties(kirakara_show_cast_encoder_thread_tests PROPERTIES TIMEOUT 15)
    endif()

    option(KIRAKARA_TEST_CAST_FAILURES "Enable fault injection in a private Windows test DLL" OFF)
    if(KIRAKARA_TEST_CAST_FAILURES AND KIRAKARA_BUILD_TESTS)
        target_compile_definitions(show_host PRIVATE KIRAKARA_TEST_CAST_FAILURES)
        add_executable(kirakara_show_cast_failure_tests tests/windows_cast_failure_tests.cpp)
        target_link_libraries(kirakara_show_cast_failure_tests PRIVATE show_host)
        target_compile_features(kirakara_show_cast_failure_tests PRIVATE cxx_std_20)
        set_target_properties(kirakara_show_cast_failure_tests PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
        add_test(NAME kirakara_show_cast_failure_tests COMMAND kirakara_show_cast_failure_tests)
        set_tests_properties(kirakara_show_cast_failure_tests PROPERTIES TIMEOUT 100)
    endif()

    set(_show_distribution_notices "")
    foreach(_notice IN ITEMS LICENSE THIRD_PARTY_NOTICES.md
            third_party/signalsmith-stretch/LICENSE.txt
            third_party/signalsmith-linear/LICENSE.txt
            third_party/lucide/LICENSE.txt)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/${_notice}")
        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${_notice}" _notice_text)
        string(APPEND _show_distribution_notices "\n=== ${_notice} ===\n${_notice_text}\n")
    endforeach()
    file(GENERATE OUTPUT "$<TARGET_FILE:show_host>.LICENSES.txt"
        CONTENT "${_show_distribution_notices}")

    if(KIRAKARA_BUILD_TESTS)
        add_executable(kirakara_show_unified_cast_smoke
            tests/show_host_unified_cast_smoke.cpp)
        target_compile_features(kirakara_show_unified_cast_smoke
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_unified_cast_smoke
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_unified_cast_smoke
            PRIVATE show_host ws2_32 psapi ole32 windowscodecs uuid)
        if(MINGW)
            target_link_options(kirakara_show_unified_cast_smoke
                PRIVATE -municode -static -static-libgcc -static-libstdc++)
        endif()
        set_target_properties(kirakara_show_unified_cast_smoke PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

        add_executable(kirakara_show_unified_native_smoke
            tests/show_host_unified_native_smoke.cpp)
        target_compile_features(kirakara_show_unified_native_smoke
            PRIVATE cxx_std_20)
        target_include_directories(kirakara_show_unified_native_smoke PRIVATE include)
        target_compile_definitions(kirakara_show_unified_native_smoke
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_unified_native_smoke
            PRIVATE show_host d3d11 dxgi psapi ole32 windowscodecs uuid)
        if(MINGW)
            target_link_options(kirakara_show_unified_native_smoke PRIVATE
                -municode -static -static-libgcc -static-libstdc++)
        endif()
        set_target_properties(kirakara_show_unified_native_smoke PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

        add_executable(kirakara_show_stage_visual_smoke
            tests/show_host_stage_visual_smoke.cpp)
        target_compile_features(kirakara_show_stage_visual_smoke
            PRIVATE cxx_std_20)
        target_include_directories(kirakara_show_stage_visual_smoke PRIVATE include)
        target_compile_definitions(kirakara_show_stage_visual_smoke
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_stage_visual_smoke
            PRIVATE show_host d3d11 dxgi)
        if(MINGW)
            target_link_options(kirakara_show_stage_visual_smoke PRIVATE
                -municode -static -static-libgcc -static-libstdc++)
        endif()
        set_target_properties(kirakara_show_stage_visual_smoke PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

        # Headless host-contract checks: playback command semantics, the output
        # lease side effects and the runtime half of the C ABI (struct sizes).
        # No media, no window and no GPU required, so this runs everywhere.
        add_executable(kirakara_show_audience_hud_tests tests/show_host_audience_hud_tests.cpp)
        target_compile_features(kirakara_show_audience_hud_tests PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_audience_hud_tests PRIVATE UNICODE _UNICODE NOMINMAX)
        target_include_directories(kirakara_show_audience_hud_tests PRIVATE third_party third_party/signalsmith-stretch)
        target_link_libraries(kirakara_show_audience_hud_tests PRIVATE show_host kirakara_show_host_hud ole32)
        if(MINGW)
            target_link_options(kirakara_show_audience_hud_tests PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        set_target_properties(kirakara_show_audience_hud_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
        add_test(NAME kirakara_show_audience_hud_tests COMMAND kirakara_show_audience_hud_tests)

        add_executable(kirakara_show_host_lifecycle_tests
            tests/show_host_lifecycle_tests.cpp)
        target_compile_features(kirakara_show_host_lifecycle_tests
            PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_host_lifecycle_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_host_lifecycle_tests
            PRIVATE show_host)
        if(MINGW)
            target_link_options(kirakara_show_host_lifecycle_tests PRIVATE
                -static -static-libgcc -static-libstdc++)
        endif()
        set_target_properties(kirakara_show_host_lifecycle_tests PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
        add_test(NAME kirakara_show_host_lifecycle_tests
            COMMAND kirakara_show_host_lifecycle_tests)

        add_executable(kirakara_show_idle_background_tests
            tests/idle_background_tests.cpp
            apps/show_host/cast/cast_stage_renderer.cpp)
        target_compile_features(kirakara_show_idle_background_tests PRIVATE cxx_std_20)
        target_compile_definitions(kirakara_show_idle_background_tests
            PRIVATE UNICODE _UNICODE NOMINMAX)
        target_link_libraries(kirakara_show_idle_background_tests
            PRIVATE show_host kirakara_show_host_idle_background d3d11 ole32)
        if(MINGW)
            target_link_options(kirakara_show_idle_background_tests
                PRIVATE -municode -static -static-libgcc -static-libstdc++)
        endif()
        set_target_properties(kirakara_show_idle_background_tests PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
        add_test(NAME kirakara_show_idle_background_tests
            COMMAND kirakara_show_idle_background_tests)

        # The exported symbol set is the Flutter FFI contract. Refactors that
        # move host code between translation units must not change it, so every
        # test run compares the built DLL against a committed baseline.
        # Regenerate intentionally with tools/show_host_abi.ps1 -Update.
        find_program(KIRAKARA_POWERSHELL NAMES powershell.exe)
        if(WIN32 AND KIRAKARA_POWERSHELL)
            if(CMAKE_OBJDUMP)
                set(KIRAKARA_ABI_OBJDUMP "${CMAKE_OBJDUMP}")
            else()
                set(KIRAKARA_ABI_OBJDUMP "objdump")
            endif()
            add_test(NAME kirakara_show_host_abi
                COMMAND "${KIRAKARA_POWERSHELL}"
                    -NoProfile -ExecutionPolicy Bypass
                    -File "${CMAKE_CURRENT_SOURCE_DIR}/tools/show_host_abi.ps1"
                    -Dll "$<TARGET_FILE:show_host>"
                    -Baseline "${CMAKE_CURRENT_SOURCE_DIR}/tests/abi/show_host_exports.txt"
                    -Objdump "${KIRAKARA_ABI_OBJDUMP}")
        endif()
    endif()
endif()

if(KIRAKARA_BUILD_SKIA)
    if(APPLE)
        if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "10.15")
            message(FATAL_ERROR "KIRAKARA_BUILD_SKIA requires macOS 10.15 or newer for std::filesystem")
        endif()
        set(_kirakara_skia_platform_sources src/skia/platform/font_platform_macos.cpp)
        if(IOS)
            set(_kirakara_ui_framework UIKit)
        else()
            set(_kirakara_ui_framework Cocoa)
            set(_kirakara_skia_platform_libs "-framework ApplicationServices")
        endif()
        list(APPEND _kirakara_skia_platform_libs
            "-framework CoreFoundation"
            "-framework CoreGraphics"
            "-framework CoreText"
            "-framework ImageIO")
    elseif(ANDROID)
        set(_kirakara_skia_platform_sources src/skia/platform/font_platform_android.cpp)
    elseif(UNIX)
        message(FATAL_ERROR "KIRAKARA_BUILD_SKIA Linux font platform backend (src/skia/platform/font_platform_linux.cpp) is not implemented yet")
    else()
        message(FATAL_ERROR "KIRAKARA_BUILD_SKIA is not configured for platform ${CMAKE_SYSTEM_NAME}")
    endif()

    set(KIRAKARA_SKIA_INCLUDE_DIR "" CACHE PATH "Path to Skia root directory containing include/core/SkCanvas.h")
    set(KIRAKARA_SKIA_LIBRARY "" CACHE FILEPATH "Path to libskia library")
    set(KIRAKARA_SKIA_DEFINITIONS "" CACHE STRING "Semicolon-separated compile definitions matching the Skia build")
    set(KIRAKARA_SKIA_EXTRA_LIBRARIES "" CACHE STRING "Additional libraries or frameworks required by static libskia")

    set(_kirakara_skia_target "")
    if(NOT (KIRAKARA_SKIA_INCLUDE_DIR AND KIRAKARA_SKIA_LIBRARY))
        find_package(skia CONFIG QUIET)
        if(TARGET skia::skia)
            set(_kirakara_skia_target skia::skia)
        elseif(TARGET skia)
            set(_kirakara_skia_target skia)
        else()
            find_package(unofficial-skia CONFIG QUIET)
            if(TARGET unofficial::skia::skia)
                set(_kirakara_skia_target unofficial::skia::skia)
            endif()
        endif()
    endif()

    if(NOT _kirakara_skia_target AND NOT (KIRAKARA_SKIA_INCLUDE_DIR AND KIRAKARA_SKIA_LIBRARY))
        message(FATAL_ERROR "Skia not found; install skia/unofficial-skia CMake package or set both KIRAKARA_SKIA_INCLUDE_DIR and KIRAKARA_SKIA_LIBRARY")
    endif()

    # Both the renderer and the host overlay must compile against the same Skia build.
    add_library(kirakara_skia_sdk INTERFACE)
    if(_kirakara_skia_target)
        target_link_libraries(kirakara_skia_sdk INTERFACE ${_kirakara_skia_target})
    else()
        target_include_directories(kirakara_skia_sdk SYSTEM INTERFACE "${KIRAKARA_SKIA_INCLUDE_DIR}")
        target_link_libraries(kirakara_skia_sdk INTERFACE "${KIRAKARA_SKIA_LIBRARY}")
    endif()
    if(KIRAKARA_SKIA_DEFINITIONS)
        target_compile_definitions(kirakara_skia_sdk INTERFACE ${KIRAKARA_SKIA_DEFINITIONS})
    endif()
    if(KIRAKARA_SKIA_EXTRA_LIBRARIES)
        target_link_libraries(kirakara_skia_sdk INTERFACE ${KIRAKARA_SKIA_EXTRA_LIBRARIES})
    endif()

    add_library(kirakara_show_skia
        ${_kirakara_skia_platform_sources}
        src/skia/font_resolver.cpp
        src/skia/lyric_renderer.cpp
        src/skia/song_title_renderer.cpp
    )
    add_library(Kirakara::ShowSkia ALIAS kirakara_show_skia)
    target_compile_features(kirakara_show_skia PUBLIC cxx_std_20)
    target_compile_options(kirakara_show_skia PRIVATE -Wall -Wextra -Wpedantic)
    target_include_directories(kirakara_show_skia
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>)
    target_link_libraries(kirakara_show_skia
        PUBLIC Kirakara::Show
        PRIVATE kirakara_skia_sdk ${_kirakara_skia_platform_libs})

    if((IOS AND KIRAKARA_BUILD_IOS_HOST) OR
       (APPLE AND NOT IOS AND (KIRAKARA_BUILD_MACOS_DEMO OR KIRAKARA_BUILD_MACOS_HOST)))
        enable_language(OBJCXX)
        add_subdirectory(apps/show_host_shared/overlay)
        add_library(kirakara_apple_render INTERFACE)
        target_compile_features(kirakara_apple_render INTERFACE cxx_std_20)
        target_compile_options(kirakara_apple_render INTERFACE
            -Wall -Wextra -Wpedantic -fobjc-arc)
        target_link_libraries(kirakara_apple_render
            INTERFACE
                kirakara_show_host_hud
                Kirakara::ShowSkia
                Kirakara::Show
                kirakara_skia_sdk
                "-framework ${_kirakara_ui_framework}"
                "-framework CoreFoundation"
                "-framework CoreGraphics"
                "-framework ImageIO"
                "-framework Foundation"
                "-framework Metal"
                "-framework MetalKit"
                "-framework QuartzCore"
                "-framework UniformTypeIdentifiers")
        if(NOT _kirakara_skia_target)
            get_filename_component(_kirakara_skia_lib_dir "${KIRAKARA_SKIA_LIBRARY}" DIRECTORY)
            foreach(_dep png jpeg webp zlib wuffs expat freetype2 skcms)
                if(EXISTS "${_kirakara_skia_lib_dir}/lib${_dep}.a")
                    target_link_libraries(kirakara_apple_render INTERFACE "${_kirakara_skia_lib_dir}/lib${_dep}.a")
                endif()
            endforeach()
        endif()
        if(NOT IOS AND KIRAKARA_BUILD_MACOS_DEMO)
            add_executable(kirakara_show_macos_demo apps/macos_demo/main.mm)
            target_link_libraries(kirakara_show_macos_demo PRIVATE kirakara_apple_render)
        endif()
        if(IOS)
            add_library(kirakara_host SHARED
                apps/show_host_ios/audience.mm
                apps/show_host_ios/cast_hls.cpp
                apps/show_host/cast/aac_adts_packetizer.cpp
                apps/show_host/cast/mpeg_ts_muxer.cpp
                apps/show_host_macos/cast/cast.mm
                apps/show_host_macos/cast/cast_video.mm)
            target_compile_definitions(kirakara_host PRIVATE KIRAKARA_BUILD_IOS_HOST)
        elseif(KIRAKARA_BUILD_MACOS_HOST)
            add_library(kirakara_host SHARED
                apps/show_host/cast/aac_adts_packetizer.cpp
                apps/show_host/cast/mpeg_ts_muxer.cpp
                apps/show_host_macos/stage/audience.mm
                apps/show_host_macos/cast/cast.mm
                apps/show_host_macos/cast/cast_http.cpp
                apps/show_host_macos/cast/cast_video.mm
            )
        endif()
        if(TARGET kirakara_host)
            target_sources(kirakara_host PRIVATE
                apps/show_host_macos/host/host.mm
                apps/show_host_macos/media/media.mm
                apps/show_host_macos/stage/stage.mm)
            set_target_properties(kirakara_host PROPERTIES OUTPUT_NAME "show_host")
            target_include_directories(kirakara_host PRIVATE third_party third_party/signalsmith-stretch)
            target_link_libraries(kirakara_host PRIVATE kirakara_apple_render
                "-framework AudioToolbox" "-framework VideoToolbox"
                "-framework AVFoundation"
                "-framework CoreAudio" "-framework CoreMedia" "-framework CoreVideo"
                "-framework Network" "-framework MediaToolbox" "-framework CoreImage")
            if(IOS)
                set_target_properties(kirakara_host PROPERTIES
                    FRAMEWORK TRUE OUTPUT_NAME KirakaraShow
                    MACOSX_FRAMEWORK_IDENTIFIER com.kirakara.show
                    MACOSX_FRAMEWORK_SHORT_VERSION_STRING "1.0"
                    MACOSX_FRAMEWORK_BUNDLE_VERSION "1"
                    BUILD_WITH_INSTALL_RPATH TRUE INSTALL_NAME_DIR "@rpath")
            else()
                include(tools/collect_host_binary.cmake)
                kirakara_collect_host_binary(kirakara_host)
            endif()
        endif()
    endif()
endif()
