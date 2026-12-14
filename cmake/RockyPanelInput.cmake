# Link the board's libinput runtime without exposing host libc headers to the cross compiler.
function(rocky_panel_input target)
    find_library(ROCKY_INPUT_LIBRARY NAMES input libinput.so.10 PATHS /usr/lib/aarch64-linux-gnu REQUIRED)
    # Import only the two architecture-neutral API headers when the board sysroot is runtime-only.
    # Adding host /usr/include to the cross compiler's search path would mix libc ABIs.
    foreach(header IN ITEMS libinput libudev)
        find_path(ROCKY_${header}_INCLUDE_DIR ${header}.h)
        if(NOT ROCKY_${header}_INCLUDE_DIR)
            find_path(ROCKY_${header}_INCLUDE_DIR ${header}.h NO_CMAKE_FIND_ROOT_PATH REQUIRED)
        endif()
        configure_file("${ROCKY_${header}_INCLUDE_DIR}/${header}.h" "panel-api/${header}.h" COPYONLY)
    endforeach()
    target_include_directories(${target} SYSTEM PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/panel-api")
    target_link_libraries(${target} PRIVATE "${ROCKY_INPUT_LIBRARY}")
endfunction()
