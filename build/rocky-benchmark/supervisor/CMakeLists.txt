cmake_minimum_required(VERSION 3.18)
project(RockyPanel LANGUAGES CXX)

# Match the pinned WSI build's libdrm headers and resolve runtime libraries against the board sysroot.
set(board_lib "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-gnu")
find_library(panel_drm NAMES libdrm.so.2 PATHS "${board_lib}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_library(panel_ft NAMES libfreetype.so.6 PATHS "${board_lib}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_path(ft_include ft2build.h PATHS "${CMAKE_SYSROOT}/usr/include/freetype2" "${ROCKY_DEPENDENCY_INCLUDE}"
    NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_package(Threads REQUIRED)

add_executable(rocky_panel_supervisor Supervisor.cpp)
target_compile_options(rocky_panel_supervisor PRIVATE -idirafter/usr/include)
target_link_libraries(rocky_panel_supervisor PRIVATE "${panel_drm}" Threads::Threads)

add_executable(rocky_panel_overlay Overlay.cpp OverlayPaint.cpp)
target_include_directories(rocky_panel_overlay PRIVATE "${ft_include}")
target_link_libraries(rocky_panel_overlay PRIVATE "${panel_ft}")

foreach(target rocky_panel_overlay rocky_panel_supervisor)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -mcpu=cortex-a76.cortex-a55)
    target_include_directories(${target} PRIVATE /usr/include/libdrm)
    target_link_options(${target} PRIVATE "-Wl,-rpath-link,${board_lib}")
    install(TARGETS ${target} RUNTIME DESTINATION bin)
endforeach()

install(FILES launch.py DESTINATION bin RENAME rocky-panel.py)
