set(APP_NAME rocky_tests)

set(SOURCES tests.cpp tests_projection_lifecycle.cpp tests_tessellation.cpp tests_slug_fallback.cpp
    tests_terrain_anchor.cpp tests_overlay_depth.cpp tests_overlay_lifecycle.cpp tests_texture.cpp tests_units.cpp
    tests_terrain_vectors.cpp tests_mapbox_style.cpp tests_styled_features.cpp
    tests_antimeridian.cpp tests_terrain_queries.cpp tests_geometry_pool.cpp tests_prediction.cpp
    tests_glide_landings.cpp tests_glide_planner.cpp
    tests_content_cache.cpp tests_uri_serialization.cpp catch.hpp)

add_executable(${APP_NAME} ${SOURCES})

target_link_libraries(${APP_NAME} rocky)
if(BUILD_WITH_GDAL)
    find_package(GDAL REQUIRED)
    target_link_libraries(${APP_NAME} GDAL::GDAL)
endif()

if(WIN32)
    target_link_libraries(${APP_NAME} ws2_32)
endif()

# Catch and the ECS templates can exceed the COFF section limit in MSVC debug-info builds.
target_compile_options(${APP_NAME} PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)

# Tests use json.h, which relies on nlohmann_json, which is not a public dependency of rocky
if (BUILD_WITH_JSON)
    find_package(nlohmann_json CONFIG)
    if (nlohmann_json_FOUND)
        target_link_libraries(${APP_NAME} nlohmann_json::nlohmann_json)
    endif()
endif()


if(ROCKY_TEST_QEMU)
    if(NOT CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSROOT)
        message(FATAL_ERROR "ROCKY_TEST_QEMU requires the Radxa cross-build and sysroot")
    endif()
    find_program(ROCKY_QEMU_AARCH64 qemu-aarch64 REQUIRED)
    set_property(TARGET ${APP_NAME} PROPERTY CROSSCOMPILING_EMULATOR "${ROCKY_QEMU_AARCH64};-L;${CMAKE_SYSROOT}")
endif()

if(PROJECT_IS_TOP_LEVEL AND (NOT CMAKE_CROSSCOMPILING OR ROCKY_TEST_QEMU OR CMAKE_CROSSCOMPILING_EMULATOR))
    add_test(NAME rocky.engine COMMAND ${APP_NAME} --durations yes)
    set_tests_properties(rocky.engine PROPERTIES TIMEOUT 900 FAIL_REGULAR_EXPRESSION "No tests ran")
endif()

install(TARGETS ${APP_NAME} RUNTIME DESTINATION bin)

set_target_properties(${APP_NAME} PROPERTIES FOLDER "tests")
