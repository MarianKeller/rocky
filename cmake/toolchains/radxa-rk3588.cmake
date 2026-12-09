set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(NOT DEFINED ENV{RADXA_SYSROOT} OR "$ENV{RADXA_SYSROOT}" STREQUAL "")
    message(FATAL_ERROR
        "RADXA_SYSROOT is not set. Point it at a sysroot copied from the target Radxa OS installation.")
endif()

file(TO_CMAKE_PATH "$ENV{RADXA_SYSROOT}" RADXA_SYSROOT_CMAKE)
if(NOT IS_DIRECTORY "${RADXA_SYSROOT_CMAKE}")
    message(FATAL_ERROR "RADXA_SYSROOT does not exist: ${RADXA_SYSROOT_CMAKE}")
endif()

set(CMAKE_SYSROOT "${RADXA_SYSROOT_CMAKE}")
set(CMAKE_FIND_ROOT_PATH "${RADXA_SYSROOT_CMAKE}")
if(DEFINED _VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    list(APPEND CMAKE_FIND_ROOT_PATH
        "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
endif()
if(DEFINED ENV{RADXA_CC} AND NOT "$ENV{RADXA_CC}" STREQUAL "")
    set(CMAKE_C_COMPILER "$ENV{RADXA_CC}" CACHE FILEPATH "Radxa C compiler")
else()
    set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc CACHE FILEPATH "Radxa C compiler")
endif()
if(DEFINED ENV{RADXA_CXX} AND NOT "$ENV{RADXA_CXX}" STREQUAL "")
    set(CMAKE_CXX_COMPILER "$ENV{RADXA_CXX}" CACHE FILEPATH "Radxa C++ compiler")
else()
    set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++ CACHE FILEPATH "Radxa C++ compiler")
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# GNU iconv is provided by glibc on Radxa OS. Some consumers (notably GDAL)
# still require concrete FindIconv cache entries when cross-compiling.
set(radxa_iconv_include "${RADXA_SYSROOT_CMAKE}/usr/include")
set(radxa_iconv_library
    "${RADXA_SYSROOT_CMAKE}/usr/lib/aarch64-linux-gnu/libc.so")
if(EXISTS "${radxa_iconv_include}/iconv.h" AND EXISTS "${radxa_iconv_library}")
    set(Iconv_INCLUDE_DIR "${radxa_iconv_include}" CACHE PATH
        "Radxa OS built-in iconv include directory")
    set(Iconv_LIBRARY "${radxa_iconv_library}" CACHE FILEPATH
        "Radxa OS library providing built-in iconv")
endif()

# Preserve vcpkg's standard Linux flag and binutils setup when this file is
# chainloaded while building a port. Recent vcpkg versions pass their root as
# _VCPKG_ROOT_DIR; VCPKG_ROOT is not necessarily defined this early.
set(radxa_vcpkg_root "")
if(DEFINED VCPKG_ROOT)
    set(radxa_vcpkg_root "${VCPKG_ROOT}")
elseif(DEFINED _VCPKG_ROOT_DIR)
    set(radxa_vcpkg_root "${_VCPKG_ROOT_DIR}")
endif()
if(EXISTS "${radxa_vcpkg_root}/scripts/toolchains/linux.cmake")
    include("${radxa_vcpkg_root}/scripts/toolchains/linux.cmake")
endif()
