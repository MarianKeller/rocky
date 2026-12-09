set(CURRENT_PORT_DIR "${VCPKG_ROOT_DIR}/ports/hdf5")
set(upstream_portfile "${CURRENT_PORT_DIR}/portfile.cmake")

if(TARGET_TRIPLET STREQUAL "arm64-radxa-linux-release")
    # HDF5 probes optional libraries with try-compile. A static-library
    # try-compile cannot validate the link, so explicitly disable libraries
    # that do not exist on Radxa Linux.
    file(READ "${upstream_portfile}" portfile_contents)
    string(REPLACE
        [=[        ${FEATURE_OPTIONS}]=]
        [=[        ${FEATURE_OPTIONS}
        -DH5_HAVE_LIBWS2_32=0
        -DH5_HAVE_LIBWSOCK32=0
        -DH5_HAVE_LIBUCB=0]=]
        patched_portfile_contents
        "${portfile_contents}")

    if(patched_portfile_contents STREQUAL portfile_contents)
        message(FATAL_ERROR "Unable to apply the Radxa HDF5 configuration override")
    endif()

    string(REPLACE
        [=[${CMAKE_CURRENT_LIST_DIR}/vcpkg-cmake-wrapper.cmake]=]
        "${CURRENT_PORT_DIR}/vcpkg-cmake-wrapper.cmake"
        patched_portfile_contents
        "${patched_portfile_contents}")
    string(REPLACE
        [=[${CMAKE_CURRENT_LIST_DIR}/vcpkg-port-config.cmake]=]
        "${CURRENT_PORT_DIR}/vcpkg-port-config.cmake"
        patched_portfile_contents
        "${patched_portfile_contents}")

    set(patched_portfile "${CURRENT_BUILDTREES_DIR}/radxa-portfile.cmake")
    file(WRITE "${patched_portfile}" "${patched_portfile_contents}")
    include("${patched_portfile}")
else()
    include("${upstream_portfile}")
endif()
