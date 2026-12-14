#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
source_dir="$(cd -- "$script_dir/.." && pwd)"
build_dir="${ROCKY_RADXA_BUILD_DIR:-$script_dir/arm64-radxa-linux}"
install_dir="${ROCKY_RADXA_INSTALL_DIR:-$script_dir/install-radxa}"
vcpkg_dir="${VCPKG_DIR:-$script_dir/vcpkg-linux}"

if [[ -z "${RADXA_SYSROOT:-}" || ! -d "$RADXA_SYSROOT" ]]; then
    echo "Error: RADXA_SYSROOT must name a sysroot copied from the target Radxa OS installation." >&2
    exit 1
fi

missing_sysroot_paths=()
for required_path in lib usr/include usr/lib; do
    if [[ ! -d "$RADXA_SYSROOT/$required_path" ]]; then
        missing_sysroot_paths+=("$required_path")
    fi
done
if (( ${#missing_sysroot_paths[@]} > 0 )); then
    echo "Error: RADXA_SYSROOT is incomplete; missing: ${missing_sysroot_paths[*]}" >&2
    echo "In the devcontainer, populate it with:" >&2
    echo "  bash build/sync-radxa-sysroot.sh [user@]radxa-host" >&2
    exit 1
fi

for tool in cmake ninja git aarch64-linux-gnu-gcc aarch64-linux-gnu-g++; do
    command -v "$tool" >/dev/null || {
        echo "Error: required tool '$tool' is not installed." >&2
        exit 1
    }
done

if [[ ! -f "$vcpkg_dir/scripts/buildsystems/vcpkg.cmake" ]]; then
    if [[ -e "$vcpkg_dir" ]]; then
        echo "Error: $vcpkg_dir exists but is not a vcpkg checkout." >&2
        exit 1
    fi
    git clone --branch 2026.02.27 https://github.com/microsoft/vcpkg.git "$vcpkg_dir"
fi

if [[ ! -x "$vcpkg_dir/vcpkg" ]]; then
    "$vcpkg_dir/bootstrap-vcpkg.sh" -disableMetrics
fi

cmake_fresh_args=()
if [[ "${ROCKY_RADXA_FRESH:-0}" == "1" ]]; then
    cmake_fresh_args+=(--fresh)
fi

cmake "${cmake_fresh_args[@]}" -S "$source_dir" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DROCKY_ENABLE_GCC_WARNINGS="${ROCKY_ENABLE_GCC_WARNINGS:-OFF}" \
    -DCMAKE_INSTALL_PREFIX="$install_dir" \
    -DCMAKE_TOOLCHAIN_FILE="$vcpkg_dir/scripts/buildsystems/vcpkg.cmake" \
    -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE="$source_dir/cmake/toolchains/radxa-rk3588.cmake" \
    -DVCPKG_MANIFEST_DIR="$source_dir" \
    -DVCPKG_OVERLAY_TRIPLETS="$source_dir/vcpkg-triplets" \
    -DVCPKG_TARGET_TRIPLET=arm64-radxa-linux-release \
    -DVCPKG_HOST_TRIPLET=x64-linux \
    -DROCKY_HEADLESS_PANEL=ON \
    -DROCKY_INSTALL_VCPKG_DEPENDENCY_DLLS=OFF \
    "$@"

echo "Configuration complete in $build_dir. Run build/build-radxa.sh."
