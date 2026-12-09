set(CURRENT_PORT_DIR "${VCPKG_ROOT_DIR}/ports/netcdf-c")
set(upstream_portfile "${CURRENT_PORT_DIR}/portfile.cmake")

if(TARGET_TRIPLET STREQUAL "arm64-radxa-linux-release")
    # netCDF probes functions with try-compile. A static-library try-compile
    # cannot validate the link and falsely detects this Windows-only function.
    file(READ "${upstream_portfile}" portfile_contents)
    string(REPLACE
        [=[        ${FEATURE_OPTIONS}]=]
        [=[        ${FEATURE_OPTIONS}
        -DHAVE_FILE_LENGTH_I64=0]=]
        patched_portfile_contents
        "${portfile_contents}")

    if(patched_portfile_contents STREQUAL portfile_contents)
        message(FATAL_ERROR "Unable to apply the Radxa netCDF configuration override")
    endif()

    set(patched_portfile "${CURRENT_BUILDTREES_DIR}/radxa-portfile.cmake")
    file(WRITE "${patched_portfile}" "${patched_portfile_contents}")
    include("${patched_portfile}")
else()
    include("${upstream_portfile}")
endif()
