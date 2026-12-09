set(CURRENT_PORT_DIR "${VCPKG_ROOT_DIR}/ports/libspatialite")
set(upstream_portfile "${CURRENT_PORT_DIR}/portfile.cmake")

if(TARGET_TRIPLET STREQUAL "arm64-radxa-linux-release")
    # libspatialite's Autoconf checks link the static C++ PROJ library with the
    # C compiler. Add the C++ runtime at the end of the generated LIBS list.
    file(READ "${upstream_portfile}" portfile_contents)
    string(REPLACE
        [=[set(SYSTEM_LIBS "\$LIBS")]=]
        [=[set(SYSTEM_LIBS "-lstdc++ \$LIBS")]=]
        patched_portfile_contents
        "${portfile_contents}")
    set(patched_portfile "${CURRENT_BUILDTREES_DIR}/radxa-portfile.cmake")
    file(WRITE "${patched_portfile}" "${patched_portfile_contents}")
    include("${patched_portfile}")
else()
    include("${upstream_portfile}")
endif()
