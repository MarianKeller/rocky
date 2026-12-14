cmake_minimum_required(VERSION 3.18)
project(RockyPanel LANGUAGES CXX)

include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/RockyGccWarnings.cmake")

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

set(panel_programs rocky_panel_overlay rocky_panel_supervisor)
if(ROCKY_PANEL_QT_INCLUDE)
    # The bench only needs Qt's raster painter and offscreen platform. It never links Qt into protected producers.
    find_library(panel_gui NAMES libQt6Gui.so.6 PATHS "${board_lib}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    find_library(panel_core NAMES libQt6Core.so.6 PATHS "${board_lib}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/RockyPanelInput.cmake")
    add_executable(rocky_panel_qt QtPage.cpp)
    target_include_directories(rocky_panel_qt PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../src/apps/rocky_benchmark")
    target_include_directories(rocky_panel_qt SYSTEM PRIVATE "${ROCKY_DEPENDENCY_INCLUDE}")
    target_compile_options(rocky_panel_qt PRIVATE -fPIC)
    target_include_directories(rocky_panel_qt SYSTEM PRIVATE
        "${ROCKY_PANEL_QT_INCLUDE}" "${ROCKY_PANEL_QT_INCLUDE}/QtCore" "${ROCKY_PANEL_QT_INCLUDE}/QtGui")
    target_link_libraries(rocky_panel_qt PRIVATE "${panel_gui}" "${panel_core}")
    rocky_panel_input(rocky_panel_qt)
    list(APPEND panel_programs rocky_panel_qt)
    install(PROGRAMS run-tour.sh DESTINATION bin RENAME rocky-panel-tour)
    install(FILES ../cache-tour.json ../cache-stress.json ../glide-evaluation.json DESTINATION share/rocky/benchmarks)
endif()

foreach(target IN LISTS panel_programs)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -mcpu=cortex-a76.cortex-a55)
    rocky_enable_gcc_warnings(${target})
    target_include_directories(${target} PRIVATE /usr/include/libdrm)
    target_link_options(${target} PRIVATE "-Wl,-rpath-link,${board_lib}")
    install(TARGETS ${target} RUNTIME DESTINATION bin)
endforeach()

install(FILES launch.py DESTINATION bin RENAME rocky-panel.py)
install(FILES measure_alerts.py DESTINATION bin)
