set(CURRENT_PORT_DIR "${VCPKG_ROOT_DIR}/ports/gdal")
set(upstream_portfile "${CURRENT_PORT_DIR}/portfile.cmake")

if(TARGET_TRIPLET STREQUAL "arm64-radxa-linux-release")
    # GDAL's function checks cannot link executables while cross-compiling.
    # Tell it which large-file stdio names are declared by the Radxa glibc.
    file(READ "${upstream_portfile}" portfile_contents)
    string(REPLACE
        [=[        -DVCPKG_HOST_TRIPLET=${HOST_TRIPLET} # for host pkgconf in PATH]=]
        [=[        -DVCPKG_HOST_TRIPLET=${HOST_TRIPLET} # for host pkgconf in PATH
        -DHAVE_FTELL64=0
        -DHAVE_FSEEK64=0]=]
        patched_portfile_contents
        "${portfile_contents}")

    if(patched_portfile_contents STREQUAL portfile_contents)
        message(FATAL_ERROR "Unable to apply the Radxa GDAL configuration override")
    endif()

    # Keep the optional block provider confined to GDAL's raster cache in the pinned Radxa build.
    string(REPLACE "    PATCHES\n" "    PATCHES\n        \"${CMAKE_CURRENT_LIST_DIR}/rocky-raster-pool.patch\"\n"
        pooled_portfile_contents "${patched_portfile_contents}")
    if(pooled_portfile_contents STREQUAL patched_portfile_contents)
        message(FATAL_ERROR "Unable to apply the Radxa raster block pool overlay")
    endif()
    set(patched_portfile_contents "${pooled_portfile_contents}")

    # Preserve the upstream port directory for files referenced relative to the
    # portfile after executing the generated copy from the buildtrees directory.
    string(REPLACE
        [=[${CMAKE_CURRENT_LIST_DIR}/cmake-project-include.cmake]=]
        "${CURRENT_PORT_DIR}/cmake-project-include.cmake"
        patched_portfile_contents
        "${patched_portfile_contents}")
    string(REPLACE
        [=[${CMAKE_CURRENT_LIST_DIR}/vcpkg-cmake-wrapper.cmake]=]
        "${CURRENT_PORT_DIR}/vcpkg-cmake-wrapper.cmake"
        patched_portfile_contents
        "${patched_portfile_contents}")
    string(REPLACE
        [=[${CMAKE_CURRENT_LIST_DIR}/usage]=]
        "${CURRENT_PORT_DIR}/usage"
        patched_portfile_contents
        "${patched_portfile_contents}")

    set(patched_portfile "${CURRENT_BUILDTREES_DIR}/radxa-portfile.cmake")
    file(WRITE "${patched_portfile}" "${patched_portfile_contents}")
    include("${patched_portfile}")
else()
    include("${upstream_portfile}")
endif()
