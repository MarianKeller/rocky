# The Radxa XCB development files come from the target vcpkg installation.
# Keep the upstream build recipe; this overlay only corrects its dependency
# metadata so XCB is installed before Vulkan Loader is configured.
set(CURRENT_PORT_DIR "${VCPKG_ROOT_DIR}/ports/vulkan-loader")
include("${CURRENT_PORT_DIR}/portfile.cmake")
