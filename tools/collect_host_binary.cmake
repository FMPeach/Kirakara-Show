# Keep the original library where Gradle or Xcode expects it.
function(kirakara_collect_host_binary target)
    get_filename_component(bin_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../build/bin" ABSOLUTE)
    get_target_property(name ${target} OUTPUT_NAME)
    set(output "${bin_dir}/${CMAKE_SHARED_LIBRARY_PREFIX}${name}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    if(ANDROID)
        set(collect "${CMAKE_STRIP}" --strip-unneeded -o "${output}" "$<TARGET_FILE:${target}>")
    elseif(APPLE)
        set(arch "${CMAKE_OSX_ARCHITECTURES}")
        if(NOT arch)
            set(arch "${CMAKE_SYSTEM_PROCESSOR}")
        endif()
        if(NOT arch STREQUAL "arm64")
            return()
        endif()
        set(collect "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${target}>" "${output}")
    else()
        return()
    endif()

    set(release "$<CONFIG:Release,RelWithDebInfo,MinSizeRel>")
    add_custom_command(TARGET ${target} POST_BUILD
        BYPRODUCTS "$<${release}:${output}>"
        COMMAND "$<${release}:${CMAKE_COMMAND};-E;make_directory;${bin_dir}>"
        COMMAND "$<${release}:${collect}>"
        COMMAND_EXPAND_LISTS VERBATIM)
endfunction()
