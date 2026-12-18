get_filename_component(show_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(lucide_dir "${show_root}/third_party/lucide")

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${lucide_dir}/wifi.svg"
    "${lucide_dir}/smartphone.svg"
    "${lucide_dir}/ethernet-port.svg")
file(READ "${lucide_dir}/wifi.svg" KIRAKARA_SKIA_HUD_WIFI_SVG)
file(READ "${lucide_dir}/smartphone.svg" KIRAKARA_SKIA_HUD_PHONE_SVG)
file(READ "${lucide_dir}/ethernet-port.svg" KIRAKARA_SKIA_HUD_ETHERNET_SVG)
foreach(_svg KIRAKARA_SKIA_HUD_WIFI_SVG KIRAKARA_SKIA_HUD_PHONE_SVG KIRAKARA_SKIA_HUD_ETHERNET_SVG)
    string(REPLACE "currentColor" "#f8fafc" ${_svg} "${${_svg}}")
endforeach()
foreach(_icon play pause rotate-ccw skip-forward audio-lines mic volume-1 volume-2)
    set(_file "${lucide_dir}/${_icon}.svg")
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
    set(KIRAKARA_SKIA_HUD_${_name}_SVG "${_svg}")
endforeach()
configure_file(hud_svg_data.h.in generated/skia_hud_svg_data.h @ONLY)

add_library(kirakara_show_host_hud STATIC
    hud_controller.cpp
    hud_icons.cpp
    hud_renderer.cpp)
target_compile_options(kirakara_show_host_hud PRIVATE -Wall -Wextra -Wpedantic)
target_include_directories(kirakara_show_host_hud PRIVATE
    "${show_root}/src/skia"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(kirakara_show_host_hud PRIVATE Kirakara::ShowSkia kirakara_skia_sdk)
